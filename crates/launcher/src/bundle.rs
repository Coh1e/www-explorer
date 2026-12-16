//! The release build and the development server share one static asset policy.
use std::{
    fs, io,
    path::{Path, PathBuf},
};

pub struct Asset {
    pub url: String,
    pub mime: &'static str,
    pub path: PathBuf,
}

pub fn dist() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("../../dist")
}

pub fn collect(root: &Path) -> io::Result<Vec<Asset>> {
    let mut assets = Vec::new();
    if !root.join("index.html").is_file() {
        return Err(io::Error::new(
            io::ErrorKind::NotFound,
            format!(
                "missing {}/index.html, build the web app before packaging or serving it",
                root.display()
            ),
        ));
    }
    visit(root, "", &mut assets)?;
    assets.sort_unstable_by(|a, b| a.url.cmp(&b.url));
    Ok(assets)
}

fn visit(path: &Path, prefix: &str, assets: &mut Vec<Asset>) -> io::Result<()> {
    let metadata = path.symlink_metadata()?;
    if linked(&metadata) {
        return Err(io::Error::other("links are not allowed in the web bundle"));
    }
    if metadata.is_dir() {
        for entry in fs::read_dir(path)? {
            let entry = entry?;
            let name = entry.file_name();
            let name = name
                .to_str()
                .ok_or_else(|| io::Error::other("invalid web asset name"))?;
            if name.starts_with('.') {
                continue;
            }
            // Asset URLs consist solely of independently encoded path segments.
            let mut url = format!("{prefix}/");
            for b in name.bytes() {
                if b.is_ascii_alphanumeric() || b"-._~".contains(&b) {
                    url.push(char::from(b));
                } else {
                    url.push_str(&format!("%{b:02X}"));
                }
            }
            visit(&entry.path(), &url, assets)?;
        }
    } else if metadata.is_file()
        && let Some(mime) = mime(path)
    {
        assets.push(Asset {
            url: prefix.to_owned(),
            mime,
            path: path.to_owned(),
        });
    }
    Ok(())
}

fn linked(metadata: &fs::Metadata) -> bool {
    #[cfg(windows)]
    {
        use std::os::windows::fs::MetadataExt;
        // Reject junctions as well as symlinks.
        metadata.file_attributes() & 0x400 != 0
    }
    #[cfg(not(windows))]
    metadata.is_symlink()
}

fn mime(path: &Path) -> Option<&'static str> {
    if path.file_name()? == "source.zip" {
        return Some("application/zip");
    }
    if path.file_name()? == "LICENSE" {
        return Some("text/plain; charset=utf-8");
    }
    Some(
        match path.extension()?.to_str()?.to_ascii_lowercase().as_str() {
            "html" => "text/html; charset=utf-8",
            "js" | "mjs" => "text/javascript; charset=utf-8",
            "wasm" => "application/wasm",
            "webmanifest" => "application/manifest+json",
            "json" => "application/json",
            "css" => "text/css; charset=utf-8",
            "txt" => "text/plain; charset=utf-8",
            "svg" => "image/svg+xml",
            "ico" => "image/x-icon",
            "png" => "image/png",
            "jpg" | "jpeg" => "image/jpeg",
            "webp" => "image/webp",
            "avif" => "image/avif",
            "woff" => "font/woff",
            "woff2" => "font/woff2",
            "ttf" => "font/ttf",
            "otf" => "font/otf",
            "data" | "bin" => "application/octet-stream",
            _ => return None,
        },
    )
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn serves_app_assets_but_not_local_state_or_private_files() -> io::Result<()> {
        let root = tempfile::tempdir()?;
        assert!(collect(root.path()).is_err());
        for file in [
            "index.html",
            "app.wasm",
            "source.zip",
            "personal.zip",
            "reader/api.mjs",
            "icons/app.svg",
            "app.webmanifest",
            "fonts/家 1.ttf",
            "vault.kdbx",
            ".www-explorer/metadata.json",
            ".env",
            "state.db",
        ] {
            let path = root.path().join(file);
            if let Some(parent) = path.parent() {
                fs::create_dir_all(parent)?;
            }
            fs::write(path, b"synthetic")?;
        }
        let assets = collect(root.path())?;
        let listed: Vec<_> = assets.iter().map(|a| (a.url.as_str(), a.mime)).collect();
        assert_eq!(
            listed,
            [
                ("/app.wasm", "application/wasm"),
                ("/app.webmanifest", "application/manifest+json"),
                ("/fonts/%E5%AE%B6%201.ttf", "font/ttf"),
                ("/icons/app.svg", "image/svg+xml"),
                ("/index.html", "text/html; charset=utf-8"),
                ("/reader/api.mjs", "text/javascript; charset=utf-8"),
                ("/source.zip", "application/zip"),
            ]
        );
        Ok(())
    }
}
