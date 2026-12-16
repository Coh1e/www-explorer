//! Bind only the read-only subset of the upstream ESM library. The static import
//! points at the checksummed distribution packaged beside the app's JS shim.

use js_sys::{Array, Uint8ClampedArray};
use wasm_bindgen::prelude::*;

#[wasm_bindgen(raw_module = "./mupdf/mupdf.js")]
extern "C" {
    pub type Buffer;
    #[wasm_bindgen(constructor, catch)]
    pub fn new(source: &JsValue) -> Result<Buffer, JsValue>;

    pub type Document;
    #[wasm_bindgen(static_method_of = Document, catch, js_name = openDocument)]
    pub fn open(bytes: &Buffer, media_type: &str) -> Result<Document, JsValue>;
    #[wasm_bindgen(method, catch, js_name = needsPassword)]
    pub fn needs_password(this: &Document) -> Result<bool, JsValue>;
    #[wasm_bindgen(method, catch, js_name = getMetaData)]
    pub fn metadata(this: &Document, key: &str) -> Result<Option<String>, JsValue>;
    #[wasm_bindgen(method, catch)]
    pub fn layout(this: &Document, width: f64, height: f64, em: f64) -> Result<(), JsValue>;
    #[wasm_bindgen(method, catch, js_name = countPages)]
    pub fn page_count(this: &Document) -> Result<i32, JsValue>;
    #[wasm_bindgen(method, catch, js_name = loadPage)]
    pub fn load_page(this: &Document, index: u32) -> Result<Page, JsValue>;
    #[wasm_bindgen(method, catch, js_name = outlineIterator)]
    pub fn outline(this: &Document) -> Result<OutlineIterator, JsValue>;
    #[wasm_bindgen(method, catch, js_name = resolveLink)]
    pub fn resolve(this: &Document, uri: &str) -> Result<i32, JsValue>;

    pub type OutlineIterator;
    #[wasm_bindgen(method, catch)]
    pub fn item(this: &OutlineIterator) -> Result<Option<OutlineItem>, JsValue>;
    #[wasm_bindgen(method, catch)]
    pub fn down(this: &OutlineIterator) -> Result<i32, JsValue>;
    #[wasm_bindgen(method, catch)]
    pub fn next(this: &OutlineIterator) -> Result<i32, JsValue>;
    #[wasm_bindgen(method, catch)]
    pub fn up(this: &OutlineIterator) -> Result<i32, JsValue>;

    pub type Page;
    #[wasm_bindgen(method, catch, js_name = getBounds)]
    pub fn bounds(this: &Page) -> Result<Array, JsValue>;
    #[wasm_bindgen(method, catch)]
    pub fn search(this: &Page, query: &str) -> Result<Array, JsValue>;
    #[wasm_bindgen(method, catch, js_name = toStructuredText)]
    pub fn text(this: &Page, options: &str) -> Result<StructuredText, JsValue>;
    #[wasm_bindgen(method, catch)]
    pub fn run(this: &Page, device: &DrawDevice, matrix: &Array) -> Result<(), JsValue>;

    pub type StructuredText;
    #[wasm_bindgen(method, catch, js_name = asJSON)]
    pub fn json(this: &StructuredText) -> Result<String, JsValue>;

    pub type ColorSpace;
    #[wasm_bindgen(static_method_of = ColorSpace, getter, js_name = DeviceRGB)]
    pub fn rgb() -> ColorSpace;

    pub type Pixmap;
    #[wasm_bindgen(constructor, catch)]
    pub fn new(cs: &ColorSpace, bounds: &Array, alpha: bool) -> Result<Pixmap, JsValue>;
    #[wasm_bindgen(method, catch)]
    pub fn clear(this: &Pixmap, byte: u8) -> Result<(), JsValue>;
    #[wasm_bindgen(method, catch, js_name = getPixels)]
    pub fn pixels(this: &Pixmap) -> Result<Uint8ClampedArray, JsValue>;

    pub type DrawDevice;
    #[wasm_bindgen(constructor, catch)]
    pub fn new(matrix: &Array, pixmap: &Pixmap) -> Result<DrawDevice, JsValue>;
    #[wasm_bindgen(method, catch)]
    pub fn close(this: &DrawDevice) -> Result<(), JsValue>;
}

#[wasm_bindgen]
extern "C" {
    pub type OutlineItem;
    #[wasm_bindgen(method, getter, structural)]
    pub fn title(this: &OutlineItem) -> Option<String>;
    #[wasm_bindgen(method, getter, structural)]
    pub fn uri(this: &OutlineItem) -> Option<String>;

    type Userdata;
    #[wasm_bindgen(method, structural)]
    fn destroy(this: &Userdata);
}

/// JS finalizers are not guaranteed to run before MuPDF grows its own heap.
/// A page and its pixel surface must be released even if a JS operation fails.
pub(super) struct Owned<T: JsCast>(pub T);

impl<T: JsCast> Drop for Owned<T> {
    fn drop(&mut self) {
        self.0.unchecked_ref::<Userdata>().destroy();
    }
}

impl<T: JsCast> std::ops::Deref for Owned<T> {
    type Target = T;

    fn deref(&self) -> &T {
        &self.0
    }
}
