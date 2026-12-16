use crate::{DbGroup, Entry, Error, Fields, Id, Result, Vault, find_group};
use ov_kdbx::entries::{self, find_entry_mut, find_group_mut};
use ov_kdbx::model::{Binary, MemoryProtection};
use std::mem;

fn parent_of(group: &DbGroup, entry: Id) -> Option<Id> {
    if group.entries.iter().any(|e| e.uuid == entry) {
        return Some(group.uuid);
    }
    group.groups.iter().find_map(|g| parent_of(g, entry))
}

impl Fields {
    fn apply_to(&self, entry: &mut Entry, policy: MemoryProtection) {
        for (key, value, protect) in [
            ("Title", &self.title, policy.title),
            ("UserName", &self.username, policy.user_name),
            ("Password", &self.password, true),
            ("URL", &self.url, policy.url),
            ("Notes", &self.notes, policy.notes),
        ] {
            let old = entry.field(key);
            if old.is_some_and(|field| **field.value == **value) {
                continue;
            }
            let protect = protect || old.is_some_and(|field| field.protected);
            entries::set_field(entry, key, value, protect);
        }
    }
}

// KeePass 2.62 uses PwEntry.GetSize(), an in-memory estimate with fixed
// per-item costs and UTF-16 strings. The budget is not a compressed file size.
fn history_size(entry: &Entry, pool: &[Binary]) -> u64 {
    fn text(value: &str) -> u64 {
        2 * value.encode_utf16().count() as u64
    }
    let mut size = 276 + text(&entry.override_url);
    for field in &entry.strings {
        size += 40 + text(&field.key) + text(&field.value);
    }
    for attachment in &entry.binaries {
        let data = pool.get(attachment.index as usize);
        size += 65 + text(&attachment.name) + data.map_or(0, |b| b.data.len() as u64);
    }
    for tag in &entry.tags {
        size += 8 + text(tag);
    }
    for item in &entry.custom_data {
        size += 16 + text(&item.key) + text(&item.value);
    }
    if let Some(auto) = &entry.auto_type {
        size += text(&auto.default_sequence);
        for item in &auto.associations {
            size += 24 + text(&item.window) + text(&item.keystroke_sequence);
        }
    }
    size
}

// Other entries can already exceed these limits and must be left untouched.
fn prune(history: &mut Vec<Entry>, pool: &[Binary], items: i32, size: i64) {
    let count = usize::try_from(items).unwrap_or(usize::MAX);
    let mut budget = u64::try_from(size).unwrap_or(u64::MAX);
    let mut keep = 0;
    for revision in history.iter().rev().take(count) {
        let Some(left) = budget.checked_sub(history_size(revision, pool)) else {
            break;
        };
        budget = left;
        keep += 1;
    }
    history.drain(..history.len() - keep);
}

impl Vault {
    fn destination(&self, id: Id) -> Result<()> {
        if self.in_trash(id) {
            return Err(Error::Location);
        }
        find_group(&self.db.root, id).ok_or(Error::Missing)?;
        Ok(())
    }

    fn active_parent(&self, entry: Id) -> Result<Id> {
        let parent = parent_of(&self.db.root, entry).ok_or(Error::Missing)?;
        self.destination(parent)?;
        Ok(parent)
    }

    pub fn add_group(&mut self, parent: Id, name: &str, now: i64) -> Result<Id> {
        if name.trim().is_empty() {
            return Err(Error::Name);
        }
        self.destination(parent)?;
        self.pending = None;
        entries::create_group(&mut self.db, parent, name, now).map_err(|_| Error::Random)
    }

    pub fn rename_group(&mut self, id: Id, name: &str, now: i64) -> Result<()> {
        if name.trim().is_empty() {
            return Err(Error::Name);
        }
        if id == self.root() || self.in_trash(id) {
            return Err(Error::Location);
        }
        self.pending = None;
        entries::rename_group(&mut self.db, id, name, now).map_err(|_| Error::Missing)
    }

    pub fn delete_group(&mut self, id: Id, now: i64) -> Result<()> {
        if id == self.root() || Some(id) == self.db.meta.recycle_bin_uuid {
            return Err(Error::Location);
        }
        let group = find_group(&self.db.root, id).ok_or(Error::Missing)?;
        if !group.groups.is_empty() || !group.entries.is_empty() {
            return Err(Error::Nonempty);
        }
        self.pending = None;
        entries::delete_group(&mut self.db, id, now).map_err(|_| Error::Random)
    }

    pub fn add_entry(&mut self, group: Id, fields: &Fields, now: i64) -> Result<Id> {
        self.destination(group)?;
        let id = ov_kdbx::vault::new_uuid().map_err(|_| Error::Random)?;
        let mut entry = Entry::new(id, now);
        fields.apply_to(&mut entry, self.db.meta.memory_protection);
        self.pending = None;
        find_group_mut(&mut self.db.root, group)
            .ok_or(Error::Missing)?
            .entries
            .push(entry);
        Ok(id)
    }

    fn revise(&mut self, id: Id, now: i64, change: impl FnOnce(&mut Entry)) -> Result<()> {
        self.active_parent(id)?;
        self.pending = None;
        let entry = find_entry_mut(&mut self.db.root, id).ok_or(Error::Missing)?;
        let mut history = mem::take(&mut entry.history);
        history.push(entry.clone());
        change(entry);
        entry.times.last_modification = now;
        entry.times.last_access = now;
        let meta = &self.db.meta;
        prune(
            &mut history,
            &self.db.binaries,
            meta.history_max_items,
            meta.history_max_size,
        );
        entry.history = history;
        Ok(())
    }

    pub fn edit_entry(&mut self, id: Id, fields: &Fields, now: i64) -> Result<()> {
        if self.entry(id)? == *fields {
            return Ok(());
        }
        let protection = self.db.meta.memory_protection;
        self.revise(id, now, |entry| fields.apply_to(entry, protection))
    }

    pub fn restore_history(&mut self, id: Id, index: usize, now: i64) -> Result<()> {
        let mut revision = self
            .get(id)?
            .history
            .get(index)
            .ok_or(Error::Missing)?
            .clone();
        self.revise(id, now, |entry| {
            revision.times.location_changed = entry.times.location_changed;
            revision.previous_parent_group = entry.previous_parent_group;
            *entry = revision;
        })
    }

    pub fn move_entry(&mut self, id: Id, group: Id, now: i64) -> Result<()> {
        let from = self.active_parent(id)?;
        self.relocate(id, from, group, now)
    }

    fn relocate(&mut self, id: Id, from: Id, to: Id, now: i64) -> Result<()> {
        self.destination(to)?;
        if to == from {
            return Ok(());
        }
        self.pending = None;
        let source = find_group_mut(&mut self.db.root, from).ok_or(Error::Missing)?;
        let pos = source
            .entries
            .iter()
            .position(|e| e.uuid == id)
            .ok_or(Error::Missing)?;
        let mut entry = source.entries.remove(pos);
        entry.previous_parent_group = Some(from);
        entry.times.location_changed = now;
        find_group_mut(&mut self.db.root, to)
            .ok_or(Error::Missing)?
            .entries
            .push(entry);
        Ok(())
    }

    pub fn permanent_delete(&self, id: Id) -> Result<bool> {
        let from = parent_of(&self.db.root, id).ok_or(Error::Missing)?;
        Ok(!self.db.meta.recycle_bin_enabled || self.in_trash(from))
    }

    pub fn delete_entry(&mut self, id: Id, confirm_permanent: bool, now: i64) -> Result<()> {
        if self.permanent_delete(id)? && !confirm_permanent {
            return Err(Error::Confirmation);
        }
        self.pending = None;
        entries::delete_entry(&mut self.db, id, now).map_err(|_| Error::Random)
    }

    /// If the original group was deleted, restoration without an explicit
    /// destination fails rather than silently relocating the entry.
    pub fn restore_entry(&mut self, id: Id, destination: Option<Id>, now: i64) -> Result<()> {
        let from = parent_of(&self.db.root, id).ok_or(Error::Missing)?;
        if !self.in_trash(from) {
            return Err(Error::Location);
        }
        let to = destination
            .or(self.get(id)?.previous_parent_group)
            .ok_or(Error::Missing)?;
        self.relocate(id, from, to, now)
    }
}
