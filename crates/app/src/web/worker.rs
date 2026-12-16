//! One dedicated worker per authorized directory. It owns the large database,
//! performs document probes, and yields between search and traversal batches.
use super::{
    dom,
    fs::{self, Listing, Storage},
};
use crate::{
    catalog::{Catalog, IndexTask},
    model::{INDEX_DB, Row, valid_path},
};
use explorer_reader::{Document, Metadata};
use futures_channel::oneshot;
use gloo_timers::future::TimeoutFuture;
use js_sys::{Date, Uint8Array};
use serde::{Deserialize, Serialize};
use std::{
    cell::{Cell, RefCell},
    rc::Rc,
};
use wasm_bindgen::JsCast;
use wasm_bindgen_futures::spawn_local;
use web_sys::{
    DedicatedWorkerGlobalScope as Scope, FileSystemDirectoryHandle as Dir, MessageEvent, Worker,
    WorkerOptions, WorkerType,
};

type Result<T> = std::result::Result<T, String>;

#[derive(Serialize, Deserialize)]
pub enum Request {
    Priority(u32, String),
    Pause,
    Resume,
    Cancel,
    Rebuild,
    Search(u32, String),
}
#[derive(Serialize, Deserialize)]
pub enum Reply {
    Ready,
    Loaded,
    Cached(u32, Vec<Row>),
    Browse(u32),
    Listing {
        id: u32,
        rows: Vec<Row>,
        first: bool,
        done: bool,
        draw: bool,
    },
    Probed(
        Row,
        #[serde(with = "serde_wasm_bindgen::preserve")] Uint8Array,
    ),
    Progress(String),
    Completed(String),
    Unavailable(String),
    Warning(String),
    Found(u32, Vec<Row>, bool),
}

pub struct Client {
    worker: Worker,
    queue: Rc<RefCell<Option<Vec<Request>>>>,
    _event: wasm_bindgen::closure::Closure<dyn FnMut(MessageEvent)>,
    _error: wasm_bindgen::closure::Closure<dyn FnMut(web_sys::ErrorEvent)>,
}
impl Client {
    pub fn start(dir: Dir, recv: impl Fn(Reply) + 'static) -> Result<Self> {
        let options = WorkerOptions::new();
        options.set_type(WorkerType::Module);
        let worker =
            Worker::new_with_options("./bootstrap.js", &options).map_err(|_| "无法启动后台索引")?;
        let sender = worker.clone();
        // The module imports two WASM engines before installing its message
        // handler. Do not lose an early search, directory change or pause.
        let queue = Rc::new(RefCell::new(Some(Vec::new())));
        let waiting = queue.clone();
        let notify = Rc::new(recv);
        let recv = notify.clone();
        let event = wasm_bindgen::closure::Closure::new(move |ev: MessageEvent| {
            match serde_wasm_bindgen::from_value(ev.data()) {
                Ok(Reply::Ready) => {
                    if sender.post_message(&dir).is_err() {
                        recv(Reply::Unavailable("浏览器不支持共享目录授权".into()));
                    }
                }
                Ok(Reply::Loaded) => {
                    if let Some(requests) = waiting.borrow_mut().take() {
                        for request in requests {
                            post(&sender, request);
                        }
                    }
                }
                Ok(msg) => recv(msg),
                Err(_) => dom::message("无法解析后台索引结果"),
            }
        });
        let error = wasm_bindgen::closure::Closure::new(move |_: web_sys::ErrorEvent| {
            notify(Reply::Unavailable(
                "后台索引未能运行，仍可浏览当前目录".into(),
            ));
        });
        worker.set_onmessage(Some(event.as_ref().unchecked_ref()));
        worker.set_onerror(Some(error.as_ref().unchecked_ref()));
        Ok(Self {
            worker,
            queue,
            _event: event,
            _error: error,
        })
    }
    pub fn send(&self, msg: Request) {
        if let Some(waiting) = self.queue.borrow_mut().as_mut() {
            if matches!(msg, Request::Search(..)) {
                waiting.retain(|r| !matches!(r, Request::Search(..)));
            }
            if matches!(msg, Request::Priority(..)) {
                waiting.retain(|r| !matches!(r, Request::Priority(..)));
            }
            waiting.push(msg);
        } else {
            post(&self.worker, msg);
        }
    }
}
fn post(worker: &Worker, msg: Request) {
    if serde_wasm_bindgen::to_value(&msg).map_or(true, |v| worker.post_message(&v).is_err()) {
        dom::message("无法发送索引请求");
    }
}
impl Drop for Client {
    fn drop(&mut self) {
        self.worker.set_onmessage(None);
        self.worker.set_onerror(None);
        self.worker.terminate();
    }
}

#[derive(Clone, Copy, PartialEq)]
enum Mode {
    Running,
    Paused,
    Cancelled,
    Restart,
    Done,
}

struct Scanner {
    scope: Scope,
    db: RefCell<Catalog>,
    priority: RefCell<String>,
    listing_id: Cell<Option<u32>>,
    first_names: RefCell<Option<(String, Vec<Row>)>>,
    mode: Cell<Mode>,
    wake: RefCell<Option<oneshot::Sender<()>>>,
    search: Cell<u32>,
    mounted: Cell<bool>,
}

struct Cursor {
    path: String,
    dir: Listing,
    first: bool,
    viewer: Option<u32>,
    draw: f64,
}

fn describe(e: impl std::fmt::Display) -> String {
    e.to_string()
}

pub fn run(scope: Scope) -> Result<()> {
    let scanner = Rc::new(Scanner {
        scope: scope.clone(),
        db: RefCell::new(Catalog::load(None).map_err(describe)?),
        priority: RefCell::new(String::new()),
        listing_id: Cell::new(None),
        first_names: RefCell::new(None),
        mode: Cell::new(Mode::Running),
        wake: RefCell::new(None),
        search: Cell::new(0),
        mounted: Cell::new(false),
    });
    let worker = scanner.clone();
    dom::listen(&scope, "message", move |ev| {
        let data = ev.unchecked_into::<MessageEvent>().data();
        let s = worker.clone();
        if let Some(root) = data.dyn_ref::<Dir>() {
            if s.mounted.replace(true) {
                return;
            }
            let dir = root.clone();
            spawn_local(async move {
                if let Err(msg) = s.scan(dir).await {
                    s.emit(Reply::Unavailable(msg));
                }
            });
        } else if let Ok(command) = serde_wasm_bindgen::from_value(data) {
            if matches!(
                command,
                Request::Resume | Request::Cancel | Request::Rebuild | Request::Priority(..)
            ) && let Some(wake) = s.wake.borrow_mut().take()
            {
                let _ = wake.send(());
            }
            match command {
                Request::Priority(id, dir) => s.prioritize(id, dir),
                Request::Pause if s.mode.get() == Mode::Running => s.mode.set(Mode::Paused),
                Request::Resume if s.mode.get() == Mode::Paused => s.mode.set(Mode::Running),
                Request::Pause | Request::Resume => {}
                Request::Rebuild => s.mode.set(Mode::Restart),
                Request::Cancel if s.mode.get() != Mode::Done => s.mode.set(Mode::Cancelled),
                Request::Cancel => {}
                Request::Search(id, term) => {
                    s.search.set(id);
                    if !term.is_empty() {
                        spawn_local(async move {
                            if let Err(e) = s.search(id, &term).await {
                                s.emit(Reply::Warning(e));
                            }
                        });
                    }
                }
            }
        }
    })
    .map_err(|_| "无法监听后台消息")?;
    scanner.emit(Reply::Ready);
    Ok(())
}

impl Scanner {
    fn prioritize(&self, id: u32, dir: String) {
        // An OPFS getFile() may queue behind the rest of a large listing.
        // Keep its first names available even to a viewer arriving mid-batch.
        if let Some((path, names)) = self.first_names.borrow().as_ref()
            && *path == dir
        {
            self.emit(Reply::Cached(id, names.clone()));
        } else if let Ok(rows) = self.db.borrow().first_screen(&dir)
            && !rows.is_empty()
        {
            self.emit(Reply::Cached(id, rows));
        }
        self.listing_id.set(None);
        if self.mode.get() == Mode::Running {
            match self.db.borrow().prioritize(&dir) {
                Ok(true) => self.listing_id.set(Some(id)),
                Ok(false) => {}
                Err(e) => self.emit(Reply::Warning(describe(e))),
            }
        }
        if self.listing_id.get().is_none() {
            self.emit(Reply::Browse(id));
        }
        *self.priority.borrow_mut() = dir;
    }

    fn viewer(&self, path: &str) -> Option<u32> {
        self.listing_id
            .get()
            .filter(|_| self.priority.borrow().as_str() == path)
    }

    /// The browser and scanner consume a single directory iterator. A late
    /// subscriber first receives the prefix already recorded in SQLite.
    async fn batch(&self, cursor: &mut Cursor, step: usize) -> Result<bool> {
        let path = &cursor.path;
        let (rows, done) = if cursor.first {
            let batch = cursor
                .dir
                .batch_with_names(step, |names| {
                    if names.is_empty() {
                        return;
                    }
                    *self.first_names.borrow_mut() = Some((path.clone(), names.to_vec()));
                    if let Some(id) = self.viewer(path) {
                        self.emit(Reply::Cached(id, names.to_vec()));
                    }
                })
                .await;
            self.first_names.borrow_mut().take();
            batch?
        } else {
            cursor.dir.batch(step).await?
        };
        while let Some(id) = self.viewer(path) {
            let mut first = cursor.viewer != Some(id);
            if first && !cursor.first {
                let mut after = 0;
                loop {
                    let (prefix, next) = self
                        .db
                        .borrow()
                        .scanned(path, after, 512)
                        .map_err(describe)?;
                    let n = prefix.len();
                    if n > 0 {
                        self.emit(Reply::Listing {
                            id,
                            rows: prefix,
                            first,
                            done: false,
                            draw: first,
                        });
                        first = false;
                    }
                    if n < 512 {
                        break;
                    }
                    after = next;
                    TimeoutFuture::new(0).await;
                    if self.viewer(path) != Some(id) {
                        break;
                    }
                }
            }
            if self.viewer(path) != Some(id) {
                continue;
            }
            cursor.viewer = Some(id);
            let draw = first || Date::now() - cursor.draw >= 120.;
            if draw {
                cursor.draw = Date::now();
            }
            self.db.borrow_mut().upsert(&rows).map_err(describe)?;
            self.emit(Reply::Listing {
                id,
                rows,
                first,
                done,
                draw,
            });
            if done {
                self.listing_id.set(None);
            }
            cursor.first = false;
            return Ok(done);
        }
        self.db.borrow_mut().upsert(&rows).map_err(describe)?;
        cursor.first = false;
        Ok(done)
    }

    fn emit(&self, msg: Reply) {
        if let Ok(value) = serde_wasm_bindgen::to_value(&msg)
            && self.scope.post_message(&value).is_err()
        {
            self.mode.set(Mode::Cancelled);
        }
    }
    async fn search(&self, id: u32, q: &str) -> Result<()> {
        let mut start = 0;
        let mut batch = Vec::new();
        loop {
            if self.search.get() != id {
                return Ok(());
            }
            let (mut rows, more) = self.db.borrow().search(q, start, 1024).map_err(describe)?;
            batch.append(&mut rows);
            if !batch.is_empty() || more.is_none() {
                self.emit(Reply::Found(id, std::mem::take(&mut batch), more.is_none()))
            }
            let Some(next) = more else { return Ok(()) };
            start = next;
            TimeoutFuture::new(0).await;
        }
    }

    async fn persist(&self, store: &mut Option<Storage>) -> Result<()> {
        if let Some(file) = store {
            let bytes = self.db.borrow_mut().snapshot().map_err(describe)?;
            if let Err(e) = file.save(&bytes).await {
                self.emit(Reply::Warning(format!("索引改为仅内存模式 · {e}")));
                *store = None;
            }
        }
        Ok(())
    }

    async fn scan(&self, root: Dir) -> Result<()> {
        let mut store = match Storage::open(&root, INDEX_DB).await {
            Ok((handle, bytes)) => match Catalog::load(bytes.as_deref()) {
                Ok(db) => {
                    self.db.replace(db);
                    Some(handle)
                }
                Err(e) => {
                    self.emit(Reply::Warning(describe(e)));
                    None
                }
            },
            Err(e) => {
                self.emit(Reply::Warning(e));
                None
            }
        };
        let mut listing: Option<Cursor> = None;
        let mut parked: Option<Cursor> = None;
        let mut saved = Date::now();
        let mut last = 0.;
        let mut skipped = 0u32;
        let mut sleeping = None;
        let mut next_probe = 0.;
        let mobile = fs::small_batches(&self.scope.navigator());
        let step = if mobile { 24 } else { 96 };
        self.db.borrow_mut().begin(false).map_err(describe)?;
        // Let the first Priority select the restored directory before starting
        // another (possibly very large) enumeration at the root.
        let (signal, ready) = oneshot::channel();
        *self.wake.borrow_mut() = Some(signal);
        self.emit(Reply::Loaded);
        let _ = ready.await;
        loop {
            match self.mode.get() {
                Mode::Running => {}
                Mode::Restart => {
                    self.mode.set(Mode::Running);
                    self.db.borrow_mut().begin(true).map_err(describe)?;
                    listing = None;
                    parked = None;
                    if self.listing_id.get().is_some() {
                        self.db
                            .borrow()
                            .prioritize(&self.priority.borrow())
                            .map_err(describe)?;
                    }
                    skipped = 0;
                    last = 0.;
                }
                mode => {
                    if sleeping != Some(mode) {
                        if mode == Mode::Cancelled {
                            listing = None;
                            parked = None;
                            if let Some(id) = self.listing_id.take() {
                                self.emit(Reply::Browse(id));
                            }
                            self.db.borrow().cancel().map_err(describe)?;
                        }
                        let n = self.db.borrow().count().map_err(describe)?;
                        self.persist(&mut store).await?;
                        let phase = match mode {
                            Mode::Paused => "已暂停",
                            Mode::Done => "已完成",
                            _ => "已取消",
                        };
                        let text = format!(
                            "索引{phase} · {n} 项{}",
                            if skipped > 0 {
                                format!(" · {skipped} 项未读取")
                            } else {
                                String::new()
                            }
                        );
                        self.emit(if mode == Mode::Paused {
                            Reply::Progress(text)
                        } else {
                            Reply::Completed(text)
                        });
                        sleeping = Some(mode);
                    }
                    // Sleep indefinitely between commands. A search still runs
                    // independently, including when the scanner is paused.
                    // Pausing background work must not freeze a foreground
                    // listing already requested by the user.
                    if self.mode.get() != mode {
                        continue;
                    }
                    if mode != Mode::Paused || self.listing_id.get().is_none() {
                        if self.mode.get() == mode {
                            let (wake, ready) = oneshot::channel();
                            *self.wake.borrow_mut() = Some(wake);
                            let _ = ready.await;
                        }
                        continue;
                    }
                }
            }
            if self.mode.get() != Mode::Paused {
                sleeping = None;
            }
            let priority = self.priority.borrow().clone();
            if self.listing_id.get().is_some()
                && listing.as_ref().is_some_and(|l| l.path != priority)
            {
                // Bound retained browser handles. The displaced directory stays
                // in the SQLite queue and is safe to replay.
                std::mem::swap(&mut listing, &mut parked);
                if let Some(old) = &listing
                    && old.path != priority
                {
                    self.db.borrow().rewind(&old.path).map_err(describe)?;
                    listing = None;
                }
            }
            if listing.is_none() && self.listing_id.get().is_none() {
                listing = parked.take();
            }
            if listing.is_none() {
                let path = self.db.borrow().next_dir(&priority).map_err(describe)?;
                if let Some(path) = path {
                    if parked.as_ref().is_some_and(|cursor| cursor.path == path) {
                        listing = parked.take();
                    } else {
                        match Listing::new(&root, &path).await {
                            Ok(dir) => {
                                listing = Some(Cursor {
                                    path,
                                    dir,
                                    first: true,
                                    viewer: None,
                                    draw: 0.,
                                })
                            }
                            Err(_) if !path.is_empty() => {
                                skipped += 1;
                                self.db.borrow_mut().skip_dir(&path).map_err(describe)?;
                                if let Some(id) = self.viewer(&path) {
                                    self.listing_id.set(None);
                                    self.emit(Reply::Browse(id));
                                }
                            }
                            Err(msg) => return Err(msg),
                        }
                    }
                }
            }
            if let Some(cursor) = &mut listing
                && self.batch(cursor, step).await?
            {
                self.db
                    .borrow_mut()
                    .finish_dir(&cursor.path)
                    .map_err(describe)?;
                listing = None;
            }
            if self.mode.get() != Mode::Running {
                TimeoutFuture::new(0).await;
                continue;
            }
            let exhausted = listing.is_none()
                && self
                    .db
                    .borrow()
                    .next_dir(&priority)
                    .map_err(describe)?
                    .is_none();
            if exhausted || Date::now() >= next_probe {
                let pending = self.db.borrow().pending(&priority).map_err(describe)?;
                if let Some(book) = pending {
                    match probe(&root, &book).await {
                        Ok((meta, bytes)) => {
                            if !exhausted && bytes.length() <= fs::BOOK_BUDGET {
                                // Transfer the existing buffer instead of copying it through WASM.
                                let transfer = js_sys::Array::of1(&bytes.buffer());
                                if let Ok(msg) = serde_wasm_bindgen::to_value(&Reply::Probed(
                                    book.clone(),
                                    bytes,
                                )) {
                                    let _ = self.scope.post_message_with_transfer(&msg, &transfer);
                                }
                            }
                            self.db.borrow().set_meta(&book, &meta).map_err(describe)?;
                        }
                        Err(_) => {
                            skipped += 1;
                            self.db.borrow().defer_meta(&book).map_err(describe)?;
                        }
                    };
                } else if exhausted && self.mode.get() == Mode::Running {
                    self.mode.set(Mode::Done);
                }
                next_probe = Date::now() + 500.;
            }
            if Date::now() - last > 250. || self.mode.get() == Mode::Done {
                let n = self.db.borrow().count().map_err(describe)?;
                let phase = if exhausted {
                    "读取文档信息"
                } else {
                    "扫描目录"
                };
                self.emit(Reply::Progress(format!("{phase} · {n} 项")));
                last = Date::now();
            }
            if Date::now() - saved > 12000. {
                self.persist(&mut store).await?;
                saved = Date::now();
            }
            TimeoutFuture::new(if mobile { 12 } else { 0 }).await;
        }
    }
}
struct Probe;
impl IndexTask<Uint8Array> for Probe {
    type Output = Metadata;
    fn extract(&self, book: &Row, bytes: &Uint8Array) -> Result<Metadata> {
        Document::probe(bytes, &book.path)
    }
}

async fn probe(root: &Dir, row: &Row) -> Result<(Metadata, Uint8Array)> {
    if !row.is_book() || !valid_path(&row.path) {
        return Err("文件类型不支持".into());
    }
    let file = fs::Root::Live(root.clone()).file(&row.path).await?;
    if row.modified != file.last_modified() as i64 || row.size != file.size() as i64 {
        return Err("文档已修改".into());
    }
    let bytes = fs::data(&file).await?;
    Ok((Probe.extract(row, &bytes)?, bytes))
}
