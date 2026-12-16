use std::{env, fs, io, path::PathBuf};

#[path = "src/bundle.rs"]
mod bundle;

fn main() -> io::Result<()> {
    println!("cargo::rerun-if-changed=build.rs");
    println!("cargo::rerun-if-changed=src/bundle.rs");
    if env::var_os("CARGO_FEATURE_EMBED").is_none() {
        return Ok(());
    }

    let root = bundle::dist();
    println!("cargo::rerun-if-changed={}", root.display());
    let mut source = String::from("&[\n");
    for asset in bundle::collect(&root)? {
        source.push_str(&format!(
            "    ({:?}, {:?}, include_bytes!({:?})),\n",
            asset.url, asset.mime, asset.path,
        ));
    }
    source.push_str("]\n");
    let out = env::var_os("OUT_DIR").ok_or_else(|| io::Error::other("missing Cargo OUT_DIR"))?;
    fs::write(PathBuf::from(out).join("static.rs"), source)
}
