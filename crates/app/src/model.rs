//! Relative paths and the parts of navigation that survive a move to another device.
use explorer_reader::{Metadata, ReadingState};
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;

pub const PRIVATE: &str = ".www-explorer";
pub const STATE_DB: &str = "state.sqlite3";
pub const INDEX_DB: &str = "index.sqlite3";

pub fn name(path: &str) -> &str {
    path.rsplit('/').next().unwrap_or_default()
}

pub fn parent(path: &str) -> &str {
    path.rsplit_once('/').map_or("", |v| v.0)
}

pub fn valid_part(part: &str) -> bool {
    !matches!(part, "" | "." | "..") && !part.contains(['/', '\\', '\0', ':'])
}

pub fn valid_path(path: &str) -> bool {
    path.split('/').all(valid_part)
        && !path
            .split('/')
            .next()
            .is_some_and(|s| s.eq_ignore_ascii_case(PRIVATE))
}

pub fn join(dir: &str, part: &str) -> String {
    if dir.is_empty() {
        part.into()
    } else {
        format!("{dir}/{part}")
    }
}

/// File pickers can return distinct files with the same name and no parent path.
/// Reserve all original names before assigning session-only names to duplicates.
pub fn selection_files<T>(
    selection: impl IntoIterator<Item = Result<(String, T), String>>,
) -> Result<BTreeMap<String, T>, String> {
    use std::collections::btree_map::Entry;

    let mut files = BTreeMap::new();
    let mut duplicates = BTreeMap::<String, Vec<T>>::new();
    for item in selection {
        let (path, file) = item?;
        if !valid_path(&path) {
            continue;
        }
        match files.entry(path) {
            Entry::Vacant(slot) => {
                slot.insert(file);
            }
            Entry::Occupied(slot) => duplicates.entry(slot.key().clone()).or_default().push(file),
        }
    }
    for (path, extra) in duplicates {
        let extension = name(&path)
            .rsplit_once('.')
            .filter(|(stem, _)| !stem.is_empty())
            .map_or(0, |(_, ext)| ext.len() + 1);
        let (stem, ext) = path.split_at(path.len() - extension);
        let mut suffix = 2;
        for file in extra {
            loop {
                let alias = format!("{stem} ({suffix}){ext}");
                suffix += 1;
                if let Entry::Vacant(slot) = files.entry(alias) {
                    slot.insert(file);
                    break;
                }
            }
        }
    }
    Ok(files)
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Kind {
    Folder,
    Pdf,
    Epub,
    Vault,
    Other,
}

#[derive(Default, Clone, Debug, Serialize, Deserialize, PartialEq, Eq)]
pub struct Row {
    pub path: String,
    pub dir: bool,
    pub size: i64,
    pub modified: i64,
    pub meta: Metadata,
}

impl Row {
    pub fn kind(&self) -> Kind {
        if self.dir {
            return Kind::Folder;
        }
        match name(&self.path)
            .rsplit_once('.')
            .map(|p| p.1.to_ascii_lowercase())
            .as_deref()
        {
            Some("pdf") => Kind::Pdf,
            Some("epub") => Kind::Epub,
            Some("kdbx") => Kind::Vault,
            _ => Kind::Other,
        }
    }

    pub fn is_book(&self) -> bool {
        matches!(self.kind(), Kind::Pdf | Kind::Epub)
    }

    pub fn matches(&self, needle: &str) -> bool {
        fuzzy(&self.path, needle)
            || (self.is_book()
                && (fuzzy(&self.meta.title, needle) || fuzzy(&self.meta.author, needle)))
    }
}

pub fn fuzzy(haystack: &str, lower_query: &str) -> bool {
    let mut chars = haystack.chars().flat_map(char::to_lowercase);
    lower_query.chars().all(|c| chars.any(|x| x == c))
}

#[derive(Debug, Default, Serialize, Deserialize, PartialEq, Eq, Clone, Copy)]
pub enum Sort {
    #[default]
    Name,
    Date,
    Size,
}

#[derive(Debug, Default, Serialize, Deserialize, Clone, PartialEq)]
#[serde(default)]
pub struct Position {
    pub selected: String,
    pub sort: Sort,
    pub reverse: bool,
}

impl Position {
    pub fn sort_rows(&self, rows: &mut [Row]) {
        rows.sort_unstable_by(|a, b| {
            b.dir.cmp(&a.dir).then_with(|| {
                let order = match self.sort {
                    Sort::Name => name(&a.path).cmp(name(&b.path)),
                    Sort::Date => b.modified.cmp(&a.modified),
                    Sort::Size => b.size.cmp(&a.size),
                }
                .then(a.path.cmp(&b.path));
                if self.reverse { order.reverse() } else { order }
            })
        })
    }
}

#[derive(Default, Serialize, Deserialize, Debug, PartialEq, Clone)]
#[serde(default)]
pub struct State {
    pub directory: String,
    pub positions: BTreeMap<String, Position>,
    pub books: BTreeMap<String, ReadingState>,
    pub browser_pdf: bool,
}

impl State {
    pub fn validate(&self) -> bool {
        fn root_or_path(p: &str) -> bool {
            p.is_empty() || valid_path(p)
        }
        root_or_path(&self.directory)
            && self
                .positions
                .iter()
                .all(|(dir, pos)| root_or_path(dir) && root_or_path(&pos.selected))
            && self.books.keys().all(|p| valid_path(p))
    }
}

/// Render a small overscan above and below the viewport, including at the end of a huge list.
pub fn visible(total: usize, first: usize, page: usize) -> std::ops::Range<usize> {
    let first = first.min(total.saturating_sub(page));
    first.saturating_sub(5)..total.min(first.saturating_add(page).saturating_add(5))
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn filenames_cannot_escape_the_root() {
        for p in [
            "/a",
            "../a",
            "a/./b",
            "e:/dir",
            "a\\b",
            ".WWW-explorer/index",
            "a//b",
            "",
        ] {
            assert!(!valid_path(p));
        }
        assert!(valid_path("资料/Book.PDF"));
        assert_eq!(parent("资料/Book.PDF"), "资料");
        assert!(fuzzy("Rust/Programming.pdf", "rprg"));
        assert!(fuzzy("文档/我的书.pdf", "文书"));
    }

    #[test]
    fn read_only_selection_reserves_real_names_and_keeps_every_file() {
        let paths = [
            "资料.v1.PDF",
            "资料.v1.PDF",
            "资料.v1 (2).PDF",
            "资料.v1.PDF",
            "other/资料.v1.PDF",
            "vault.kdbx",
            "vault.kdbx",
        ];
        let files = selection_files(
            paths
                .into_iter()
                .enumerate()
                .map(|(i, p)| Ok((p.into(), i))),
        )
        .expect("synthetic selection");
        assert_eq!(files.len(), paths.len());
        assert_eq!(files["资料.v1.PDF"], 0);
        assert_eq!(files["资料.v1 (2).PDF"], 2);
        assert_eq!(files["资料.v1 (3).PDF"], 1);
        assert_eq!(files["资料.v1 (4).PDF"], 3);
        assert_eq!(files["other/资料.v1.PDF"], 4);
        assert_eq!(files["vault.kdbx"], 5);
        assert_eq!(files["vault (2).kdbx"], 6);
    }

    #[test]
    fn read_only_selection_keeps_dotfiles_and_filters_private_paths() {
        let files = selection_files(
            [
                "dir.x/README",
                "dir.x/README",
                ".notes",
                ".notes",
                ".www-explorer/state.sqlite3",
                "../bad",
            ]
            .into_iter()
            .map(|path| Ok((path.into(), ()))),
        )
        .expect("synthetic selection");
        assert_eq!(files.len(), 4);
        assert!(files.contains_key("dir.x/README (2)"));
        assert!(files.contains_key(".notes (2)"));
    }

    #[test]
    fn bounded_window_at_both_ends() {
        assert_eq!(visible(0, 4, 20), 0..0);
        assert_eq!(visible(1_000_000, 0, 20), 0..25);
        assert_eq!(visible(1_000_000, 300, 20), 295..325);
        assert_eq!(visible(1_000_000, 1_000_001, 20), 999975..1_000_000);
    }
}
