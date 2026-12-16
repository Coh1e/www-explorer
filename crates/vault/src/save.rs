use crate::{Error, Id, Result, Vault};
use neotales_keepass::{
    CredentialProvider, KdbxCredentials, KdbxError, KdbxFile, KdbxInnerStreamCipher, KdbxReadLimits,
};
use ov_kdbx::CompositeKey;
use ov_kdbx::model::{Database, Entry, Group};
use sha2::{Digest, Sha256};
use std::collections::HashSet;
use zeroize::Zeroizing;

#[derive(Clone)]
pub(super) struct PasswordHash(Zeroizing<[u8; 32]>);

impl CredentialProvider for PasswordHash {
    fn key_component(&mut self) -> std::result::Result<[u8; 32], KdbxError> {
        Ok(*self.0)
    }
}

impl PasswordHash {
    fn key(&self) -> CompositeKey {
        CompositeKey::new().with_password_hash(&self.0)
    }
}

// A successful comparison of two decoded models cannot detect a field
// silently discarded on the first decode. Independently parse the original
// before the first write. This additional KDF never runs for read-only use.
fn check_source(bytes: &[u8], key: &PasswordHash) -> Result<()> {
    let mut credentials = KdbxCredentials::with_provider(None, Box::new(key.clone()))
        .map_err(|_| Error::Unsupported)?;
    let limits = KdbxReadLimits::default().with_kdbx3(true);
    let source =
        KdbxFile::load(bytes, &mut credentials, &limits).map_err(|_| Error::Unsupported)?;
    if !source.can_save_losslessly()
        || source
            .source_write_options()
            .is_some_and(|options| options.inner_stream != KdbxInnerStreamCipher::ChaCha20)
        || !tags_supported(&source.root)
    {
        return Err(Error::Unsupported);
    }
    Ok(())
}

// OpenVireo also treats commas as separators and trims tags. The independent
// parser preserves both, so refuse to normalize existing tag values on save.
fn tags_supported(group: &neotales_keepass::Group) -> bool {
    fn valid(tags: &[String]) -> bool {
        tags.iter().all(|t| !t.contains(',') && t.trim() == t)
    }
    fn entry_valid(entry: &neotales_keepass::Entry) -> bool {
        valid(&entry.tags) && entry.history.iter().all(entry_valid)
    }
    valid(&group.tags)
        && group.entries.iter().all(entry_valid)
        && group.groups.iter().all(tags_supported)
}

fn fingerprint(bytes: &[u8]) -> [u8; 32] {
    Sha256::digest(bytes).into()
}

// Only current entries participate in the navigation ID set. A historical
// version deliberately shares its entry's UUID.
fn validate(db: &Database) -> Result<()> {
    fn valid_entry(entry: &Entry, pool_len: usize) -> bool {
        entry.binaries.iter().all(|r| (r.index as usize) < pool_len)
            && entry
                .history
                .iter()
                .all(|e| e.uuid == entry.uuid && valid_entry(e, pool_len))
    }
    fn valid_group(group: &Group, pool_len: usize, ids: &mut HashSet<Id>) -> bool {
        !group.uuid.is_nil()
            && ids.insert(group.uuid)
            && group
                .entries
                .iter()
                .all(|e| !e.uuid.is_nil() && ids.insert(e.uuid) && valid_entry(e, pool_len))
            && group
                .groups
                .iter()
                .all(|child| valid_group(child, pool_len, ids))
    }
    let version = db.header.version;
    if !matches!((version.major, version.minor), (3, 1) | (4, 0..=1))
        || db.meta.recycle_bin_uuid == Some(db.root.uuid)
        || !valid_group(&db.root, db.binaries.len(), &mut HashSet::new())
    {
        return Err(Error::Unsupported);
    }
    Ok(())
}

impl Vault {
    pub fn open(bytes: &[u8], password: &str) -> Result<Self> {
        let key = PasswordHash(Zeroizing::new(Sha256::digest(password.as_bytes()).into()));
        let db = ov_kdbx::read(bytes, &key.key()).map_err(|_| Error::Unlock)?;
        validate(&db)?;
        Ok(Self {
            db,
            key,
            unchecked_source: Some(bytes.into()),
            original: fingerprint(bytes),
            pending: None,
        })
    }

    /// Re-open with the same key and compare the entire model, including opaque
    /// metadata, attachments, protection flags, history, cipher and KDF. A
    /// 3.1 source becomes 4.x on save. PreviousParentGroup can require 4.1.
    fn verify(&self, bytes: &[u8]) -> Result<()> {
        let mut reopened =
            ov_kdbx::read(bytes, &self.key.key()).map_err(|_| Error::Verification)?;
        if reopened.header.version != ov_kdbx::write_version(&self.db) {
            return Err(Error::Verification);
        }
        reopened.header.version = self.db.header.version;
        if reopened != self.db {
            return Err(Error::Verification);
        }
        Ok(())
    }

    /// Make a candidate on a private edit copy. The caller must re-read the
    /// original, check it, persist its encrypted backup, write the candidate
    /// and call finish_save with the actual bytes read from disk.
    pub fn prepare_save(&mut self) -> Result<Vec<u8>> {
        self.pending = None;
        validate(&self.db)?;
        if let Some(source) = &self.unchecked_source {
            check_source(source, &self.key)?;
            self.unchecked_source = None;
        }
        let bytes = ov_kdbx::write(&self.db, &self.key.key()).map_err(|_| Error::Encode)?;
        self.verify(&bytes)?;
        self.pending = Some(fingerprint(&bytes));
        Ok(bytes)
    }

    /// Also usable for verifying an encrypted backup or checking for a
    /// second external change immediately before replacing the original.
    pub fn check_original(&self, latest: &[u8]) -> Result<()> {
        if fingerprint(latest) != self.original {
            return Err(Error::Conflict);
        }
        Ok(())
    }

    /// Matching the exact ciphertext verified in prepare_save also checks
    /// non-semantic header data such as the newly randomized IV.
    pub fn finish_save(&mut self, readback: &[u8]) -> Result<()> {
        let hash = fingerprint(readback);
        if self.pending != Some(hash) {
            return Err(Error::Readback);
        }
        self.original = hash;
        self.pending = None;
        self.db.header.version = ov_kdbx::write_version(&self.db);
        Ok(())
    }
}
