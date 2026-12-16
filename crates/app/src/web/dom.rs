//! DOM construction stays in Rust. Filenames and document metadata are text nodes only.
use wasm_bindgen::{JsCast, JsValue, closure::Closure};
use web_sys::{Document, Event, EventTarget, HtmlElement, HtmlInputElement, Window};

pub const BLUE: &str = "#1746a2";
pub const INK: &str = "#192235";
pub const MUTED: &str = "#65738a";
pub const LINE: &str = "#dae1ed";

pub fn win() -> Window {
    web_sys::window().expect("UI running in a Window")
}
pub fn doc() -> Document {
    win().document().expect("UI running in a document")
}
pub fn find(id: &str) -> Option<HtmlElement> {
    doc().get_element_by_id(id).and_then(|e| e.dyn_into().ok())
}
pub fn input(id: &str) -> Result<HtmlInputElement, String> {
    find(id)
        .and_then(|e| e.dyn_into().ok())
        .ok_or_else(|| "输入框不可用".into())
}
pub fn message(text: &str) {
    if let Some(area) = find("notice") {
        area.set_text_content(Some(text));
        area.set_hidden(text.is_empty());
    }
}
pub fn listen(
    target: &EventTarget,
    event: &str,
    f: impl FnMut(Event) + 'static,
) -> Result<(), JsValue> {
    // Delegated listeners live for the lifetime of this document or worker.
    let cb = Closure::wrap(Box::new(f) as Box<dyn FnMut(Event)>);
    target.add_event_listener_with_callback(event, cb.as_ref().unchecked_ref())?;
    cb.forget();
    Ok(())
}

#[derive(Clone)]
pub struct El(pub HtmlElement);

impl El {
    pub fn attr(self, key: &str, value: &str) -> Self {
        self.0
            .set_attribute(key, value)
            .expect("static DOM attribute");
        self
    }
    pub fn id(self, value: &str) -> Self {
        self.0.set_id(value);
        self
    }
    pub fn action(self, value: &str) -> Self {
        self.attr("data-action", value)
    }
    pub fn style(self, prop: &str, value: &str) -> Self {
        self.0
            .style()
            .set_property(prop, value)
            .expect("element has writable inline style");
        self
    }
    pub fn child(self, child: &El) -> Self {
        self.push(child);
        self
    }
    pub fn push(&self, child: &El) {
        self.0.append_child(&child.0).expect("acyclic DOM tree");
    }
    pub fn clear(&self) {
        self.0.set_text_content(None);
    }
}

pub fn el(tag: &str, text: &str) -> El {
    let e: HtmlElement = doc()
        .create_element(tag)
        .expect("static element name")
        .unchecked_into();
    if !text.is_empty() {
        e.set_text_content(Some(text));
    }
    El(e)
}
pub fn button(label: &str, action: &str) -> El {
    el("button", label)
        .attr("type", "button")
        .action(action)
        .style("font", "inherit")
        .style("font-size", "14px")
        .style("color", BLUE)
        .style("cursor", "pointer")
        .style("border", "1px solid #c4cfe2")
        .style("border-radius", "3px")
        .style("padding", "5px 10px")
        .style("background", "#f8faff")
}
pub fn link(label: &str, action: &str) -> El {
    el("a", label)
        .attr("href", "#")
        .action(action)
        .style("color", BLUE)
        .style("text-underline-offset", "3px")
        .style("cursor", "pointer")
}
// A press opens a local item. Giving it an href also opens the system link
// menu on long press, covering the preview on mobile browsers.
pub fn item_button(label: &str, action: &str) -> El {
    el("button", label)
        .attr("type", "button")
        .action(action)
        .style("appearance", "none")
        .style("padding", "0")
        .style("border", "none")
        .style("background", "transparent")
        .style("text-align", "left")
        .style("font", "inherit")
        .style("color", BLUE)
        .style("text-decoration", "underline")
        .style("text-underline-offset", "3px")
        .style("cursor", "pointer")
        .style("user-select", "none")
        .style("-webkit-touch-callout", "none")
}
pub fn bar() -> El {
    el("div", "")
        .style("display", "flex")
        .style("align-items", "center")
        .style("gap", "8px")
        .style("flex-wrap", "wrap")
}
pub fn field(id: &str, label: &str) -> El {
    el("input", "")
        .id(id)
        .attr("aria-label", label)
        .attr("placeholder", label)
        .attr("autocomplete", "off")
        .style("font", "inherit")
        .style("min-width", "0")
        .style("padding", "7px")
        .style("border", "1px solid #a4b2cb")
        .style("border-radius", "3px")
        .style("color", INK)
}
pub fn divider() -> El {
    el("hr", "")
        .style("border", "none")
        .style("border-top", "1px solid #dae1ed")
        .style("margin", "14px 0")
}
