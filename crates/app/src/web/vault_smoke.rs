//! Browser-only smoke test. Each run creates a private, random OPFS directory.
//! No file picker, real credentials, system clipboard or application state.
use super::dom::{El, doc, input, win};
use super::fs::{self, Listing, Root, Storage};
use super::vault::{Effect, Session};
use crate::catalog::{self, Catalog};
use crate::model::{INDEX_DB, Kind, PRIVATE, STATE_DB, State};
use explorer_vault::{Fields, Vault};
use js_sys::Promise;
use ov_kdbx::vault::{aes_kdf, create_kdbx, new_uuid};
use sha2::{Digest, Sha256};
use wasm_bindgen::{JsCast, JsValue};
use wasm_bindgen_futures::JsFuture;
use web_sys::{
    FileSystemDirectoryHandle as Dir, FileSystemFileHandle as Handle,
    FileSystemGetDirectoryOptions, FileSystemGetFileOptions, FileSystemRemoveOptions,
    FileSystemWritableFileStream,
};

pub(super) type Check<T = ()> = Result<T, Box<dyn std::error::Error>>;
const TIME: i64 = 1_704_000_000;
const FILE: &str = "sample.kdbx";
pub(super) const KEY: &str = "synthetic-master-marker";
const TITLE: &str = "synthetic-title-marker";
pub(super) const FIRST: &str = "synthetic-original-marker";
pub(super) const USER: &str = "synthetic-username-marker";
const LATEST: &str = "synthetic-updated-marker";

pub(super) async fn wait(promise: Promise) -> Check<JsValue> {
    JsFuture::from(promise).await.map_err(|err| {
        let kind = err
            .dyn_ref::<web_sys::DomException>()
            .map(|e| e.name())
            .unwrap_or_default();
        format!("OPFS operation failed ({kind})").into()
    })
}

pub(super) async fn seed(dir: &Dir, name: &str, bytes: &[u8]) -> Check {
    let options = FileSystemGetFileOptions::new();
    options.set_create(true);
    let handle: Handle = wait(dir.get_file_handle_with_options(name, &options))
        .await?
        .unchecked_into();
    let out: FileSystemWritableFileStream = wait(handle.create_writable()).await?.unchecked_into();
    wait(out.write_with_u8_array(bytes).map_err(|_| "seed write")?).await?;
    wait(out.close()).await?;
    Ok(())
}

pub(super) fn synthetic() -> Check<Vec<u8>> {
    let mut db = create_kdbx("test", TIME)?;
    db.header.kdf = aes_kdf(64)?;
    let key = ov_kdbx::CompositeKey::new().with_password(KEY);
    let mut vault = Vault::open(&ov_kdbx::write(&db, &key)?, KEY)?;
    vault.add_entry(
        vault.root(),
        &Fields {
            title: TITLE.into(),
            password: FIRST.into(),
            username: USER.into(),
            url: String::new(),
            notes: String::new(),
        },
        TIME,
    )?;
    Ok(vault.prepare_save()?)
}

fn edit(session: &mut Session, target: &El) -> Check<Box<Vault>> {
    session.render(target, false);
    session.key("l")?;
    target.clear();
    session.render(target, false);
    for action in ["vault:edit", "vault:move", "vault:delete", "vault:save"] {
        if session.action(action).is_ok() {
            return Err("read-only mutation allowed".into());
        }
    }
    if !input("vault-password")?.value().is_empty() {
        return Err("unmasked password".into());
    }
    target.clear();
    session.render(target, true);
    session.action("vault:edit")?;
    target.clear();
    session.render(target, true);
    session.action("vault:generate")?;
    let field = input("vault-password")?;
    if field.value().len() != 16 || field.type_() != "password" {
        return Err("generator".into());
    }
    field.set_value(LATEST);
    let Effect::Save(draft) = session.action("vault:save")? else {
        return Err("missing edit".into());
    };
    Ok(draft)
}

fn cancel_deletions(mut db: Vault, target: &El) -> Check {
    fn leave_and_return(session: &mut Session, target: &El) -> Check {
        if !matches!(session.action("vault:leave")?, Effect::Leave) {
            return Err("vault did not stay mounted".into());
        }
        target.clear();
        session.render(target, true);
        if session.action("vault:delete").is_ok() || session.action("vault:save").is_ok() {
            return Err("deletion survived leaving the vault".into());
        }
        Ok(())
    }

    // Root rows are the empty group, the recycle bin and the original entry.
    db.add_group(db.root(), "Empty", TIME)?;
    let removed = db.add_entry(db.root(), &Fields::default(), TIME)?;
    db.delete_entry(removed, false, TIME)?;
    let mut session = Session::new(FILE.into(), db);
    session.render(target, true);
    session.key("G")?;
    session.key("l")?;
    session.action("vault:delete")?;
    leave_and_return(&mut session, target)?;

    // Moving one row up reaches the bin only if the cursor was preserved.
    session.key("k")?;
    session.key("l")?;
    for step in 1..=2 {
        session.key("l")?;
        for _ in 0..step {
            if !matches!(session.action("vault:delete")?, Effect::Render) {
                return Err("permanent deletion skipped confirmation".into());
            }
        }
        leave_and_return(&mut session, target)?;
    }

    session.key("h")?;
    session.key("k")?;
    session.key("l")?;
    session.action("vault:drop")?;
    leave_and_return(&mut session, target)?;
    if doc()
        .query_selector("[data-action='vault:drop']")
        .ok()
        .flatten()
        .is_none()
    {
        return Err("empty group selection lost".into());
    }
    target.clear();
    Ok(())
}

async fn snapshots(dir: &Dir) -> Check {
    let mut index = Catalog::load(None)?;
    index.begin(true)?;
    let (rows, done) = Listing::new(dir, "").await?.batch(10).await?;
    if !done || rows.len() != 2 || rows.iter().filter(|r| r.kind() == Kind::Vault).count() != 1 {
        return Err("unexpected listing or exposed backup".into());
    }
    index.upsert(&rows)?;
    index.finish_dir("")?;
    if index.pending("")?.is_some() || !index.search(TITLE, 0, 10)?.0.is_empty() {
        return Err("unexpected metadata job or search result".into());
    }
    let mut state = State::default();
    state.positions.entry(String::new()).or_default().selected = FILE.into();
    for (name, bytes) in [
        (INDEX_DB, index.snapshot()?),
        (STATE_DB, catalog::write_state(&state)?),
    ] {
        let (mut writer, _) = Storage::open(dir, name).await?;
        let (mut stale, _) = Storage::open(dir, name).await?;
        writer.save(&bytes).await?;
        if stale.save(&[]).await.is_ok() {
            return Err("stale SQLite write".into());
        }
        let (_, stored) = Storage::open(dir, name).await?;
        let stored = stored.ok_or("missing SQLite file")?;
        if stored != bytes
            || [KEY, TITLE, FIRST, LATEST, USER].iter().any(|marker| {
                stored
                    .windows(marker.len())
                    .any(|slice| slice == marker.as_bytes())
            })
        {
            return Err("SQLite integrity or privacy".into());
        }
        if name == INDEX_DB {
            if Catalog::load(Some(&stored))?.count()? != 2 {
                return Err("index reload".into());
            }
        } else if catalog::read_state(&stored)? != state {
            return Err("state reload".into());
        }
    }
    Ok(())
}

async fn exercise(dir: &Dir) -> Check {
    let original = synthetic()?;
    seed(dir, FILE, &original).await?;
    // Identical bytes ensure the extension guard is tested independently
    // of the original-file fingerprint check.
    seed(dir, "ordinary.txt", &original).await?;
    let root = Root::Live(dir.clone());
    let source = fs::data(&root.file(FILE).await?).await?.to_vec();
    let mut stale = Vault::open(&source, KEY)?;
    let mut session = Session::new(FILE.into(), stale.clone());
    let target = El(doc().body().ok_or("body")?);
    cancel_deletions(stale.clone(), &target)?;
    let mut draft = edit(&mut session, &target)?;
    target.clear();
    fs::save_vault(dir, FILE, &mut draft).await?;
    session.saved(*draft);
    let saved = fs::data(&root.file(FILE).await?).await?.to_vec();
    let mut reopened = Vault::open(&saved, KEY)?;
    let id = reopened.search(TITLE).first().ok_or("missing entry")?.id;
    if reopened.entry(id)?.password != LATEST || reopened.revision(id, 0)?.fields.password != FIRST
    {
        return Err("edited value or history".into());
    }
    let private: Dir = wait(dir.get_directory_handle(PRIVATE))
        .await?
        .unchecked_into();
    let backup = format!("backup-{:x}.kdbx", Sha256::digest(&original));
    let handle: Handle = wait(private.get_file_handle(&backup))
        .await?
        .unchecked_into();
    if fs::data(&fs::get_file(&handle).await?).await?.to_vec() != original {
        return Err("encrypted backup differs".into());
    }
    if root.file(&format!("{PRIVATE}/{backup}")).await.is_ok()
        || fs::save_vault(dir, FILE, &mut stale).await.is_ok()
        || fs::save_vault(dir, "ordinary.txt", &mut stale)
            .await
            .is_ok()
        || fs::data(&root.file(FILE).await?).await?.to_vec() != saved
        || fs::data(&root.file("ordinary.txt").await?).await?.to_vec() != original
    {
        return Err("conflict or ordinary-file protection".into());
    }
    let next_backup = format!("backup-{:x}.kdbx", Sha256::digest(&saved));
    seed(&private, &next_backup, &original).await?;
    reopened.restore_history(id, 0, TIME + 1)?;
    if fs::save_vault(dir, FILE, &mut reopened).await.is_ok()
        || fs::data(&root.file(FILE).await?).await?.to_vec() != saved
    {
        return Err("backup collision did not block replacement".into());
    }
    snapshots(dir).await
}

async fn test() -> Check {
    let opfs: Dir = wait(win().navigator().storage().get_directory())
        .await?
        .unchecked_into();
    let name = format!("vault-smoke-{}", new_uuid()?);
    let opts = FileSystemGetDirectoryOptions::new();
    opts.set_create(true);
    let dir: Dir = wait(opfs.get_directory_handle_with_options(&name, &opts))
        .await?
        .unchecked_into();
    let result = exercise(&dir).await;
    let cleanup = FileSystemRemoveOptions::new();
    cleanup.set_recursive(true);
    wait(opfs.remove_entry_with_options(&name, &cleanup)).await?;
    result
}

pub async fn run() -> Result<(), String> {
    test().await.map_err(|e| e.to_string())
}
