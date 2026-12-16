use super::*;
use ov_kdbx::{
    CompositeKey,
    entries::set_field,
    model::{Argon2Type, Binary, BinaryRef, Cipher, CustomDataItem, XmlElement},
    vault::{aes_kdf, argon2_kdf, create_kdbx, new_uuid},
};
use zeroize::Zeroizing;

const T: i64 = 1_704_000_000;

fn sample() -> Fields {
    Fields {
        title: "论坛 & Site".into(),
        username: "alice".into(),
        password: "only-in-memory".into(),
        url: "https://example.invalid".into(),
        notes: "first\nsecond".into(),
    }
}

fn database() -> Database {
    let mut db = create_kdbx("test", T).expect("synthetic db");
    db.header.kdf = aes_kdf(64).expect("test KDF");
    db
}

fn file(db: &Database) -> Vec<u8> {
    let key = CompositeKey::new().with_password("测试");
    ov_kdbx::write(db, &key).expect("synthetic KDBX")
}

fn vault(db: &Database) -> Result<Vault> {
    Vault::open(&file(db), "测试")
}

#[test]
fn correct_and_incorrect_key_and_integrity() -> Result<()> {
    let mut bytes = file(&database());
    assert!(Vault::open(&bytes, "测试").is_ok());
    assert!(matches!(Vault::open(&bytes, "wrong"), Err(Error::Unlock)));
    let pos = bytes.len() - 40;
    bytes[pos] ^= 1;
    assert!(Vault::open(&bytes, "测试").is_err());
    assert!(Vault::open(&bytes[..15], "测试").is_err());
    Ok(())
}

#[test]
fn save_checks_candidate_conflict_backup_and_exact_readback() -> Result<()> {
    let bytes = file(&database());
    let mut v = Vault::open(&bytes, "测试")?;
    let id = v.add_entry(v.root(), &sample(), T)?;
    assert!(v.unchecked_source.is_some());
    let candidate = v.prepare_save()?;
    assert!(v.unchecked_source.is_none());
    assert!(
        !candidate
            .windows(sample().password.len())
            .any(|w| w == sample().password.as_bytes())
    );
    v.check_original(&bytes)?;
    assert_eq!(v.check_original(&candidate), Err(Error::Conflict));
    assert_eq!(v.finish_save(&bytes), Err(Error::Readback));
    v.finish_save(&candidate)?;
    v.check_original(&candidate)?;
    assert_eq!(v.check_original(&bytes), Err(Error::Conflict));

    let staged = v.prepare_save()?;
    assert!(staged != candidate);
    v.delete_entry(id, false, T + 1)?;
    assert_eq!(v.finish_save(&staged), Err(Error::Readback));
    Ok(())
}

#[test]
fn rejects_unmodeled_data_even_when_normal_decoding_succeeds() -> Result<()> {
    let mut bytes = file(&database());
    bytes.extend_from_slice(b"synthetic trailer");
    let mut v = Vault::open(&bytes, "测试")?;
    assert!(matches!(v.prepare_save(), Err(Error::Unsupported)));

    let mut db = database();
    let id = new_uuid().expect("test UUID");
    let mut entry = Entry::new(id, T);
    // An extension on a *known* element disappears before a typed-model
    // comparison can see it. Use the writer's passthrough XML to reproduce it.
    entry.unknown.push(XmlElement {
        name: "String".into(),
        children: vec![
            XmlElement {
                name: "Key".into(),
                text: "Synthetic".into(),
                ..Default::default()
            },
            XmlElement {
                name: "Value".into(),
                text: "test".into(),
                ..Default::default()
            },
            XmlElement {
                name: "Extension".into(),
                text: "opaque".into(),
                ..Default::default()
            },
        ],
        ..Default::default()
    });
    db.root.entries.push(entry);
    let mut v = vault(&db)?;
    assert!(v.get(id)?.unknown.is_empty());
    assert!(v.get(id)?.field("Synthetic").is_some());
    v.edit_entry(id, &sample(), T + 1)?;
    for _ in 0..2 {
        assert!(matches!(v.prepare_save(), Err(Error::Unsupported)));
        assert!(v.pending.is_none());
    }
    Ok(())
}

#[test]
fn rejects_tag_normalization_and_unknown_headers() -> Result<()> {
    let mut db = database();
    db.header.unknown_fields.push((99, vec![1, 2, 3]));
    assert!(matches!(
        vault(&db)?.prepare_save(),
        Err(Error::Unsupported)
    ));
    db.header.unknown_fields.clear();
    db.root.tags.push("personal,work".into());
    let mut v = vault(&db)?;
    assert_eq!(v.db.root.tags.len(), 2);
    assert!(matches!(v.prepare_save(), Err(Error::Unsupported)));
    Ok(())
}

#[test]
fn refuses_unsupported_versions_duplicate_ids_and_broken_references() -> Result<()> {
    let mut v = vault(&database())?;
    v.db.header.version.minor = 2;
    assert!(matches!(v.prepare_save(), Err(Error::Unsupported)));
    v.db.header.version.minor = 1;
    v.db.root.entries.push(Entry::new(v.root(), T));
    assert!(matches!(v.prepare_save(), Err(Error::Unsupported)));
    v.db.root.entries[0].uuid = new_uuid().expect("test uuid");
    v.db.root.entries[0].binaries.push(BinaryRef {
        name: "missing".into(),
        index: 0,
    });
    assert!(matches!(v.prepare_save(), Err(Error::Unsupported)));
    Ok(())
}

#[test]
fn round_trip_preserves_opaque_data_attachments_and_unrelated_entries() -> Result<()> {
    let mut db = database();
    db.header.cipher = Cipher::ChaCha20;
    db.header.kdf = argon2_kdf(Argon2Type::Id, 1024 * 1024, 2, 1).expect("test kdf");
    db.binaries.push(Binary {
        data: Zeroizing::new(vec![1, 2, 0, 0xff, 7]),
        protected: true,
    });
    let id = new_uuid().expect("test uuid");
    let mut entry = Entry::new(id, T);
    entry.binaries.push(BinaryRef {
        name: "附件".into(),
        index: 0,
    });
    set_field(&mut entry, "Recovery", "example <&>", true);
    set_field(&mut entry, "Notes", "protected notes", true);
    entry.tags.push("demo".into());
    entry.custom_data.push(CustomDataItem {
        key: "custom".into(),
        value: "tag".into(),
        last_modification: None,
    });
    db.meta.custom_data.push(CustomDataItem {
        key: "plugin".into(),
        value: "preserved".into(),
        last_modification: Some(T),
    });
    db.root.entries.push(entry);
    let other = Entry::new(new_uuid().expect("test uuid"), T);
    db.root.entries.push(other.clone());

    let mut v = vault(&db)?;
    let backup = v.get(id)?.clone();
    v.edit_entry(id, &sample(), T + 1)?;
    let updated = Vault::open(&v.prepare_save()?, "测试")?;
    let saved = updated.get(id)?;
    assert!(saved.history[0] == backup);
    assert!(saved.field("Notes").is_some_and(|field| field.protected));
    assert!(saved.field("Recovery") == backup.field("Recovery"));
    assert!(saved.tags == backup.tags && saved.custom_data == backup.custom_data);
    assert!(updated.db.meta.custom_data == db.meta.custom_data);
    assert!(saved.binaries == backup.binaries);
    assert!(updated.db.binaries == db.binaries && updated.get(other.uuid)? == &other);
    assert!(updated.db.header.kdf == db.header.kdf && updated.db.header.cipher == db.header.cipher);
    assert!(updated.entry(id)? == sample());
    Ok(())
}

#[test]
fn restoring_history_snapshots_current_version_and_applies_limits() -> Result<()> {
    let mut db = database();
    db.meta.history_max_items = 2;
    let mut v = vault(&db)?;
    let mut draft = sample();
    let id = v.add_entry(v.root(), &draft, T)?;
    for i in 1..=3 {
        draft.title = i.to_string();
        v.edit_entry(id, &draft, T + i)?;
    }
    let history = v.history(id)?;
    assert_eq!(history.len(), 2);
    assert_eq!(history[0].time, T + 1);
    assert_eq!(v.restore_history(id, 2, T + 4), Err(Error::Missing));
    v.restore_history(id, 0, T + 4)?;
    assert!(v.entry(id)? == history[0].fields);
    assert!(v.history(id)?[1].fields == draft);
    v.db.meta.history_max_size = 1;
    v.edit_entry(id, &draft, T + 5)?;
    assert!(v.history(id)?.is_empty());
    v.db.meta.history_max_size = -1;
    v.db.meta.history_max_items = 0;
    v.edit_entry(id, &sample(), T + 6)?;
    assert!(v.history(id)?.is_empty());
    Ok(())
}

#[test]
fn history_budget_uses_keepass_size_including_utf16_and_attachments() -> Result<()> {
    let mut db = database();
    let id = new_uuid().expect("test UUID");
    let mut entry = Entry::new(id, T);
    entry.strings.clear();
    set_field(&mut entry, "a", "A📔", true);
    db.binaries.push(Binary {
        data: Zeroizing::new(vec![1, 2, 3]),
        protected: true,
    });
    entry.binaries.push(BinaryRef {
        name: "demo".into(),
        index: 0,
    });
    // KeePass PwEntry.GetSize() yields 276 + 48 + 76 for this revision.
    db.root.entries.push(entry);
    for (limit, count) in [(399, 0), (400, 1)] {
        db.meta.history_max_size = limit;
        let mut v = vault(&db)?;
        v.edit_entry(id, &sample(), T + 1)?;
        assert_eq!(v.revision_times(id)?.len(), count);
    }
    Ok(())
}

#[test]
fn group_and_entry_operations_survive_save() -> Result<()> {
    let mut v = vault(&database())?;
    let root = v.root();
    let from = v.add_group(root, "Books", T)?;
    let to = v.add_group(from, "Nested", T)?;
    v.rename_group(to, "Other", T)?;
    assert_eq!(v.delete_group(root, T), Err(Error::Location));
    assert_eq!(v.delete_group(from, T), Err(Error::Nonempty));
    let id = v.add_entry(from, &sample(), T)?;
    assert_eq!(v.move_entry(id, Id::nil(), T), Err(Error::Missing));
    assert_eq!(v.entries(from)[0].id, id);
    v.move_entry(id, to, T + 1)?;
    assert_eq!(v.entries(to)[0].id, id);
    assert_eq!(v.delete_group(to, T), Err(Error::Nonempty));
    v.move_entry(id, root, T + 2)?;
    v.delete_group(to, T + 3)?;
    let v = Vault::open(&v.prepare_save()?, "测试")?;
    assert_eq!(v.entries(root)[0].id, id);
    assert!(
        v.groups()
            .iter()
            .any(|g| g.id == to && g.trash && g.name == "Other")
    );
    Ok(())
}

#[test]
fn trash_hidden_from_search_and_permanent_delete_requires_confirmation() -> Result<()> {
    let mut v = vault(&database())?;
    let group = v.add_group(v.root(), "A", T)?;
    let id = v.add_entry(group, &sample(), T)?;
    assert_eq!(v.search("SITE")[0].id, id);
    assert_eq!(v.search("alice")[0].id, id);
    assert!(v.search("only-in-memory").is_empty());
    assert!(!v.permanent_delete(id)?);
    v.delete_entry(id, false, T + 1)?;

    let mut v = Vault::open(&v.prepare_save()?, "测试")?;
    let bin = v.db.meta.recycle_bin_uuid.ok_or(Error::Missing)?;
    assert!(v.entries(bin)[0].trash);
    assert!(v.search("site").is_empty());
    assert!(v.permanent_delete(id)?);
    assert_eq!(v.delete_entry(id, false, T + 2), Err(Error::Confirmation));
    v.restore_entry(id, None, T + 3)?;
    assert_eq!(v.entries(group)[0].id, id);
    v.delete_entry(id, false, T + 4)?;
    v.delete_group(group, T + 4)?;
    assert_eq!(v.restore_entry(id, None, T + 5), Err(Error::Location));
    v.restore_entry(id, Some(v.root()), T + 5)?;
    assert_eq!(v.entries(v.root())[0].id, id);
    v.delete_entry(id, false, T + 6)?;
    v.delete_entry(id, true, T + 7)?;
    assert!(v.entry(id).is_err());
    assert!(v.db.deleted_objects.iter().any(|e| e.uuid == id));
    Ok(())
}

#[test]
fn disabled_trash_stays_disabled() -> Result<()> {
    let mut db = database();
    db.meta.recycle_bin_enabled = false;
    let mut v = vault(&db)?;
    let id = v.add_entry(v.root(), &sample(), T)?;
    assert!(v.permanent_delete(id)?);
    assert_eq!(v.delete_entry(id, false, T + 1), Err(Error::Confirmation));
    v.delete_entry(id, true, T + 2)?;
    assert!(v.entry(id).is_err() && v.db.meta.recycle_bin_uuid.is_none());
    Ok(())
}

#[test]
fn timeout_locks_on_deadline_and_clock_rollback() {
    assert!(!expired(T, T + 299));
    assert!(expired(T, T + 300));
    assert!(expired(T, T - 1));
    assert!(expired(T, i64::MAX));
}
