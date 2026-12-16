use super::*;
use fs::Listing;

impl App {
    pub(super) fn choose(&mut self) {
        if !fs::supports_writes(&win()) {
            if let Ok(picker) = input("select-dir") {
                picker.click();
            }
            return;
        }
        spawn_local(async move {
            let selected = fs::pick(&win()).await;
            update(|app| {
                if let Some(dir) = selected? {
                    app.mount(Root::Live(dir))?;
                }
                Ok(())
            });
        });
    }

    pub(super) fn mount(&mut self, root: Root) -> Result {
        let id = self.session.wrapping_add(1);
        *self = Self {
            session: id,
            navigation: self.navigation.wrapping_add(1),
            listing_id: self.listing_id.wrapping_add(1),
            root: Some(root.clone()),
            screen: Screen::List,
            loading: true,
            ..Self::default()
        };
        if let Root::Live(dir) = root {
            self.index_hint = "准备索引…".into();
            self.render()?;
            spawn_local(async move {
                let state = load_state(&dir).await;
                update(|app| {
                    if app.session != id {
                        return Ok(());
                    }
                    match state {
                        Ok((file, data)) => {
                            app.state = data;
                            app.save = Some(Rc::new(SaveQueue {
                                pending: RefCell::new(None),
                                file: RefCell::new(Some(file)),
                                serial: id,
                            }));
                        }
                        Err(e) => app.mount_warning = format!("阅读进度仅本次有效 · {e}"),
                    }
                    match Client::start(dir, move |reply| {
                        update(|app| {
                            if app.session == id {
                                app.reply(reply)?
                            }
                            Ok(())
                        })
                    }) {
                        Ok(client) => app.worker = Some(client),
                        Err(e) => app.index_hint = e,
                    }
                    app.navigate(app.state.directory.clone())
                });
            });
            Ok(())
        } else {
            self.index_hint = "只读 · 本次选择".into();
            self.navigate(String::new())
        }
    }
    pub(super) fn navigate(&mut self, path: String) -> Result {
        let root = self.root.clone().ok_or("请先选择目录")?;
        if !path.is_empty() && !valid_path(&path) {
            return Err("无效目录".into());
        }
        self.navigation = self.navigation.wrapping_add(1);
        self.screen = Screen::List;
        self.search = None;
        self.search_id = self.search_id.wrapping_add(1);
        self.state.directory = path.clone();
        self.cursor = 0;
        self.rows.clear();
        self.cached = false;
        self.scroll = 0;
        self.loading = true;
        self.listing_id = self.listing_id.wrapping_add(1);
        let id = self.listing_id;
        if let Some(client) = &self.worker {
            client.send(Request::Search(self.search_id, String::new()));
            client.send(Request::Priority(id, path.clone()));
        }
        self.render()?;
        if let Root::Live(dir) = root {
            if self.worker.is_none() {
                self.browse(dir);
            }
        } else {
            self.rows = root.selected_rows(&path, None);
            self.finish_list()?;
        }
        Ok(())
    }

    fn browse(&self, dir: Dir) {
        let id = self.listing_id;
        let path = self.state.directory.clone();
        spawn_local(async move {
            if let Err(error) = load_rows(dir, path.clone(), id).await {
                update(|app| {
                    if app.listing_id == id {
                        app.loading = false;
                        if !path.is_empty() {
                            app.navigate(String::new())?;
                        } else {
                            app.refresh_list(false);
                        }
                        message(&error);
                    }
                    Ok(())
                });
            }
        });
    }

    fn batch(&mut self, mut rows: Vec<Row>, first: bool, done: bool, draw: bool) -> Result {
        if first {
            self.rows = rows;
            self.cached = false;
            if self.search.is_none() {
                self.cursor = self.cursor.min(self.rows.len().saturating_sub(1));
            }
        } else {
            self.rows.append(&mut rows);
        }
        if done {
            self.finish_list()?;
        } else if self.screen == Screen::List && self.search.is_none() && draw {
            self.refresh_list(false);
        }
        Ok(())
    }

    fn finish_list(&mut self) -> Result {
        self.loading = false;
        let position = self
            .state
            .positions
            .entry(self.state.directory.clone())
            .or_default();
        position.sort_rows(&mut self.rows);
        let cursor = self
            .rows
            .iter()
            .position(|row| row.path == position.selected)
            .unwrap_or(0);
        if let Some(search) = self.search.as_mut() {
            search.previous = cursor;
        } else {
            self.cursor = cursor;
            if self.screen == Screen::List {
                self.refresh_list(true);
            }
        }
        self.remember();
        Ok(())
    }

    pub(super) fn displayed(&self) -> &[Row] {
        self.search.as_ref().map_or(&self.rows, |s| &s.result)
    }
    pub(super) fn remember_cursor(&mut self) {
        if self.search.is_none()
            && let Some(row) = self.rows.get(self.cursor)
        {
            self.state
                .positions
                .entry(self.state.directory.clone())
                .or_default()
                .selected = row.path.clone();
            self.remember();
        }
    }
    pub(super) fn sort(&mut self, sort: Sort) {
        if self.search.is_some() {
            return;
        }
        let pos = self
            .state
            .positions
            .entry(self.state.directory.clone())
            .or_default();
        pos.reverse = pos.sort == sort && !pos.reverse;
        pos.sort = sort;
        let selected = self.rows.get(self.cursor).map(|r| r.path.clone());
        pos.sort_rows(&mut self.rows);
        self.cursor = selected
            .and_then(|path| self.rows.iter().position(|r| r.path == path))
            .unwrap_or_default();
        self.remember_cursor();
        self.refresh_list(true);
    }

    pub(super) fn focus_search(&mut self) -> Result {
        if self.search.is_none() {
            self.previous_scroll = self.scroll;
            self.scroll = 0;
            self.search = Some(Search {
                previous: self.cursor,
                ..Search::default()
            });
            self.cursor = 0;
            self.render()?;
        }
        let input = input("file-query")?;
        let _ = input.focus();
        input.select();
        Ok(())
    }
    pub(super) fn search(&mut self, value: &str) {
        let Some(search) = self.search.as_mut() else {
            return;
        };
        self.search_id = self.search_id.wrapping_add(1);
        search.query = value.trim().to_lowercase();
        search.result.clear();
        search.reselect = None;
        self.cursor = 0;
        self.scroll = 0;
        search.complete = search.query.is_empty();
        if let Some(client) = &self.worker {
            client.send(Request::Search(self.search_id, search.query.clone()));
        } else if !search.complete
            && let Some(root) = &self.root
        {
            search.result = match root {
                Root::ReadOnly { .. } => root.selected_rows("", Some(&search.query)),
                Root::Live(_) => self
                    .rows
                    .iter()
                    .filter(|r| r.matches(&search.query))
                    .cloned()
                    .collect(),
            };
            search.complete = true;
        }
        self.refresh_list(true);
    }
    pub(super) fn clear_search(&mut self) -> Result {
        if let Some(search) = self.search.take() {
            self.cursor = search.previous.min(self.rows.len().saturating_sub(1));
            self.scroll = self.previous_scroll;
            self.search_id = self.search_id.wrapping_add(1);
            if let Some(client) = &self.worker {
                client.send(Request::Search(self.search_id, String::new()));
            }
            self.render()?;
        }
        Ok(())
    }
    fn reply(&mut self, msg: Reply) -> Result {
        let finished = matches!(msg, Reply::Completed(_));
        match msg {
            Reply::Probed(book, bytes) => self.recent.remember(book, bytes),
            Reply::Browse(id) if id == self.listing_id && self.loading => {
                if let Some(Root::Live(dir)) = &self.root {
                    self.browse(dir.clone());
                }
            }
            Reply::Listing {
                id,
                rows,
                first,
                done,
                draw,
            } if self.listing_id == id && self.loading => {
                self.batch(rows, first, done, draw)?;
            }
            Reply::Cached(id, rows)
                if id == self.listing_id
                    && self.loading
                    && self.rows.is_empty()
                    && self.search.is_none() =>
            {
                self.rows = rows;
                self.cached = true;
                self.refresh_list(false);
            }
            Reply::Found(id, mut rows, done) if self.search_id == id => {
                if let Some(search) = &mut self.search {
                    let restore = search
                        .reselect
                        .as_ref()
                        .and_then(|path| rows.iter().position(|r| r.path == *path));
                    if let Some(index) = restore {
                        self.cursor = search.result.len() + index;
                    }
                    if restore.is_some() || done {
                        search.reselect = None;
                    }
                    search.complete = done;
                    search.result.append(&mut rows);
                    if self.screen == Screen::List {
                        self.refresh_list(restore.is_some());
                    }
                }
            }
            Reply::Completed(hint) | Reply::Progress(hint) => {
                self.index_idle = finished;
                if finished {
                    self.recent = fs::RecentBooks::default();
                }
                if let Some(panel) = find("index-controls") {
                    panel.set_hidden(finished);
                }
                self.index_hint = hint;
                if let Some(label) = find("index-progress") {
                    label.set_text_content(Some(&self.index_hint));
                }
                if finished
                    && let Some(search) = &self.search
                    && !search.query.is_empty()
                {
                    let term = search.query.clone();
                    let selected = search.result.get(self.cursor).map(|r| r.path.clone());
                    self.search(&term);
                    if let Some(search) = &mut self.search {
                        search.reselect = selected;
                    }
                }
            }
            Reply::Unavailable(text) => {
                self.worker = None;
                if self.loading
                    && let Some(Root::Live(dir)) = &self.root
                {
                    self.listing_id = self.listing_id.wrapping_add(1);
                    self.browse(dir.clone());
                }
                self.index_hint = "仅搜索当前目录".into();
                self.mount_warning = text;
                if let Some(s) = &self.search {
                    self.search(&s.query.clone());
                }
                if self.screen == Screen::List {
                    self.render()?;
                }
            }
            Reply::Warning(text) => {
                self.mount_warning = text;
                message(&self.mount_warning);
            }
            _ => {}
        }
        Ok(())
    }
}

async fn load_state(dir: &Dir) -> Result<(Storage, State)> {
    let (file, bytes) = Storage::open(dir, STATE_DB).await?;
    let state = match bytes {
        None => State::default(),
        Some(b) => catalog::read_state(&b).map_err(|e| e.to_string())?,
    };
    Ok((file, state))
}

async fn load_rows(dir: Dir, path: String, id: u32) -> Result {
    let listing = Listing::new(&dir, &path).await?;
    let batch_size = if fs::small_batches(&win().navigator()) {
        32
    } else {
        128
    };
    let mut draw = 0.;
    let mut first = true;
    loop {
        let (batch, done) = if first {
            listing
                .batch_with_names(32, |names| {
                    update(|app| {
                        if app.listing_id == id && app.rows.is_empty() && app.search.is_none() {
                            app.rows.extend_from_slice(names);
                            app.refresh_list(false);
                        }
                        Ok(())
                    })
                })
                .await?
        } else {
            listing.batch(batch_size).await?
        };
        if !APP.with_borrow(|app| app.listing_id == id) {
            break;
        }
        let repaint = Date::now() - draw > 120.;
        if repaint {
            draw = Date::now();
        }
        update(|app| app.batch(batch, first, done, repaint));
        if done {
            break;
        }
        first = false;
        TimeoutFuture::new(0).await;
    }
    Ok(())
}
