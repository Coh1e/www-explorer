//! Integration checks for the dedicated test build, using isolated OPFS handles.
use super::vault_smoke::{Check, KEY, seed, synthetic, wait};
use super::*;
use web_sys::{
    Event, FileSystemGetDirectoryOptions, FileSystemRemoveOptions, KeyboardEvent, KeyboardEventInit,
};

pub(super) fn start() {
    let Ok(hash) = win().location().hash() else {
        return;
    };
    spawn_local(async move {
        let (name, result) = match hash.as_str() {
            "#vault" => ("VAULT", vault_smoke::run().await),
            "#library" | "#list" | "#scale" | "#reader" | "#large" => {
                ("LIBRARY", run(&hash).await.map_err(|e| e.to_string()))
            }
            _ => return,
        };
        if result.is_ok() && matches!(hash.as_str(), "#list" | "#reader") {
            doc().set_title("PREVIEW_OK");
            return;
        }
        let status =
            result.map_or_else(|e| format!("{name}_FAILED {e}"), |()| format!("{name}_OK"));
        if hash == "#large" && status == "LIBRARY_OK" {
            doc().set_title(&format!("{status} {}", doc().title()));
        } else {
            doc().set_title(&status);
        }
        if let Some(body) = doc().body() {
            body.set_text_content(Some(&status));
        }
    });
}

fn key(k: &str) -> Check {
    let opts = KeyboardEventInit::new();
    opts.set_key(k);
    opts.set_bubbles(true);
    let event = KeyboardEvent::new_with_keyboard_event_init_dict("keydown", &opts)
        .map_err(|_| "keyboard")?;
    doc().dispatch_event(&event).map_err(|_| "dispatch")?;
    Ok(())
}
fn click(cmd: &str) -> Check {
    let target = doc()
        .query_selector(&format!(r#"[data-action="{cmd}"]:not(form)"#))
        .map_err(|_| "selector")?
        .ok_or_else(|| format!("missing control {cmd}"))?;
    target.unchecked_ref::<web_sys::HtmlElement>().click();
    Ok(())
}

/// Verify both keyboard and button routes in this isolated test page.
/// Do not dispatch either command until the in-memory sink is installed.
fn copy_commands() -> Check {
    let calls = Rc::new(std::cell::Cell::new(0usize));
    let seen = calls.clone();
    let sink = Closure::<dyn FnMut(String) -> js_sys::Promise>::new(move |text: String| {
        let i = seen.get();
        let expected = if i.is_multiple_of(2) {
            vault_smoke::USER
        } else {
            vault_smoke::FIRST
        };
        if text == expected {
            seen.set(i + 1);
        }
        js_sys::Promise::resolve(&JsValue::UNDEFINED)
    });
    let name = JsValue::from_str("writeText");
    let clipboard = win().navigator().clipboard();
    if !js_sys::Reflect::set(&clipboard, &name, sink.as_ref()).unwrap_or(false)
        || !js_sys::Reflect::get(&win().navigator().clipboard(), &name)
            .is_ok_and(|f| f == *sink.as_ref())
    {
        return Err("missing clipboard test sink".into());
    }
    key("u")?;
    key("p")?;
    key("l")?;
    click("vault:user")?;
    click("vault:password")?;
    js_sys::Reflect::delete_property(&clipboard, &name).map_err(|_| "clipboard cleanup")?;
    if calls.get() != 4 {
        return Err("copy commands".into());
    }
    Ok(())
}

async fn until(label: &str, ready: impl Fn(&App) -> bool) -> Check {
    let large = win().location().hash().as_deref() == Ok("#large");
    for i in 0..if large { 7200 } else { 800 } {
        if APP.with_borrow(&ready) {
            return Ok(());
        }
        if large && i % 400 == 0 {
            doc().set_title(&format!(
                "Waiting {label} {}s / {}",
                i / 40,
                APP.with_borrow(|a| a.index_hint.clone())
            ));
        }
        TimeoutFuture::new(25).await;
    }
    let hint = APP.with_borrow(|app| app.index_hint.clone());
    let notice = find("notice")
        .and_then(|e| e.text_content())
        .unwrap_or_default();
    Err(format!("timeout {label} ({hint} · {notice})").into())
}

async fn subdir(root: &Dir, name: &str) -> Check<Dir> {
    let options = FileSystemGetDirectoryOptions::new();
    options.set_create(true);
    Ok(wait(root.get_directory_handle_with_options(name, &options))
        .await?
        .unchecked_into())
}
async fn run(mode: &str) -> Check {
    let opfs: Dir = wait(win().navigator().storage().get_directory())
        .await?
        .unchecked_into();
    let name = format!("library-{}", ov_kdbx::vault::new_uuid()?);
    let scope = subdir(&opfs, &name).await?;
    let root = subdir(&scope, "Library").await?;
    let result = exercise(&root, mode).await;
    let summary = doc().title();
    let writes = until("flush", |a| {
        (a.worker.is_none() || a.index_idle)
            && a.save.as_ref().is_none_or(|s| s.file.borrow().is_some())
    })
    .await;
    // Stop the scanner before removing the synthetic files, keeping just
    // the final rendered view for screenshot inspection.
    APP.with_borrow_mut(|a| *a = App::default());
    let cleanup = FileSystemRemoveOptions::new();
    cleanup.set_recursive(true);
    let removed = wait(opfs.remove_entry_with_options(&name, &cleanup)).await;
    result?;
    writes?;
    removed.map_err(|e| format!("temporary directory cleanup: {e}"))?;
    doc().set_title(&summary);
    Ok(())
}
async fn mount(dir: &Dir) -> Check {
    APP.with_borrow_mut(|a| a.mount(Root::Live(dir.clone())))?;
    until("listing", |a| !a.loading && !a.rows.is_empty()).await
}
fn search(text: &str) -> Check {
    key("/")?;
    let field = input("file-query")?;
    field.set_value(text);
    // The event bubbles from the user-facing search control.
    let init = web_sys::EventInit::new();
    init.set_bubbles(true);
    let ev = Event::new_with_event_init_dict("input", &init).map_err(|_| "input event")?;
    field.dispatch_event(&ev).map_err(|_| "dispatch input")?;
    Ok(())
}
fn cache_limits() -> Check {
    let mut cache = fs::RecentBooks::default();
    let mut row = Row {
        path: "a.pdf".into(),
        size: 8,
        modified: 5,
        ..Row::default()
    };
    let bytes = js_sys::Uint8Array::new_with_length(8);
    cache.remember(row.clone(), bytes.clone());
    if cache.get(&row).is_none() {
        return Err("missing document snapshot".into());
    }
    row.modified += 1;
    if cache.get(&row).is_some() {
        return Err("outdated document snapshot".into());
    }
    row.path = "test.kdbx".into();
    cache.remember(row.clone(), bytes);
    if cache.get(&row).is_some() {
        return Err("non-document accepted".into());
    }
    row.size = i64::from(fs::BOOK_BUDGET);
    for path in ["one.pdf", "two.epub"] {
        row.path = path.into();
        cache.remember(
            row.clone(),
            js_sys::Uint8Array::new_with_length(fs::BOOK_BUDGET),
        );
    }
    if cache.get(&row).is_none() {
        return Err("recent book was evicted".into());
    }
    row.path = "one.pdf".into();
    if cache.get(&row).is_some() {
        return Err("book budget exceeded".into());
    }
    Ok(())
}

async fn exercise(dir: &Dir, mode: &str) -> Check {
    if mode == "#large" {
        return large(dir).await;
    }
    let books = subdir(dir, "Books").await?;
    seed(&books, "A.pdf", &fixtures::pdf()).await?;
    seed(&books, "B.epub", &fixtures::epub()?).await?;
    seed(dir, "Personal.kdbx", &synthetic()?).await?;
    seed(dir, "Readme.txt", b"untouched").await?;
    mount(dir).await?;
    if mode == "#scale" {
        cache_limits()?;
        APP.with_borrow_mut(|a| {
            a.rows.extend((0..100_000).map(|i| Row {
                path: format!("test-{i:06}.txt"),
                ..Row::default()
            }));
            a.refresh_list(true);
        });
        key("G")?;
        if !APP.with_borrow(|a| a.cursor == 100_002)
            || find("lines")
                .ok_or("list")?
                .text_content()
                .is_none_or(|s| !s.contains("test-099999.txt") || s.len() > 10000)
        {
            return Err("virtual range".into());
        }
        key(" ")?;
        key("Escape")?;
        key("g")?;
        key("g")?;
        if !APP.with_borrow(|a| a.cursor == 0) {
            return Err("gg".into());
        }
        return Ok(());
    }
    if mode == "#list" {
        return until("index", |a| a.index_hint.starts_with("索引已完成")).await;
    }
    key("l")?;
    until("Books", |a| {
        !a.loading && a.rows.len() == 2 && a.state.directory == "Books"
    })
    .await?;
    if doc()
        .query_selector(r#"[data-row="0"] button[data-action="open:0"]"#)
        .map_err(|_| "row selector")?
        .is_none()
    {
        return Err("long press must not target a native link".into());
    }
    key(" ")?;
    until("preview", |a| a.book.as_ref().is_some_and(|b| b.preview)).await?;
    if !find("page-text")
        .and_then(|el| el.text_content())
        .is_some_and(|text| text.contains("Example\nTurn to page two."))
    {
        return Err("missing line break in the PDF selection".into());
    }
    if mode == "#reader" {
        listen(&doc(), "selectionchange", |_| {
            if win().get_selection().ok().flatten().is_some_and(|s| {
                s.to_string()
                    .as_string()
                    .is_some_and(|text| text.trim() == "Example")
            }) {
                doc().set_title("SELECTED_OK");
            }
        })
        .map_err(|_| "selection listener")?;
        return Ok(());
    }
    key("j")?;
    key("Escape")?;
    if !APP.with_borrow(|a| a.cursor == 0 && a.state.books.is_empty()) {
        return Err("preview changed state".into());
    }
    for (i, term) in [(0, "Needle"), (1, "阅读")] {
        click(&format!("open:{i}"))?;
        until("open", |a| a.screen == Screen::Reading).await?;
        key("/")?;
        input("book-term")?.set_value(term);
        click("book:submit")?;
        until("search inside", |a| {
            a.book.as_ref().is_some_and(|b| b.state.page == 1)
        })
        .await?;
        let text = find("page-text")
            .and_then(|el| el.text_content())
            .ok_or("missing text layer")?;
        if !text.contains(term) || text.contains("Turn to page two") {
            return Err("stale text layer".into());
        }
        key("Escape")?;
        key("b")?;
        key("Escape")?;
    }
    until("index", |a| a.index_hint.starts_with("索引已完成")).await?;
    search("Reader")?;
    until("metadata", |a| {
        a.search
            .as_ref()
            .is_some_and(|s| s.complete && s.result.len() == 2)
    })
    .await?;
    key("Escape")?;
    until("write", |a| {
        a.save.as_ref().is_some_and(|s| s.file.borrow().is_some())
    })
    .await?;
    let moved = subdir(dir, "Migrated").await?;
    let moved_books = subdir(&moved, "Books").await?;
    seed(&moved_books, "A.pdf", &fixtures::pdf()).await?;
    seed(&moved_books, "B.epub", &fixtures::epub()?).await?;
    let state_dir = subdir(&moved, PRIVATE).await?;
    for f in [STATE_DB, INDEX_DB] {
        let (_, bytes) = Storage::open(dir, f).await?;
        seed(&state_dir, f, &bytes.ok_or("missing database")?).await?;
    }
    mount(&moved).await?;
    if !APP.with_borrow(|a| {
        a.state.directory == "Books"
            && a.cursor == 1
            && a.state.books.len() == 2
            && a.state
                .books
                .values()
                .all(|s| s.page == 1 && s.bookmarks.contains(&1))
    }) {
        return Err("portable state".into());
    }
    key("Enter")?;
    until("resume", |a| {
        a.book.as_ref().is_some_and(|b| b.state.page == 1)
    })
    .await?;
    key("Escape")?;
    mount(dir).await?;
    key("h")?;
    until("root", |a| !a.loading && a.state.directory.is_empty()).await?;
    let index = APP
        .with_borrow(|a| a.rows.iter().position(|r| r.kind() == Kind::Vault))
        .ok_or("missing vault")?;
    click(&format!("open:{index}"))?;
    input("master").map_err(|_| "unlock form")?.set_value(KEY);
    click("unlock")?;
    until("unlock", |a| a.screen == Screen::Vault).await?;
    copy_commands()?;
    click("vault:edit")?;
    click("vault:generate")?;
    let control = doc()
        .query_selector(r#"form[data-action="vault:save"] button[type="submit"]"#)
        .map_err(|_| "save form")?
        .ok_or("missing save button")?;
    control.unchecked_ref::<web_sys::HtmlElement>().click();
    until("save via form", |a| {
        !a.busy && find("vault-password").is_none()
    })
    .await?;
    key("h")?;
    if !APP.with_borrow(|a| a.vault.is_some() && a.screen == Screen::List) {
        return Err("temporary mount".into());
    }
    key("Enter")?;
    APP.with_borrow_mut(|a| a.last_use -= 301);
    key("l")?;
    if !APP.with_borrow(|a| a.vault.is_none() && a.screen == Screen::List) {
        return Err("idle lock".into());
    }
    Ok(())
}

async fn large(dir: &Dir) -> Check {
    let folder = subdir(dir, "Files").await?;
    seed(dir, "Example.pdf", &fixtures::pdf()).await?;
    let opts = web_sys::FileSystemGetFileOptions::new();
    opts.set_create(true);
    for batch in 0..500 {
        if batch % 25 == 0 {
            doc().set_title(&format!("Seeding {} of 100000", batch * 200));
        }
        let promises = js_sys::Array::new();
        for i in 0..200 {
            promises.push(
                &folder.get_file_handle_with_options(
                    &format!("item-{:06}.txt", batch * 200 + i),
                    &opts,
                ),
            );
        }
        wait(js_sys::Promise::all(&promises))
            .await
            .map_err(|e| format!("seed batch {batch}: {e}"))?;
    }
    doc().set_title("Opening directory");
    let start = Date::now();
    mount(dir).await?;
    until("worker start", |a| a.index_hint.starts_with("扫描目录")).await?;
    key("l")?;
    until("partial listing", |a| !a.rows.is_empty()).await?;
    let first = Date::now() - start;
    doc().set_title(&format!("Timing first {first}ms"));
    key("j")?;
    key(" ")?;
    if !APP.with_borrow(|a| a.loading && a.cursor == 1 && matches!(a.screen, Screen::Preview(_))) {
        return Err("preview during enumeration".into());
    }
    key("Escape")?;
    search("Example.pdf")?;
    until("search while indexing", |a| !a.displayed().is_empty()).await?;
    key("Enter")?;
    until("open while indexing", |a| a.book.is_some()).await?;
    key("j")?;
    key("Escape")?;
    key("Escape")?;
    let opened = Date::now() - start;
    doc().set_title(&format!("Timing first {first}ms, read {opened}ms"));
    click("options")?;
    click("pause")?;
    until("pause", |a| a.index_hint.contains("已暂停")).await?;
    click("pause")?;
    for _ in 0..1200 {
        let (n, hint, done) = APP.with_borrow(|a| {
            (
                a.rows.len(),
                a.index_hint.clone(),
                !a.loading && a.index_hint.starts_with("索引已完成"),
            )
        });
        if done {
            if n != 100_000 || !hint.contains("100002") {
                return Err("large scan count".into());
            }
            key("G")?;
            if !APP.with_borrow(|a| a.cursor == 99_999) {
                return Err("jump to end".into());
            }
            doc().set_title(&format!(
                "Timing first {first}ms, read {opened}ms, complete {}ms",
                Date::now() - start
            ));
            return Ok(());
        }
        doc().set_title(&format!("List {n} / {hint}"));
        TimeoutFuture::new(250).await;
    }
    Err("large scan did not finish".into())
}
