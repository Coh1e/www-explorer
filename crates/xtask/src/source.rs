//! Ship the corresponding source with every build, even outside a Git checkout.
//! Keep the list explicit: a local file next to the sources is never opt-in.
use crate::Result;
use std::{
    fs::{self, File},
    io::{self, BufWriter, Write},
    path::{Component, Path},
};
use zip::{ZipWriter, write::SimpleFileOptions};

const SOURCES: &[&str] = &[
    ".github/workflows/release.yml",
    "AGENTS.md",
    "Cargo.lock",
    "Cargo.toml",
    "LICENSE",
    "README.md",
    "SPEC.md",
    "package-lock.json",
    "package.json",
    "crates/app/Cargo.toml",
    "crates/app/src/catalog.rs",
    "crates/app/src/lib.rs",
    "crates/app/src/model.rs",
    "crates/app/src/web/book.rs",
    "crates/app/src/web/browser_smoke.rs",
    "crates/app/src/web/dom.rs",
    "crates/app/src/web/events.rs",
    "crates/app/src/web/fs.rs",
    "crates/app/src/web/library.rs",
    "crates/app/src/web/mod.rs",
    "crates/app/src/web/vault.rs",
    "crates/app/src/web/vault/view.rs",
    "crates/app/src/web/vault_smoke.rs",
    "crates/app/src/web/view.rs",
    "crates/app/src/web/worker.rs",
    "crates/launcher/Cargo.toml",
    "crates/launcher/build.rs",
    "crates/launcher/src/browser.rs",
    "crates/launcher/src/bundle.rs",
    "crates/launcher/src/main.rs",
    "crates/launcher/src/server.rs",
    "crates/launcher/tests/portable.rs",
    "crates/launcher/tests/ui.rs",
    "crates/reader/Cargo.toml",
    "crates/reader/examples/fixtures/mod.rs",
    "crates/reader/examples/reader_smoke.rs",
    "crates/reader/src/lib.rs",
    "crates/reader/src/mupdf.rs",
    "crates/reader/src/mupdf/ffi.rs",
    "crates/reader/src/raster.rs",
    "crates/vault/Cargo.toml",
    "crates/vault/src/edit.rs",
    "crates/vault/src/lib.rs",
    "crates/vault/src/password.rs",
    "crates/vault/src/save.rs",
    "crates/vault/src/tests.rs",
    "crates/xtask/Cargo.toml",
    "crates/xtask/src/main.rs",
    "crates/xtask/src/package.rs",
    "crates/xtask/src/source.rs",
    "crates/xtask/src/web.rs",
];

fn linked(meta: &fs::Metadata) -> bool {
    #[cfg(windows)]
    {
        use std::os::windows::fs::MetadataExt;
        use windows_sys::Win32::Storage::FileSystem::FILE_ATTRIBUTE_REPARSE_POINT;
        // Includes junctions and directory mount points as well as symlinks.
        meta.file_attributes() & FILE_ATTRIBUTE_REPARSE_POINT != 0
    }
    #[cfg(not(windows))]
    meta.is_symlink()
}

fn has_other_names(file: &File) -> io::Result<bool> {
    #[cfg(windows)]
    {
        use std::os::windows::io::AsRawHandle;
        use windows_sys::Win32::Storage::FileSystem::{
            BY_HANDLE_FILE_INFORMATION, GetFileInformationByHandle,
        };
        let mut info = BY_HANDLE_FILE_INFORMATION::default();
        // SAFETY: the borrowed File owns a live handle for this call and the
        // output points to an initialized structure of the expected type.
        if unsafe { GetFileInformationByHandle(file.as_raw_handle(), &mut info) } == 0 {
            return Err(io::Error::last_os_error());
        }
        Ok(info.nNumberOfLinks != 1)
    }
    #[cfg(unix)]
    {
        use std::os::unix::fs::MetadataExt;
        Ok(file.metadata()?.nlink() != 1)
    }
    #[cfg(not(any(unix, windows)))]
    Err(io::Error::other("cannot verify source link count"))
}

fn source_file(root: &Path, name: &str) -> Result<File> {
    // Check directories from the top down before touching their contents.
    let mut path = root.to_owned();
    for component in Path::new(name).components() {
        let Component::Normal(part) = component else {
            return Err(format!("invalid relative source path: {name}").into());
        };
        let meta = path.symlink_metadata()?;
        if !meta.is_dir() || linked(&meta) {
            return Err(format!("refusing linked source directory: {name}").into());
        }
        path.push(part);
    }
    let meta = path.symlink_metadata()?;
    if linked(&meta) || !meta.is_file() {
        return Err(format!("refusing linked or non-file source: {name}").into());
    }
    let file = File::open(path)?;
    if has_other_names(&file)? {
        return Err(format!("refusing hard-linked source: {name}").into());
    }
    Ok(file)
}

pub fn archive(root: &Path, destination: &Path) -> Result {
    let mut zip = ZipWriter::new(BufWriter::new(File::create_new(destination)?));
    for &name in SOURCES {
        let mut file =
            source_file(root, name).map_err(|e| format!("cannot include source {name}: {e}"))?;
        zip.start_file(name, SimpleFileOptions::default())?;
        io::copy(&mut file, &mut zip)?;
    }
    zip.finish()?.flush()?;
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::Read;

    #[test]
    fn archive_contains_only_expected_paths_and_exact_contents() -> Result {
        let root = tempfile::tempdir()?;
        let extras = [
            ".git/config",
            ".env",
            "target/debug/tmp.rs",
            ".github/workflows/local.yml",
            "crates/app/src/local.rs",
            "crates/app/.cargo/config.toml",
            "crates/other/src/main.rs",
        ];
        for &relative in SOURCES.iter().chain(&extras) {
            let path = root.path().join(relative);
            fs::create_dir_all(path.parent().ok_or("missing parent")?)?;
            fs::write(path, relative)?;
        }
        let destination = root.path().join("source.zip");
        archive(root.path(), &destination)?;
        let mut zip = zip::ZipArchive::new(File::open(destination)?)?;
        assert_eq!(zip.len(), SOURCES.len());
        for &name in SOURCES {
            let mut content = String::new();
            zip.by_name(name)?.read_to_string(&mut content)?;
            assert_eq!(content, name);
        }
        Ok(())
    }

    #[test]
    fn linked_source_is_never_packaged() -> Result {
        let root = tempfile::tempdir()?;
        let private = root.path().join("private");
        fs::write(&private, b"synthetic")?;
        fs::hard_link(private, root.path().join("README.md"))?;
        assert!(source_file(root.path(), "README.md").is_err());
        assert!(source_file(root.path(), "../README.md").is_err());
        #[cfg(unix)]
        {
            fs::write(root.path().join("other"), b"synthetic")?;
            std::os::unix::fs::symlink(root.path(), root.path().join("crates"))?;
            assert!(source_file(root.path(), "crates/other").is_err());
        }
        Ok(())
    }
}
