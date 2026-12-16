//! File System Access boundaries. Only metadata names can be created. A vault
//! must already exist, and is checked against the open session before replacement.
use crate::model::*;
use explorer_vault::Vault;
use js_sys::{Array, AsyncIterator, Function, IteratorNext, Object, Promise, Reflect, Uint8Array};
use sha2::{Digest, Sha256};
use std::{
    collections::{BTreeMap, VecDeque},
    rc::Rc,
};
use wasm_bindgen::{JsCast, JsValue};
use wasm_bindgen_futures::JsFuture;
use web_sys::{
    DomException, File, FileList, FileSystemDirectoryHandle as Dir, FileSystemFileHandle as Handle,
    FileSystemGetDirectoryOptions, FileSystemGetFileOptions, FileSystemHandle,
    FileSystemHandleKind, FileSystemWritableFileStream,
};

type Result<T> = std::result::Result<T, String>;

fn error(context: &str, e: JsValue) -> String {
    let kind = e
        .dyn_ref::<DomException>()
        .map(|ex| ex.name())
        .unwrap_or_default();
    let why = match kind.as_str() {
        "AbortError" => "操作已取消",
        "NotAllowedError" | "SecurityError" => "未获授权，请重新选择目录",
        "NotFoundError" => "文件或目录不存在",
        "QuotaExceededError" => "可用空间不足",
        "NoModificationAllowedError" => "文件正在使用或不可写",
        "NotReadableError" => "文件已改变或无法读取",
        _ => "文件系统操作失败",
    };
    format!("{context} · {why}")
}
async fn resolve(p: Promise, context: &str) -> Result<JsValue> {
    JsFuture::from(p).await.map_err(|e| error(context, e))
}

pub fn supports_writes(window: &web_sys::Window) -> bool {
    let nav = window.navigator();
    let platform = nav.platform().unwrap_or_default();
    let apple_mobile = matches!(platform.as_str(), "iPhone" | "iPad" | "iPod")
        || (platform.starts_with("Mac") && nav.max_touch_points() > 1);
    !apple_mobile
        && Reflect::get(window, &"showDirectoryPicker".into()).is_ok_and(|v| v.is_function())
}

/// File reads run in parallel inside each batch, on both the UI and worker.
/// Low-memory phones can have many cores, so CPU count alone isn't sufficient.
pub fn small_batches(navigator: &JsValue) -> bool {
    let number = |key: &str| {
        Reflect::get(navigator, &key.into())
            .ok()
            .and_then(|v| v.as_f64())
    };
    number("hardwareConcurrency").is_some_and(|n| n <= 4.)
        || number("deviceMemory").is_some_and(|n| n <= 4.)
        || Reflect::get(navigator, &"userAgent".into())
            .ok()
            .and_then(|s| s.as_string())
            .is_some_and(|ua| ua.contains("Android"))
}

pub async fn pick(window: &web_sys::Window) -> Result<Option<Dir>> {
    let picker = Reflect::get(window, &"showDirectoryPicker".into())
        .ok()
        .and_then(|v| v.dyn_into::<Function>().ok())
        .ok_or("此浏览器只能选择只读文件夹")?;
    let opts = Object::new();
    Reflect::set(&opts, &"mode".into(), &"readwrite".into()).map_err(|_| "无法设置目录权限")?;
    let p = picker
        .call1(window, &opts)
        .map_err(|e| error("选择目录", e))?;
    match JsFuture::from(Promise::from(p)).await {
        Ok(h) => Ok(Some(h.unchecked_into())),
        Err(e)
            if e.dyn_ref::<DomException>()
                .is_some_and(|ex| ex.name() == "AbortError") =>
        {
            Ok(None)
        }
        Err(e) => Err(error("选择目录", e)),
    }
}

#[derive(Clone)]
pub enum Root {
    Live(Dir),
    ReadOnly {
        label: String,
        files: Rc<BTreeMap<String, File>>,
    },
}
impl Root {
    pub fn selection(list: &FileList) -> Result<Self> {
        let mut label = "本地文件".to_owned();
        let map = selection_files((0..list.length()).map(|i| {
            let file = list.item(i).ok_or("读取选择失败")?;
            let path = Reflect::get(&file, &"webkitRelativePath".into())
                .ok()
                .and_then(|v| v.as_string())
                .unwrap_or_default();
            let key = if let Some((root, rel)) = path.split_once('/') {
                label = root.into();
                rel.to_owned()
            } else {
                file.name()
            };
            Ok((key, file))
        }))?;
        if map.is_empty() {
            return Err("没有可读取的文件".into());
        }
        Ok(Self::ReadOnly {
            label,
            files: Rc::new(map),
        })
    }
    pub fn label(&self) -> String {
        match self {
            Self::Live(h) => h.name(),
            Self::ReadOnly { label, .. } => label.clone(),
        }
    }
    pub fn writable(&self) -> bool {
        matches!(self, Self::Live(_))
    }
    pub async fn file(&self, path: &str) -> Result<File> {
        if !valid_path(path) {
            return Err("无效的文件路径".into());
        }
        match self {
            Self::Live(dir) => get_file(&file_handle(dir, path).await?).await,
            Self::ReadOnly { files, .. } => {
                files.get(path).cloned().ok_or_else(|| "文件不存在".into())
            }
        }
    }
    pub fn selected_rows(&self, path: &str, query: Option<&str>) -> Vec<Row> {
        let mut out = BTreeMap::new();
        let prefix = if path.is_empty() {
            String::new()
        } else {
            format!("{path}/")
        };
        if let Self::ReadOnly { files, .. } = self {
            for (rel, f) in files.iter() {
                if let Some(q) = query {
                    if fuzzy(rel, q) {
                        out.insert(rel.clone(), row(rel, f));
                    }
                } else if let Some(suffix) = rel.strip_prefix(&prefix) {
                    if let Some((dir, _)) = suffix.split_once('/') {
                        let sub = join(path, dir);
                        out.entry(sub.clone()).or_insert_with(|| Row {
                            path: sub,
                            dir: true,
                            ..Row::default()
                        });
                    } else {
                        out.insert(rel.clone(), row(rel, f));
                    }
                }
            }
        }
        out.into_values().collect()
    }
}

pub async fn directory(root: &Dir, path: &str) -> Result<Dir> {
    let mut dir = root.clone();
    if !path.is_empty() {
        if !valid_path(path) {
            return Err("无效的目录路径".into());
        }
        for part in path.split('/') {
            dir = resolve(dir.get_directory_handle(part), "读取子目录")
                .await?
                .unchecked_into();
        }
    }
    Ok(dir)
}

async fn file_handle(root: &Dir, path: &str) -> Result<Handle> {
    if !valid_path(path) {
        return Err("无效的文件路径".into());
    }
    let dir = directory(root, parent(path)).await?;
    Ok(resolve(dir.get_file_handle(name(path)), "定位文件")
        .await?
        .unchecked_into())
}
pub async fn get_file(h: &Handle) -> Result<File> {
    Ok(resolve(h.get_file(), "读取文件").await?.unchecked_into())
}
pub async fn data(file: &File) -> Result<Uint8Array> {
    Ok(Uint8Array::new(
        &resolve(file.array_buffer(), "读取文件内容").await?,
    ))
}
pub fn row(path: &str, f: &File) -> Row {
    Row {
        path: path.to_owned(),
        size: f.size() as i64,
        modified: f.last_modified() as i64,
        ..Row::default()
    }
}

/// Reuse bytes already read by a metadata job when the filesystem is busy
/// enumerating a large directory. Only short-lived, version-matched snapshots
/// of PDF and EPUB are eligible. Never request an extra read to populate this.
pub const BOOK_BUDGET: u32 = 8 * 1024 * 1024;
#[derive(Default)]
pub struct RecentBooks(VecDeque<(Row, Uint8Array, f64)>);
impl RecentBooks {
    pub fn remember(&mut self, row: Row, bytes: Uint8Array) {
        if !row.is_book() || bytes.length() > BOOK_BUDGET || row.size != bytes.length() as i64 {
            return;
        }
        let now = js_sys::Date::now();
        self.0
            .retain(|(r, _, expiry)| r.path != row.path && *expiry > now);
        let mut used = bytes.length() + self.0.iter().map(|(_, b, _)| b.length()).sum::<u32>();
        while used > BOOK_BUDGET || self.0.len() >= 8 {
            let Some((_, old, _)) = self.0.pop_front() else {
                break;
            };
            used -= old.length();
        }
        self.0.push_back((row, bytes, now + 30_000.));
    }
    pub fn get(&self, row: &Row) -> Option<Uint8Array> {
        let now = js_sys::Date::now();
        self.0
            .iter()
            .find(|(r, _, expiry)| {
                *expiry > now
                    && r.path == row.path
                    && r.size == row.size
                    && r.modified == row.modified
            })
            .map(|(_, data, _)| data.clone())
    }
}

pub struct Listing {
    base: String,
    items: AsyncIterator,
}

impl Listing {
    pub async fn new(root: &Dir, path: &str) -> Result<Self> {
        let dir = directory(root, path).await?;
        Ok(Self {
            base: path.into(),
            items: dir.values(),
        })
    }
    /// Read size and timestamp concurrently in small groups. Directory handles
    /// do not expose timestamps. Never enumerate inside the metadata directory.
    pub async fn batch(&self, limit: usize) -> Result<(Vec<Row>, bool)> {
        self.batch_with_names(limit, |_| {}).await
    }
    pub async fn batch_with_names(
        &self,
        limit: usize,
        names: impl FnOnce(&[Row]),
    ) -> Result<(Vec<Row>, bool)> {
        let mut rows = Vec::with_capacity(limit);
        let mut done = false;
        let mut handles = Vec::new();
        for _ in 0..limit {
            let value: IteratorNext = resolve(
                self.items.next().map_err(|e| error("列举目录", e))?,
                "列举目录",
            )
            .await?
            .unchecked_into();
            if value.done() {
                done = true;
                break;
            }
            let handle: FileSystemHandle = value.value().unchecked_into();
            let path = join(&self.base, &handle.name());
            if !valid_path(&path) {
                continue;
            }
            let dir = handle.kind() == FileSystemHandleKind::Directory;
            if !dir {
                let file: Handle = handle.unchecked_into();
                handles.push((rows.len(), file));
            }
            rows.push(Row {
                path,
                dir,
                size: if dir { 0 } else { -1 },
                ..Row::default()
            });
        }
        if !done {
            names(&rows);
        }
        let files = Array::new();
        for (_, handle) in &handles {
            files.push(&handle.get_file());
        }
        let results = Array::from(&resolve(Promise::all_settled(&files), "文件属性").await?);
        for (index, (pos, _)) in handles.into_iter().enumerate() {
            let file = Reflect::get(&results.get(index as u32), &"value".into())
                .ok()
                .and_then(|v| v.dyn_into::<File>().ok());
            if let Some(f) = file {
                rows[pos].size = f.size() as i64;
                rows[pos].modified = f.last_modified() as i64;
            } else {
                rows[pos].size = -1;
            }
        }
        Ok((rows, done))
    }
}

async fn private_dir(root: &Dir) -> Result<Dir> {
    let opts = FileSystemGetDirectoryOptions::new();
    opts.set_create(true);
    Ok(resolve(
        root.get_directory_handle_with_options(PRIVATE, &opts),
        "打开 .www-explorer",
    )
    .await?
    .unchecked_into())
}
async fn create(dir: &Dir, filename: &str) -> Result<Handle> {
    let opts = FileSystemGetFileOptions::new();
    opts.set_create(true);
    Ok(resolve(
        dir.get_file_handle_with_options(filename, &opts),
        "创建应用文件",
    )
    .await?
    .unchecked_into())
}
async fn read(h: &Handle) -> Result<Vec<u8>> {
    Ok(data(&get_file(h).await?).await?.to_vec())
}

async fn stream(handle: &Handle) -> Result<FileSystemWritableFileStream> {
    let opts = web_sys::FileSystemCreateWritableOptions::new();
    Reflect::set(&opts, &"mode".into(), &"exclusive".into()).map_err(|_| "设置独占写入失败")?;
    Ok(
        resolve(handle.create_writable_with_options(&opts), "打开写入流")
            .await?
            .unchecked_into(),
    )
}

async fn put(out: &FileSystemWritableFileStream, bytes: &[u8]) -> Result<()> {
    let write = out
        .write_with_u8_array(bytes)
        .map_err(|e| error("准备写入", e))?;
    resolve(write, "写入文件").await?;
    Ok(())
}

async fn finish(out: &FileSystemWritableFileStream, result: Result<()>) -> Result<()> {
    if let Err(e) = result {
        let _ = JsFuture::from(out.abort()).await;
        return Err(e);
    }
    resolve(out.close(), "提交写入").await?;
    Ok(())
}

pub struct Storage {
    dir: Dir,
    filename: &'static str,
    previous: Option<[u8; 32]>,
}

impl Storage {
    pub async fn open(root: &Dir, filename: &'static str) -> Result<(Self, Option<Vec<u8>>)> {
        if !matches!(filename, STATE_DB | INDEX_DB) {
            return Err("无效的数据库名".into());
        }
        let dir = private_dir(root).await?;
        let bytes = match JsFuture::from(dir.get_file_handle(filename)).await {
            Ok(h) => Some(read(&h.unchecked_into()).await?),
            Err(e)
                if e.dyn_ref::<DomException>()
                    .is_some_and(|e| e.name() == "NotFoundError") =>
            {
                None
            }
            Err(e) => return Err(error("打开本地数据库", e)),
        };
        // An interrupted first create can leave an empty application file.
        // Treat only zero bytes as absent. Never replace an unrecognized DB.
        let bytes = bytes.filter(|b| !b.is_empty());
        let previous = bytes.as_deref().map(|v| Sha256::digest(v).into());
        Ok((
            Self {
                dir,
                filename,
                previous,
            },
            bytes,
        ))
    }
    pub async fn save(&mut self, bytes: &[u8]) -> Result<()> {
        let h = create(&self.dir, self.filename).await?;
        let out = stream(&h).await?;
        let result = async {
            let prior = read(&h).await?;
            let same = match self.previous {
                Some(hash) => hash == <[u8; 32]>::from(Sha256::digest(&prior)),
                None => prior.is_empty(),
            };
            if !same {
                return Err("本地数据库已被修改，请重新授权目录后再试".into());
            }
            put(&out, bytes).await
        }
        .await;
        finish(&out, result).await?;
        self.previous = Some(Sha256::digest(bytes).into());
        Ok(())
    }
}

pub async fn save_vault(root: &Dir, path: &str, db: &mut Vault) -> Result<()> {
    if !valid_path(path)
        || !name(path)
            .rsplit_once('.')
            .is_some_and(|(_, ext)| ext.eq_ignore_ascii_case("kdbx"))
    {
        return Err("只允许保存密码库".into());
    }
    let next = db.prepare_save().map_err(|e| e.to_string())?;
    let handle = file_handle(root, path).await?;
    let original = read(&handle).await?;
    db.check_original(&original).map_err(|e| e.to_string())?;
    let dir = private_dir(root).await?;
    // Identical ciphertext can share its backup. Never overwrite a different one.
    let backup = format!("backup-{:x}.kdbx", Sha256::digest(&original));
    let bh = create(&dir, &backup).await?;
    if get_file(&bh).await?.size() == 0. {
        let backup_stream = stream(&bh).await?;
        let result = async {
            if get_file(&bh).await?.size() != 0. {
                return Err("已有备份发生变化，保存已停止".into());
            }
            put(&backup_stream, &original).await
        }
        .await;
        finish(&backup_stream, result).await?;
    }
    if read(&bh).await? != original {
        return Err("加密备份校验失败，保存已停止".into());
    }
    let output = stream(&handle).await?;
    let result = async {
        put(&output, &next).await?;
        // The browser exposes the staged bytes only on close. Check again after
        // the potentially slow encryption and backup, immediately before commit.
        db.check_original(&read(&handle).await?)
            .map_err(|e| e.to_string())
    }
    .await;
    finish(&output, result).await?;
    let actual = read(&handle)
        .await
        .map_err(|_| format!("写回后无法读取，请检查 {PRIVATE}/{backup}"))?;
    db.finish_save(&actual)
        .map_err(|_| format!("写回校验失败，请检查 {PRIVATE}/{backup}"))
}
