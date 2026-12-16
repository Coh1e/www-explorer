#include "catalog.h"
#include <string.h>

bool valid_path(const char *path)
{
    if (!path || strpbrk(path, "\\:")) return false;
    for (const char *part = path;;) {
        size_t n = strcspn(part, "/");
        if (!n || (n == 1 && *part == '.') || (n == 2 && !memcmp(part, "..", 2))) return false;
        if (part == path && n == sizeof ".www-explorer" - 1 &&
            !sqlite3_strnicmp(part, ".www-explorer", (int)n)) return false;
        if (!part[n]) return true;
        part += n+1;
    }
}

bool book_path(const char *path)
{
    const char *ext = strrchr(path, '.');
    return ext && (!sqlite3_stricmp(ext, ".pdf") || !sqlite3_stricmp(ext, ".epub") ||
                   !sqlite3_stricmp(ext, ".fb2") || !sqlite3_stricmp(ext, ".cbz"));
}

static size_t rune(const char *s)
{
    size_t len = 1;
    while (((unsigned char)s[len] & 0xc0) == 0x80) ++len;
    return len;
}

bool fuzzy(const char *text, const char *query)
{
    while (*query && *text) {
        size_t len = rune(text);
        if (len == rune(query) && !sqlite3_strnicmp(text, query, (int)len)) query += len;
        text += len;
    }
    return !*query;
}

static int sql(sqlite3 *db, const char *query)
{
    return sqlite3_exec(db, query, NULL, NULL, NULL);
}

static int finish(sqlite3 *db, int result)
{
    if (result == SQLITE_OK) result = sql(db, "COMMIT");
    if (result != SQLITE_OK) sql(db, "ROLLBACK");
    return result;
}

static int prepare(sqlite3 *db, sqlite3_stmt **s, const char *query)
{
    return sqlite3_prepare_v2(db, query, -1, s, NULL);
}

static int execute(sqlite3_stmt *s)
{
    int result = sqlite3_step(s);
    sqlite3_reset(s);
    return result == SQLITE_DONE ? SQLITE_OK : result;
}

static int single(sqlite3 *db, const char *query, const char *path)
{
    sqlite3_stmt *s = NULL;
    int rc = prepare(db, &s, query);
    if (!rc) rc = sqlite3_bind_text(s, 1, path, -1, SQLITE_STATIC);
    if (!rc) rc = execute(s);
    sqlite3_finalize(s);
    return rc;
}

static int restore(sqlite3 *db, int kind, const void *data, sqlite3_int64 size)
{
    if (size < 512 || size > 0x7fffffff || memcmp(data, "SQLite format 3", 16))
        return SQLITE_NOTADB;
    unsigned char *copy = sqlite3_malloc64(size);
    if (!copy) return SQLITE_NOMEM;
    memcpy(copy, data, (size_t)size);
    int rc = sqlite3_deserialize(db, "main", copy, size, size,
        SQLITE_DESERIALIZE_FREEONCLOSE | SQLITE_DESERIALIZE_RESIZEABLE);
    if (rc) return rc;
    sqlite3_stmt *s = NULL;
    rc = prepare(db, &s, "SELECT application_id,user_version FROM pragma_application_id,"
                          "pragma_user_version");
    if (!rc && (sqlite3_step(s) != SQLITE_ROW || sqlite3_column_int(s, 0) != kind ||
                sqlite3_column_int(s, 1) != 1)) rc = SQLITE_NOTADB;
    sqlite3_finalize(s);
    return rc;
}

int db_open(sqlite3 **out, int kind, const void *bytes, sqlite3_int64 size)
{
    *out = NULL;
    if ((kind != INDEX_DB && kind != STATE_DB) || (!bytes && size)) return SQLITE_MISUSE;
    sqlite3 *db = NULL;
    int rc = sqlite3_open(":memory:", &db);
    if (!rc) rc = sql(db, "PRAGMA trusted_schema=OFF;PRAGMA temp_store=MEMORY;");
    if (!rc && bytes) rc = restore(db, kind, bytes, size);
    if (!rc && !bytes) {
        rc = sql(db, "PRAGMA user_version=1");
        if (!rc && kind == STATE_DB)
            rc = sql(db, "PRAGMA application_id=0x57575331;"
                "CREATE TABLE state(id INTEGER PRIMARY KEY,data TEXT NOT NULL)");
        else if (!rc)
            rc = sql(db, "PRAGMA application_id=0x57574931;"
                "CREATE TABLE files(path TEXT NOT NULL UNIQUE,folder INTEGER NOT NULL,"
                "bytes INTEGER NOT NULL,modified INTEGER NOT NULL,title TEXT NOT NULL DEFAULT '',"
                "author TEXT NOT NULL DEFAULT '',seen INTEGER NOT NULL,pending INTEGER NOT NULL,"
                "parent TEXT NOT NULL);"
                "CREATE INDEX probe ON files(pending) WHERE pending=1;"
                "CREATE INDEX priority ON files(parent) WHERE pending=1;"
                "CREATE INDEX children ON files(parent,folder DESC,path);"
                "CREATE TABLE queue(path TEXT NOT NULL UNIQUE);"
                "CREATE TABLE generation(seq INTEGER NOT NULL);INSERT INTO generation VALUES(0)");
    }
    if (!rc && kind == INDEX_DB)
        rc = sql(db, "CREATE TABLE IF NOT EXISTS visited(path TEXT PRIMARY KEY) WITHOUT ROWID");
    if (rc) sqlite3_close(db);
    else *out = db;
    return rc;
}

int db_begin_scan(sqlite3 *db, bool restart)
{
    int rc = sql(db, "BEGIN");
    if (rc) return rc;
    sqlite3_stmt *s = NULL;
    rc = prepare(db, &s, "SELECT EXISTS(SELECT 1 FROM queue),"
                        "EXISTS(SELECT 1 FROM files WHERE pending=1)");
    if (!rc) {
        int step = sqlite3_step(s);
        if (step != SQLITE_ROW) rc = step;
        else restart |= !sqlite3_column_int(s, 0) && !sqlite3_column_int(s, 1);
    }
    sqlite3_finalize(s);
    if (!rc) rc = sql(db, restart ?
        "DELETE FROM queue;DELETE FROM visited;UPDATE generation SET seq=seq+1;"
        "INSERT INTO queue VALUES('')" :
        "UPDATE files SET seen=-1 WHERE seen=(SELECT seq FROM generation) "
        "AND parent IN (SELECT path FROM queue)");
    return finish(db, rc);
}

int db_cancel(sqlite3 *db)
{
    int rc = sql(db, "BEGIN");
    return rc ? rc : finish(db, sql(db, "DELETE FROM queue;UPDATE files SET pending=2 WHERE pending=1"));
}

int db_observe(sqlite3 *db, const FileRow *rows, int count)
{
    int rc = sql(db, "BEGIN");
    if (rc) return rc;
    sqlite3_stmt *save = NULL, *queue = NULL;
    rc = prepare(db, &save,
        "INSERT INTO files(path,folder,bytes,modified,seen,pending,parent) "
        "VALUES(?1,?2,?3,?4,(SELECT seq FROM generation),?5,?6) "
        "ON CONFLICT(path) DO UPDATE SET "
        "pending=CASE WHEN pending!=2 AND folder=?2 AND bytes=?3 AND modified=?4 THEN pending ELSE ?5 END,"
        "title=CASE WHEN folder=?2 AND bytes=?3 AND modified=?4 THEN title ELSE '' END,"
        "author=CASE WHEN folder=?2 AND bytes=?3 AND modified=?4 THEN author ELSE '' END,"
        "folder=?2,bytes=?3,modified=?4,seen=excluded.seen,parent=?6");
    if (!rc) rc = prepare(db, &queue, "INSERT OR IGNORE INTO queue SELECT ?1 "
        "WHERE NOT EXISTS(SELECT 1 FROM visited WHERE path=?1)");
    for (int i = 0; i < count && !rc; ++i) {
        const FileRow *r = &rows[i];
        if (!valid_path(r->path)) { rc = SQLITE_CONSTRAINT; break; }
        const char *slash = strrchr(r->path, '/');
        rc = sqlite3_bind_text(save, 1, r->path, -1, SQLITE_STATIC);
        if (!rc) rc = sqlite3_bind_int(save, 2, r->folder);
        if (!rc) rc = sqlite3_bind_int64(save, 3, r->size);
        if (!rc) rc = sqlite3_bind_int64(save, 4, r->modified);
        if (!rc) rc = sqlite3_bind_int(save, 5, !r->folder && book_path(r->path));
        if (!rc) rc = sqlite3_bind_text(save, 6, r->path, slash ? (int)(slash-r->path) : 0, SQLITE_STATIC);
        if (!rc) rc = execute(save);
        if (!rc && r->folder) {
            rc = sqlite3_bind_text(queue, 1, r->path, -1, SQLITE_STATIC);
            if (!rc) rc = execute(queue);
        }
    }
    sqlite3_finalize(save);
    sqlite3_finalize(queue);
    return finish(db, rc);
}

int db_finish(sqlite3 *db, const char *dir, bool unreadable)
{
    if (*dir && !valid_path(dir)) return SQLITE_CONSTRAINT;
    if (unreadable && !*dir) return SQLITE_IOERR;
    int rc = sql(db, "BEGIN");
    if (rc) return rc;
    if (unreadable) rc = single(db, "UPDATE files SET seen=(SELECT seq FROM generation) "
        "WHERE path>=?1||'/' AND path<?1||'0' AND EXISTS(SELECT 1 FROM files "
        "WHERE path=?1 AND folder=1 AND seen=(SELECT seq FROM generation))", dir);
    if (!rc) rc = single(db, "INSERT OR IGNORE INTO visited VALUES(?1)", dir);
    if (!rc) rc = single(db, "DELETE FROM queue WHERE path=?1", dir);
    if (!rc) rc = sql(db, "DELETE FROM files WHERE NOT EXISTS(SELECT 1 FROM queue) "
        "AND seen!=(SELECT seq FROM generation)");
    return finish(db, rc);
}

int db_prioritize(sqlite3 *db, const char *dir)
{
    if (*dir && !valid_path(dir)) return SQLITE_CONSTRAINT;
    return single(db, "INSERT OR IGNORE INTO queue SELECT ?1 WHERE EXISTS(SELECT 1 FROM queue)"
        " AND NOT EXISTS(SELECT 1 FROM visited WHERE path=?1)", dir);
}

static int string_result(sqlite3_stmt *s, int col, char **out)
{
    const char *value = (const char *)sqlite3_column_text(s, col);
    if (!value || strlen(value) != (size_t)sqlite3_column_bytes(s, col)) return SQLITE_CORRUPT;
    *out = sqlite3_mprintf("%s", value);
    return *out ? SQLITE_OK : SQLITE_NOMEM;
}

int db_next(sqlite3 *db, const char *priority, char **out)
{
    *out = NULL;
    sqlite3_stmt *s = NULL;
    int rc = prepare(db, &s, "SELECT path FROM queue WHERE path=?1 UNION ALL "
                            "SELECT path FROM queue LIMIT 1");
    if (!rc) rc = sqlite3_bind_text(s, 1, priority, -1, SQLITE_STATIC);
    if (!rc) {
        rc = sqlite3_step(s);
        if (rc == SQLITE_DONE) rc = SQLITE_OK;
        else if (rc == SQLITE_ROW) {
            rc = string_result(s, 0, out);
            if (!rc && **out && !valid_path(*out)) {
                sqlite3_free(*out);
                *out = NULL;
                rc = SQLITE_CORRUPT;
            }
        }
    }
    sqlite3_finalize(s);
    return rc;
}

int db_metadata(sqlite3 *db, const FileRow *r, const char *title, const char *author)
{
    if (r->folder || !valid_path(r->path) || !book_path(r->path)) return SQLITE_CONSTRAINT;
    sqlite3_stmt *s = NULL;
    int rc = prepare(db, &s, "UPDATE files SET title=?1,author=?2,pending=?3 "
        "WHERE path=?4 AND bytes=?5 AND modified=?6 AND folder=0 AND pending=1");
    if (!rc) rc = sqlite3_bind_text(s, 1, title ? title : "", -1, SQLITE_STATIC);
    if (!rc) rc = sqlite3_bind_text(s, 2, author ? author : "", -1, SQLITE_STATIC);
    if (!rc) rc = sqlite3_bind_int(s, 3, title || author ? 0 : 2);
    if (!rc) rc = sqlite3_bind_text(s, 4, r->path, -1, SQLITE_STATIC);
    if (!rc) rc = sqlite3_bind_int64(s, 5, r->size);
    if (!rc) rc = sqlite3_bind_int64(s, 6, r->modified);
    if (!rc) rc = execute(s);
    sqlite3_finalize(s);
    return rc;
}

static const char *text_column(sqlite3_stmt *s, int column)
{
    const char *v = (const char *)sqlite3_column_text(s, column);
    return v && strlen(v) == (size_t)sqlite3_column_bytes(s, column) ? v : NULL;
}

int db_search(sqlite3 *db, const char *query, sqlite3_int64 *cursor, int limit,
              int (*emit)(void *, const FileRow *, const char *, const char *), void *arg)
{
    if (limit <= 0 || !query || !emit) return SQLITE_MISUSE;
    sqlite3_stmt *s = NULL;
    int rc = prepare(db, &s, "SELECT path,folder,bytes,modified,title,author,rowid "
        "FROM files WHERE rowid>?1 ORDER BY rowid LIMIT ?2");
    if (!rc) rc = sqlite3_bind_int64(s, 1, *cursor);
    if (!rc) rc = sqlite3_bind_int(s, 2, limit);
    int n = 0;
    sqlite3_int64 last = *cursor;
    while (!rc) {
        int step = sqlite3_step(s);
        if (step == SQLITE_DONE) break;
        if (step != SQLITE_ROW) { rc = step; break; }
        ++n;
        last = sqlite3_column_int64(s, 6);
        FileRow r = {text_column(s, 0), sqlite3_column_int(s, 1) != 0,
                     sqlite3_column_int64(s, 2), sqlite3_column_int64(s, 3)};
        if (!valid_path(r.path)) continue;
        bool book = !r.folder && book_path(r.path);
        const char *title = book ? text_column(s, 4) : "";
        const char *author = book ? text_column(s, 5) : "";
        if (!title || !author) { rc = SQLITE_CORRUPT; break; }
        if (fuzzy(r.path, query) || fuzzy(title, query) || fuzzy(author, query))
            rc = emit(arg, &r, title, author);
    }
    sqlite3_finalize(s);
    if (!rc) *cursor = n == limit ? last : 0;
    return rc;
}

/* Each row is a path plus a flag indicating whether the root is permitted. */
static int validate_state(sqlite3 *db, const char *json)
{
    sqlite3_stmt *s = NULL;
    int rc = prepare(db, &s,
        "SELECT json_type(?1)='object' AND coalesce(json_type(?1,'$.directory'),'text')='text' "
        "AND coalesce(json_type(?1,'$.positions'),'object')='object' "
        "AND coalesce(json_type(?1,'$.books'),'object')='object' "
        "AND coalesce(json_type(?1,'$.browser_pdf'),'false') IN ('true','false') "
        "AND NOT EXISTS(SELECT 1 FROM json_each(?1,'$.positions') WHERE type!='object' "
        "OR coalesce(json_type(value,'$.selected'),'text')!='text' "
        "OR coalesce(json_extract(value,'$.sort'),'Name') NOT IN ('Name','Size','Date') "
        "OR coalesce(json_type(value,'$.reverse'),'false') NOT IN ('true','false')) "
        "AND NOT EXISTS(SELECT 1 FROM json_each(?1,'$.books') AS book WHERE type!='object' "
        "OR coalesce(json_type(value,'$.page'),'integer')!='integer' "
        "OR json_extract(value,'$.page') NOT BETWEEN 0 AND 4294967295 "
        "OR coalesce(json_type(value,'$.zoom'),'real') NOT IN ('real','integer') "
        "OR coalesce(json_type(value,'$.bookmarks'),'array')!='array' "
        "OR EXISTS(SELECT 1 FROM json_each(book.value,'$.bookmarks') AS mark "
        "WHERE mark.type!='integer' OR mark.value NOT BETWEEN 0 AND 4294967295))");
    if (!rc) rc = sqlite3_bind_text(s, 1, json, -1, SQLITE_STATIC);
    if (!rc && (sqlite3_step(s) != SQLITE_ROW || !sqlite3_column_int(s, 0))) rc = SQLITE_CONSTRAINT;
    sqlite3_finalize(s);
    if (rc) return rc;
    rc = prepare(db, &s,
        "SELECT coalesce(json_extract(?1,'$.directory'),''),1 "
        "UNION ALL SELECT key,1 FROM json_each(?1,'$.positions') "
        "UNION ALL SELECT coalesce(json_extract(value,'$.selected'),''),1 FROM json_each(?1,'$.positions') "
        "UNION ALL SELECT key,0 FROM json_each(?1,'$.books')");
    if (!rc) rc = sqlite3_bind_text(s, 1, json, -1, SQLITE_STATIC);
    while (!rc) {
        int step = sqlite3_step(s);
        if (step == SQLITE_DONE) break;
        if (step != SQLITE_ROW) { rc = step; break; }
        const char *p = text_column(s, 0);
        if (!p || ((!sqlite3_column_int(s, 1) || *p) && !valid_path(p))) rc = SQLITE_CONSTRAINT;
    }
    sqlite3_finalize(s);
    return rc;
}

int state_read(sqlite3 *db, char **json)
{
    *json = NULL;
    sqlite3_stmt *s = NULL;
    int rc = prepare(db, &s, "SELECT data FROM state WHERE id=1");
    if (!rc) {
        rc = sqlite3_step(s);
        if (rc == SQLITE_ROW) rc = string_result(s, 0, json);
        else if (rc == SQLITE_DONE) rc = SQLITE_CORRUPT;
    }
    sqlite3_finalize(s);
    if (!rc) rc = validate_state(db, *json);
    if (rc) { sqlite3_free(*json); *json = NULL; }
    return rc;
}

int state_write(sqlite3 *db, const char *json)
{
    int rc = validate_state(db, json);
    return rc ? rc : single(db, "INSERT OR REPLACE INTO state(id,data) VALUES(1,?1)", json);
}
