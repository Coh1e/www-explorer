use super::*;

const HEIGHT: i32 = 35;
const FACE: &str = r#"ui-monospace, "Cascadia Mono", Consolas, "Liberation Mono", "Microsoft YaHei UI", "PingFang SC", monospace"#;
const VERSION: &str = env!("CARGO_PKG_VERSION");

fn narrow() -> bool {
    doc()
        .document_element()
        .is_some_and(|v| v.client_width() < 680)
}

fn small(text: &str) -> El {
    el("span", text)
        .style("color", MUTED)
        .style("font-size", "13px")
}
fn external(text: &str, url: &str) -> El {
    el("a", text)
        .attr("href", url)
        .attr("target", "_blank")
        .attr("rel", "noopener noreferrer")
        .style("color", BLUE)
        .style("text-underline-offset", "3px")
}
fn spacer() -> El {
    el("span", "").style("flex", "1")
}
fn action(label: &str, cmd: &str) -> El {
    button(label, cmd)
        .style("background", BLUE)
        .style("border-color", BLUE)
        .style("color", "white")
}
fn heading(name: &str) -> El {
    el("h1", name)
        .style("margin", "24px 0 16px")
        .style("font-size", "clamp(24px, 4vw, 36px)")
        .style("line-height", "1.25")
        .style("letter-spacing", "-0.045em")
        .style("overflow-wrap", "anywhere")
}

pub(super) fn frame() -> std::result::Result<(), JsValue> {
    let body = El(doc().body().ok_or("missing body")?)
        .style("margin", "0")
        .style("font-family", FACE)
        .style("font-size", "16px")
        .style("line-height", "1.55")
        .style("background", "#ffffff")
        .style("color", INK);
    let container = el("div", "")
        .style("max-width", "1080px")
        .style("margin", "0 auto")
        .style(
            "padding",
            "clamp(14px, 4.5vw, 58px) clamp(14px, 5vw, 60px) 28px",
        );
    let top = bar()
        .child(
            &el("img", "")
                .attr("src", "./icon-192.png")
                .attr("alt", "")
                .attr("width", "28")
                .attr("height", "28"),
        )
        .child(&el("strong", "www-explorer").style("font-size", "15px"))
        .child(&small(&format!("v{VERSION}")))
        .child(&spacer())
        .child(&small("").id("offline"));
    container.push(&top);
    let notice = el("div", "")
        .attr("role", "status")
        .id("notice")
        .style("font-size", "14px")
        .style("color", "#923717")
        .style("margin", "10px 0")
        .style("overflow-wrap", "anywhere");
    notice.0.set_hidden(true);
    container.push(&notice);
    container.push(&el("main", "").id("content"));
    let footer = bar()
        .style("font-size", "13px")
        .style("gap", "12px")
        .child(&external("Blog", "https://blog.coh1e.com"))
        .child(&external("Source", "./source.zip").attr("download", "www-explorer-source.zip"))
        .child(&external("AGPL-3.0", "./LICENSE"))
        .child(&spacer())
        .child(&small("Local files only"));
    container.push(&el("footer", "").child(&divider()).child(&footer));
    body.push(&container);
    for (id, directory) in [("select-dir", true), ("select-files", false)] {
        let mut control = el("input", "")
            .id(id)
            .attr("type", "file")
            .attr("multiple", "")
            .attr("hidden", "");
        if directory {
            control = control.attr("webkitdirectory", "");
        }
        body.push(&control);
    }
    Ok(())
}

fn home(target: &El) {
    let native = fs::supports_writes(&win());
    target.push(&heading("Index of /"));
    target.push(
        &bar()
            .style("border-bottom", "1px solid #8897af")
            .style("padding", "0 0 7px")
            .child(&small("Name"))
            .child(&spacer())
            .child(&small("Access")),
    );
    let choices = if native {
        vec![
            ("[DIR]", "打开本地目录…", "pick", "读写应用状态"),
            ("[FILE]", "打开文件…", "pick-file", "只读"),
        ]
    } else {
        vec![
            ("[DIR]", "打开本地目录…", "pick-ro", "只读"),
            ("[FILE]", "打开文件…", "pick-file", "只读"),
        ]
    };
    for (kind, label, cmd, access) in choices {
        let line = bar()
            .style("padding", "10px 0")
            .style("border-bottom", "1px solid #edf0f6")
            .child(&small(kind).style("width", "54px"))
            .child(&link(label, cmd).style("font-weight", "600"))
            .child(&spacer())
            .child(&small(access));
        target.push(&line);
    }
    let note = if native {
        "文件只在本机处理。索引、书签和阅读进度保存在所选目录的 .www-explorer/ 中。"
    } else {
        "文件只在本机处理。当前浏览器使用只读模式，阅读进度仅在本次打开期间保留。"
    };
    target.push(
        &el("p", note)
            .style("font-size", "14px")
            .style("color", MUTED)
            .style("margin", "24px 0 8px"),
    );
    let tools = bar().style("font-size", "14px").style("gap", "18px");
    if native {
        tools.push(&link("以只读方式选择目录", "pick-ro"));
    }
    tools.push(&link("快捷键与使用说明", "help"));
    target.push(&tools);
}

fn help(target: &El) {
    target.push(&heading("使用说明"));
    for (key, action) in [
        ("j / k", "向下 / 向上移动"),
        ("h / l", "上级目录 / 进入选中项"),
        ("gg / G", "首项 / 末项"),
        ("/", "搜索相对路径、书名和作者"),
        ("Space", "临时预览，Esc 返回原位置"),
        ("Enter", "打开文件或目录"),
        ("u / p", "在密码库内复制用户名 / 密码"),
        ("L", "锁定密码库"),
        ("触屏", "点按打开，长按预览，阅读时滑动翻页或双指缩放"),
    ] {
        target.push(
            &bar()
                .style("padding", "6px 0")
                .child(&el("kbd", key).style("color", BLUE).style("width", "92px"))
                .child(&el("span", action)),
        );
    }
    target.push(&divider());
    target.push(&el(
        "p",
        "支持 PDF、EPUB 和 KDBX。只有主动修改的密码库允许写回。首次使用前请保留独立备份。",
    ));
    target.push(&button("返回", "close"));
}

fn date(ms: i64) -> String {
    if ms <= 0 {
        return "—".into();
    }
    let d = Date::new(&JsValue::from_f64(ms as f64));
    format!(
        "{:04}-{:02}-{:02}  {:02}:{:02}",
        d.get_full_year(),
        d.get_month() + 1,
        d.get_date(),
        d.get_hours(),
        d.get_minutes()
    )
}

fn size(row: &Row) -> String {
    if row.dir || row.size < 0 {
        return "—".into();
    }
    if row.size < 1024 {
        return format!("{} B", row.size);
    }
    let mut n = row.size as f64;
    for unit in ["KiB", "MiB", "GiB", "TiB"] {
        n /= 1024.;
        if n < 1024. {
            return format!("{n:.1} {unit}");
        }
    }
    format!("{} B", row.size)
}

fn panel(target: &El, row: &Row) {
    target.push(&heading(name(&row.path)));
    let kind = match row.kind() {
        Kind::Folder => "目录",
        Kind::Vault => "KeePass 密码库 · 打开后查看条目",
        _ => "文件",
    };
    for (k, v) in [
        ("类型", kind.into()),
        ("相对路径", row.path.clone()),
        ("修改时间", date(row.modified)),
        ("大小", size(row)),
    ] {
        target.push(
            &bar()
                .child(&small(k).style("min-width", "92px"))
                .child(&el("span", &v).style("overflow-wrap", "anywhere")),
        );
    }
    target.push(&divider());
    target.push(&bar().child(&button("返回 · Esc", "close")));
}

fn unlock(target: &El, path: &str, writable: bool) {
    target.push(&heading(name(path)));
    let form = el("form", "")
        .action("unlock")
        .attr("autocomplete", "off")
        .style("max-width", "440px");
    form.push(&el("label", "主密码").attr("for", "master"));
    form.push(
        &field("master", "输入主密码")
            .attr("type", "password")
            .attr("autocomplete", "off")
            .attr("spellcheck", "false")
            .style("width", "100%")
            .style("margin", "8px 0 14px")
            .style("box-sizing", "border-box"),
    );
    form.push(
        &bar()
            .child(&action("解锁", "unlock").attr("type", "submit"))
            .child(&button("取消", "close")),
    );
    target.push(&form);
    target.push(
        &el(
            "p",
            if writable {
                "闲置 5 分钟后自动锁定。保存时先备份原库到 .www-explorer/，KDBX 3.1 会升级至 4.x。"
            } else {
                "只读模式。闲置 5 分钟后自动锁定。"
            },
        )
        .style("font-size", "14px")
        .style("color", MUTED),
    );
    if let Ok(control) = input("master") {
        let _ = control.focus();
    }
}

fn columns(mobile: bool) -> El {
    el("div", "")
        .style("display", "grid")
        .style("align-items", "center")
        .style("column-gap", "10px")
        .style(
            "grid-template-columns",
            if mobile {
                "minmax(0, 1fr) 80px"
            } else {
                "minmax(0, 1fr) 184px 106px"
            },
        )
        .style("padding", "0 6px")
        .style("box-sizing", "border-box")
        .style("height", &format!("{HEIGHT}px"))
}
fn file_line(row: &Row, index: usize, active: bool, mobile: bool, query: bool) -> El {
    let prefix = match row.kind() {
        Kind::Folder => "[DIR]",
        Kind::Pdf => "[PDF]",
        Kind::Epub => "[EPUB]",
        Kind::Vault => "[KEY]",
        Kind::Other => "[FILE]",
    };
    let path = if query { &row.path } else { name(&row.path) };
    let text = if row.dir {
        format!("{path}/")
    } else {
        path.into()
    };
    let cmd = format!("open:{index}");
    let first = el("div", "")
        .style("display", "flex")
        .style("gap", "10px")
        .style("align-items", "center")
        .style("min-width", "0")
        .child(
            &small(prefix)
                .style("min-width", "6ch")
                .style("white-space", "pre")
                .style("color", if active { BLUE } else { MUTED }),
        )
        .child(
            &item_button(&text, &cmd)
                .attr("title", &row.path)
                .style("white-space", "nowrap")
                .style("overflow", "hidden")
                .style("text-overflow", "ellipsis"),
        );
    let line = columns(mobile)
        .attr("data-row", &index.to_string())
        .attr("role", "option")
        .style("user-select", "none")
        .style("-webkit-touch-callout", "none")
        .attr("aria-selected", if active { "true" } else { "false" })
        .action(&cmd)
        .style("cursor", "pointer")
        .style("background", if active { "#e5efff" } else { "transparent" })
        .style(
            "box-shadow",
            if active {
                "inset 3px 0 #1746a2"
            } else {
                "none"
            },
        )
        .child(&first);
    if !mobile {
        line.push(&small(&date(row.modified)).style("white-space", "pre"));
    }
    line.push(&small(&size(row)).style("text-align", "right"));
    line
}

impl App {
    pub(super) fn render(&self) -> Result {
        let target = El(find("content").ok_or("页面容器不可用")?);
        target.clear();
        message("");
        match &self.screen {
            Screen::Home => home(&target),
            Screen::Help => help(&target),
            Screen::List => self.list(&target),
            Screen::Reading => {
                target.push(&divider());
                target.push(&button("返回目录", "close").id("reader-backup"));
                self.book
                    .as_ref()
                    .ok_or("没有可用的文档")?
                    .render(&target)?;
                if let Some(backup) = find("reader-backup") {
                    backup.remove();
                }
            }
            Screen::Unlock(path) => unlock(
                &target,
                path,
                self.root.as_ref().is_some_and(Root::writable),
            ),
            Screen::Vault => {
                if let Some(v) = &self.vault {
                    target.push(&divider());
                    v.render(&target, self.root.as_ref().is_some_and(Root::writable));
                }
            }
            Screen::Preview(row) => panel(&target, row),
        }
        Ok(())
    }

    fn list(&self, target: &El) {
        let Some(root) = self.root.as_ref() else {
            return;
        };
        let dir = &self.state.directory;
        let path = if dir.is_empty() {
            format!("Index of /{}/", root.label())
        } else {
            format!("Index of /{}/{dir}/", root.label())
        };
        target.push(&heading(&path));
        let tools = bar().style("margin-bottom", "12px");
        if let Some(search) = &self.search {
            let query = field("file-query", "搜索路径、书名或作者")
                .attr("type", "search")
                .style("flex", "1");
            query
                .0
                .unchecked_ref::<HtmlInputElement>()
                .set_value(&search.query);
            tools.push(&query);
            tools.push(&button("取消", "unsearch"));
        } else {
            if !dir.is_empty() {
                tools.push(&link("../ 上级目录", "up"));
            }
            tools.push(&button("搜索 /", "search"));
            tools.push(&button("预览", "preview"));
            tools.push(&spacer());
            if self.vault.is_some() {
                tools.push(&button("锁定密码库", "lock").id("lock-vault"));
            }
            tools.push(&button("选项", "options"));
            tools.push(&button("切换目录", "home"));
        }
        target.push(&tools);
        let options = bar().id("options").style("margin-bottom", "12px");
        // A display declaration overrides the native hidden attribute.
        let wrap = el("div", "").id("settings");
        wrap.0.set_hidden(true);
        options.push(&button(
            if self.state.browser_pdf {
                "PDF · 浏览器"
            } else {
                "PDF · 内置阅读器"
            },
            "pdf-mode",
        ));
        if self.worker.is_some() {
            let controls = el("span", "").id("index-controls");
            controls.0.set_hidden(self.index_idle);
            controls.push(&button(
                if self.paused {
                    "继续索引"
                } else {
                    "暂停索引"
                },
                "pause",
            ));
            controls.push(&button("取消索引", "cancel-index").style("margin-left", "8px"));
            options.push(&controls);
            options.push(&button("重新扫描", "rebuild"));
        }
        options.push(&button("使用说明", "help"));
        wrap.push(&options);
        target.push(&wrap);
        if !self.mount_warning.is_empty() {
            message(&self.mount_warning);
        }
        let mobile = narrow();
        let header = columns(mobile)
            .style("border-bottom", "1px solid #98a6bb")
            .style("font-size", "14px");
        for (label, cmd) in [
            ("Name", "sort-name"),
            ("Last modified", "sort-date"),
            ("Size", "sort-size"),
        ] {
            if mobile && cmd == "sort-date" {
                continue;
            }
            let cell = if self.search.is_none() {
                link(label, cmd)
            } else {
                el("span", label)
            };
            header.push(
                &cell
                    .style("color", INK)
                    .style("text-decoration", "none")
                    .style("font-weight", "bold")
                    .style(
                        "text-align",
                        if cmd == "sort-size" { "right" } else { "left" },
                    ),
            );
        }
        target.push(&header);
        let view = el("div", "")
            .id("viewport")
            .attr("role", "listbox")
            .attr("aria-label", "目录")
            .style("overflow-y", "auto")
            .style("overscroll-behavior", "contain")
            .style("max-height", "max(175px, calc(100dvh - 340px))")
            .style("min-height", "105px")
            .style("margin", "3px 0 10px")
            .child(&el("div", "").id("lines"));
        target.push(&view);
        target.push(
            &bar()
                .child(&small("").id("current"))
                .child(&spacer())
                .child(&small(&self.index_hint).id("index-progress")),
        );
        self.draw_list(&view.0, self.scroll);
        view.0.set_scroll_top(self.scroll);
    }

    pub(super) fn refresh_list(&mut self, reveal: bool) {
        let Some(view) = find("viewport") else { return };
        let mut top = view.scroll_top();
        if reveal {
            let here = self.cursor as i32 * HEIGHT;
            let h = view.client_height().max(HEIGHT);
            if here < top {
                top = here;
            }
            if here + HEIGHT > top + h {
                top = here + HEIGHT - h;
            }
        }
        self.draw_list(&view, top);
        if reveal {
            view.set_scroll_top(top);
        }
        self.scroll = view.scroll_top();
    }

    fn draw_list(&self, view: &web_sys::HtmlElement, scroll: i32) {
        let Some(lines) = find("lines").map(El) else {
            return;
        };
        let all = self.displayed();
        let count = all.len();
        let first = scroll.max(0) / HEIGHT;
        // The first paint precedes the list's intrinsic height. Reserve enough
        // rows for the full viewport, even when the previous result was empty.
        let height = doc()
            .document_element()
            .map_or(view.client_height(), |e| e.client_height());
        let page = (height.max(175) / HEIGHT + 1) as usize;
        let range = visible(count, first as usize, page);
        let mobile = narrow();
        if count == 0 {
            let label = if let Some(s) = &self.search {
                if s.query.is_empty() {
                    "输入搜索词"
                } else if s.complete {
                    "没有匹配的文件"
                } else {
                    "搜索中…"
                }
            } else if self.loading {
                "读取目录…"
            } else {
                "目录为空"
            };
            lines.clear();
            lines.push(&small(label));
        } else {
            let group = el("div", "")
                .style(
                    "padding-top",
                    &format!("{}px", range.start * HEIGHT as usize),
                )
                .style(
                    "padding-bottom",
                    &format!("{}px", (count - range.end) * HEIGHT as usize),
                );
            for i in range {
                group.push(&file_line(
                    &all[i],
                    i,
                    i == self.cursor,
                    mobile,
                    self.search.is_some(),
                ));
            }
            lines.clear();
            lines.push(&group);
        }
        if let Some(label) = find("current") {
            let busy = if let Some(s) = &self.search {
                !s.complete
            } else {
                self.loading
            };
            label.set_text_content(Some(&format!(
                "{}/{}{}",
                (self.cursor + 1).min(count),
                count,
                if self.cached && self.search.is_none() {
                    " · 索引预览，正在刷新…"
                } else if busy {
                    " …"
                } else {
                    ""
                }
            )));
        }
    }
}
