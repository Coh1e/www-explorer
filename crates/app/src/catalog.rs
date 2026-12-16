//! Portable SQLite snapshots. Only the worker opens the potentially large index.
//! A reading-state change never rewrites that index.
use crate::model::{Row, State, parent, valid_path};
use explorer_reader::Metadata;
use rusqlite::{Connection, MAIN_DB, OptionalExtension, params};

#[derive(Debug, thiserror::Error)]
pub enum Error {
    #[error("SQLite 操作失败：{0}")]
    Sql(#[from] rusqlite::Error),
    #[error("阅读状态格式错误：{0}")]
    State(#[from] serde_json::Error),
    #[error("无法识别此数据库的格式或版本，已停止写入")]
    Format,
    #[error("索引或阅读状态包含无效路径")]
    InvalidPath,
}

pub type Result<T> = std::result::Result<T, Error>;
const INDEX: i32 = 0x57574931;
const STATE: i32 = 0x57575331;

fn open(bytes: Option<&[u8]>, id: i32) -> Result<Connection> {
    let mut db = Connection::open_in_memory()?;
    db.execute_batch("PRAGMA trusted_schema=OFF; PRAGMA temp_store=MEMORY;")?;
    if let Some(bytes) = bytes {
        if !bytes.starts_with(b"SQLite format 3\0") || bytes.len() < 512 {
            return Err(Error::Format);
        }
        db.deserialize_read_exact(MAIN_DB, bytes, bytes.len(), false)?;
        let read_id: i32 = db.query_row("PRAGMA application_id", [], |r| r.get(0))?;
        let version: i32 = db.query_row("PRAGMA user_version", [], |r| r.get(0))?;
        if read_id != id || version != 1 {
            return Err(Error::Format);
        }
    } else {
        db.pragma_update(None, "application_id", id)?;
        db.pragma_update(None, "user_version", 1)?;
    }
    Ok(db)
}

pub fn read_state(bytes: &[u8]) -> Result<State> {
    let db = open(Some(bytes), STATE)?;
    let json: String = db.query_row("SELECT data FROM state WHERE id=1", [], |r| r.get(0))?;
    let state: State = serde_json::from_str(&json)?;
    if !state.validate() {
        return Err(Error::InvalidPath);
    }
    Ok(state)
}

pub fn write_state(state: &State) -> Result<Vec<u8>> {
    if !state.validate() {
        return Err(Error::InvalidPath);
    }
    let mut db = open(None, STATE)?;
    db.execute_batch("CREATE TABLE state(id INTEGER PRIMARY KEY, data TEXT NOT NULL)")?;
    db.execute(
        "INSERT INTO state VALUES(1,?1)",
        [serde_json::to_string(state)?],
    )?;
    Ok(db.serialize(MAIN_DB)?.to_vec())
}

pub struct Catalog(Connection);

/// Full text and metadata are independent jobs. Only metadata is enabled in v1.
pub trait IndexTask<Data: ?Sized = [u8]> {
    type Output;
    fn extract(&self, file: &Row, data: &Data) -> std::result::Result<Self::Output, String>;
}

impl Catalog {
    pub fn load(bytes: Option<&[u8]>) -> Result<Self> {
        let db = open(bytes, INDEX)?;
        if bytes.is_none() {
            db.execute_batch(
                "CREATE TABLE files(
                  path TEXT NOT NULL UNIQUE, folder INTEGER NOT NULL, bytes INTEGER NOT NULL,
                  modified INTEGER NOT NULL, title TEXT NOT NULL DEFAULT '', author TEXT NOT NULL DEFAULT '',
                  seen INTEGER NOT NULL, pending INTEGER NOT NULL, parent TEXT NOT NULL
                );
                CREATE INDEX probe ON files(pending) WHERE pending=1;
                CREATE INDEX priority ON files(parent) WHERE pending=1;
                CREATE INDEX children ON files(parent,folder DESC,path);
                CREATE TABLE queue(path TEXT NOT NULL UNIQUE);
                CREATE TABLE generation(seq INTEGER NOT NULL);
                INSERT INTO generation VALUES (0);"
            )?;
        }
        // A requested directory can be visited before its parent discovers it.
        // Existing v1 snapshots did not track this ordering.
        db.execute_batch(
            "CREATE TABLE IF NOT EXISTS visited(path TEXT PRIMARY KEY) WITHOUT ROWID;",
        )?;
        Ok(Self(db))
    }
    pub fn snapshot(&mut self) -> Result<Vec<u8>> {
        Ok(self.0.serialize(MAIN_DB)?.to_vec())
    }
    pub fn count(&self) -> Result<usize> {
        Ok(self
            .0
            .query_row("SELECT count(*) FROM files", [], |r| r.get::<_, i64>(0))?
            as usize)
    }
    /// A bounded first screen while the browser enumerates a previously seen
    /// directory. The real handle must still be resolved before opening any row.
    pub fn first_screen(&self, directory: &str) -> Result<Vec<Row>> {
        let mut statement = self.0.prepare_cached(
            "SELECT path,folder,bytes,modified,title,author FROM files
             WHERE parent=?1 ORDER BY folder DESC,path LIMIT 128",
        )?;
        let mut rows = statement.query([directory])?;
        let mut screen = Vec::new();
        while let Some(record) = rows.next()? {
            let item = decode(record)?;
            if valid_path(&item.path) && parent(&item.path) == directory {
                screen.push(item);
            }
        }
        Ok(screen)
    }
    /// Resume the traversal or the independent metadata tail. A browser
    /// iterator cannot survive a restart, so forget the observations of each
    /// unfinished directory before replaying it. Keep its cached metadata.
    pub fn begin(&mut self, restart: bool) -> Result<()> {
        let tx = self.0.transaction()?;
        let (traversal, metadata): (bool, bool) = tx.query_row(
            "SELECT EXISTS(SELECT 1 FROM queue),EXISTS(SELECT 1 FROM files WHERE pending=1)",
            [],
            |r| Ok((r.get(0)?, r.get(1)?)),
        )?;
        if restart || (!traversal && !metadata) {
            tx.execute_batch(
                "DELETE FROM queue; DELETE FROM visited;
                UPDATE generation SET seq=seq+1; INSERT INTO queue VALUES('')",
            )?;
        } else if traversal {
            tx.execute_batch(
                "UPDATE files SET seen=-1
                WHERE seen=(SELECT seq FROM generation) AND parent IN (SELECT path FROM queue)",
            )?;
        }
        tx.commit()?;
        Ok(())
    }
    /// Drop pending traversal without pruning files from unvisited directories.
    pub fn cancel(&self) -> Result<()> {
        self.0
            .execute_batch("DELETE FROM queue; UPDATE files SET pending=2 WHERE pending=1;")?;
        Ok(())
    }

    /// True when a foreground listing can share the current scan. If the
    /// directory is already indexed, the UI may list it independently.
    pub fn prioritize(&self, path: &str) -> Result<bool> {
        if !path.is_empty() && !valid_path(path) {
            return Err(Error::InvalidPath);
        }
        self.0.execute(
            "INSERT OR IGNORE INTO queue SELECT ?1 WHERE EXISTS(SELECT 1 FROM queue)
             AND NOT EXISTS(SELECT 1 FROM visited WHERE path=?1)",
            [path],
        )?;
        Ok(self.0.query_row(
            "SELECT EXISTS(SELECT 1 FROM queue WHERE path=?1)",
            [path],
            |r| r.get(0),
        )?)
    }

    pub fn rewind(&self, path: &str) -> Result<()> {
        self.0.execute(
            "UPDATE files SET seen=-1 WHERE parent=?1 AND seen=(SELECT seq FROM generation)",
            [path],
        )?;
        Ok(())
    }

    /// Replay the prefix already scanned when a reader joins an active
    /// enumeration. Continue by rowid so each earlier row is considered once.
    pub fn scanned(&self, path: &str, after: i64, limit: usize) -> Result<(Vec<Row>, i64)> {
        let mut stmt = self.0.prepare_cached(
            "SELECT path,folder,bytes,modified,title,author,rowid FROM files NOT INDEXED
             WHERE rowid>?1 AND parent=?2 AND seen=(SELECT seq FROM generation)
             ORDER BY rowid LIMIT ?3",
        )?;
        let mut query = stmt.query(params![after, path, limit as i64])?;
        let mut rows = Vec::new();
        let mut last = after;
        while let Some(row) = query.next()? {
            let entry = decode(row)?;
            if !valid_path(&entry.path) || parent(&entry.path) != path {
                return Err(Error::InvalidPath);
            }
            rows.push(entry);
            last = row.get(6)?;
        }
        Ok((rows, last))
    }
    pub fn next_dir(&self, priority: &str) -> Result<Option<String>> {
        let next: Option<String> = self
            .0
            .query_row(
                "SELECT path FROM queue WHERE path=?1 UNION ALL SELECT path FROM queue LIMIT 1",
                [priority],
                |r| r.get(0),
            )
            .optional()?;
        if next
            .as_ref()
            .is_some_and(|s| !s.is_empty() && !valid_path(s))
        {
            return Err(Error::InvalidPath);
        }
        Ok(next)
    }
    pub fn upsert(&mut self, rows: &[Row]) -> Result<()> {
        let tx = self.0.transaction()?;
        let seq: i64 = tx.query_row("SELECT seq FROM generation", [], |r| r.get(0))?;
        {
            let mut save=tx.prepare_cached(
                "INSERT INTO files(path,folder,bytes,modified,seen,pending,parent) VALUES(?1,?2,?3,?4,?5,?6,?7)
                 ON CONFLICT(path) DO UPDATE SET
                  pending=CASE WHEN pending!=2 AND folder=?2 AND bytes=?3 AND modified=?4 THEN pending ELSE ?6 END,
                 title=CASE WHEN folder=?2 AND bytes=?3 AND modified=?4 THEN title ELSE '' END,
                 author=CASE WHEN folder=?2 AND bytes=?3 AND modified=?4 THEN author ELSE '' END,
                 folder=?2,bytes=?3,modified=?4,seen=?5")?;
            let mut enqueue = tx.prepare_cached(
                "INSERT OR IGNORE INTO queue
                SELECT ?1 WHERE NOT EXISTS(SELECT 1 FROM visited WHERE path=?1)",
            )?;
            for row in rows {
                if !valid_path(&row.path) {
                    return Err(Error::InvalidPath);
                }
                save.execute(params![
                    row.path,
                    row.dir,
                    row.size,
                    row.modified,
                    seq,
                    row.is_book(),
                    parent(&row.path)
                ])?;
                if row.dir {
                    enqueue.execute([&row.path])?;
                }
            }
        }
        tx.commit()?;
        Ok(())
    }
    pub fn finish_dir(&mut self, path: &str) -> Result<()> {
        let tx = self.0.transaction()?;
        tx.execute("INSERT OR IGNORE INTO visited VALUES(?1)", [path])?;
        tx.execute("DELETE FROM queue WHERE path=?1", [path])?;
        if !tx.query_row("SELECT EXISTS(SELECT 1 FROM queue)", [], |r| {
            r.get::<_, bool>(0)
        })? {
            tx.execute(
                "DELETE FROM files WHERE seen!=(SELECT seq FROM generation)",
                [],
            )?;
        }
        tx.commit()?;
        Ok(())
    }

    /// A transient read error does not mean every child was deleted. Only
    /// protect the previously known subtree of a still-observed directory.
    pub fn skip_dir(&mut self, path: &str) -> Result<()> {
        self.0.execute(
            "UPDATE files SET seen=(SELECT seq FROM generation)
             WHERE path>=?1||'/' AND path<?1||'0' AND EXISTS(
               SELECT 1 FROM files WHERE path=?1 AND folder=1 AND seen=(SELECT seq FROM generation)
             )",
            [path],
        )?;
        self.finish_dir(path)
    }
    pub fn pending(&self, priority: &str) -> Result<Option<Row>> {
        let mut query=self.0.prepare_cached(
            "SELECT path,folder,bytes,modified,title,author FROM files WHERE pending=1 AND parent=?1
             AND seen=(SELECT seq FROM generation)
             UNION ALL SELECT path,folder,bytes,modified,title,author FROM files
             WHERE pending=1 AND seen=(SELECT seq FROM generation) LIMIT 1")?;
        Ok(query.query_row([priority], decode).optional()?)
    }
    pub fn set_meta(&self, file: &Row, meta: &Metadata) -> Result<()> {
        if !file.is_book() {
            return Err(Error::Format);
        }
        self.0.execute(
            "UPDATE files SET title=?1,author=?2,pending=0
            WHERE path=?3 AND bytes=?4 AND modified=?5 AND folder=0",
            params![meta.title, meta.author, file.path, file.size, file.modified],
        )?;
        Ok(())
    }

    /// Failed reads are distinct from a successful probe with empty metadata.
    /// Retry once the next scan observes this file, never in a tight loop.
    pub fn defer_meta(&self, file: &Row) -> Result<()> {
        self.0.execute(
            "UPDATE files SET pending=2 WHERE path=?1 AND bytes=?2 AND modified=?3 AND pending=1",
            params![file.path, file.size, file.modified],
        )?;
        Ok(())
    }

    /// Use a rowid cursor, not OFFSET. Callers yield to cancellation between batches.
    pub fn search(&self, query: &str, after: i64, chunk: usize) -> Result<(Vec<Row>, Option<i64>)> {
        let mut stmt = self.0.prepare_cached(
            "SELECT path,folder,bytes,modified,title,author,rowid FROM files
            WHERE rowid>?1 ORDER BY rowid LIMIT ?2",
        )?;
        let mut rows = stmt.query(params![after, chunk as i64])?;
        let mut found = Vec::new();
        let mut last = None;
        let lower = query.to_lowercase();
        let mut n = 0;
        while let Some(record) = rows.next()? {
            let file = decode(record)?;
            if valid_path(&file.path) && file.matches(&lower) {
                found.push(file);
            }
            last = Some(record.get(6)?);
            n += 1;
        }
        Ok((found, if n == chunk { last } else { None }))
    }
}

fn decode(record: &rusqlite::Row<'_>) -> rusqlite::Result<Row> {
    Ok(Row {
        path: record.get(0)?,
        dir: record.get(1)?,
        size: record.get(2)?,
        modified: record.get(3)?,
        meta: Metadata {
            title: record.get(4)?,
            author: record.get(5)?,
        },
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::model::{Position, Sort};
    fn file(path: &str) -> Row {
        Row {
            path: path.into(),
            size: 4,
            modified: 1,
            ..Row::default()
        }
    }
    #[test]
    fn portable_state_keeps_books_and_directory_selection() -> Result<()> {
        let mut s = State {
            directory: "书".into(),
            ..State::default()
        };
        s.books
            .entry("书/旅程.epub".into())
            .or_default()
            .toggle_bookmark();
        s.positions.insert(
            "书".into(),
            Position {
                selected: "书/旅程.epub".into(),
                sort: Sort::Date,
                reverse: false,
            },
        );
        let bytes = write_state(&s)?;
        assert!(bytes.starts_with(b"SQLite format 3\0"));
        assert_eq!(s, read_state(&bytes)?);
        assert!(Catalog::load(Some(&bytes)).is_err());
        s.directory = "D:/Private".into();
        assert!(write_state(&s).is_err());
        assert!(read_state(&[0; 512]).is_err());
        Ok(())
    }
    #[test]
    fn checkpoint_and_incremental_metadata() -> Result<()> {
        let mut db = Catalog::load(None)?;
        db.begin(false)?;
        db.upsert(&[
            Row {
                dir: true,
                ..file("A")
            },
            file("vault.kdbx"),
            file("gone.txt"),
        ])?;
        db.finish_dir("")?;
        let mut db = Catalog::load(Some(&db.snapshot()?))?;
        db.begin(false)?;
        assert_eq!(db.next_dir("")?.as_deref(), Some("A"));
        let mut book = file("A/Rust.PDF");
        db.upsert(std::slice::from_ref(&book))?;
        db.finish_dir("A")?;
        assert_eq!(db.first_screen("A")?, vec![book.clone()]);
        assert_eq!(db.first_screen("")?[0].path, "A");
        assert_eq!(db.pending("A")?, Some(book.clone()));
        let meta = Metadata {
            title: "Rust Book".into(),
            author: "Somebody".into(),
        };
        db.set_meta(&book, &meta)?;
        assert!(db.set_meta(&file("vault.kdbx"), &meta).is_err());
        assert_eq!(db.search("smbdy", 0, 100)?.0.len(), 1);
        db.begin(false)?;
        db.upsert(&[Row {
            dir: true,
            ..file("A")
        }])?;
        db.finish_dir("")?;
        db.upsert(std::slice::from_ref(&book))?;
        db.finish_dir("A")?;
        assert!(db.pending("")?.is_none());
        // Both the PDF and its parent directory remain.
        assert_eq!(db.count()?, 2);
        assert!(db.search("gone", 0, 10)?.0.is_empty());
        book.modified += 1;
        db.upsert(std::slice::from_ref(&book))?;
        assert_eq!(db.pending("")?, Some(book));
        assert!(db.search("smbdy", 0, 10)?.0.is_empty());
        Ok(())
    }
    #[test]
    fn cancellation_keeps_known_files_but_removes_the_resume_point() -> Result<()> {
        let mut db = Catalog::load(None)?;
        db.begin(false)?;
        db.upsert(&[
            Row {
                dir: true,
                ..file("next")
            },
            file("keep.txt"),
        ])?;
        db.finish_dir("")?;
        db.cancel()?;
        let mut db = Catalog::load(Some(&db.snapshot()?))?;
        assert!(db.next_dir("").is_ok_and(|p| p.is_none()));
        assert_eq!(db.count()?, 2);
        db.begin(false)?;
        assert_eq!(db.next_dir("next")?.as_deref(), Some(""));
        Ok(())
    }
    #[test]
    fn replay_prunes_only_missing_rows_from_unfinished_directories() -> Result<()> {
        let mut db = Catalog::load(None)?;
        db.begin(false)?;
        db.upsert(&[
            file("complete.txt"),
            Row {
                dir: true,
                ..file("A")
            },
        ])?;
        db.finish_dir("")?;
        db.upsert(&[file("A/deleted.pdf"), file("A/changed.pdf")])?;
        let mut db = Catalog::load(Some(&db.snapshot()?))?;
        db.begin(false)?;
        assert_eq!(db.next_dir("")?.as_deref(), Some("A"));
        assert!(db.scanned("A", 0, 10)?.0.is_empty());
        assert!(db.pending("A")?.is_none());
        db.upsert(&[file("A/changed.pdf"), file("A/new.pdf")])?;
        db.finish_dir("A")?;
        assert_eq!(db.count()?, 4);
        assert!(db.search("deleted", 0, 10)?.0.is_empty());
        assert_eq!(db.first_screen("")?.len(), 2);
        Ok(())
    }

    #[test]
    fn metadata_resumes_without_a_new_traversal_and_failures_retry_on_rescan() -> Result<()> {
        let book = file("book.epub");
        let mut db = Catalog::load(None)?;
        db.begin(false)?;
        db.upsert(std::slice::from_ref(&book))?;
        db.finish_dir("")?;
        let mut db = Catalog::load(Some(&db.snapshot()?))?;
        db.begin(false)?;
        assert!(db.next_dir("")?.is_none());
        assert_eq!(db.pending("")?, Some(book.clone()));
        db.defer_meta(&book)?;
        assert!(db.pending("")?.is_none());
        for restart in [false, true] {
            db.begin(restart)?;
            assert_eq!(db.next_dir("")?.as_deref(), Some(""));
            db.upsert(std::slice::from_ref(&book))?;
            db.finish_dir("")?;
            assert_eq!(db.pending("")?, Some(book.clone()));
            db.defer_meta(&book)?;
        }
        Ok(())
    }

    #[test]
    fn priority_can_precede_parent_and_replay_an_active_listing() -> Result<()> {
        let mut db = Catalog::load(None)?;
        db.begin(false)?;
        assert!(db.prioritize("../invalid").is_err());
        assert!(db.prioritize("A/B")?);
        assert_eq!(db.next_dir("A/B")?.as_deref(), Some("A/B"));
        db.upsert(&[file("A/B/first"), file("A/B/second")])?;
        let (first, token) = db.scanned("A/B", 0, 1)?;
        assert_eq!(first, vec![file("A/B/first")]);
        assert_eq!(db.scanned("A/B", token, 1)?.0, vec![file("A/B/second")]);
        db.finish_dir("A/B")?;
        db.upsert(&[Row {
            dir: true,
            ..file("A")
        }])?;
        db.finish_dir("")?;
        db.upsert(&[Row {
            dir: true,
            ..file("A/B")
        }])?;
        assert!(!db.prioritize("A/B")?);
        db.finish_dir("A")?;
        assert!(db.next_dir("A/B")?.is_none());
        assert_eq!(db.count()?, 4);
        Ok(())
    }

    #[test]
    fn inaccessible_directory_does_not_erase_known_children() -> Result<()> {
        let mut db = Catalog::load(None)?;
        let folder = Row {
            dir: true,
            ..file("A")
        };
        db.begin(false)?;
        db.upsert(&[folder.clone(), file("A-other.txt")])?;
        db.finish_dir("")?;
        db.upsert(&[file("A/keep.txt")])?;
        db.finish_dir("A")?;
        db.begin(false)?;
        db.upsert(&[folder])?;
        db.finish_dir("")?;
        db.skip_dir("A")?;
        assert_eq!(db.count()?, 2);
        assert_eq!(db.first_screen("A")?, vec![file("A/keep.txt")]);
        Ok(())
    }

    #[test]
    fn large_catalog_search_is_batched() -> Result<()> {
        let mut db = Catalog::load(None)?;
        db.begin(false)?;
        for chunk in 0..100 {
            db.upsert(
                &(0..1000)
                    .map(|i| file(&format!("{chunk:03}-{i:03}.txt")))
                    .collect::<Vec<_>>(),
            )?;
        }
        db.finish_dir("")?;
        assert_eq!(db.count()?, 100_000);
        assert_eq!(db.first_screen("")?.len(), 128);
        let (batch, token) = db.search("TXT", 0, 250)?;
        assert_eq!(batch.len(), 250);
        let second = db.search("txt", token.expect("next"), 250)?.0;
        assert_ne!(batch[0].path, second[0].path);
        Ok(())
    }
}
