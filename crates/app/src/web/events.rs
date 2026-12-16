use super::*;
use std::cell::Cell;
use web_sys::{Element, Event, KeyboardEvent, TouchEvent, TouchList};

fn event_element(ev: &Event) -> Option<Element> {
    ev.target()?.dyn_into::<Element>().ok()
}
fn command(ev: &Event) -> Option<String> {
    let element = event_element(ev)?.closest("[data-action]").ok()??;
    if element.tag_name() == "FORM" && ev.type_() != "submit" {
        return None;
    }
    element.get_attribute("data-action")
}

impl App {
    fn choose_row(&mut self, index: usize, preview: bool) -> Result {
        let Some(item) = self.displayed().get(index).cloned() else {
            return Ok(());
        };
        self.cursor = index;
        self.open(item, preview)
    }
    fn up(&mut self) -> Result {
        if self.search.is_some() {
            self.clear_search()
        } else if self.state.directory.is_empty() {
            Ok(())
        } else {
            self.navigate(parent(&self.state.directory).into())
        }
    }

    fn action(&mut self, cmd: &str) -> Result {
        if self.expire()? || self.busy {
            return Ok(());
        }
        if cmd.starts_with("vault:") && self.screen == Screen::Vault {
            return self.vault_event(None, cmd);
        }
        if cmd.starts_with("book:")
            && let Some(book) = self.book.as_mut()
        {
            let effect = book.action(cmd)?;
            return self.book_event(effect);
        }
        match cmd {
            "pick" => self.choose(),
            "pick-ro" => input("select-dir")?.click(),
            "pick-file" => input("select-files")?.click(),
            "home" => {
                self.remember_cursor();
                *self = Self {
                    session: self.session.wrapping_add(1),
                    listing_id: self.listing_id.wrapping_add(1),
                    navigation: self.navigation.wrapping_add(1),
                    ..Self::default()
                };
                return self.render();
            }
            "options" => {
                if let Some(panel) = find("settings") {
                    panel.set_hidden(!panel.hidden());
                }
            }
            "help" => {
                self.screen = Screen::Help;
                return self.render();
            }
            "close" => return self.close(),
            "up" => return self.up(),
            "search" => return self.focus_search(),
            "unsearch" => return self.clear_search(),
            "preview" => return self.choose_row(self.cursor, true),
            "unlock" => return self.unlock(),
            "lock" => {
                self.vault = None;
                self.render()?;
                message("密码库已锁定");
            }
            "pdf-mode" => {
                self.state.browser_pdf = !self.state.browser_pdf;
                self.remember();
                self.render()?;
                if let Some(panel) = find("settings") {
                    panel.set_hidden(false);
                }
            }
            "sort-name" => self.sort(Sort::Name),
            "sort-date" => self.sort(Sort::Date),
            "sort-size" => self.sort(Sort::Size),
            "pause" | "cancel-index" | "rebuild" => {
                if let Some(client) = &self.worker {
                    self.index_idle = false;
                    self.paused = cmd == "pause" && !self.paused;
                    client.send(match cmd {
                        "cancel-index" => Request::Cancel,
                        "rebuild" => Request::Rebuild,
                        _ if self.paused => Request::Pause,
                        _ => Request::Resume,
                    });
                    self.render()?;
                    if let Some(panel) = find("settings") {
                        panel.set_hidden(false);
                    }
                }
            }
            _ => {
                if let Some((op, index)) = cmd.split_once(':')
                    && matches!(op, "open" | "preview")
                    && let Ok(i) = index.parse()
                {
                    return self.choose_row(i, op == "preview");
                }
            }
        }
        Ok(())
    }

    fn key(&mut self, k: &str) -> Result {
        if self.expire()? || self.busy {
            return Ok(());
        }
        match self.screen {
            Screen::Vault => return self.vault_event(Some(k), ""),
            Screen::Reading => {
                if let Some(book) = self.book.as_mut() {
                    let effect = book.key(k)?;
                    return self.book_event(effect);
                }
                return self.close();
            }
            Screen::List => {}
            Screen::Home => {
                return match k {
                    "?" => self.action("help"),
                    "Enter" | "o" => self.action("pick"),
                    _ => Ok(()),
                };
            }
            _ => {
                return if matches!(k, "Escape" | "h" | " ") {
                    self.close()
                } else {
                    Ok(())
                };
            }
        }
        let gg = self.pending_g && k == "g";
        self.pending_g = !gg && k == "g";
        let end = self.displayed().len().saturating_sub(1);
        match k {
            "k" | "ArrowUp" => self.cursor = self.cursor.saturating_sub(1),
            "j" | "ArrowDown" => self.cursor = (self.cursor + 1).min(end),
            "g" if gg => self.cursor = 0,
            "Home" => self.cursor = 0,
            "G" | "End" => self.cursor = end,
            "h" | "Backspace" | "ArrowLeft" => return self.up(),
            "l" | "ArrowRight" | "Enter" => return self.choose_row(self.cursor, false),
            " " => return self.choose_row(self.cursor, true),
            "/" => return self.focus_search(),
            "?" => return self.action("help"),
            "Escape" => return self.clear_search(),
            "L" => return self.action("lock"),
            _ => return Ok(()),
        }
        self.refresh_list(true);
        self.remember_cursor();
        Ok(())
    }
}

fn keydown(event: Event) {
    let tag = event_element(&event)
        .map(|el| el.tag_name())
        .unwrap_or_default();
    let key = event.unchecked_into::<KeyboardEvent>();
    if key.is_composing() || key.ctrl_key() || key.alt_key() || key.meta_key() {
        return;
    }
    let k = key.key();
    if matches!(tag.as_str(), "INPUT" | "TEXTAREA" | "SELECT") && k != "Escape" {
        if event_element(&key).is_some_and(|el| el.id() == "file-query")
            && matches!(k.as_str(), "Enter" | "ArrowUp" | "ArrowDown")
        {
            key.prevent_default();
            update(|app| app.key(&k));
        }
        return;
    }
    if matches!(tag.as_str(), "A" | "BUTTON") && matches!(k.as_str(), "Enter" | " ") {
        return;
    }
    if matches!(
        k.as_str(),
        "Tab" | "Shift" | "Control" | "Alt" | "Meta" | "F5" | "F12"
    ) {
        return;
    }
    if matches!(
        k.as_str(),
        " " | "/" | "ArrowUp" | "ArrowDown" | "Home" | "End" | "Backspace" | "Enter" | "Escape"
    ) {
        key.prevent_default()
    }
    update(|app| app.key(&k))
}

#[derive(Clone, Copy)]
struct Gesture {
    x: f64,
    y: f64,
    dist: f64,
    ratio: f64,
}
impl Gesture {
    fn read(touches: TouchList) -> Option<Self> {
        let t = touches.item(0)?;
        let x = t.client_x() as f64;
        let y = t.client_y() as f64;
        let dist = touches.item(1).map_or(0., |u| {
            (u.client_x() as f64 - x).hypot(u.client_y() as f64 - y)
        });
        Some(Self {
            x,
            y,
            dist,
            ratio: 1.,
        })
    }
}

fn touches(suppress: Rc<Cell<bool>>) -> std::result::Result<(), JsValue> {
    let gesture = Rc::new(Cell::new(None::<Gesture>));
    let timer = Rc::new(RefCell::new(None::<gloo_timers::callback::Timeout>));
    let (start, hold, ignored) = (gesture.clone(), timer.clone(), suppress.clone());
    listen(&doc(), "touchstart", move |ev| {
        // Only suppress the synthetic click from the press that opened a
        // preview, never the user's next intentional tap.
        ignored.set(false);
        let ev = ev.unchecked_into::<TouchEvent>();
        let position = Gesture::read(ev.touches());
        start.set(position);
        hold.borrow_mut().take();
        if position.is_some_and(|p| p.dist > 0.) {
            return;
        }
        let Some(cmd) = command(&ev) else { return };
        let preview = if let Some(i) = cmd.strip_prefix("open:") {
            format!("preview:{i}")
        } else if let Some(i) = cmd.strip_prefix("vault:open:") {
            format!("vault:preview:{i}")
        } else {
            return;
        };
        let flag = ignored.clone();
        let active = start.clone();
        *hold.borrow_mut() = Some(gloo_timers::callback::Timeout::new(500, move || {
            active.set(None);
            flag.set(true);
            update(|app| app.action(&preview));
            gloo_timers::callback::Timeout::new(500, move || flag.set(false)).forget();
        }));
    })?;
    let (moving, pending) = (gesture.clone(), timer.clone());
    listen(&doc(), "touchmove", move |ev| {
        let current = Gesture::read(ev.unchecked_into::<TouchEvent>().touches());
        if let (Some(here), Some(mut from)) = (current, moving.get()) {
            if (here.x - from.x).hypot(here.y - from.y) > 9. || here.dist > 0. {
                pending.borrow_mut().take();
            }
            if from.dist > 0. && here.dist > 0. {
                from.ratio = here.dist / from.dist;
                moving.set(Some(from));
            }
        }
    })?;
    let (cancel, stop) = (timer.clone(), gesture.clone());
    listen(&doc(), "touchcancel", move |_| {
        cancel.borrow_mut().take();
        stop.set(None);
    })?;
    listen(&doc(), "touchend", move |ev| {
        timer.borrow_mut().take();
        if suppress.get() && ev.cancelable() {
            ev.prevent_default();
        }
        let Some(start) = gesture.take() else { return };
        if start.dist == 0.
            && win()
                .get_selection()
                .ok()
                .flatten()
                .is_some_and(|s| !s.is_collapsed())
        {
            return;
        }
        let Some(end) = Gesture::read(ev.unchecked_into::<TouchEvent>().changed_touches()) else {
            return;
        };
        update(|app| {
            if app.screen == Screen::Reading
                && let Some(book) = app.book.as_mut()
            {
                let effect = book.swipe(end.x - start.x, end.y - start.y, start.ratio)?;
                app.book_event(effect)?;
            }
            Ok(())
        });
    })
}

pub(super) fn install() -> std::result::Result<(), JsValue> {
    let suppress = Rc::new(Cell::new(false));
    touches(suppress.clone())?;
    listen(&doc(), "click", move |ev| {
        if suppress.replace(false) {
            ev.prevent_default();
            return;
        }
        if let Some(action) = command(&ev) {
            ev.prevent_default();
            update(|app| app.action(&action));
        }
    })?;
    listen(&doc(), "submit", |ev| {
        ev.prevent_default();
        if let Some(action) = command(&ev) {
            update(|app| app.action(&action));
        }
    })?;
    listen(&doc(), "change", |ev| {
        let Some(node) = ev
            .target()
            .and_then(|n| n.dyn_into::<HtmlInputElement>().ok())
        else {
            return;
        };
        if matches!(node.id().as_str(), "select-files" | "select-dir")
            && let Some(list) = node.files()
            && list.length() > 0
        {
            update(|app| app.mount(Root::selection(&list)?));
            node.set_value("");
        }
    })?;
    listen(&doc(), "input", |ev| {
        if let Some(q) = ev
            .target()
            .and_then(|n| n.dyn_into::<HtmlInputElement>().ok())
            && q.id() == "file-query"
        {
            update(|app| {
                app.search(&q.value());
                Ok(())
            });
        }
    })?;
    listen(&doc(), "keydown", keydown)?;
    for e in ["pointerdown", "keydown", "input", "touchstart"] {
        listen(&doc(), e, |_| {
            update(|app| {
                if !app.expire()? && app.screen == Screen::Vault {
                    app.last_use = now();
                }
                Ok(())
            })
        })?;
    }
    for e in ["focus", "pageshow"] {
        listen(&win(), e, |_| update(|app| app.expire().map(|_| ())))?;
    }
    listen(&doc(), "visibilitychange", |_| {
        update(|app| app.expire().map(|_| ()))
    })?;
    listen(&win(), "pagehide", |_| {
        update(|app| {
            app.vault = None;
            if matches!(app.screen, Screen::Vault | Screen::Unlock(_)) {
                app.close()?;
            }
            Ok(())
        })
    })?;
    let scroll = Closure::<dyn FnMut(Event)>::new(move |ev: Event| {
        if event_element(&ev).is_some_and(|e| e.id() == "viewport") {
            update(|app| {
                app.refresh_list(false);
                Ok(())
            });
        }
    });
    doc().add_event_listener_with_callback_and_bool(
        "scroll",
        scroll.as_ref().unchecked_ref(),
        true,
    )?;
    scroll.forget();
    listen(&win(), "resize", |_| {
        update(|app| {
            if matches!(app.screen, Screen::List | Screen::Reading)
                && doc()
                    .active_element()
                    .is_none_or(|e| e.tag_name() != "INPUT")
            {
                app.render()?;
            }
            Ok(())
        })
    })
}
