//! Build one self-contained site, then reuse those bytes for both release packages.

mod package;
mod source;
mod web;

use std::{
    env,
    error::Error,
    ffi::OsString,
    fs, io,
    path::{Path, PathBuf},
    process::Command,
};

type Result<T = ()> = std::result::Result<T, Box<dyn Error>>;
const WASM: &str = "wasm32-unknown-unknown";

fn main() -> Result {
    let action = env::args().nth(1);
    let root = workspace()?;
    env::set_current_dir(root)?;
    if !Path::new("node_modules/workbox-cli/build/bin.js").is_file()
        || !Path::new("node_modules/mupdf/dist/mupdf.js").is_file()
    {
        return Err("missing offline dependencies, run npm ci --ignore-scripts first".into());
    }
    let target = root.join("target");
    fs::create_dir_all(&target)?;
    let staging = tempfile::Builder::new()
        .prefix("xtask-")
        .tempdir_in(&target)?;
    let site = staging.path().join("site");
    fs::create_dir(&site)?;
    let dist = match action.as_deref() {
        Some("reader-smoke") => return reader_smoke(&target, &site),
        Some("browser-smoke") => {
            // Test-only hooks must never reach the public site or its offline cache.
            run(wasm_build(&target).args([
                "--profile",
                "web",
                "-p",
                "explorer-app",
                "--features",
                "browser-smoke",
            ]))?;
            bindings(&target, &site, "web", "web/explorer_app.wasm")?;
            web::generate(&site)?;
            target.join("browser-smoke")
        }
        Some("web" | "release") => {
            build_site(&target, &site)?;
            root.join("dist")
        }
        _ => {
            return Err(
                "usage: cargo run --locked -p xtask -- web|release|reader-smoke|browser-smoke"
                    .into(),
            );
        }
    };
    package::publish(&site, &dist, &target)?;
    println!("Published {}", dist.display());
    if action.as_deref() == Some("release") {
        run(cargo(&target).args([
            "build",
            "--release",
            "--locked",
            "-p",
            "www-explorer",
            "--features",
            "embed",
        ]))?;
        package::release(&dist, &target.join("release"))?;
    }
    Ok(())
}

fn build_site(target: &Path, site: &Path) -> Result {
    run(wasm_build(target).args(["--profile", "web", "-p", "explorer-app"]))?;
    bindings(target, site, "web", "web/explorer_app.wasm")?;
    web::generate(site)?;
    let files = package::inventory(site)?;
    web::precache(site, &files)
}

fn run(cmd: &mut Command) -> Result {
    let name = cmd.get_program().to_string_lossy().into_owned();
    let status = cmd
        .status()
        .map_err(|e| io::Error::new(e.kind(), format!("{name}: {e}")))?;
    if !status.success() {
        return Err(format!("{name} failed ({status})").into());
    }
    Ok(())
}

fn workspace() -> Result<&'static Path> {
    Path::new(env!("CARGO_MANIFEST_DIR"))
        .ancestors()
        .nth(2)
        .ok_or_else(|| "missing workspace root".into())
}

fn cargo(target: &Path) -> Command {
    let mut cmd = Command::new(env::var_os("CARGO").unwrap_or_else(|| "cargo".into()));
    cmd.env("CARGO_TARGET_DIR", target);
    cmd
}

fn toolchain_component(target: &Path, prefix: &str, file: &str) -> Option<PathBuf> {
    let mut choices = fs::read_dir(target.join("toolchain"))
        .ok()?
        .flatten()
        .filter(|entry| entry.file_name().to_string_lossy().starts_with(prefix))
        .map(|entry| entry.path().join(file))
        .filter(|path| path.exists());
    let path = choices.next()?;
    choices.next().is_none().then_some(path)
}

fn wasm_build(target: &Path) -> Command {
    let mut build = cargo(target);
    build.args(["build", "--locked", "--target", WASM]);
    // A standalone Windows Rust distribution may have no rustup or Clang.
    // Support an unpacked rust-std component and Zig without changing user settings.
    let flags = "CARGO_TARGET_WASM32_UNKNOWN_UNKNOWN_RUSTFLAGS";
    if env::var_os(flags).is_none()
        && env::var_os("CARGO_ENCODED_RUSTFLAGS").is_none()
        && env::var_os("RUSTFLAGS").is_none()
        && let Some(sysroot) =
            toolchain_component(target, "rust-std-", "rust-std-wasm32-unknown-unknown")
    {
        build.env(
            "CARGO_ENCODED_RUSTFLAGS",
            format!("--sysroot={}", sysroot.display()),
        );
    }
    if cfg!(windows)
        && env::var_os("CC_wasm32_unknown_unknown").is_none()
        && Command::new("clang").arg("--version").output().is_err()
        && Command::new("zig").arg("version").output().is_ok()
    {
        build
            .env("CC_wasm32_unknown_unknown", "zig cc")
            .env("AR_wasm32_unknown_unknown", "zig ar")
            .env("CRATE_CC_NO_DEFAULTS", "1")
            .env(
                "CFLAGS_wasm32_unknown_unknown",
                "-target wasm32-freestanding -Os",
            )
            .env("ZIG_GLOBAL_CACHE_DIR", target.join("zig-cache"));
    }
    build
}

fn bindings(target: &Path, site: &Path, mode: &str, input: &str) -> Result {
    let bindgen = env::var_os("WASM_BINDGEN")
        .or_else(|| {
            toolchain_component(target, "wasm-bindgen-", "wasm-bindgen.exe").map(OsString::from)
        })
        .unwrap_or_else(|| OsString::from("wasm-bindgen"));
    run(Command::new(bindgen)
        .args([
            "--target",
            mode,
            "--out-name",
            "app",
            "--no-typescript",
            "--out-dir",
        ])
        .arg(site)
        .arg(target.join(WASM).join(input)))
}

fn reader_smoke(target: &Path, site: &Path) -> Result {
    run(wasm_build(target).args(["-p", "explorer-reader", "--example", "reader_smoke"]))?;
    bindings(
        target,
        site,
        "experimental-nodejs-module",
        "debug/examples/reader_smoke.wasm",
    )?;
    web::copy_mupdf(site)?;
    let samples = tempfile::Builder::new()
        .prefix("reader-samples-")
        .tempdir_in(target)?;
    run(Command::new("node")
        .current_dir(samples.path())
        .arg(site.join("app.js")))?;
    println!(
        "PDF and EPUB checks passed. Samples in {}",
        samples.keep().display()
    );
    Ok(())
}

#[test]
#[ignore = "requires the WASM toolchain and npm ci --ignore-scripts"]
fn complete_offline_site() -> Result {
    let target = workspace()?.join("target");
    let scratch = tempfile::tempdir_in(&target)?;
    let site = scratch.path().join("site");
    fs::create_dir(&site)?;
    build_site(&target, &site)?;
    let module = fs::read_to_string(site.join("app.js"))?;
    assert!(module.contains("./mupdf/mupdf.js"));
    assert!(module.contains("app_bg.wasm"));
    assert!(site.join("app_bg.wasm").is_file());
    Ok(())
}
