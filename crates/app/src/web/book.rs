//! The reader and Space preview share one in-memory document. Only the outer
//! application persists ReadingState, and only after an explicit open.
use super::dom::{El, LINE, MUTED, bar, button, divider, el, field, find, input, link, win};
use explorer_reader::{Chapter, Document, ReadingState};
use std::cell::Cell;
use wasm_bindgen::JsCast;
use web_sys::{CanvasRenderingContext2d, HtmlCanvasElement};

pub enum Effect {
    Stay,
    Render,
    Leave,
    Search(String),
}

type Action = Result<Effect, String>;

#[derive(Clone, Copy, PartialEq)]
enum Panel {
    Page,
    Outline,
    Bookmarks,
    Find,
}

struct Scan {
    token: String,
    page: u32,
    step: i32,
    remaining: u32,
}

struct Surface {
    canvas: El,
    selection: Option<El>,
    display_size: (i32, i32),
    page: u32,
    width: u32,
    highlight: String,
}

// Keep the bitmap responsible for typography. Native text nodes at MuPDF's
// line bounds give the browser its usual drag, touch selection and copy UI.
fn selection_layer(doc: &Document, page: u32, canvas: &El) -> Option<El> {
    let lines = doc.text_lines(page).ok()?;
    if lines.is_empty() {
        return None;
    }
    let width = canvas.0.client_width();
    let height = canvas.0.client_height();
    let context = canvas
        .0
        .unchecked_ref::<HtmlCanvasElement>()
        .get_context("2d")
        .ok()??
        .dyn_into::<CanvasRenderingContext2d>()
        .ok()?;
    context.set_font("16px sans-serif");
    let layer = el("div", "")
        .id("page-text")
        .style("position", "absolute")
        .style("overflow", "hidden")
        .style("width", &format!("{width}px"))
        .style("height", &format!("{height}px"))
        .style("font", "16px/16px sans-serif")
        .style("white-space", "pre")
        .style("color", "transparent")
        .style("user-select", "text")
        .style("-webkit-user-select", "text");
    for line in lines {
        let measured = context.measure_text(&line.text).ok()?.width();
        if !measured.is_finite() || measured <= 0. {
            continue;
        }
        let sx = line.width * f64::from(width) / measured;
        let sy = line.height * f64::from(height) / 16.;
        // Positioned spans have no natural line break in a browser selection.
        layer.push(
            &el("span", &format!("{}\n", line.text))
                .attr("dir", "auto")
                .style("position", "absolute")
                .style("left", &format!("{}%", 100. * line.left))
                .style("top", &format!("{}%", 100. * line.top))
                .style("transform-origin", "top left")
                .style("transform", &format!("scale({sx},{sy})")),
        );
    }
    Some(layer)
}

thread_local! {
    // Unique across books so callbacks from an old search cannot navigate
    // a different document opened while yielding to the event loop.
    static SERIAL: Cell<u64> = const { Cell::new(0) };
}

pub struct Book {
    pub path: String,
    pub state: ReadingState,
    pub preview: bool,
    doc: Document,
    chapters: Result<Vec<Chapter>, String>,
    panel: Panel,
    cursor: usize,
    first_g: bool,
    term: String,
    matches: Option<u32>,
    scan: Option<Scan>,
    surface: Cell<Option<Surface>>,
}

impl Book {
    pub fn new(doc: Document, path: String, mut state: ReadingState, preview: bool) -> Self {
        state.normalize(doc.page_count());
        Self {
            path,
            state,
            preview,
            chapters: doc.outline(),
            doc,
            panel: Panel::Page,
            cursor: 0,
            first_g: false,
            term: String::new(),
            matches: None,
            scan: None,
            surface: Cell::new(None),
        }
    }

    pub fn render(&self, target: &El) -> Result<(), String> {
        let meta = self.doc.metadata();
        let name = self.path.rsplit('/').next().unwrap_or(&self.path);
        let heading = bar().child(&link("../ 返回", "book:leave"));
        if self.preview {
            heading.push(&el("span", "临时预览").style("color", MUTED));
            heading.push(&button("打开", "book:open").attr("title", "Enter"));
        }
        heading.push(&el("strong", name).style("overflow-wrap", "anywhere"));
        let detail = [meta.title, meta.author]
            .into_iter()
            .filter(|s| !s.is_empty() && s != name)
            .collect::<Vec<_>>()
            .join(" · ");
        if !detail.is_empty() {
            heading.push(
                &el("span", &detail)
                    .style("color", MUTED)
                    .style("overflow-wrap", "anywhere"),
            );
        }
        target.push(&heading);
        target.push(&divider());
        target.push(&self.tools());
        match self.panel {
            Panel::Page => {}
            Panel::Find => self.find_bar(target)?,
            Panel::Outline | Panel::Bookmarks => self.list(target),
        }
        let zoom = self.state.zoom;
        let frame = el("div", "")
            .style("position", "relative")
            .style("margin-top", "12px")
            .style("overflow", "auto")
            .style("overscroll-behavior-x", "contain")
            .style("border", &format!("1px solid {LINE}"))
            .style("background", "#f4f6fa");
        target.push(&frame);
        // Keep one surface. Opening the outline or moving its cursor should
        // not run a complex PDF through the renderer on every key press.
        let dpr = win().device_pixel_ratio().clamp(1., 2.);
        let width = (f64::from(frame.0.client_width().max(1)) * dpr * zoom)
            .round()
            .max(1.) as u32;
        let highlight = if self.matches.is_some_and(|n| n > 0) {
            self.term.as_str()
        } else {
            ""
        };
        let page = self.state.page;
        let mut surface = self.surface.take().unwrap_or_else(|| Surface {
            canvas: el("canvas", ""),
            selection: None,
            display_size: (0, 0),
            page,
            width: 0,
            highlight: String::new(),
        });
        let resized = surface.page != page || surface.width != width;
        if resized || surface.highlight != highlight {
            let element = surface.canvas.0.unchecked_ref::<HtmlCanvasElement>();
            self.doc.render(page, width, highlight, element)?;
            surface.width = width;
            surface.page = page;
            surface.highlight = highlight.to_owned();
        }
        let touch = if zoom > 1. { "pan-x pan-y" } else { "pan-y" };
        surface.canvas = surface
            .canvas
            .attr("aria-label", &format!("第 {} 页", self.state.page + 1))
            .style("display", "block")
            .style("margin", "auto")
            .style("max-width", &format!("{}%", 100. * zoom))
            .style("max-height", &format!("{}dvh", 70. * zoom))
            .style("touch-action", touch);
        frame.push(&surface.canvas);
        let size = (
            surface.canvas.0.client_width(),
            surface.canvas.0.client_height(),
        );
        if resized || surface.display_size != size {
            surface.selection = selection_layer(&self.doc, page, &surface.canvas);
            surface.display_size = size;
        }
        if let Some(layer) = &surface.selection {
            frame.push(
                &layer
                    .clone()
                    .style("touch-action", touch)
                    .style("left", &format!("{}px", surface.canvas.0.offset_left()))
                    .style("top", &format!("{}px", surface.canvas.0.offset_top())),
            );
        }
        self.surface.set(Some(surface));
        target.push(
            &el(
                "p",
                "j/k 翻页 · gg/G 首页/末页 · +/− 缩放 · t 目录 · / 查找 · Esc 返回",
            )
            .style("color", MUTED)
            .style("font-size", "13px"),
        );
        Ok(())
    }

    fn tools(&self) -> El {
        let page = field("book-page", "跳至页码")
            .attr("inputmode", "numeric")
            .attr("value", &(self.state.page + 1).to_string())
            .attr("title", "输入页码并按 Enter")
            .style("width", "4ch")
            .style("text-align", "center")
            .style("padding", "4px");
        let pages = bar()
            .child(&button("上一页", "book:prev"))
            .child(&el("form", "").action("book:jump").child(&page))
            .child(&el("span", &format!("/ {}", self.doc.page_count())))
            .child(&button("下一页", "book:next"));
        let zoom = bar()
            .child(&button("−", "book:out").attr("aria-label", "缩小"))
            .child(
                &link(&format!("{:.0}%", self.state.zoom * 100.), "book:fit")
                    .attr("title", "适合页面"),
            )
            .child(&button("+", "book:in").attr("aria-label", "放大"));
        let controls = bar()
            .child(&pages)
            .child(&zoom)
            .child(&link("目录", "book:outline"))
            .child(&link("查找", "book:find"))
            .child(&link(
                &format!("书签 ({})", self.state.bookmarks.len()),
                "book:marks",
            ));
        if !self.preview {
            let marked = self.state.bookmarks.contains(&self.state.page);
            let label = if marked {
                "移除书签"
            } else {
                "添加书签"
            };
            controls.push(&button(label, "book:mark").attr("title", "b"));
        }
        controls
    }

    fn find_bar(&self, target: &El) -> Result<(), String> {
        let form = el("form", "")
            .action("book:submit")
            .style("display", "flex")
            .style("gap", "8px")
            .style("flex-wrap", "wrap")
            .style("margin-top", "10px")
            .child(
                &field("book-term", "在文档中查找")
                    .attr("type", "search")
                    .attr("spellcheck", "false")
                    .attr("value", &self.term)
                    .style("max-width", "100%"),
            )
            .child(&button("查找", "book:submit"))
            .child(&link("上一处", "book:earlier"))
            .child(&link("下一处", "book:later"))
            .child(&link("关闭", "book:close"));
        let note = match self.matches {
            Some(0) => "没有匹配的页面".to_owned(),
            Some(500) => format!("第 {} 页，显示前 500 处匹配", self.state.page + 1),
            Some(n) => format!("第 {} 页，{n} 处匹配", self.state.page + 1),
            None => String::new(),
        };
        form.push(
            &el("span", &note)
                .id("book-result")
                .attr("role", "status")
                .style("color", MUTED),
        );
        target.push(&form);
        if self.scan.is_none() && self.matches.is_none() {
            let field = input("book-term")?;
            let _ = field.focus();
            field.select();
        }
        Ok(())
    }

    fn item_count(&self) -> usize {
        match self.panel {
            Panel::Outline => self.chapters.as_ref().map_or(0, Vec::len),
            Panel::Bookmarks => self.state.bookmarks.len(),
            _ => 0,
        }
    }

    fn item_page(&self, i: usize) -> Option<u32> {
        match self.panel {
            Panel::Outline => self.chapters.as_ref().ok()?.get(i).map(|c| c.page),
            Panel::Bookmarks => self.state.bookmarks.iter().nth(i).copied(),
            _ => None,
        }
    }

    fn list(&self, target: &El) {
        let list = el("nav", "")
            .style("margin", "12px 0")
            .style("max-height", "32dvh")
            .style("overflow", "auto");
        let header = bar().child(&link("关闭", "book:close"));
        let len = self.item_count();
        if len == 0 {
            let msg = if self.panel == Panel::Bookmarks {
                "还没有书签"
            } else {
                self.chapters
                    .as_ref()
                    .err()
                    .map_or("文档没有目录", String::as_str)
            };
            header.push(&el("span", msg).style("color", MUTED));
        }
        // Limit the number of DOM nodes even for manuals with deep outlines.
        const PAGE: usize = 24;
        let start = self.cursor / PAGE * PAGE;
        if start != 0 {
            header.push(&link("前一组", &format!("book:row:{}", start - PAGE)));
        }
        if start + PAGE < len {
            header.push(&link("后一组", &format!("book:row:{}", start + PAGE)));
        }
        list.push(&header);
        let mut active = None;
        for i in start..len.min(start + PAGE) {
            let Some(page) = self.item_page(i) else {
                continue;
            };
            let mut label = format!("第 {} 页", page + 1);
            let mut level = 0;
            if self.panel == Panel::Outline
                && let Ok(chapters) = &self.chapters
            {
                label.push_str(&format!("　{}", chapters[i].title));
                level = chapters[i].depth.min(8);
            }
            let mut row = link(&label, &format!("book:go:{page}"))
                .style("display", "block")
                .style("padding", "4px")
                .style("padding-left", &format!("{}ch", level * 2 + 1))
                .style("overflow-wrap", "anywhere");
            if i == self.cursor {
                row = row.style("background", "#e4edff");
                active = Some(row.clone());
            }
            list.push(&row);
        }
        target.push(&list);
        if let Some(row) = active {
            let y = row.0.offset_top() - list.0.offset_top();
            list.0
                .set_scroll_top((y - list.0.client_height() / 2).max(0));
        }
    }

    fn show(&mut self, panel: Panel) -> Action {
        self.scan = None;
        self.matches = None;
        self.panel = panel;
        self.cursor = 0;
        Ok(Effect::Render)
    }

    fn go(&mut self, page: u32) -> Action {
        self.state.page = page.min(self.doc.page_count() - 1);
        self.show(Panel::Page)
    }

    fn turn(&mut self, step: i32) -> Action {
        self.state.turn(step, self.doc.page_count());
        self.show(Panel::Page)
    }

    fn zoom(&mut self, value: f64) -> Action {
        self.state.zoom = value.clamp(0.25, 4.);
        Ok(Effect::Render)
    }

    pub fn action(&mut self, action: &str) -> Action {
        self.first_g = false;
        match action {
            "book:leave" => Ok(Effect::Leave),
            "book:open" => {
                self.preview = false;
                self.show(Panel::Page)
            }
            "book:close" => self.show(Panel::Page),
            "book:outline" => self.show(Panel::Outline),
            "book:marks" => self.show(Panel::Bookmarks),
            "book:mark" if !self.preview => {
                self.state.toggle_bookmark();
                self.show(Panel::Page)
            }
            "book:find" => self.show(Panel::Find),
            "book:submit" => self.search(0),
            "book:earlier" => self.search(-1),
            "book:later" => self.search(1),
            "book:prev" => self.turn(-1),
            "book:next" => self.turn(1),
            "book:jump" => {
                let page = input("book-page")?
                    .value()
                    .trim()
                    .parse::<u32>()
                    .ok()
                    .filter(|n| (1..=self.doc.page_count()).contains(n))
                    .ok_or("页码超出范围")?;
                self.go(page - 1)
            }
            "book:in" => self.zoom(self.state.zoom * 1.25),
            "book:out" => self.zoom(self.state.zoom / 1.25),
            "book:fit" => self.zoom(1.),
            _ => {
                if let Some(page) = action.strip_prefix("book:go:") {
                    return self.go(page.parse().map_err(|_| "页码无效")?);
                }
                if let Some(row) = action.strip_prefix("book:row:") {
                    self.cursor = row
                        .parse::<usize>()
                        .map_err(|_| "目录位置无效")?
                        .min(self.item_count().saturating_sub(1));
                    return Ok(Effect::Render);
                }
                Ok(Effect::Stay)
            }
        }
    }

    pub fn key(&mut self, key: &str) -> Action {
        let gg = self.first_g && key == "g";
        self.first_g = key == "g" && !gg;
        if matches!(self.panel, Panel::Bookmarks | Panel::Outline) {
            let last = self.item_count().saturating_sub(1);
            match key {
                "j" | "ArrowDown" => self.cursor = (self.cursor + 1).min(last),
                "k" | "ArrowUp" => self.cursor = self.cursor.saturating_sub(1),
                "g" if gg => self.cursor = 0,
                "G" | "End" => self.cursor = last,
                "l" | "Enter" => {
                    if let Some(page) = self.item_page(self.cursor) {
                        return self.go(page);
                    }
                }
                "Escape" | "h" => return self.show(Panel::Page),
                "/" => return self.show(Panel::Find),
                _ => return Ok(Effect::Stay),
            }
            return Ok(Effect::Render);
        }
        match key {
            "Escape" | "h" if self.panel != Panel::Page => self.show(Panel::Page),
            "Escape" | "h" => Ok(Effect::Leave),
            " " if self.preview => Ok(Effect::Leave),
            "Enter" | "l" if self.preview => self.action("book:open"),
            "j" | "l" | " " | "Enter" | "PageDown" | "ArrowRight" | "ArrowDown" => self.turn(1),
            "k" | "PageUp" | "ArrowLeft" | "ArrowUp" => self.turn(-1),
            "g" if gg => self.go(0),
            "Home" => self.go(0),
            "G" | "End" => self.go(self.doc.page_count() - 1),
            "+" | "=" => self.action("book:in"),
            "-" => self.action("book:out"),
            "0" => self.zoom(1.),
            "t" => self.show(Panel::Outline),
            "b" => self.action("book:mark"),
            "B" => self.show(Panel::Bookmarks),
            "/" => self.show(Panel::Find),
            "n" if self.panel == Panel::Find => self.search(1),
            "N" if self.panel == Panel::Find => self.search(-1),
            _ => Ok(Effect::Stay),
        }
    }

    pub fn swipe(&mut self, dx: f64, dy: f64, scale: f64) -> Action {
        if scale.is_finite() && scale > 0. && (scale - 1.).abs() > 0.05 {
            return self.zoom(self.state.zoom * scale);
        }
        // Leave horizontal panning to a magnified page.
        if self.state.zoom <= 1. && dx.abs() > 45. && dx.abs() > dy.abs() * 1.4 {
            return self.turn(if dx < 0. { 1 } else { -1 });
        }
        Ok(Effect::Stay)
    }

    fn search(&mut self, direction: i32) -> Action {
        let term = input("book-term")?.value().trim().to_owned();
        if term.is_empty() {
            return Err("请输入查找内容".into());
        }
        let step = if direction < 0 { -1 } else { 1 };
        let page = if direction == 0 || self.term != term {
            self.state.page
        } else {
            self.wrapped(self.state.page, step)
        };
        self.term = term;
        self.matches = None;
        let token = SERIAL.with(|s| {
            s.set(s.get().wrapping_add(1));
            s.get().to_string()
        });
        self.scan = Some(Scan {
            token: token.clone(),
            page,
            step,
            remaining: self.doc.page_count(),
        });
        Ok(Effect::Search(token))
    }

    fn wrapped(&self, page: u32, step: i32) -> u32 {
        (i64::from(page) + i64::from(step)).rem_euclid(i64::from(self.doc.page_count())) as u32
    }

    /// Yield between short batches. A stale callback can neither continue a
    /// replacement query nor change the page after the search panel closes.
    pub fn search_step(&mut self, token: &str) -> Action {
        let Some(mut scan) = self.scan.take_if(|scan| scan.token == token) else {
            return Ok(Effect::Stay);
        };
        let start = js_sys::Date::now();
        for _ in 0..8 {
            let count = self.doc.search_page(scan.page, &self.term)?;
            scan.remaining -= 1;
            if count > 0 || scan.remaining == 0 {
                if count > 0 {
                    self.state.page = scan.page;
                }
                self.matches = Some(count);
                return Ok(Effect::Render);
            }
            scan.page = self.wrapped(scan.page, scan.step);
            if js_sys::Date::now() - start >= 8. {
                break;
            }
        }
        if let Some(status) = find("book-result") {
            let total = self.doc.page_count();
            status.set_text_content(Some(&format!(
                "已查找 {} / {} 页 · Esc 取消",
                total - scan.remaining,
                total
            )));
        }
        self.scan = Some(scan);
        Ok(Effect::Search(token.to_owned()))
    }
}
