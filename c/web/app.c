#include "app.h"
#include "vault_ui.h"
#include "store.h"
#include "worker.h"
#include <emscripten.h>
#include <emscripten/html5.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum Mode mode;
Js main_area, notice;
int session;
static Js file_input, folder_input, viewport, content, root, handles;
static Item *items;
Item *item_at(size_t index) { return items+index; }
static size_t count, capacity, *visible, total, selected, directory;
static int order, direction = 1;
static char *filter;
static bool loading, busy;
static bool navigated, preview;
static Js popup;
static void open_as(size_t index, bool transient);
static Js worker, cached;
static bool paused;
static double next_update, cached_until;
static size_t cached_index;
static void request(int kind);
static void index_action(Js event, int kind);
#define ROOT SIZE_MAX
#define HEIGHT 35
static const char *dir_path(void) { return directory == ROOT ? "" : items[directory].row.path; }
static const char *basename_of(const char *p) { const char *s = strrchr(p, '/'); return s ? s+1 : p; }

void message(const char *s)
{
    if (notice) set(notice, "textContent", str(s));
    else worker_error(s);
}
void clear(Js el) { call(el, "replaceChildren"); }
void px(Js el, const char *prop, double value)
{
    char buf[48];
    snprintf(buf, sizeof buf, "%.2fpx", value);
    style(el, prop, buf);
}
Js bar(Js parent)
{
    Js el = element(parent, "div", NULL);
    style(el, "display", "flex");
    style(el, "alignItems", "center");
    style(el, "gap", "12px");
    style(el, "flexWrap", "wrap");
    return el;
}
Js button(Js parent, const char *label, Handler action, int id)
{
    Js b = element(parent, "button", label);
    style(b, "font", "inherit");
    style(b, "background", "transparent");
    style(b, "padding", "4px 0");
    style(b, "border", "0");
    style(b, "cursor", "pointer");
    style(b, "color", "#183c77");
    style(b, "textAlign", "left");
    listen(b, "click", action, id);
    return b;
}

static void reset(void)
{
    ++session;
    if (popup) { call(popup,"close"); drop(popup); popup=0; }
    vault_lock();
    close_reader();
    state_close();
    if (worker) { call(worker, "terminate"); drop(worker); worker = 0; }
    drop(cached); cached = 0;
    paused = false; next_update = 0;
    navigated = false;
    order = 0;
    direction = 1;
    for (size_t i = 0; i < count; ++i) {
        free((void *)items[i].row.path);
        free(items[i].marks);
        free(items[i].title); free(items[i].author);
        drop(items[i].handle);
    }
    free(items); free(visible); free(filter);
    items = NULL; visible = NULL; filter = NULL;
    count = capacity = total = selected = 0;
    directory = ROOT;
    drop(root); root = 0;
    drop(handles); handles = keep(create("Map"));
    drop(viewport); drop(content); viewport = content = 0;
    busy = loading = false;
    mode = HOME;
    clear(main_area);
    message("");
}

static size_t lookup(const char *path)
{
    Js id = call(handles, "get", str(path));
    return id == UNDEFINED ? ROOT : (size_t)number(id);
}

static bool append(const char *path, Js handle, bool folder)
{
    if (!valid_path(path)) return true;
    if (count == capacity) {
        size_t cap = capacity ? capacity * 2 : 256;
        Item *next = realloc(items, cap * sizeof *items);
        if (!next) return false;
        items = next;
        size_t *indices = realloc(visible, cap * sizeof *visible);
        if (!indices) return false;
        visible = indices;
        capacity = cap;
    }
    char *copy = strdup(path);
    if (!copy) return false;
    FileRow row = {copy, folder, -1, 0};
    if (!folder && truth(handle) && !truth(get(handle, "kind"))) {
        row.size = number(get(handle, "size"));
        row.modified = number(get(handle, "lastModified"));
    }
    items[count] = (Item){.row=row, .handle=keep(handle), .zoom=1};
    if (!folder && reader_format(copy)) state_restore(&items[count]);
    call(handles, "set", str(path), num(count));
    ++count;
    return true;
}

static int compare(const void *x, const void *y)
{
    FileRow a = items[*(const size_t *)x].row, b = items[*(const size_t *)y].row;
    if (a.folder != b.folder) return b.folder-a.folder;
    if (order == 1 && a.modified != b.modified) return direction*(a.modified > b.modified ? -1 : 1);
    if (order == 2 && a.size != b.size) return direction*(a.size > b.size ? -1 : 1);
    return direction * strcmp(a.path, b.path);
}

static unsigned query_id;
static size_t cursor;
static void paint(Js,int);
static void scan_matches(void *context)
{
    if ((uintptr_t)context!=query_id || mode!=LIST || !filter || !*filter) return;
    size_t mark=scope(), old=total;
    size_t limit=cursor+8192;
    if (limit>count) limit=count;
    while (cursor<limit) {
        Item *it=items+cursor;
        if (fuzzy(it->row.path,filter) || (it->title && fuzzy(it->title,filter)) ||
            (it->author && fuzzy(it->author,filter))) visible[total++]=cursor;
        ++cursor;
    }
    if (cursor<count) emscripten_async_call(scan_matches,context,0);
    else if (total) {
        size_t active=visible[selected];
        qsort(visible,total,sizeof *visible,compare);
        for (size_t i=0;i<total;i++) if (visible[i]==active) { selected=i; break; }
    }
    if (limit>8192 && (old!=total || cursor==count)) paint(0,0);
    unwind(mark);
}
static void rebuild(void)
{
    const char *dir = dir_path();
    size_t len = strlen(dir);
    total = 0;
    ++query_id;
    if (filter && *filter) {
        selected=cursor=0;
        scan_matches((void *)(uintptr_t)query_id);
        return;
    }
    for (size_t i = 0; i < count; ++i) {
        const char *p = items[i].row.path;
        if (len && (strncmp(p, dir, len) || p[len] != '/')) continue;
        if (strchr(p + (len ? len+1 : 0), '/')) continue;
        visible[total++] = i;
    }
    if (total) qsort(visible, total, sizeof *visible, compare);
    if (selected >= total) selected = total ? total-1 : 0;
}

static void pick_row(Js event, int id)
{
    (void)event;
    if (mode != LIST || (size_t)id >= total) return;
    selected = id;
    open_item(visible[id]);
}
static unsigned gesture;
static size_t held;
static void long_press(void *arg)
{
    if (mode!=LIST || (uintptr_t)arg!=gesture || held>=count) return;
    size_t mark=scope();
    open_as(held,true);
    unwind(mark);
}
static void touch_row(Js event,int id)
{
    ++gesture;
    if (id<0 || (size_t)id>=total || strcmp(string(get(event,"pointerType")),"touch")) return;
    selected=id;
    held=visible[id];
    emscripten_async_call(long_press,(void *)(uintptr_t)gesture,500);
}
static void no_menu(Js event,int id)
{
    (void)id;
    if (!strcmp(string(get(event,"pointerType")),"touch")) call(event,"preventDefault");
}
static void paint(Js event, int unused)
{
    (void)event; (void)unused;
    if (mode != LIST) return;
    double y = number(get(viewport, "scrollTop"));
    int first = (int)(y/HEIGHT)-5;
    if (first < 0) first = 0;
    int end = first + (int)(number(get(viewport, "clientHeight"))/HEIGHT) + 12;
    bool narrow = number(get(viewport, "clientWidth")) < 660;
    clear(content);
    px(content, "height", total*HEIGHT);
    Js frag = call(global("document"), "createDocumentFragment");
    for (int i = first; i < end && (size_t)i < total; ++i) {
        size_t mark = scope();
        const FileRow *r = &items[visible[i]].row;
        Js row = bar(frag);
        style(row, "position", "absolute");
        style(row, "width", "100%");
        style(row, "flexWrap", "nowrap");
        px(row, "top", i*HEIGHT); px(row, "height", HEIGHT);
        if ((size_t)i == selected) style(row, "background", "#eaf1ff");
        const char *name = filter && *filter ? r->path : basename_of(r->path);
        Js link = button(row, name, pick_row, i);
        listen(link,"pointerdown",touch_row,i);
        listen(link,"contextmenu",no_menu,0);
        if (r->folder) call(link, "append", str("/"));
        style(link, "fontWeight", r->folder ? "600" : "400");
        style(link, "flex", "1"); style(link, "overflow", "hidden");
        style(link, "whiteSpace", "nowrap"); style(link, "textOverflow", "ellipsis");
        attr(link, "title", r->path);
        if (!narrow) {
            char date[40] = "-", size[48] = "-";
            if (r->modified) {
                time_t t = r->modified/1000;
                struct tm *tm = localtime(&t);
                if (tm) strftime(date, sizeof date, "%Y-%m-%d %H:%M", tm);
            }
            if (!r->folder && r->size >= 0) {
                double n = r->size;
                int unit = 0;
                while (n >= 1024 && unit < 4) { n /= 1024; ++unit; }
                snprintf(size, sizeof size, "%.1f %s", n, ((const char *[]){"B","KiB","MiB","GiB","TiB"})[unit]);
            }
            px(element(row, "span", date), "width", 186);
            Js last = element(row, "span", size);
            px(last, "width", 110); style(last, "textAlign", "right");
        }
        unwind(mark);
    }
    call(content, "appendChild", frag);
}

static void reveal(void)
{
    double top = number(get(viewport, "scrollTop")), h = number(get(viewport, "clientHeight"));
    if (selected*HEIGHT < top) set(viewport, "scrollTop", num(selected*HEIGHT));
    else if ((selected+1)*HEIGHT > top) set(viewport, "scrollTop", num((selected+1)*HEIGHT-h));
    paint(0,0);
}

static void sort(Js event, int id)
{
    (void)event;
    direction = id == order ? -direction : 1;
    order = id; selected = 0;
    show_list();
    state_position(dir_path(), total ? items[visible[selected]].row.path : "", order, direction);
}
static void home(Js event, int id);
static void up(Js event, int id)
{
    (void)event; (void)id;
    if (filter) { free(filter); filter = NULL; selected = 0; show_list(); return; }
    if (directory == ROOT) { home(0,0); return; }
    const char *p = dir_path();
    const char *slash = strrchr(p, '/');
    char *parent = slash ? strndup(p, slash-p) : NULL;
    size_t previous = directory;
    directory = parent ? lookup(parent) : ROOT;
    free(parent);
    show_list();
    for (size_t i = 0; i < total; ++i) if (visible[i] == previous) { selected = i; break; }
    reveal();
    state_position(dir_path(), total ? items[visible[selected]].row.path : "", order, direction);
}

static void search_input(Js event, int id)
{
    (void)id;
    free(filter);
    filter = strdup(string(get(get(event, "target"), "value")));
    selected = 0;
    rebuild(); reveal();
}
static void search(Js event, int id)
{
    (void)event; (void)id;
    if (!filter) filter = strdup("");
    show_list();
}

void show_list(void)
{
    ++gesture;
    size_t restore = (mode==READING || mode==PREVIEW || mode==VAULT) && total ? visible[selected] : ROOT;
    mode = LIST;
    clear(main_area);
    rebuild();
    if (restore!=ROOT) for (size_t i=0;i<total;i++) if (visible[i]==restore) { selected=i; break; }
    Js heading = element(main_area, "h1", "Index of /");
    style(heading, "overflowWrap", "anywhere");
    style(heading, "fontSize", "clamp(23px, 4vw, 34px)");
    if (root) call(heading, "append", get(root, "name"), str("/"));
    if (directory != ROOT) call(heading, "append", str(dir_path()), str("/"));
    Js tools = bar(main_area);
    Js settings=element(tools,"details",NULL);
    element(settings,"summary","选项");
    button(settings,browser_pdf()?"PDF · 浏览器":"PDF · 内置阅读器",toggle_pdf,0);
    element(settings,"div","j / k 移动 · h 返回 · l 打开 · gg / G 首尾 · 空格或长按预览");
    element(settings,"div","阅读时 t 目录 · / 搜索 · b 添加书签 · B 书签列表");
    if (root) {
        if (loading) {
            button(tools, paused ? "继续索引" : "暂停索引", index_action, paused ? RESUME : PAUSE);
            button(tools, "取消索引", index_action, CANCEL);
        } else button(tools, "重新扫描", index_action, OPEN);
    }
    button(tools, filter ? "关闭搜索" : directory == ROOT ? "返回首页" : "../", up, 0);
    if (filter) {
        Js input = element(tools, "input", NULL);
        attr(input, "placeholder", "搜索路径、书名或作者");
        set(input, "value", str(filter));
        listen(input, "input", search_input, 0);
        call(input, "focus");
    } else button(tools, "搜索 /", search, 0);
    Js head = bar(main_area);
    style(head, "borderBottom", "1px solid #bbc7d9");
    style(button(head, "Name", sort, 0), "flex", "1");
    if (number(get(main_area, "clientWidth")) >= 660) {
        px(button(head, "Last modified", sort, 1), "width", 186);
        px(button(head, "Size", sort, 2), "width", 110);
    }
    drop(viewport); drop(content);
    viewport = keep(element(main_area, "div", NULL));
    style(viewport, "height", "max(220px, 58vh)");
    style(viewport, "overflowY", "auto");
    content = keep(element(viewport, "div", NULL));
    style(content, "position", "relative");
    listen(viewport, "scroll", paint, 0);
    px(content, "height", total*HEIGHT);
    reveal();
    if (!total && !loading && !filter) element(content, "p", "空目录");
}

static void revoke(void *context)
{
    size_t mark=scope();
    Js url=(uintptr_t)context;
    call(global("URL"),"revokeObjectURL",url);
    drop(url);
    unwind(mark);
}
static void loaded(Js result, bool failed, void *context)
{
    if ((int)(intptr_t)context != session) return;
    busy = false;
    if (popup) {
        if (failed) call(popup,"close");
        else if (!truth(get(popup,"closed"))) {
            Js parts=create("Array"), opts=object();
            call(parts,"push",result); set(opts,"type",str("application/pdf"));
            Js url=call(global("URL"),"createObjectURL",create("Blob",parts,opts));
            set(popup,"location",url);
            emscripten_async_call(revoke,(void *)(uintptr_t)keep(url),60000);
        }
        drop(popup); popup=0;
        if (!failed) { message(""); return; }
    }
    if (failed) { message("无法读取文件。请检查权限后重试。"); return; }
    size_t i = (size_t)number(get(handles, "opening"));
    if (i >= count) return;
    message("");
    if (vault_path(items[i].row.path)) unlock_screen(i, result, root);
    else read_item(i, result, preview);
}

static void got_file(Js result, bool failed, void *context)
{
    if ((int)(intptr_t)context != session) return;
    if (failed) { loaded(result, true, context); return; }
    then(call(result, "arrayBuffer"), loaded, context);
}

static void resolved(Js handle, bool failed, void *ticket)
{
    if ((int)(intptr_t)ticket != session) return;
    if (failed) { loaded(handle, true, ticket); return; }
    size_t index = (size_t)number(get(handles, "opening"));
    items[index].handle = keep(handle);
    then(call(handle,"getFile"), got_file, ticket);
}

static void dismiss(Js e,int id)
{
    (void)e; (void)id; show_list();
}
void open_item(size_t index) { open_as(index,false); }
static void open_as(size_t index,bool transient)
{
    if (index >= count || busy) return;
    navigated = true;
    preview=transient;
    Item *it = &items[index];
    const char *format=reader_format(it->row.path);
    if (preview && (!format || it->row.folder)) {
        mode=PREVIEW; clear(main_area);
        button(main_area,"退出预览",dismiss,0);
        element(main_area,"h2",it->row.path);
        if (it->row.folder) element(main_area,"p","目录");
        else {
            char info[96];
            snprintf(info,sizeof info,"%lld B",(long long)it->row.size);
            element(main_area,"p",it->row.size<0?"大小未知":info);
        }
        return;
    }
    if (!preview && !it->row.folder && format && !strcmp(format,"pdf") && browser_pdf()) {
        Js tab=call(global("window"),"open",str("about:blank"),str("_blank"));
        if (!truth(tab)) { message("请允许打开 PDF 窗口"); return; }
        set(tab,"opener",NIL);
        popup=keep(tab);
    }
    state_position(dir_path(), it->row.path, order, direction);
    if (it->row.folder) {
        directory = index;
        request(PRIORITY);
        selected = 0;
        free(filter); filter = NULL;
        const char *preferred = state_selection(dir_path(), &order, &direction);
        show_list();
        for (size_t i = 0; i < total; ++i)
            if (!strcmp(items[visible[i]].row.path, preferred)) { selected = i; break; }
        reveal();
        state_position(dir_path(), total ? items[visible[selected]].row.path : "", order, direction);
    } else if (reader_format(it->row.path) || vault_path(it->row.path)) {
        if (vault_path(it->row.path) && vault_resume(index)) return;
        busy = true;
        message("正在打开…");
        set(handles, "opening", num(index));
        void *ticket = (void *)(intptr_t)session;
        if (loading && cached && cached_index == index && emscripten_get_now() < cached_until)
            loaded(cached, false, ticket);
        else if (!truth(it->handle)) resolve_path(root,it->row.path,false,resolved,ticket);
        else if (truth(get(it->handle, "getFile"))) then(call(it->handle, "getFile"), got_file, ticket);
        else got_file(it->handle, false, ticket);
    } else message("暂不支持此文件格式。");
}

static void list_done(void)
{
    loading = false;
    drop(cached); cached = 0;
    if (mode == LIST || mode == HOME) {
        if (!navigated && root) {
            size_t dir = lookup(state_directory());
            if (dir != ROOT && items[dir].row.folder) directory = dir;
            const char *preferred = state_selection(dir_path(), &order, &direction);
            rebuild();
            for (size_t i = 0; i < total; ++i)
                if (!strcmp(items[visible[i]].row.path, preferred)) { selected = i; break; }
        }
        show_list();
    }
#ifdef SMOKE
    smoke_list(count);
#endif
}

void choose_files(Js files)
{
    reset();
    int n = number(get(files, "length"));
    Js reserved = create("Set");
    for (int i = 0; i < n; ++i) {
        size_t mark = scope();
        Js file = call(files, "item", num(i));
        Js path = get(file, "webkitRelativePath");
        call(reserved, "add", truth(path) ? path : get(file, "name"));
        unwind(mark);
    }
    for (int i = 0; i < n; ++i) {
        size_t mark = scope();
        Js file = call(files, "item", num(i));
        Js rel = get(file, "webkitRelativePath");
        const char *path = string(truth(rel) ? rel : get(file, "name"));
        if (valid_path(path)) {
            char *copy = strdup(path);
            if (!copy) { message("内存不足"); break; }
            for (char *p = copy; *p; ++p) if (*p == '/') {
                *p = 0;
                if (lookup(copy) == ROOT && !append(copy, 0, true)) message("内存不足");
                *p = '/';
            }
            const char *ext = strrchr(basename_of(path), '.');
            if (!ext || ext == basename_of(path)) ext = path+strlen(path);
            char *alias = NULL;
            for (int j = 2; lookup(alias ? alias : copy) != ROOT ||
                    (alias && truth(call(reserved, "has", str(alias)))); ++j) {
                sqlite3_free(alias);
                alias = sqlite3_mprintf("%.*s (%d)%s", (int)(ext-path), path, j, ext);
                if (!alias) break;
            }
            if (!append(alias ? alias : copy, file, false)) message("内存不足");
            sqlite3_free(alias);
            free(copy);
        }
        unwind(mark);
    }
    list_done();
}

static void request(int kind)
{
    if (!worker) return;
    Js packet = object();
    set(packet, "kind", num(kind));
    if (kind == OPEN) {
        set(packet, "root", root);
#ifdef SMOKE
        static bool first=true;
        set(packet,"interrupt",first ? YES:NO);
        first=false;
#endif
    }
    if (kind == PRIORITY) set(packet, "path", str(dir_path()));
    call(worker, "postMessage", packet);
}
static void index_action(Js event, int kind)
{
    (void)event;
    if (kind == OPEN) {
        Js dir = root;
        if (dir) choose_directory(dir);
        return;
    }
    request(kind);
    if (kind == RESUME) { paused = false; show_list(); }
}
static void worker_failed(Js event, int ticket)
{
    (void)event;
    if (ticket != session) return;
    message("后台索引启动失败，请重新扫描。");
    loading = false;
    if (mode == LIST) show_list();
}

static void refresh_rows(void)
{
    if (mode != LIST) return;
    size_t old = total ? visible[selected] : ROOT;
    rebuild();
    if (old != ROOT)
        for (size_t i = 0; i < total; ++i) if (visible[i] == old) { selected = i; break; }
    paint(0, 0);
}

static void worker_reply(Js event, int ticket)
{
    if (ticket != session) return;
    Js reply = get(event, "data");
    int kind = number(get(reply, "kind"));
    if (kind == READY) request(OPEN);
    else if (kind == ERROR_NOTICE) message(string(get(reply, "text")));
    else if (kind == DONE || kind == CANCELLED) {
        if (kind == CANCELLED) message("已取消索引");
        list_done();
    } else if (kind == PAUSED) {
        paused = true;
        if (mode == LIST) show_list();
    } else if (kind == LIST_NAMES || kind == ATTRS || kind == CHECKPOINT) {
        Js rows = get(reply, "items");
#ifdef SMOKE
        if (kind==CHECKPOINT && number(get(rows,"length"))) smoke_checkpoint();
#endif
        int n = number(get(rows, "length"));
        for (int i = 0; i < n; ++i) {
            size_t mark = scope();
            Js row = call(rows, "at", num(i));
            const char *path = string(get(row, "path"));
            if (kind != ATTRS && lookup(path)==ROOT) {
                if (!append(path, get(row, "handle"), truth(get(row,"folder")))) {
                    message("目录过大，内存不足。");
                    request(CANCEL);
                }
            }
            if (kind != LIST_NAMES) {
                size_t index = lookup(path);
                if (index != ROOT) {
                    items[index].row.size = number(get(row,"size"));
                    items[index].row.modified = number(get(row,"modified"));
                    if (kind==CHECKPOINT && book_path(path)) {
                        items[index].title=strdup(string(get(row,"title")));
                        items[index].author=strdup(string(get(row,"author")));
                    }
                }
            }
            unwind(mark);
        }
#ifdef SMOKE
        if (mode==LIST && kind==LIST_NAMES) smoke_progress(count);
#endif
        double now = emscripten_get_now();
        if (mode == LIST && now > next_update) {
            refresh_rows();
            next_update = now+180;
        }
    } else if (kind == META) {
        size_t index = lookup(string(get(reply, "path")));
        if (index == ROOT || !book_path(items[index].row.path)) return;
        Item *it = items+index;
        free(it->title); free(it->author);
        it->title = strdup(string(get(reply,"title")));
        it->author = strdup(string(get(reply,"author")));
        Js bytes = get(reply, "bytes");
        if (truth(bytes)) {
            drop(cached);
            cached = keep(bytes);
            cached_index = index;
            cached_until = emscripten_get_now()+30000;
        }
    }
}

void choose_directory(Js handle)
{
    keep(handle);
    reset();
    root = handle;
    loading = true;
    state_open(root);
}
void start_listing(void)
{
    show_list();
    worker = keep(create("Worker", str("./app.js")));
    listen(worker, "message", worker_reply, session);
    listen(worker, "error", worker_failed, session);
}
static void picked(Js result, bool failed, void *context)
{
    (void)context;
    if (!failed) choose_directory(result);
    else if (truth(result) && strcmp(string(get(result, "name")), "AbortError"))
        message("无法授权目录，可以尝试只读方式。");
}
static void select_files(Js event, int id)
{
    (void)id;
    Js input = get(event, "target");
    choose_files(get(input, "files"));
    set(input, "value", str(""));
}
static void pick(Js event, int id)
{
    (void)event;
    if (id == 1) call(file_input, "click");
    else if (id == 2) call(folder_input, "click");
    else {
        Js options = object();
        set(options, "mode", str("readwrite"));
        then(call(global("window"), "showDirectoryPicker", options), picked, NULL);
    }
}

static Js offline;
static void cache_ready(Js result, bool failed, void *context)
{
    (void)result; (void)context;
    set(offline,"textContent",str(failed ? "离线缓存不可用" : "离线缓存就绪"));
}
static void registered(Js result, bool failed, void *context)
{
    if (failed) cache_ready(result,true,context);
    else then(get(get(global("navigator"),"serviceWorker"),"ready"),cache_ready,NULL);
}

static void home(Js event, int id)
{
    (void)event; (void)id;
    reset();
    element(main_area, "h1", "Index of /");
    bool native = truth(global("showDirectoryPicker"));
    button(bar(main_area), "[DIR]   打开本地目录…", pick, native ? 0 : 2);
    button(bar(main_area), "[FILE]  打开文件…   只读", pick, 1);
    if (native) button(bar(main_area), "以只读方式选择目录", pick, 2);
    element(main_area, "p", "文件只在本机处理。只读模式下，阅读进度仅在本次打开期间保留。");
}

static bool key_action(const char *key)
{
    static bool g;
    Js active = get(global("document"), "activeElement");
    const char *tag = string(get(active, "tagName"));
    if (mode==PREVIEW) {
        if (!strcmp(key,"Escape") || !strcmp(key,"h") || !strcmp(key," ")) show_list();
        return true;
    }
    if (mode == VAULT) return vault_key(key, !strcmp(tag,"INPUT") || !strcmp(tag,"TEXTAREA") || !strcmp(tag,"SELECT"));
    if (!strcmp(tag, "INPUT") || !strcmp(tag, "TEXTAREA")) {
        if (!strcmp(key, "Escape")) { if (mode == LIST) up(0,0); else reader_key(key); }
        else if (!strcmp(key, "Enter") && !strcmp(tag, "INPUT")) call(active, "blur");
        else return false;
        return true;
    }
    if (mode == READING) { reader_key(key); return !strcmp(key, "/"); }
    if (mode != LIST) return false;
    bool gg = g && !strcmp(key, "g");
    g = !gg && !strcmp(key, "g");
    if (!strcmp(key, "j") || !strcmp(key, "ArrowDown")) { if (selected+1 < total) ++selected; }
    else if (!strcmp(key, "k") || !strcmp(key, "ArrowUp")) { if (selected) --selected; }
    else if (gg) selected = 0;
    else if (!strcmp(key, "G")) selected = total ? total-1 : 0;
    else if (!strcmp(key, "h") || !strcmp(key,"Escape")) up(0,0);
    else if (!strcmp(key,"/")) search(0,0);
    else if (!strcmp(key,"l") || !strcmp(key,"Enter") || !strcmp(key," ")) {
        if (total) open_as(visible[selected],!strcmp(key," "));
    } else return false;
    if (mode == LIST) reveal();
    return true;
}

static bool keydown(int type, const EmscriptenKeyboardEvent *event, void *context)
{
    (void)type; (void)context;
    if (event->ctrlKey || event->metaKey || event->altKey) return false;
    size_t mark = scope();
    bool consumed = key_action(event->key);
    unwind(mark);
    return consumed;
}

int main(void)
{
    dom_init();
    if (!truth(global("document"))) { worker_start(); unwind(0); return 0; }
    Js page = body();
    style(page, "fontFamily", "ui-monospace, Consolas, Microsoft YaHei UI, monospace");
    style(page, "maxWidth", "1080px"); style(page, "margin", "0 auto");
    style(page, "padding", "clamp(14px, 4vw, 52px)");
    style(page, "color", "#192b42"); style(page, "lineHeight", "1.55");
    element(page, "strong", "www-explorer");
    notice = keep(element(page, "div", NULL));
    attr(notice, "role", "status"); style(notice, "color", "#923717");
    main_area = keep(element(page, "main", NULL));
    element(page, "hr", NULL);
    Js footer = bar(page);
    style(footer, "fontSize", "13px");
    attr(element(footer, "a", "Blog"), "href", "https://blog.coh1e.com");
    attr(element(footer, "a", "Source"), "href", "./source.zip");
    attr(element(footer, "a", "AGPL-3.0"), "href", "./LICENSE");
    attr(element(footer,"a","第三方许可"),"href","./THIRD-PARTY.txt");
    element(footer, "span", "Local files only");
    Js sw=get(global("navigator"),"serviceWorker");
    if (truth(sw)) {
        offline=keep(element(footer,"span","正在准备离线缓存…"));
        then(call(sw,"register",str("./sw.js")),registered,NULL);
    }
    for (int i = 0; i < 2; ++i) {
        Js input = element(page, "input", NULL);
        attr(input, "type", "file"); attr(input, "multiple", ""); attr(input, "hidden", "");
        if (i) attr(input, "webkitdirectory", "");
        listen(input, "change", select_files, 0);
        *(i ? &folder_input : &file_input) = keep(input);
    }
    emscripten_set_keydown_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, NULL, false, keydown);
    listen(page,"pointerup",touch_row,-1);
    listen(page,"pointercancel",touch_row,-1);
    vault_watch();
    home(0,0);
#ifdef SMOKE
    smoke_start();
#endif
    unwind(0);
    return 0;
}
