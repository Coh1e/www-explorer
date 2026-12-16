mod book;
#[cfg(feature = "browser-smoke")]
mod browser_smoke;
mod dom;
mod events;
#[cfg(feature = "browser-smoke")]
#[path = "../../../reader/examples/fixtures/mod.rs"]
mod fixtures;
mod fs;
mod library;
mod vault;
#[cfg(feature = "browser-smoke")]
mod vault_smoke;
mod view;
mod worker;

use crate::{catalog, model::*};
use book::Book;
use dom::*;
use explorer_reader::Document;
use explorer_vault::Vault;
use fs::{Root, Storage};
use gloo_timers::{callback::Interval, future::TimeoutFuture};
use js_sys::Date;
use std::{cell::RefCell, rc::Rc};
use wasm_bindgen::{JsCast, prelude::*};
use wasm_bindgen_futures::spawn_local;
use web_sys::{
    DedicatedWorkerGlobalScope, FileSystemDirectoryHandle as Dir, HtmlInputElement, Url,
};
use worker::{Client, Reply, Request};
use zeroize::Zeroizing;

type Result<T = ()> = std::result::Result<T, String>;

thread_local! {
    static APP:RefCell<App> = RefCell::new(App::default());
}

fn update<F: FnOnce(&mut App) -> Result>(f: F) {
    APP.with_borrow_mut(|app| {
        if let Err(e) = f(app) {
            message(&e)
        }
    })
}
fn now() -> i64 {
    (Date::now() / 1000.) as i64
}

#[derive(Default, PartialEq)]
enum Screen {
    #[default]
    Home,
    List,
    Preview(Row),
    Reading,
    Unlock(String),
    Vault,
    Help,
}

#[derive(Default)]
struct Search {
    query: String,
    result: Vec<Row>,
    complete: bool,
    previous: usize,
    reselect: Option<String>,
}

#[derive(Default)]
struct App {
    root: Option<Root>,
    recent: fs::RecentBooks,
    state: State,
    session: u32,
    navigation: u32,
    listing_id: u32,
    worker: Option<Client>,
    index_hint: String,
    index_idle: bool,
    paused: bool,
    save: Option<Rc<SaveQueue>>,
    screen: Screen,
    rows: Vec<Row>,
    loading: bool,
    cached: bool,
    cursor: usize,
    search: Option<Search>,
    search_id: u32,
    scroll: i32,
    previous_scroll: i32,
    mount_warning: String,
    pending_g: bool,
    book: Option<Book>,
    vault: Option<vault::Session>,
    last_use: i64,
    busy: bool,
}

/// Coalesce movement while a previous snapshot is being written. A directory
/// switch has its own queue so an in-flight save cannot target the new root.
struct SaveQueue {
    pending: RefCell<Option<State>>,
    file: RefCell<Option<Storage>>,
    serial: u32,
}
impl SaveQueue {
    fn save(self: &Rc<Self>, state: &State) {
        *self.pending.borrow_mut() = Some(state.clone());
        let Some(mut file) = self.file.borrow_mut().take() else {
            return;
        };
        let owner = self.clone();
        spawn_local(async move {
            loop {
                let Some(state) = owner.pending.borrow_mut().take() else {
                    break;
                };
                let result = match catalog::write_state(&state) {
                    Ok(bytes) => file.save(&bytes).await,
                    Err(e) => Err(e.to_string()),
                };
                if let Err(e) = result {
                    update(|app| {
                        if app.session == owner.serial {
                            app.save = None;
                            message(&format!("无法保存阅读状态 · {e}"));
                        }
                        Ok(())
                    });
                    return;
                }
                if owner.pending.borrow().is_none() {
                    break;
                }
                TimeoutFuture::new(80).await;
            }
            owner.file.replace(Some(file));
        })
    }
}

impl App {
    fn remember(&self) {
        if let Some(store) = &self.save {
            store.save(&self.state)
        }
    }
    fn expire(&mut self) -> Result<bool> {
        if self.vault.is_some() && explorer_vault::expired(self.last_use, now()) {
            self.vault = None;
            if self.screen == Screen::Vault {
                self.screen = Screen::List;
                self.render()?;
            } else if let Some(btn) = find("lock-vault") {
                btn.remove();
            }
            message("密码库已自动锁定");
            return Ok(true);
        }
        Ok(false)
    }
    fn vault_event(&mut self, key: Option<&str>, action: &str) -> Result {
        if self.expire()? || self.busy {
            return Ok(());
        }
        self.last_use = now();
        let session = self.vault.as_mut().ok_or("密码库已锁定")?;
        match if let Some(k) = key {
            session.key(k)
        } else {
            session.action(action)
        }? {
            vault::Effect::Stay => Ok(()),
            vault::Effect::Render => self.render(),
            vault::Effect::Leave => self.close(),
            vault::Effect::Lock => {
                self.vault = None;
                self.close()
            }
            vault::Effect::Save(mut draft) => {
                let Some(Root::Live(root)) = self.root.clone() else {
                    return Err("当前目录为只读".into());
                };
                let path = session.path.clone();
                self.busy = true;
                let serial = self.session;
                if let Some(content) = find("content") {
                    content.set_inert(true);
                }
                message("正在验证并保存密码库…");
                spawn_local(async move {
                    TimeoutFuture::new(20).await;
                    let result = fs::save_vault(&root, &path, &mut draft).await;
                    update(|app| {
                        if app.session != serial {
                            return Ok(());
                        }
                        app.busy = false;
                        if let Some(content) = find("content") {
                            content.set_inert(false);
                        }
                        result?;
                        if let Some(session) = &mut app.vault {
                            session.saved(*draft);
                            app.render()?;
                        }
                        message("密码库已保存并通过校验");
                        Ok(())
                    });
                });
                Ok(())
            }
        }
    }
    fn unlock(&mut self) -> Result {
        let Screen::Unlock(path) = &self.screen else {
            return Ok(());
        };
        let control = input("master")?;
        let password = Zeroizing::new(control.value());
        control.set_value("");
        control.set_disabled(true);
        let navigation = self.navigation;
        let path = path.clone();
        let root = self.root.clone().ok_or("请重新选择目录")?;
        self.busy = true;
        message("正在解锁…");
        let serial = self.session;
        spawn_local(async move {
            let result = async {
                let file = root.file(&path).await?;
                let bytes = fs::data(&file).await?;
                TimeoutFuture::new(20).await;
                Vault::open(&bytes.to_vec(), password.as_str()).map_err(|e| e.to_string())
            }
            .await;
            drop(password);
            update(|app| {
                if app.session != serial {
                    return Ok(());
                }
                app.busy = false;
                if navigation != app.navigation {
                    return Ok(());
                }
                control.set_disabled(false);
                if result.is_err() {
                    let _ = control.focus();
                }
                let db = result?;
                app.vault = Some(vault::Session::new(path, db));
                app.last_use = now();
                app.screen = Screen::Vault;
                app.render()
            });
        });
        Ok(())
    }
    fn book_event(&mut self, effect: book::Effect) -> Result {
        match effect {
            book::Effect::Leave => self.close(),
            book::Effect::Stay => Ok(()),
            book::Effect::Render => {
                let book = self.book.as_ref().ok_or("文档已关闭")?;
                if !book.preview {
                    self.state
                        .books
                        .insert(book.path.clone(), book.state.clone());
                    self.remember();
                }
                self.render()
            }
            book::Effect::Search(token) => {
                let seq = self.navigation;
                spawn_local(async move {
                    TimeoutFuture::new(1).await;
                    update(|app| {
                        if seq == app.navigation
                            && let Some(book) = app.book.as_mut()
                        {
                            let effect = book.search_step(&token)?;
                            app.book_event(effect)?;
                        }
                        Ok(())
                    });
                });
                Ok(())
            }
        }
    }
    fn close(&mut self) -> Result {
        self.navigation = self.navigation.wrapping_add(1);
        self.book = None;
        self.screen = if self.root.is_some() {
            Screen::List
        } else {
            Screen::Home
        };
        self.render()
    }
    fn open(&mut self, row: Row, preview: bool) -> Result {
        self.expire()?;
        self.remember_cursor();
        self.navigation = self.navigation.wrapping_add(1);
        let seq = self.navigation;
        if preview && !row.is_book() {
            self.screen = Screen::Preview(row);
            return self.render();
        }
        let path = row.path.clone();
        match row.kind() {
            Kind::Folder => self.navigate(path),
            Kind::Vault => {
                if self.vault.as_ref().is_some_and(|v| v.path == path) {
                    self.last_use = now();
                    self.screen = Screen::Vault;
                } else {
                    self.screen = Screen::Unlock(path);
                }
                self.render()
            }
            Kind::Pdf | Kind::Epub => {
                let root = self.root.clone().ok_or("请先选择目录")?;
                let external = !preview && self.state.browser_pdf && row.kind() == Kind::Pdf;
                let popup = if external {
                    Some(
                        win()
                            .open_with_url_and_target("about:blank", "_blank")
                            .map_err(|_| "无法创建 PDF 窗口")?
                            .ok_or("请允许浏览器打开 PDF 窗口")?,
                    )
                } else {
                    None
                };
                message("正在打开文档…");
                let snapshot = if self.loading {
                    self.recent.get(&row)
                } else {
                    None
                };
                spawn_local(async move {
                    let result = async {
                        if let Some(window) = &popup {
                            let file = root.file(&path).await?;
                            let pdf = file
                                .slice_with_f64_and_f64_and_content_type(
                                    0.,
                                    file.size(),
                                    "application/pdf",
                                )
                                .map_err(|_| "无法准备浏览器 PDF 文档")?;
                            let url = Url::create_object_url_with_blob(&pdf)
                                .map_err(|_| "无法生成本地文件地址")?;
                            window
                                .location()
                                .replace(&url)
                                .map_err(|_| "无法打开浏览器阅读器")?;
                            gloo_timers::callback::Timeout::new(120000, move || {
                                let _ = Url::revoke_object_url(&url);
                            })
                            .forget();
                            return Ok(None);
                        }
                        let bytes = if let Some(bytes) = snapshot {
                            bytes
                        } else {
                            fs::data(&root.file(&path).await?).await?
                        };
                        Document::open(&bytes, &path).map(Some)
                    }
                    .await;
                    if result.is_err()
                        && let Some(window) = popup
                    {
                        let _ = window.close();
                    }
                    update(|app| {
                        if seq != app.navigation {
                            return Ok(());
                        }
                        message("");
                        if let Some(document) = result? {
                            let state = app.state.books.get(&path).cloned().unwrap_or_default();
                            app.book = Some(Book::new(document, path, state, preview));
                            app.screen = Screen::Reading;
                            app.render()?;
                        }
                        Ok(())
                    });
                });
                Ok(())
            }
            Kind::Other => {
                self.screen = Screen::Preview(row);
                self.render()
            }
        }
    }
}

#[cfg(not(feature = "browser-smoke"))]
fn service_worker() {
    use js_sys::Reflect;
    use wasm_bindgen_futures::JsFuture;
    let navigator = win().navigator();
    if !Reflect::has(&navigator, &"serviceWorker".into()).unwrap_or(false) {
        return;
    }
    let sw = navigator.service_worker();
    let registration = sw.register("./sw.js");
    spawn_local(async move {
        if JsFuture::from(registration).await.is_err() {
            message("离线缓存不可用，关闭窗口前请保持站点可访问");
        } else if let Ok(ready) = sw.ready()
            && JsFuture::from(ready).await.is_ok()
            && let Some(label) = find("offline")
        {
            label.set_text_content(Some("离线就绪"));
        }
    });
}

#[wasm_bindgen(start)]
pub fn boot() -> std::result::Result<(), JsValue> {
    if let Some(scope) = js_sys::global().dyn_ref::<DedicatedWorkerGlobalScope>() {
        return worker::run(scope.clone()).map_err(JsValue::from);
    }
    view::frame()?;
    events::install()?;
    update(|app| app.render());
    #[cfg(feature = "browser-smoke")]
    browser_smoke::start();
    #[cfg(not(feature = "browser-smoke"))]
    service_worker();
    Interval::new(5000, || update(|app| app.expire().map(|_| ()))).forget();
    Ok(())
}
