mod ffi;

use crate::{Chapter, Metadata, raster::Raster};
use ffi::Owned;
use js_sys::{Array, Uint8Array};
use wasm_bindgen::{JsCast, JsValue};
use web_sys::{CanvasRenderingContext2d, HtmlCanvasElement, ImageData};

/// The document stays in MuPDF's heap. Only the visible page is rasterized.
pub struct Document {
    inner: Owned<ffi::Document>,
    count: u32,
    metadata: Metadata,
}

fn error(action: &'static str) -> impl FnOnce(JsValue) -> String {
    move |cause| {
        if let Some(e) = cause.dyn_ref::<js_sys::Error>() {
            format!("{action}失败（{}）", String::from(e.message()))
        } else if let Some(message) = cause.as_string() {
            format!("{action}失败（{message}）")
        } else {
            format!("{action}失败")
        }
    }
}

fn open(bytes: &Uint8Array, filename: &str) -> Result<(Owned<ffi::Document>, bool), String> {
    let ext = filename.rsplit('.').next().unwrap_or_default();
    let epub = ext.eq_ignore_ascii_case("epub");
    let mime = if epub {
        "application/epub+zip"
    } else if ext.eq_ignore_ascii_case("pdf") {
        "application/pdf"
    } else {
        return Err("阅读器仅支持 PDF 和 EPUB".into());
    };
    if bytes.length() == 0 {
        return Err("文档为空".into());
    }
    // MuPDF's implicit buffer is destroyed only when openDocument succeeds.
    // Own it here so a batch of corrupt files cannot exhaust the WASM heap.
    // Passing a full ArrayBuffer also avoids an extra JS typed-array copy.
    let backing = bytes.buffer();
    let source = if bytes.byte_offset() == 0
        && bytes.byte_length() == backing.byte_length()
        && backing.is_instance_of::<js_sys::ArrayBuffer>()
    {
        backing.as_ref()
    } else {
        bytes.as_ref()
    };
    let buffer = Owned(ffi::Buffer::new(source).map_err(error("创建文档缓冲区"))?);
    let doc = Owned(ffi::Document::open(&buffer, mime).map_err(error("打开文档"))?);
    if doc.needs_password().map_err(error("检查文档密码"))? {
        return Err("文档需要密码，请使用支持解锁的阅读器打开".into());
    }
    Ok((doc, epub))
}

fn metadata(doc: &ffi::Document) -> Result<Metadata, String> {
    let field = |key| {
        doc.metadata(key)
            .map(|s| s.unwrap_or_default().trim().to_owned())
            .map_err(error("读取文档元数据"))
    };
    Ok(Metadata {
        title: field("info:Title")?,
        author: field("info:Author")?,
    })
}

fn array(values: &[f64]) -> Array {
    values.iter().copied().map(JsValue::from).collect()
}

fn coordinates<const N: usize>(values: &Array) -> Result<[f64; N], String> {
    let mut coords = [0.; N];
    for (i, c) in coords.iter_mut().enumerate() {
        *c = values
            .get(i as u32)
            .as_f64()
            .filter(|v| v.is_finite())
            .ok_or("无效的页面坐标")?;
    }
    Ok(coords)
}

impl Document {
    /// Extract metadata without laying out a full EPUB, computing its page
    /// count or touching the DOM. Suitable for an indexing worker.
    pub fn probe(bytes: &Uint8Array, filename: &str) -> Result<Metadata, String> {
        let (doc, _) = open(bytes, filename)?;
        metadata(&doc)
    }

    pub fn open(bytes: &Uint8Array, filename: &str) -> Result<Self, String> {
        let (inner, epub) = open(bytes, filename)?;
        if epub {
            // Use a fixed virtual page size on every device. Zoom changes only
            // the raster scale, so portable bookmarks retain their locations.
            inner.layout(420., 630., 14.).map_err(error("EPUB 排版"))?;
        }
        let count = inner.page_count().map_err(error("获取页数"))?;
        if count <= 0 {
            return Err("文档没有可读取的页面".into());
        }
        Ok(Self {
            metadata: metadata(&inner)?,
            count: count as u32,
            inner,
        })
    }

    pub fn page_count(&self) -> u32 {
        self.count
    }

    pub fn metadata(&self) -> Metadata {
        self.metadata.clone()
    }

    pub fn outline(&self) -> Result<Vec<Chapter>, String> {
        // loadOutline builds a native tree with no release handle in the JS
        // binding. Its iterator has an explicit destructor and no recursion.
        let cursor = Owned(self.inner.outline().map_err(error("读取目录"))?);
        let mut result = Vec::new();
        let mut depth = 0;
        while let Some(item) = cursor.item().map_err(error("读取章节"))? {
            if let (Some(title), Some(uri)) = (item.title(), item.uri())
                && let Ok(page) = self.inner.resolve(&uri)
                && page >= 0
                && (page as u32) < self.count
            {
                result.push(Chapter {
                    title,
                    page: page as u32,
                    depth,
                });
            }
            // 0 means a valid item, 1 an empty insertion slot and -1 no move.
            match cursor.down().map_err(error("读取子章节"))? {
                0 => {
                    depth += 1;
                    continue;
                }
                1 if cursor.up().map_err(error("返回章节"))? != 0 => break,
                _ => {}
            }
            while cursor.next().map_err(error("读取下一章"))? != 0 {
                if depth == 0 || cursor.up().map_err(error("返回章节"))? != 0 {
                    return Ok(result);
                }
                depth -= 1;
            }
        }
        Ok(result)
    }

    fn page(&self, page: u32) -> Result<Owned<ffi::Page>, String> {
        if page >= self.count {
            return Err("页码超出文档范围".into());
        }
        self.inner
            .load_page(page)
            .map(Owned)
            .map_err(error("载入页面"))
    }

    /// Extract a single page. Drop both native objects before returning.
    pub fn text_lines(&self, page: u32) -> Result<Vec<crate::TextLine>, String> {
        let page = self.page(page)?;
        let bounds = page.bounds().map_err(error("读取页面尺寸"))?;
        let text = Owned(page.text("").map_err(error("提取页面文字"))?);
        let json = text.json().map_err(error("读取文字位置"))?;
        crate::text_lines(&json, coordinates(&bounds)?)
    }

    /// A single bounded search step. The caller can yield to the event loop or
    /// cancel between pages, and the result never needs a whole-book text cache.
    pub fn search_page(&self, page: u32, query: &str) -> Result<u32, String> {
        if query.trim().is_empty() {
            return Ok(0);
        }
        let hits = self.page(page)?.search(query).map_err(error("文档搜索"))?;
        Ok(hits.length())
    }

    /// Return owned RGBA pixels when drawing without a DOM (e.g. in a worker).
    /// For an on-screen canvas prefer render(), which avoids a full-frame copy.
    pub fn render_rgba(&self, page: u32, width_px: u32) -> Result<(u32, u32, Vec<u8>), String> {
        let page = self.page(page)?;
        let (raster, bitmap) = draw(&page, width_px)?;
        let pixels = bitmap.pixels().map_err(error("读取页面像素"))?.to_vec();
        Ok((raster.width, raster.height, pixels))
    }

    pub fn render(
        &self,
        page: u32,
        width_px: u32,
        query: &str,
        canvas: &HtmlCanvasElement,
    ) -> Result<(), String> {
        let page = self.page(page)?;
        let (raster, bitmap) = draw(&page, width_px)?;
        // getPixels is a borrowed view into MuPDF memory. Copy it to the
        // canvas before calling into MuPDF again (heap growth detaches views).
        let image = ImageData::new_with_js_u8_clamped_array_and_sh(
            &bitmap.pixels().map_err(error("读取页面像素"))?,
            raster.width,
            raster.height,
        )
        .map_err(error("创建图像"))?;
        canvas.set_width(raster.width);
        canvas.set_height(raster.height);
        let context = canvas
            .get_context("2d")
            .map_err(error("打开画布"))?
            .and_then(|ctx| ctx.dyn_into::<CanvasRenderingContext2d>().ok())
            .ok_or("浏览器不支持二维画布")?;
        context
            .put_image_data(&image, 0., 0.)
            .map_err(error("绘制页面"))?;
        drop(bitmap);
        if !query.trim().is_empty() {
            let hits = page.search(query).map_err(error("文档搜索"))?;
            highlight(&context, &raster, hits)?;
        }
        Ok(())
    }
}

fn draw(page: &ffi::Page, width: u32) -> Result<(Raster, Owned<ffi::Pixmap>), String> {
    let bounds = page.bounds().map_err(error("读取页面尺寸"))?;
    let raster = Raster::new(coordinates(&bounds)?, width)?;
    let bbox = array(&[0., 0., raster.width as f64, raster.height as f64]);
    // MuPDF uses premultiplied alpha. Start on white paper to produce opaque
    // RGBA suitable for ImageData without an extra full-frame conversion.
    let bitmap = Owned(
        ffi::Pixmap::new(&ffi::ColorSpace::rgb(), &bbox, true).map_err(error("分配页面位图"))?,
    );
    bitmap.clear(255).map_err(error("初始化页面位图"))?;
    let identity = array(&[1., 0., 0., 1., 0., 0.]);
    let device = Owned(ffi::DrawDevice::new(&identity, &bitmap).map_err(error("创建绘图设备"))?);
    let result = page.run(&device, &array(&raster.matrix));
    let close = device.close();
    result.map_err(error("渲染页面"))?;
    close.map_err(error("完成页面渲染"))?;
    Ok((raster, bitmap))
}

fn highlight(
    context: &CanvasRenderingContext2d,
    raster: &Raster,
    hits: Array,
) -> Result<(), String> {
    context.set_fill_style_str("#ffbd2e");
    context.set_global_alpha(0.45);
    for hit in hits.iter() {
        for quad in Array::from(&hit).iter() {
            let points = coordinates::<8>(&Array::from(&quad))?;
            context.begin_path();
            // MuPDF orders corners UL, UR, LL, LR rather than by perimeter.
            for i in [0, 2, 6, 4] {
                let (x, y) = raster.point(points[i], points[i + 1]);
                context.line_to(x, y);
            }
            context.close_path();
            context.fill();
        }
    }
    context.set_global_alpha(1.);
    Ok(())
}
