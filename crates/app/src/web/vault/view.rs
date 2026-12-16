use super::super::dom::{
    El, LINE, MUTED, bar, button, divider, el, field, find, item_button, link,
};
use super::{Fields, Id, MISSING, PAGE_SIZE, Page, Row, Session, win};
use wasm_bindgen::JsCast;
use web_sys::{HtmlInputElement, HtmlTextAreaElement};

fn hint(text: &str) -> El {
    el("span", text)
        .style("font-size", "14px")
        .style("color", MUTED)
}

fn submit(title: &str) -> El {
    // Only the form, not this submit button, carries the delegated action.
    el("button", title)
        .attr("type", "submit")
        .style("font", "inherit")
        .style("padding", "5px 12px")
        .style("cursor", "pointer")
}

fn label(id: &str, text: &str) -> El {
    el("label", text).attr("for", id).style("flex", "0 0 62px")
}

fn focus(id: &'static str) {
    // The outer view appends the completed subtree after render returns.
    gloo_timers::callback::Timeout::new(0, move || {
        if let Some(node) = find(id) {
            if id != "vault-current" {
                let _ = node.focus();
            } else {
                let rect = node.get_bounding_client_rect();
                let height = win()
                    .inner_height()
                    .ok()
                    .and_then(|v| v.as_f64())
                    .unwrap_or(0.);
                if rect.top() < 0. || rect.bottom() > height {
                    node.scroll_into_view_with_bool(rect.top() < 0.);
                }
            }
        }
    })
    .forget();
}

fn editable(id: &str, title: &str, value: &str) -> El {
    let node = field(id, title)
        .attr("spellcheck", "false")
        .attr("autocapitalize", "off")
        .style("box-sizing", "border-box")
        .style("flex", "1 1 140px");
    if id == "vault-password" {
        node.0.set_attribute("type", "password").expect("input");
        node.0
            .set_attribute("autocomplete", "new-password")
            .expect("input");
    }
    node.0.unchecked_ref::<HtmlInputElement>().set_value(value);
    node
}

fn display(text: &str) -> El {
    el("span", text)
        .style("white-space", "pre-wrap")
        .style("overflow-wrap", "anywhere")
        .style("flex", "1 1 140px")
}

fn fields_table(data: &Fields, editing: bool) -> El {
    let table = el("div", "").style("max-width", "54em");
    for (name, id, value) in [
        ("标题", "vault-title", data.title.as_str()),
        ("用户名", "vault-user", data.username.as_str()),
        ("密码", "vault-password", data.password.as_str()),
        ("网址", "vault-url", data.url.as_str()),
        ("备注", "vault-notes", data.notes.as_str()),
    ] {
        let row = bar().style("margin", "10px 0");
        let control = if editing && id == "vault-notes" {
            let node = el("textarea", "")
                .id(id)
                .attr("rows", "5")
                .attr("autocomplete", "off")
                .attr("spellcheck", "false")
                .style("flex", "1 1 140px")
                .style("font", "inherit")
                .style("min-width", "0")
                .style("padding", "7px");
            node.0
                .unchecked_ref::<HtmlTextAreaElement>()
                .set_value(value);
            node
        } else if editing {
            editable(id, name, value)
        } else if id == "vault-password" {
            // Only put the actual value into the input on an explicit reveal.
            editable(id, name, "")
                .attr("readonly", "")
                .attr("placeholder", "••••••••")
        } else {
            display(value).id(id)
        };
        row.push(&label(id, name));
        row.push(&control);
        if id != "vault-notes"
            && value.contains(['\r', '\n'])
            && (editing || id == "vault-password")
        {
            row.push(&hint(
                "包含换行，单行框省略换行。复制或保留原值时会保留换行。",
            ));
        }
        match id {
            "vault-user" => row.push(&button("复制用户名", "vault:user")),
            "vault-password" => {
                row.push(&button("显示", "vault:reveal").id("vault-reveal"));
                row.push(&button("复制密码", "vault:password"));
                if editing {
                    row.push(&button("生成", "vault:generate"));
                }
            }
            _ => {}
        }
        table.push(&row);
    }
    table
}

impl Session {
    fn group_path(&self, group: Id) -> String {
        let mut parts = Vec::new();
        let mut parent = self.folder(group);
        while let Some(folder) = parent {
            if folder.id == self.db.root() {
                break;
            }
            parts.push(folder.name.as_str());
            parent = folder.parent.and_then(|id| self.folder(id));
        }
        parts.reverse();
        if parts.is_empty() {
            "/".to_owned()
        } else {
            format!("/{}/", parts.join("/"))
        }
    }

    pub fn render(&self, target: &El, writable: bool) {
        self.writable.set(writable);
        let top = bar()
            .child(&link("返回文件", "vault:leave"))
            .child(&hint(if writable {
                "已解锁"
            } else {
                "已解锁 · 只读"
            }))
            .child(&button("上锁 · L", "vault:lock").style("margin-left", "auto"));
        target.push(&top);
        let parent = if self.query.is_some() && !matches!(self.page, Page::List | Page::Search) {
            self.selected().map_or(self.group, |entry| entry.group)
        } else {
            self.group
        };
        target.push(
            &el(
                "h2",
                &format!(
                    "Index of /{}{}",
                    self.path.trim_matches('/'),
                    self.group_path(parent)
                ),
            )
            .style("font-size", "1.25em")
            .style("overflow-wrap", "anywhere"),
        );
        if !matches!(self.page, Page::List) {
            target.push(&link("← 返回", "vault:back"));
        }
        if let Err(e) = self.body(target) {
            target.push(&el("p", &e));
        }
    }

    fn body(&self, target: &El) -> Result<(), String> {
        let writable = self.writable.get();
        let form = |action: &str| el("form", "").action(action).attr("autocomplete", "off");
        match self.page {
            Page::List => self.list(target),
            Page::Search => {
                let search = bar()
                    .child(&editable(
                        "vault-query",
                        "搜索标题、用户名或网址",
                        self.query.as_deref().unwrap_or_default(),
                    ))
                    .child(&submit("查找"));
                target.push(&form("vault:find").child(&search));
                focus("vault-query");
            }
            Page::Preview => {
                match self.rows.get(self.cursor).ok_or(MISSING)? {
                    Row::Group(group) => {
                        let subgroups = self
                            .groups
                            .iter()
                            .filter(|child| child.parent == Some(group.id))
                            .count();
                        target.push(&el(
                            "p",
                            &format!(
                                "{} · {} 个分组，{} 个条目",
                                group.name,
                                subgroups,
                                self.db.entries(group.id).len()
                            ),
                        ));
                    }
                    Row::Entry(_) => target.push(&fields_table(&self.fields()?, false)),
                }
                target.push(&button("打开", &format!("vault:open:{}", self.cursor)));
            }
            Page::Details(id) | Page::History(id, _) => {
                let item = self.selected()?;
                let history = self.db.revision_times(id).map_err(|e| e.to_string())?;
                let selected = if let Page::History(_, i) = self.page {
                    Some(i)
                } else {
                    None
                };
                if let Some(index) = selected {
                    target.push(&el("h3", &format!("历史版本 {}", index + 1)));
                }
                target.push(&fields_table(&self.fields()?, false));
                if writable {
                    let actions = bar();
                    if selected.is_some() {
                        if !item.trash {
                            actions.push(&button("恢复并保存此版本", "vault:save"));
                        }
                    } else {
                        if !item.trash {
                            actions.push(&button("编辑", "vault:edit"));
                        }
                        actions.push(&button(
                            if item.trash { "恢复…" } else { "移动…" },
                            "vault:move",
                        ));
                        actions.push(&button("删除…", "vault:delete"));
                    }
                    target.push(&actions);
                }
                if !history.is_empty() {
                    target.push(&divider());
                    target.push(&el("h3", "历史版本"));
                    let versions = bar();
                    for (i, &time) in history.iter().enumerate().rev() {
                        let date = js_sys::Date::new_0();
                        date.set_time(time as f64 * 1000.);
                        let date = if date.get_time().is_finite() {
                            date.to_iso_string().as_string().unwrap_or_default()
                        } else {
                            String::new()
                        };
                        let name = format!(
                            "#{} {}",
                            i + 1,
                            date.replace('T', " ").replace(".000Z", " UTC")
                        );
                        versions.push(&link(&name, &format!("vault:history:{i}")));
                    }
                    target.push(&versions);
                }
            }
            Page::Edit(id) if writable => {
                let fields = id
                    .map(|id| self.db.entry(id))
                    .transpose()
                    .map_err(|e| e.to_string())?
                    .unwrap_or_default();
                target.push(&el(
                    "h3",
                    if id.is_some() {
                        "编辑条目"
                    } else {
                        "新增条目"
                    },
                ));
                target.push(
                    &form("vault:save")
                        .child(&fields_table(&fields, true))
                        .child(&submit("保存")),
                );
                focus("vault-title");
            }
            Page::GroupName | Page::Rename if writable => {
                let value = if matches!(self.page, Page::Rename) {
                    &self.folder(self.group).ok_or(MISSING)?.name[..]
                } else {
                    ""
                };
                let group_name = bar()
                    .child(&editable("vault-name", "分组名称", value).attr("required", ""))
                    .child(&submit("保存"));
                target.push(&form("vault:save").child(&group_name));
                focus("vault-name");
            }
            Page::Move(id) if writable => {
                let item = self.selected()?;
                let dest = self
                    .db
                    .restore_destination(id)
                    .filter(|_| item.trash)
                    .unwrap_or(self.db.root());
                let select = el("select", "")
                    .id("vault-target")
                    .attr("aria-label", "目标分组")
                    .style("max-width", "100%")
                    .style("font", "inherit")
                    .style("padding", "6px");
                for group in self
                    .groups
                    .iter()
                    .filter(|g| !g.trash && g.id != item.group)
                {
                    let mut option = el("option", &self.group_path(group.id))
                        .attr("value", &group.id.to_string());
                    if group.id == dest {
                        option = option.attr("selected", "");
                    }
                    select.push(&option);
                }
                target.push(&el("p", &format!("选择「{}」的目标分组", item.title)));
                target.push(&form("vault:save").child(
                    &bar().child(&select).child(&submit(if item.trash {
                        "恢复"
                    } else {
                        "移动"
                    })),
                ));
            }
            Page::Delete(id, second) if writable => {
                let permanent = self.db.permanent_delete(id).map_err(|e| e.to_string())?;
                let (what, answer) = if second {
                    ("再次确认永久删除，无法从回收站恢复", "确认永久删除")
                } else if permanent && !self.selected()?.trash {
                    ("回收站已停用，将永久删除此条目及其历史记录", "继续删除")
                } else if permanent {
                    ("将永久删除此条目及其历史记录", "继续删除")
                } else {
                    ("将条目移入回收站", "移入回收站")
                };
                target.push(&el("p", &format!("{what}「{}」", self.selected()?.title)));
                target.push(
                    &bar()
                        .child(&button("取消", "vault:back"))
                        .child(&button(answer, "vault:delete").style("color", "#ac291a")),
                );
            }
            Page::DeleteGroup if writable => {
                target.push(&el("p", "确认删除此空分组？"));
                target.push(
                    &bar()
                        .child(&button("取消", "vault:back"))
                        .child(&button("删除分组", "vault:save")),
                );
            }
            _ => return Err("当前密码库只读。".into()),
        }
        Ok(())
    }

    fn selected(&self) -> Result<&super::Item, String> {
        match self.rows.get(self.cursor) {
            Some(Row::Entry(item)) => Ok(item),
            _ => Err(MISSING.into()),
        }
    }

    fn list(&self, target: &El) {
        let actions = bar();
        let current = self.folder(self.group);
        if self.query.is_some() || self.group != self.db.root() {
            actions.push(&link(
                if self.query.is_some() {
                    "退出搜索"
                } else {
                    "../"
                },
                "vault:back",
            ));
        }
        actions.push(&button("搜索 /", "vault:search"));
        if self.writable.get() && self.query.is_none() && current.is_some_and(|g| !g.trash) {
            actions.push(&button("新增条目", "vault:add"));
            actions.push(&button("新建分组", "vault:group"));
            if self.group != self.db.root() {
                actions.push(&button("重命名", "vault:rename"));
                if self.rows.is_empty() {
                    actions.push(&button("删除空分组", "vault:drop"));
                }
            }
        }
        target.push(&actions);
        if let Some(query) = &self.query {
            target.push(&el(
                "p",
                &format!("「{query}」· {} 个结果", self.rows.len()),
            ));
        }
        target.push(&divider());
        if self.rows.is_empty() {
            target.push(&hint(if self.query.is_some() {
                "未找到条目"
            } else {
                "空目录"
            }));
            return;
        }
        let first = self.cursor / PAGE_SIZE * PAGE_SIZE;
        for (index, row) in self.rows.iter().enumerate().skip(first).take(PAGE_SIZE) {
            let mut line = bar().style("padding", "6px").style("flex-wrap", "nowrap");
            if self.cursor == index {
                line = line
                    .id("vault-current")
                    .attr("aria-current", "true")
                    .style("background", "#eaf1ff");
            }
            let text = match row {
                Row::Group(g) => format!("{}/", g.name),
                Row::Entry(item) if item.title.is_empty() => "(未命名)".into(),
                Row::Entry(item) => item.title.clone(),
            };
            let title = item_button(&text, &format!("vault:open:{index}"))
                .style("overflow-wrap", "anywhere")
                .style("flex", "1 1 50%");
            if self.query.is_some()
                && let Row::Entry(item) = row
            {
                title.push(&hint(&self.group_path(item.group)).style("display", "block"));
            }
            line.push(&title);
            if let Row::Entry(item) = row {
                line.push(
                    &hint(&item.username)
                        .style("flex", "1 1 35%")
                        .style("overflow-wrap", "anywhere"),
                );
            }
            line.push(&link("预览", &format!("vault:preview:{index}")).style("font-size", "13px"));
            target.push(&line);
        }
        let pager = bar()
            .style("border-top", &format!("1px solid {LINE}"))
            .style("padding-top", "10px");
        if first > 0 {
            pager.push(&button("上一页", "vault:prev"));
        }
        if first + PAGE_SIZE < self.rows.len() {
            pager.push(&button("下一页", "vault:next"));
        }
        pager.push(&hint(&format!(
            "{}/{} · u 复制用户名 · p 复制密码",
            self.cursor + 1,
            self.rows.len()
        )));
        target.push(&pager);
        focus("vault-current");
    }
}
