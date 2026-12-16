//! An unlocked KDBX is a separate, in-memory navigation context. Only the
//! encrypted file's own path is visible outside this module.
mod view;

use super::dom::{doc, input, message, win};
use explorer_vault::{Fields, Group, Id, Item, Vault, generate_password};
use std::cell::Cell;
use wasm_bindgen::JsCast;
use wasm_bindgen_futures::{JsFuture, spawn_local};
use web_sys::{HtmlSelectElement, HtmlTextAreaElement};
use zeroize::Zeroizing;

pub enum Effect {
    Stay,
    Render,
    Leave,
    Lock,
    Save(Box<Vault>),
}

enum Row {
    Group(Group),
    Entry(Item),
}

impl Row {
    fn id(&self) -> Id {
        match self {
            Row::Group(g) => g.id,
            Row::Entry(e) => e.id,
        }
    }
}

#[derive(Clone, Copy)]
enum Page {
    List,
    Search,
    Preview,
    Details(Id),
    History(Id, usize),
    Edit(Option<Id>),
    GroupName,
    Rename,
    Move(Id),
    Delete(Id, bool),
    DeleteGroup,
}

pub struct Session {
    pub path: String,
    db: Vault,
    writable: Cell<bool>,
    groups: Vec<Group>,
    group: Id,
    rows: Vec<Row>,
    cursor: usize,
    query: Option<String>,
    page: Page,
    first_g: bool,
    // Navigation happens only after the outer view has verified the write.
    after_save: Option<(Id, Option<Id>)>,
}

const PAGE_SIZE: usize = 64;
type Action = Result<Effect, String>;
const MISSING: &str = "找不到条目或分组。";

fn clip(value: &str, success: &'static str) -> Action {
    if value.is_empty() {
        return Err("该字段为空，剪贴板未改动。".into());
    }
    let clipboard = win().navigator().clipboard();
    if clipboard.is_undefined() || clipboard.is_null() {
        return Err("当前环境不支持剪贴板。".into());
    }
    // Start the clipboard request synchronously while the gesture is active.
    let write = clipboard.write_text(value);
    spawn_local(async move {
        message(if JsFuture::from(write).await.is_ok() {
            success
        } else {
            "无法写入剪贴板，请检查浏览器权限。"
        });
    });
    Ok(Effect::Stay)
}

impl Session {
    pub fn new(path: String, db: Vault) -> Self {
        let group = db.root();
        let mut session = Self {
            path,
            groups: db.groups(),
            db,
            writable: Cell::new(false),
            group,
            rows: Vec::new(),
            cursor: 0,
            query: None,
            page: Page::List,
            first_g: false,
            after_save: None,
        };
        session.refresh(None);
        session
    }

    fn folder(&self, id: Id) -> Option<&Group> {
        self.groups.iter().find(|g| g.id == id)
    }

    fn refresh(&mut self, selected: Option<Id>) {
        self.rows = if let Some(query) = &self.query {
            self.db.search(query).into_iter().map(Row::Entry).collect()
        } else {
            self.groups
                .iter()
                .filter(|g| g.parent == Some(self.group))
                .cloned()
                .map(Row::Group)
                .chain(self.db.entries(self.group).into_iter().map(Row::Entry))
                .collect()
        };
        self.cursor = selected
            .and_then(|id| self.rows.iter().position(|row| row.id() == id))
            .unwrap_or_default();
        self.page = Page::List;
    }

    fn enter(&mut self, group: Id, selected: Option<Id>) {
        self.group = group;
        self.query = None;
        self.refresh(selected);
    }

    pub fn saved(&mut self, db: Vault) {
        self.db = db;
        self.groups = self.db.groups();
        let (group, target) = self.after_save.take().unwrap_or((self.group, None));
        self.enter(group, target);
    }

    fn back(&mut self) -> Effect {
        self.page = match self.page {
            Page::List if self.query.is_some() => {
                self.enter(self.group, self.rows.get(self.cursor).map(Row::id));
                Page::List
            }
            Page::List => {
                let Some(parent) = self.folder(self.group).and_then(|g| g.parent) else {
                    return Effect::Leave;
                };
                self.enter(parent, Some(self.group));
                Page::List
            }
            Page::History(id, _) | Page::Edit(Some(id)) | Page::Move(id) | Page::Delete(id, _) => {
                Page::Details(id)
            }
            _ => Page::List,
        };
        Effect::Render
    }

    fn fields(&self) -> Result<Fields, String> {
        match self.page {
            Page::History(id, index) => self.db.revision(id, index).map(|r| r.fields),
            Page::Edit(id) if self.writable.get() => return self.draft(id),
            Page::Details(id) => self.db.entry(id),
            Page::List | Page::Preview => match self.rows.get(self.cursor) {
                Some(Row::Entry(item)) => self.db.entry(item.id),
                _ => return Err("请先选择密码条目。".into()),
            },
            _ => return Err("请先选择密码条目。".into()),
        }
        .map_err(|e| e.to_string())
    }

    fn draft(&self, id: Option<Id>) -> Result<Fields, String> {
        let notes = doc()
            .get_element_by_id("vault-notes")
            .and_then(|el| el.dyn_into::<HtmlTextAreaElement>().ok())
            .ok_or(MISSING)?;
        let mut draft = Fields {
            title: input("vault-title")?.value(),
            username: input("vault-user")?.value(),
            password: input("vault-password")?.value(),
            url: input("vault-url")?.value(),
            notes: notes.value(),
        };
        // Browser inputs discard line breaks and textarea returns LF. Editing
        // another field must not rewrite an imported password or its notes.
        if let Some(id) = id {
            let old = self.db.entry(id).map_err(|e| e.to_string())?;
            for (input, original) in [
                (&mut draft.title, &old.title),
                (&mut draft.username, &old.username),
                (&mut draft.password, &old.password),
                (&mut draft.url, &old.url),
            ] {
                if original.contains(['\r', '\n'])
                    && original
                        .chars()
                        .filter(|&c| !matches!(c, '\r' | '\n'))
                        .eq(input.chars())
                {
                    input.clone_from(original);
                }
            }
            if old.notes.contains('\r')
                && old.notes.replace("\r\n", "\n").replace('\r', "\n") == draft.notes
            {
                draft.notes.clone_from(&old.notes);
            }
        }
        Ok(draft)
    }

    fn jump(&mut self, index: usize) -> Effect {
        self.cursor = index.min(self.rows.len().saturating_sub(1));
        Effect::Render
    }

    fn open(&mut self) -> Effect {
        match self.rows.get(self.cursor) {
            Some(Row::Group(group)) => self.enter(group.id, None),
            Some(Row::Entry(item)) => self.page = Page::Details(item.id),
            None => return Effect::Stay,
        }
        Effect::Render
    }

    pub fn key(&mut self, key: &str) -> Action {
        let gg = self.first_g && key == "g";
        self.first_g = key == "g" && !gg;
        if matches!(key, "Escape" | "h" | "Backspace" | "ArrowLeft") {
            return Ok(self.back());
        }
        if key == "L" {
            return Ok(Effect::Lock);
        }
        if matches!(
            self.page,
            Page::List | Page::Preview | Page::Details(_) | Page::History(..)
        ) {
            match key {
                "u" => return self.action("vault:user"),
                "p" => return self.action("vault:password"),
                _ => {}
            }
        }
        Ok(match self.page {
            Page::List => match key {
                "j" | "ArrowDown" => self.jump(self.cursor + 1),
                "k" | "ArrowUp" => self.jump(self.cursor.saturating_sub(1)),
                "G" | "End" => self.jump(self.rows.len()),
                "Home" => self.jump(0),
                "g" if gg => self.jump(0),
                "l" | "Enter" | "ArrowRight" => self.open(),
                "/" => self.show(Page::Search),
                " " if !self.rows.is_empty() => self.show(Page::Preview),
                _ => Effect::Stay,
            },
            Page::Preview => match key {
                " " => self.back(),
                "l" | "Enter" | "ArrowRight" => self.open(),
                _ => Effect::Stay,
            },
            _ => Effect::Stay,
        })
    }

    fn show(&mut self, page: Page) -> Effect {
        self.page = page;
        Effect::Render
    }

    pub fn action(&mut self, action: &str) -> Action {
        let op = action.strip_prefix("vault:").ok_or(MISSING)?;
        let (op, arg) = op.split_once(':').unwrap_or((op, ""));
        match op {
            "lock" => return Ok(Effect::Lock),
            "leave" => {
                // Keep the mounted directory and cursor, never a pending deletion.
                if matches!(self.page, Page::Delete(..) | Page::DeleteGroup) {
                    self.page = Page::List;
                    self.after_save = None;
                }
                return Ok(Effect::Leave);
            }
            "back" => return Ok(self.back()),
            "search" => return Ok(self.show(Page::Search)),
            "find" => {
                let text = input("vault-query")?.value();
                self.query = (!text.trim().is_empty()).then_some(text);
                self.refresh(None);
                return Ok(Effect::Render);
            }
            "next" => return Ok(self.jump(self.cursor + PAGE_SIZE)),
            "prev" => return Ok(self.jump(self.cursor.saturating_sub(PAGE_SIZE))),
            "open" | "preview" => {
                let idx = arg.parse::<usize>().map_err(|_| MISSING)?;
                self.rows.get(idx).ok_or(MISSING)?;
                self.cursor = idx;
                return Ok(if op == "open" {
                    self.open()
                } else {
                    self.show(Page::Preview)
                });
            }
            "user" | "password" => {
                let fields = self.fields()?;
                return match (op, self.page) {
                    ("user", Page::History(..)) => {
                        clip(&fields.username, "已复制历史版本的用户名。")
                    }
                    (_, Page::History(..)) => clip(&fields.password, "已复制历史版本的密码。"),
                    ("user", _) => clip(&fields.username, "已复制用户名。"),
                    _ => clip(&fields.password, "已复制密码。"),
                };
            }
            "reveal" => {
                let field = input("vault-password")?;
                let reveal = field.type_() == "password";
                if !matches!(self.page, Page::Edit(_)) {
                    if reveal {
                        field.set_value(&self.fields()?.password);
                    } else {
                        field.set_value("");
                    }
                }
                field.set_type(if reveal { "text" } else { "password" });
                if let Some(button) = doc().get_element_by_id("vault-reveal") {
                    button.set_text_content(Some(if reveal { "隐藏" } else { "显示" }));
                }
                return Ok(Effect::Stay);
            }
            "history" => {
                let Some(Row::Entry(item)) = self.rows.get(self.cursor) else {
                    return Err(MISSING.into());
                };
                let id = item.id;
                let index = arg.parse().map_err(|_| MISSING)?;
                self.db.revision(id, index).map_err(|e| e.to_string())?;
                return Ok(self.show(Page::History(id, index)));
            }
            _ => {}
        }
        if !self.writable.get() {
            return Err("当前密码库只读。".into());
        }
        match (op, self.page) {
            ("add", Page::List) => Ok(self.show(Page::Edit(None))),
            ("group", Page::List) => Ok(self.show(Page::GroupName)),
            ("rename", Page::List) => Ok(self.show(Page::Rename)),
            ("drop", Page::List) => Ok(self.show(Page::DeleteGroup)),
            ("edit", Page::Details(id)) => Ok(self.show(Page::Edit(Some(id)))),
            ("move", Page::Details(id)) => Ok(self.show(Page::Move(id))),
            ("delete", Page::Details(id)) => Ok(self.show(Page::Delete(id, false))),
            ("delete", Page::Delete(id, false))
                if self.db.permanent_delete(id).map_err(|e| e.to_string())? =>
            {
                Ok(self.show(Page::Delete(id, true)))
            }
            ("generate", Page::Edit(_)) => {
                let password = Zeroizing::new(generate_password().map_err(|e| e.to_string())?);
                let field = input("vault-password")?;
                field.set_type("password");
                field.set_value(&password);
                if let Some(button) = doc().get_element_by_id("vault-reveal") {
                    button.set_text_content(Some("显示"));
                }
                message("已生成 16 位密码，保存后生效。");
                Ok(Effect::Stay)
            }
            ("save", _) | ("delete", Page::Delete(..)) => self.save().map_err(|e| e.to_string()),
            _ => Err(MISSING.into()),
        }
    }

    fn save(&mut self) -> Result<Effect, Box<dyn std::error::Error>> {
        let now = (js_sys::Date::now() / 1000.) as i64;
        let mut db = Box::new(self.db.clone());
        let mut group = self.group;
        let mut selected = None;
        if let Some(Row::Entry(e)) = self.rows.get(self.cursor)
            && !matches!(
                self.page,
                Page::Edit(None) | Page::GroupName | Page::Rename | Page::DeleteGroup
            )
        {
            group = e.group;
        }
        match self.page {
            Page::Edit(id) => {
                let draft = self.draft(id)?;
                selected = Some(if let Some(id) = id {
                    db.edit_entry(id, &draft, now)?;
                    id
                } else {
                    db.add_entry(group, &draft, now)?
                });
            }
            Page::History(id, index) => {
                db.restore_history(id, index, now)?;
                selected = Some(id);
            }
            Page::GroupName => {
                selected = Some(db.add_group(group, &input("vault-name")?.value(), now)?)
            }
            Page::Rename => db.rename_group(group, &input("vault-name")?.value(), now)?,
            Page::DeleteGroup => {
                db.delete_group(group, now)?;
                group = self.folder(group).and_then(|g| g.parent).ok_or(MISSING)?;
            }
            Page::Delete(id, confirmed) => db.delete_entry(id, confirmed, now)?,
            Page::Move(id) => {
                let dest = doc()
                    .get_element_by_id("vault-target")
                    .and_then(|el| el.dyn_into::<HtmlSelectElement>().ok())
                    .ok_or(MISSING)?
                    .value()
                    .parse()
                    .map_err(|_| MISSING)?;
                if self.folder(group).is_some_and(|g| g.trash) {
                    db.restore_entry(id, Some(dest), now)?;
                } else {
                    db.move_entry(id, dest, now)?;
                }
                group = dest;
                selected = Some(id);
            }
            _ => return Err(MISSING.into()),
        }
        self.after_save = Some((group, selected));
        Ok(Effect::Save(db))
    }
}
