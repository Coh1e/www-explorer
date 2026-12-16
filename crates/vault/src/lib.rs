//! In-memory KeePass editing. The browser owns all file access.
#![forbid(unsafe_code)]

use ov_kdbx::entries::{find_entry, find_group};
use ov_kdbx::model::{Database, Entry, Group as DbGroup};
use std::sync::Arc;
use zeroize::ZeroizeOnDrop;

mod edit;
mod password;
mod save;
#[cfg(test)]
mod tests;

pub use ov_kdbx::model::Uuid as Id;
pub use password::generate_password;

pub const IDLE_SECONDS: i64 = 5 * 60;

/// Unix seconds. Check again on focus because timers can be suspended.
pub fn expired(last_activity: i64, now: i64) -> bool {
    now < last_activity || now.saturating_sub(last_activity) >= IDLE_SECONDS
}

/// Never display parser diagnostics: names, XML and field content can occur
/// in errors, including those from malformed or unsupported files.
#[derive(Debug, PartialEq, Eq, thiserror::Error)]
pub enum Error {
    #[error("无法解锁。请检查主密码、文件完整性和 KDBX 格式。")]
    Unlock,
    #[error("无法确认能无损保留此密码库的数据及加密设置，已阻止覆盖。")]
    Unsupported,
    #[error("无法获得安全随机数。")]
    Random,
    #[error("条目、分组或历史版本不存在。")]
    Missing,
    #[error("此操作不适用于根目录或回收站。")]
    Location,
    #[error("请先移走分组中的条目和子分组。")]
    Nonempty,
    #[error("请输入分组名称。")]
    Name,
    #[error("此操作将永久删除条目，请再次确认。")]
    Confirmation,
    #[error("生成加密密码库失败，原文件未修改。")]
    Encode,
    #[error("新密码库未通过完整性校验，已阻止覆盖。")]
    Verification,
    #[error("原文件已更改，未覆盖。请上锁后重新打开密码库。")]
    Conflict,
    #[error("写回内容与已验证的密码库不一致，请检查加密备份。")]
    Readback,
}

pub type Result<T> = std::result::Result<T, Error>;

/// No Debug/serialization implementations for decrypted application data.
#[derive(Clone, Default, PartialEq, Eq, ZeroizeOnDrop)]
pub struct Fields {
    pub title: String,
    pub username: String,
    pub password: String,
    pub url: String,
    pub notes: String,
}

impl From<&Entry> for Fields {
    fn from(entry: &Entry) -> Self {
        Self {
            title: entry.title().into(),
            username: entry.field_text("UserName").into(),
            password: entry.field_text("Password").into(),
            url: entry.field_text("URL").into(),
            notes: entry.field_text("Notes").into(),
        }
    }
}

#[derive(Clone)]
pub struct Group {
    pub id: Id,
    pub parent: Option<Id>,
    pub name: String,
    pub trash: bool,
}

#[derive(Clone)]
pub struct Item {
    pub id: Id,
    pub group: Id,
    pub title: String,
    pub username: String,
    pub trash: bool,
}

impl Item {
    fn new(entry: &Entry, group: Id, trash: bool) -> Self {
        Self {
            id: entry.uuid,
            group,
            title: entry.title().into(),
            username: entry.field_text("UserName").into(),
            trash,
        }
    }
}

#[derive(Clone)]
pub struct Revision {
    pub time: i64,
    pub fields: Fields,
}

/// Drop all copies on lock. OpenVireo zeroizes the derived key, entry
/// strings and binaries. Plaintext passwords are never needed again.
#[derive(Clone)]
pub struct Vault {
    db: Database,
    key: save::PasswordHash,
    // Share the original ciphertext across drafts until the first save.
    unchecked_source: Option<Arc<[u8]>>,
    original: [u8; 32],
    pending: Option<[u8; 32]>,
}

impl Vault {
    pub fn root(&self) -> Id {
        self.db.root.uuid
    }

    fn in_trash(&self, group: Id) -> bool {
        self.db
            .meta
            .recycle_bin_uuid
            .and_then(|id| find_group(&self.db.root, id))
            .and_then(|bin| find_group(bin, group))
            .is_some()
    }

    pub fn groups(&self) -> Vec<Group> {
        fn walk(
            group: &DbGroup,
            parent: Option<Id>,
            bin: Option<Id>,
            trash: bool,
            out: &mut Vec<Group>,
        ) {
            let trash = trash || Some(group.uuid) == bin;
            out.push(Group {
                id: group.uuid,
                parent,
                name: group.name.clone(),
                trash,
            });
            for child in &group.groups {
                walk(child, Some(group.uuid), bin, trash, out);
            }
        }
        let mut groups = Vec::new();
        walk(
            &self.db.root,
            None,
            self.db.meta.recycle_bin_uuid,
            false,
            &mut groups,
        );
        groups
    }

    pub fn entries(&self, group: Id) -> Vec<Item> {
        let trash = self.in_trash(group);
        let Some(parent) = find_group(&self.db.root, group) else {
            return Vec::new();
        };
        parent
            .entries
            .iter()
            .map(|entry| Item::new(entry, group, trash))
            .collect()
    }

    /// In-memory search of visible entry fields. Never match password,
    /// protected custom data, notes, revisions or the entire trash subtree.
    pub fn search(&self, query: &str) -> Vec<Item> {
        fn search_group(
            group: &DbGroup,
            bin: Option<Id>,
            enabled: bool,
            query: &str,
            out: &mut Vec<Item>,
        ) {
            if Some(group.uuid) == bin {
                return;
            }
            let enabled = group.enable_searching.unwrap_or(enabled);
            if enabled {
                for e in &group.entries {
                    if ["Title", "UserName", "URL"]
                        .iter()
                        .any(|key| e.field_text(key).to_lowercase().contains(query))
                    {
                        out.push(Item::new(e, group.uuid, false));
                    }
                }
            }
            for child in &group.groups {
                search_group(child, bin, enabled, query, out);
            }
        }
        let mut results = Vec::new();
        search_group(
            &self.db.root,
            self.db.meta.recycle_bin_uuid,
            true,
            &query.trim().to_lowercase(),
            &mut results,
        );
        results
    }

    fn get(&self, id: Id) -> Result<&Entry> {
        find_entry(&self.db.root, id).ok_or(Error::Missing)
    }

    pub fn entry(&self, id: Id) -> Result<Fields> {
        Ok(self.get(id)?.into())
    }

    pub fn restore_destination(&self, id: Id) -> Option<Id> {
        let previous = self.get(id).ok()?.previous_parent_group?;
        find_group(&self.db.root, previous)
            .filter(|_| !self.in_trash(previous))
            .map(|g| g.uuid)
    }

    pub fn revision(&self, id: Id, index: usize) -> Result<Revision> {
        let entry = self.get(id)?.history.get(index).ok_or(Error::Missing)?;
        Ok(Revision {
            time: entry.times.last_modification,
            fields: entry.into(),
        })
    }

    /// Build a picker without copying every previous password into the UI.
    pub fn revision_times(&self, id: Id) -> Result<Vec<i64>> {
        Ok(self
            .get(id)?
            .history
            .iter()
            .map(|e| e.times.last_modification)
            .collect())
    }

    /// Oldest first. The position in this list is the restore index.
    pub fn history(&self, id: Id) -> Result<Vec<Revision>> {
        Ok(self
            .get(id)?
            .history
            .iter()
            .map(|entry| Revision {
                time: entry.times.last_modification,
                fields: entry.into(),
            })
            .collect())
    }
}
