//! Headless integration probe for the distributed MuPDF WASM binary.
//! cargo run --locked -p xtask -- reader-smoke

#![cfg(target_arch = "wasm32")]

mod fixtures;
use explorer_reader::Document;
use fixtures::{epub, pdf};
use js_sys::Uint8Array;
use wasm_bindgen::prelude::*;

#[wasm_bindgen(raw_module = "node:fs")]
extern "C" {
    #[wasm_bindgen(js_name = writeFileSync, catch)]
    fn write_file(name: &str, bytes: &Uint8Array) -> Result<(), JsValue>;
}

#[wasm_bindgen(raw_module = "./mupdf/mupdf.js")]
extern "C" {
    type Buffer;
    #[wasm_bindgen(constructor)]
    fn new() -> Buffer;
    #[wasm_bindgen(method, js_name = asUint8Array)]
    fn bytes(this: &Buffer) -> Uint8Array;
    #[wasm_bindgen(method)]
    fn destroy(this: &Buffer);
}

fn engine_heap_size() -> u32 {
    let buffer = Buffer::new();
    let size = buffer.bytes().buffer().byte_length();
    buffer.destroy();
    size
}

fn nested_outline() -> Result<(), JsValue> {
    let bytes = fixtures::epub_with_nav(
        r#"<navPoint id="a"><navLabel><text>Part</text></navLabel><content src="a.xhtml"/>
            <navPoint id="b"><navLabel><text>Section</text></navLabel><content src="b.xhtml"/></navPoint>
        </navPoint>
        <navPoint id="c"><navLabel><text>End</text></navLabel><content src="b.xhtml"/></navPoint>"#,
    ).map_err(|e| e.to_string())?;
    let doc = Document::open(&Uint8Array::from(&bytes[..]), "Nested.epub")?;
    let outline = doc.outline()?;
    let rows = outline
        .iter()
        .map(|c| (c.title.as_str(), c.page, c.depth))
        .collect::<Vec<_>>();
    if rows != [("Part", 0, 0), ("Section", 1, 1), ("End", 1, 0)] {
        return Err(format!("unexpected nested table of contents: {rows:?}").into());
    }
    Ok(())
}

#[wasm_bindgen(start)]
pub fn verify() -> Result<(), JsValue> {
    // A corrupt book must release its input before the next file is opened.
    let before = engine_heap_size();
    let bad = Uint8Array::new_with_length(4 * 1024 * 1024);
    for _ in 0..16 {
        if Document::probe(&bad, "corrupt.epub").is_ok() {
            return Err("corrupt EPUB accepted".into());
        }
    }
    if engine_heap_size() > before + bad.length() * 2 {
        return Err("failed probes retained their input buffers".into());
    }
    nested_outline()?;
    for (name, body, term) in [
        ("Two pages.PDF", pdf(), "Needle"),
        (
            "Two chapters.epub",
            epub().map_err(|e| e.to_string())?,
            "阅读",
        ),
    ] {
        let bytes = Uint8Array::from(&body[..]);
        if name.ends_with(".epub") && Document::probe(&bytes.subarray(0, 3), name).is_ok() {
            return Err("probe read beyond the selected byte range".into());
        }
        let meta = Document::probe(&bytes, name)?;
        let doc = Document::open(&bytes, name)?;
        if doc.page_count() != 2
            || doc.metadata() != meta
            || meta.title != "Example"
            || meta.author != "Reader"
        {
            return Err(format!("{name}: {} pages, {meta:?}", doc.page_count()).into());
        }
        let chapters = doc.outline()?;
        if chapters.len() != 1 || chapters[0].page != 1 || chapters[0].title != "Section" {
            return Err(format!("{name}: unexpected outline {chapters:?}").into());
        }
        if doc.search_page(0, term)? != 0
            || doc.search_page(1, term)? != 1
            || doc.search_page(2, term).is_ok()
        {
            return Err(format!("{name}: wrong search results").into());
        }
        if doc.text_lines(0)?.iter().any(|l| l.text.contains(term))
            || !doc
                .text_lines(1)?
                .iter()
                .any(|l| l.text.contains(term) && l.width > 0. && l.height > 0.)
            || doc.text_lines(2).is_ok()
        {
            return Err(format!("{name}: wrong text layer").into());
        }
        for width in [240, 480] {
            let (w, h, pixels) = doc.render_rgba(1, width)?;
            let (colors, padding) = pixels.as_chunks::<4>();
            if w != width
                || h != width * 3 / 2
                || !padding.is_empty()
                || colors.len() != (w * h) as usize
                || colors.iter().all(|rgba| rgba[0] > 200)
                || colors.iter().any(|rgba| rgba[3] != 255)
            {
                return Err(format!("{name}: expected opaque page with text, got {w}×{h}").into());
            }
        }
        write_file(name, &bytes)?;
    }
    Ok(())
}
