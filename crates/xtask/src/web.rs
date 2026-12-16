use crate::{Result, package::MAX_ASSET, run};
use build_html::{Html, HtmlPage, HtmlVersion};
use genco::prelude::*;
use serde_json::json;
use std::{fs, io::BufWriter, path::Path, process::Command};

const THEME: &str = "#183c77";
const LANG: &str = "zh-CN";

fn page(lang: &str) -> Result<String> {
    let version = HtmlVersion::HTML5;
    let mut document = HtmlPage::new()
        .with_meta([("charset", "utf-8")])
        .with_meta([
            ("http-equiv","Content-Security-Policy"),
            ("content", "default-src 'self'; script-src 'self' 'wasm-unsafe-eval'; style-src 'self' 'unsafe-inline'; object-src 'none'; base-uri 'none'; form-action 'none'"),
        ])
        .with_meta([
            ("name", "viewport"),
            ("content", "width=device-width, initial-scale=1"),
        ])
        .with_meta([("name", "theme-color"), ("content", THEME)])
        .with_title("www-explorer")
        .with_head_link("./manifest.webmanifest", "manifest")
        .with_head_link("./icon-192.png", "icon")
        .with_head_link("./icon-192.png", "apple-touch-icon")
        .with_script_link_attr("./bootstrap.js", [("type", "module")])
        .to_html_string();
    // build_html has no root attribute setter. Use its own serializer to
    // append the language to the generated opening tag after the doctype.
    let attrs = if lang.is_empty() {
        version.html_attrs()
    } else {
        [("lang", lang)].into()
    };
    let offset = version.doctype().len();
    let end = document[offset..]
        .find('>')
        .ok_or("missing document root")?;
    document.insert_str(offset + end, &attrs.to_string());
    Ok(document)
}

fn bootstrap() -> Result<String> {
    let init = js::import("./app.js", "init").into_default();
    let tokens: js::Tokens = quote!(await $init(););
    Ok(tokens.to_file_string()?)
}

/// A 32×32 pixel grid keeps the small icon's tab, outline and opening crisp.
fn icon(path: &Path, size: u32) -> Result {
    let mut data = Vec::with_capacity((size * size * 3) as usize);
    for y in 0..size {
        for x in 0..size {
            let (x, y) = (x * 32 / size, y * 32 / size);
            let tab = (4..14).contains(&x) && (7..10).contains(&y);
            let outer = (4..28).contains(&x) && (9..25).contains(&y);
            let mouth = (6..26).contains(&x) && (11..14).contains(&y);
            data.extend_from_slice(if (tab || outer) && !mouth {
                &[0x18, 0x3c, 0x77]
            } else {
                &[255; 3]
            });
        }
    }
    let mut encoder = png::Encoder::new(BufWriter::new(fs::File::create(path)?), size, size);
    encoder.set_color(png::ColorType::Rgb);
    encoder.set_depth(png::BitDepth::Eight);
    let mut writer = encoder.write_header()?;
    writer.write_image_data(&data)?;
    writer.finish()?;
    Ok(())
}

pub fn copy_mupdf(site: &Path) -> Result {
    let mupdf = site.join("mupdf");
    fs::create_dir(&mupdf)?;
    let package = crate::workspace()?.join("node_modules/mupdf");
    for name in ["mupdf.js", "mupdf-wasm.js", "mupdf-wasm.wasm"] {
        fs::copy(package.join("dist").join(name), mupdf.join(name))?;
    }
    fs::copy(package.join("LICENSE"), mupdf.join("LICENSE"))?;
    Ok(())
}

pub fn generate(site: &Path) -> Result {
    crate::source::archive(crate::workspace()?, &site.join("source.zip"))?;
    fs::write(site.join("index.html"), page(LANG)?)?;
    fs::write(site.join("bootstrap.js"), bootstrap()?)?;
    fs::copy(crate::workspace()?.join("LICENSE"), site.join("LICENSE"))?;
    copy_mupdf(site)?;
    let mut icons = Vec::new();
    for size in [192, 512] {
        let name = format!("icon-{size}.png");
        icon(&site.join(&name), size)?;
        icons.push(json!({
            "src": name,
            "type": "image/png",
            "sizes": format!("{size}x{size}"),
        }));
    }
    let manifest = json!({
        "name": "www-explorer",
        "short_name": "www-explorer",
        "lang": LANG,
        "start_url": "./",
        "scope": "./",
        "display": "standalone",
        "background_color": "#ffffff",
        "theme_color": THEME,
        "icons": icons,
    });
    fs::write(
        site.join("manifest.webmanifest"),
        serde_json::to_vec_pretty(&manifest)?,
    )?;
    Ok(())
}

pub fn precache(site: &Path, files: &[String]) -> Result {
    let cfg = site.with_file_name("workbox.json");
    let params = json!({
        "globDirectory": site,
        "globPatterns": ["**/*"],
        "swDest": site.join("sw.js"),
        "inlineWorkboxRuntime": true,
        "sourcemap": false,
        "maximumFileSizeToCacheInBytes": MAX_ASSET,
        "skipWaiting": false,
        "clientsClaim": false,
        "cleanupOutdatedCaches": true,
        "navigateFallback": "index.html"
    });
    fs::write(&cfg, serde_json::to_vec(&params)?)?;
    run(Command::new("node")
        .current_dir(crate::workspace()?)
        .env("NO_UPDATE_NOTIFIER", "1")
        .args(["node_modules/workbox-cli/build/bin.js", "generateSW"])
        .arg(cfg))?;
    let js = fs::read_to_string(site.join("sw.js"))?;
    if js.len() > MAX_ASSET {
        return Err("generated service worker exceeds Cloudflare Pages limit".into());
    }
    for asset in files {
        if !js.contains(&format!("\"{asset}\"")) && !js.contains(&format!("'{asset}'")) {
            return Err(format!("missing offline resource: {asset}").into());
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn entry_is_relative_to_its_install_location() -> Result {
        let html = page(LANG)?;
        for part in [
            LANG,
            "viewport",
            "./manifest.webmanifest",
            "module",
            "./bootstrap.js",
        ] {
            assert!(html.contains(part));
        }
        assert!(!html.contains("https://"));
        let module = bootstrap()?;
        assert!(module.contains("./app.js"));
        assert!(module.contains("await"));
        Ok(())
    }

    #[test]
    #[ignore = "requires Node and npm ci --ignore-scripts"]
    fn workbox_precaches_the_full_engine() -> Result {
        let scratch = tempfile::tempdir_in(crate::workspace()?.join("target"))?;
        let site = scratch.path().join("site");
        fs::create_dir(&site)?;
        generate(&site)?;
        let files = crate::package::inventory(&site)?;
        precache(&site, &files)?;
        assert!(site.join("sw.js").is_file());
        Ok(())
    }
}
