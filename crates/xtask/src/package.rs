use crate::Result;
use sha2::{Digest, Sha256};
use std::{
    fs::{self, File},
    io::{self, BufReader, BufWriter, Write},
    path::Path,
};
use zip::{ZipWriter, write::SimpleFileOptions};

pub const MAX_ASSET: usize = 25 * 1024 * 1024;

pub fn inventory(site: &Path) -> Result<Vec<String>> {
    let mut files = Vec::new();
    let mut directories = vec![site.to_owned()];
    while let Some(dir) = directories.pop() {
        for entry in fs::read_dir(dir)? {
            let entry = entry?;
            let path = entry.path();
            let ty = entry.file_type()?;
            if ty.is_dir() {
                directories.push(path);
                continue;
            }
            if !ty.is_file() {
                return Err(format!("unexpected non-file resource {}", path.display()).into());
            }
            if entry.metadata()?.len() > MAX_ASSET as u64 {
                return Err(format!("{} exceeds the 25 MiB Pages limit", path.display()).into());
            }
            let relative = path
                .strip_prefix(site)?
                .to_str()
                .ok_or("invalid asset name")?;
            files.push(relative.replace('\\', "/"));
        }
    }
    files.sort_unstable();
    Ok(files)
}

/// Publish an already validated directory as a unit. Move old contents out of
/// the way, including any local additions, so they cannot leak into the ZIP.
pub fn publish(site: &Path, dist: &Path, target: &Path) -> Result {
    if !dist.try_exists()? {
        fs::rename(site, dist)?;
        return Ok(());
    }
    let metadata = dist.symlink_metadata()?;
    if !metadata.is_dir() || metadata.is_symlink() {
        return Err(format!("expected a regular output directory: {}", dist.display()).into());
    }
    let backup = tempfile::Builder::new()
        .prefix("previous-")
        .tempdir_in(target)?
        .keep()
        .join("dist");
    fs::rename(dist, &backup)?;
    println!("Previous site retained at {}", backup.display());
    if let Err(e) = fs::rename(site, dist) {
        fs::rename(&backup, dist)?;
        return Err(e.into());
    }
    Ok(())
}

fn checksum(file: &Path) -> Result<String> {
    let mut digest = Sha256::new();
    io::copy(&mut BufReader::new(File::open(file)?), &mut digest)?;
    Ok(format!("{:x}", digest.finalize()))
}

pub fn release(site: &Path, output: &Path) -> Result {
    let exe = "www-explorer.exe";
    let web = "www-explorer-web.zip";
    let binary_hash = checksum(&output.join(exe))?;
    let mut tmp = tempfile::NamedTempFile::new_in(output)?;
    let mut zip = ZipWriter::new(BufWriter::new(&mut tmp));
    for path in inventory(site)? {
        zip.start_file(&path, SimpleFileOptions::default())?;
        io::copy(&mut File::open(site.join(path))?, &mut zip)?;
    }
    zip.finish()?.flush()?;
    let web_hash = checksum(tmp.path())?;
    tmp.persist(output.join(web))?;
    let mut sums = tempfile::NamedTempFile::new_in(output)?;
    writeln!(sums, "{binary_hash}  {exe}")?;
    writeln!(sums, "{web_hash}  {web}")?;
    sums.persist(output.join("SHA256SUMS"))?;
    println!("Release artifacts in {}", output.display());
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::Read;
    use zip::ZipArchive;

    #[test]
    fn stale_assets_never_ship_and_old_content_survives() -> Result {
        let root = tempfile::tempdir()?;
        let stage = root.path().join("stage");
        let dist = root.path().join("dist");
        fs::create_dir_all(stage.join("lib"))?;
        fs::create_dir_all(&dist)?;
        fs::write(stage.join("index.html"), b"index")?;
        fs::write(stage.join("lib/extra.wasm"), b"wasm")?;
        fs::write(dist.join("private.txt"), b"local addition")?;
        publish(&stage, &dist, root.path())?;
        let backup = fs::read_dir(root.path())?
            .flatten()
            .find(|d| d.file_name().to_string_lossy().starts_with("previous-"))
            .ok_or("backup missing")?;
        assert_eq!(
            fs::read(backup.path().join("dist/private.txt"))?,
            b"local addition"
        );
        fs::write(root.path().join("www-explorer.exe"), b"binary")?;
        release(&dist, root.path())?;
        let mut zip = ZipArchive::new(File::open(root.path().join("www-explorer-web.zip"))?)?;
        assert_eq!(zip.len(), 2);
        for name in ["index.html", "lib/extra.wasm"] {
            let mut buf = Vec::new();
            zip.by_name(name)?.read_to_end(&mut buf)?;
            assert_eq!(buf, fs::read(dist.join(name))?);
        }
        let hashes = fs::read_to_string(root.path().join("SHA256SUMS"))?;
        assert_eq!(hashes.lines().count(), 2);
        for line in hashes.lines() {
            let (expected, name) = line.split_once("  ").ok_or("invalid checksum format")?;
            assert_eq!(checksum(&root.path().join(name))?, expected);
        }
        Ok(())
    }

    #[test]
    fn oversized_asset_prevents_publishing() -> Result {
        let directory = tempfile::tempdir()?;
        File::create(directory.path().join("large.wasm"))?.set_len(MAX_ASSET as u64 + 1)?;
        assert!(inventory(directory.path()).is_err());
        Ok(())
    }
}
