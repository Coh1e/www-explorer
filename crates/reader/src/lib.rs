//! PDF and EPUB navigation. All stored page numbers are zero-based.

use serde::{Deserialize, Serialize};
use std::collections::BTreeSet;

#[cfg(target_arch = "wasm32")]
mod mupdf;
#[cfg(target_arch = "wasm32")]
pub use mupdf::Document;

/// A text run on the visible page, in fractions of the page bounds.
#[derive(Debug)]
pub struct TextLine {
    pub text: String,
    pub left: f64,
    pub top: f64,
    pub width: f64,
    pub height: f64,
}

// Limit the optional selection layer independently of the page raster.
#[cfg(any(target_arch = "wasm32", test))]
fn text_lines(data: &str, bounds: [f64; 4]) -> Result<Vec<TextLine>, String> {
    #[derive(Deserialize)]
    struct Page {
        blocks: Vec<Block>,
    }
    #[derive(Deserialize)]
    struct Block {
        #[serde(default)]
        lines: Vec<Line>,
    }
    #[derive(Deserialize)]
    struct Line {
        text: String,
        bbox: Bounds,
    }
    #[derive(Deserialize)]
    struct Bounds {
        x: f64,
        y: f64,
        w: f64,
        h: f64,
    }
    let [x0, y0, x1, y1] = bounds;
    let (w, h) = (x1 - x0, y1 - y0);
    if w <= 0. || h <= 0. || !w.is_finite() || !h.is_finite() || data.len() > 4 * 1024 * 1024 {
        return Err("页面文字层超出范围".into());
    }
    let page: Page = serde_json::from_str(data).map_err(|_| "无法读取页面文字")?;
    let mut result = Vec::new();
    let mut bytes = 0;
    for line in page.blocks.into_iter().flat_map(|b| b.lines) {
        let b = line.bbox;
        if line.text.is_empty() || b.w <= 0. || b.h <= 0. {
            continue;
        }
        let left = (b.x - x0) / w;
        let top = (b.y - y0) / h;
        let width = b.w / w;
        let height = b.h / h;
        if !(0.0..=2.0).contains(&width)
            || !(0.0..=2.0).contains(&height)
            || left >= 1.
            || top >= 1.
            || left + width <= 0.
            || top + height <= 0.
        {
            continue;
        }
        bytes += line.text.len();
        if result.len() == 4096 || bytes > 256 * 1024 {
            return Err("页面文字过多".into());
        }
        result.push(TextLine {
            text: line.text,
            left,
            top,
            width,
            height,
        });
    }
    Ok(result)
}

#[cfg(test)]
#[test]
fn text_layout_uses_the_page_origin_and_skips_images() -> Result<(), String> {
    let page = r#"{"blocks":[{"type":"image"},{"lines":[
        {"text":"中文","bbox":{"x":30,"y":45,"w":60,"h":20}},
        {"text":"outside","bbox":{"x":700,"y":40,"w":60,"h":20}}
    ]}]}"#;
    let lines = text_lines(page, [10., 5., 210., 405.])?;
    assert_eq!(lines.len(), 1);
    assert_eq!(lines[0].text, "中文");
    assert_eq!((lines[0].left, lines[0].top), (0.1, 0.1));
    assert_eq!((lines[0].width, lines[0].height), (0.3, 0.05));
    assert!(text_lines(page, [0.; 4]).is_err());
    assert!(text_lines("{}", [0., 0., 1., 1.]).is_err());
    Ok(())
}

#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct Metadata {
    pub title: String,
    pub author: String,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Chapter {
    pub title: String,
    pub page: u32,
    pub depth: u32,
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
#[serde(default)]
pub struct ReadingState {
    pub page: u32,
    pub bookmarks: BTreeSet<u32>,
    /// Relative to the width of the reader viewport.
    pub zoom: f64,
}

impl Default for ReadingState {
    fn default() -> Self {
        Self {
            page: 0,
            bookmarks: BTreeSet::new(),
            zoom: 1.0,
        }
    }
}

impl ReadingState {
    /// An external edit may have changed the number of pages since the last visit.
    pub fn normalize(&mut self, page_count: u32) {
        self.page = self.page.min(page_count.saturating_sub(1));
        self.bookmarks.retain(|&p| p < page_count);
        self.zoom = if self.zoom.is_finite() {
            self.zoom.clamp(0.25, 4.0)
        } else {
            1.0
        };
    }

    pub fn turn(&mut self, delta: i32, page_count: u32) {
        self.page = self
            .page
            .saturating_add_signed(delta)
            .min(page_count.saturating_sub(1));
    }

    /// Returns true when the current page is now bookmarked.
    pub fn toggle_bookmark(&mut self) -> bool {
        if self.bookmarks.remove(&self.page) {
            return false;
        }
        self.bookmarks.insert(self.page)
    }
}

#[cfg(any(target_arch = "wasm32", test))]
mod raster;

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn page_turns_stop_at_edges() {
        let mut state = ReadingState::default();
        state.turn(-1, 5);
        assert_eq!(state.page, 0);
        state.turn(2, 5);
        assert_eq!(state.page, 2);
        state.turn(i32::MAX, 5);
        assert_eq!(state.page, 4);
        state.turn(1, 0);
        assert_eq!(state.page, 0);
    }

    #[test]
    fn progress_and_ordered_bookmarks_survive_reload() {
        let mut state = ReadingState::default();
        state.turn(8, 25);
        assert!(state.toggle_bookmark());
        state.turn(-4, 25);
        assert!(state.toggle_bookmark());
        assert_eq!(state.bookmarks, BTreeSet::from([4, 8]));
        state.zoom = 1.5;
        let stored = serde_json::to_string(&state).unwrap();
        let mut restored: ReadingState = serde_json::from_str(&stored).unwrap();
        assert_eq!(restored, state);
        assert!(!restored.toggle_bookmark());
        assert_eq!(restored.bookmarks, BTreeSet::from([8]));
    }

    #[test]
    fn stale_or_partial_state_is_normalized() {
        let mut state: ReadingState =
            serde_json::from_str(r#"{"page":42,"bookmarks":[0,2,3,10]}"#).unwrap();
        state.normalize(3);
        assert_eq!(state.page, 2);
        assert_eq!(state.bookmarks, BTreeSet::from([0, 2]));
        assert_eq!(state.zoom, 1.0);
        state.zoom = f64::NAN;
        state.normalize(0);
        assert_eq!(state, ReadingState::default());
    }
}
