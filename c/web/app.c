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

int session;
static Item *items;
Item *item_at(size_t index) { return items+index; }
static size_t count, capacity, *visible, total, selected, directory;
static size_t opening;
static int order, direction = 1;
static char *filter;
static bool loading, busy;
static bool navigated, preview;
static void open_as(size_t index, bool transient);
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
    if (present(notice)) set_text(notice,s);
    else worker_error(s);
}
EM_JS(void,clear,(Js node),{ node.replaceChildren(); })
EM_JS(Js,fragment,(void),{ return document.createDocumentFragment(); })
EM_JS(void,attach,(Js parent,Js node),{ parent.appendChild(node); })
EM_JS(void,append_text,(Js node,const char *text),{ node.append(UTF8ToString(text)); })
EM_JS(double,client_width,(Js node),{ return node.clientWidth; })
EM_JS(double,client_height,(Js node),{ return node.clientHeight; })
EM_JS(double,scroll_top,(Js node),{ return node.scrollTop; })
EM_JS(void,scroll_to,(Js node,double top),{ node.scrollTop=top; })
EM_JS(bool,is_touch,(Js e),{ return e.pointerType==="touch"; })
EM_JS(void,prevent,(Js e),{ e.preventDefault(); })
EM_JS(Js,active_tag,(void),{ return document.activeElement?.tagName; })
EM_JS(void,blur_active,(void),{ document.activeElement?.blur(); })

// The file list and its path index share a lifetime with the C item array.
EM_JS(void,reset_files,(void),{ Module.files=[]; Module.paths=new Map(); })
EM_JS(int,lookup_path,(const char *path),{ return Module.paths.get(UTF8ToString(path)) ?? -1; })
EM_JS(void,index_file,(const char *path,size_t index,Js handle),{
    Module.paths.set(UTF8ToString(path),index);
    Module.files[index]=handle;
})
EM_JS(Js,item_handle,(size_t index),{ return Module.files[index]; })
EM_JS(bool,is_handle,(Js file),{ return !!file.kind; })
EM_JS(Js,file_path,(Js file),{ return file.webkitRelativePath || file.name; })
EM_JS(Js,reserve_paths,(Js files),{ return new Set(Array.from(files,f=>f.webkitRelativePath || f.name)); })
EM_JS(bool,has_path,(Js paths,const char *name),{ return paths.has(UTF8ToString(name)); })
EM_JS(Js,input_files,(Js node),{ return node.files; })
EM_JS(bool,can_pick,(void),{ return !!globalThis.showDirectoryPicker; })
EM_JS(Js,pick_root,(void),{
    try { return showDirectoryPicker({mode:"readwrite"}); } catch(e) { return Promise.reject(e); }
})
EM_JS(Js,pdf_tab,(void),{
    const tab=window.open("about:blank","_blank");
    if (tab) tab.opener=null;
    return tab;
})
EM_JS(void,close_tab,(Js tab),{ tab.close(); })
EM_JS(void,show_pdf,(Js tab,Js buffer),{
    if (tab.closed) return;
    const url=URL.createObjectURL(new Blob([buffer],{type:"application/pdf"}));
    tab.location=url;
    setTimeout(()=>URL.revokeObjectURL(url),60000);
})
EM_JS(Js,start_worker,(void),{ try { return new Worker("./app.js"); } catch(e) { return null; } })
EM_JS(void,terminate_worker,(Js w),{ w.terminate(); })
EM_JS(bool,send_request,(Js w,int kind,Js dir,const char *path,bool interrupt),{
    try {
        w.postMessage({kind:kind, root:dir, path:path ? UTF8ToString(path) : "", interrupt:!!interrupt});
        return true;
    } catch(e) { return false; }
})
EM_JS(Js,worker_notice,(Js reply),{ return reply.text; })
EM_JS(Js,worker_bytes,(Js reply),{ return reply.bytes; })
EM_JS(double,row_time,(Js row),{ return row.modified; })
EM_JS(bool,cache_supported,(void),{ return !!navigator.serviceWorker; })
EM_JS(Js,cache_register,(void),{
    try { return navigator.serviceWorker.register("./sw.js").then(()=>navigator.serviceWorker.ready); }
    catch(e) { return Promise.reject(e); }
})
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
    on_event(b, "click", action, id);
    return b;
}

static void reset(void)
{
    ++session;
    if (present(resource(POPUP))) { close_tab(resource(POPUP)); retain(POPUP,NIL); }
    vault_lock();
    close_reader();
    state_close();
    if (present(resource(INDEX_WORKER))) { terminate_worker(resource(INDEX_WORKER)); retain(INDEX_WORKER,NIL); }
    retain(CACHED_BOOK,NIL);
    paused = false; next_update = 0;
    navigated = false;
    order = 0;
    direction = 1;
    for (size_t i = 0; i < count; ++i) {
        free((void *)items[i].row.path);
        free(items[i].marks);
        free(items[i].title); free(items[i].author);
    }
    free(items); free(visible); free(filter);
    items = NULL; visible = NULL; filter = NULL;
    count = capacity = total = selected = 0;
    directory = ROOT;
    retain(ROOT_DIR,NIL);
    reset_files();
    retain(VIEWPORT,NIL); retain(CONTENT,NIL);
    busy = loading = false;
    mode = HOME;
    clear(main_area);
    message("");
}

static size_t lookup(const char *path)
{
    int id=lookup_path(path);
    return id<0 ? ROOT:(size_t)id;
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
    if (!folder && present(handle) && !is_handle(handle)) {
        row.size = file_size(handle);
        row.modified = modified(handle);
    }
    items[count] = (Item){.row=row, .zoom=1};
    if (!folder && reader_format(copy)) state_restore(&items[count]);
    index_file(path,count,handle);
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
    if (limit>8192 && (old!=total || cursor==count)) paint(NIL,0);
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
    if (id<0 || (size_t)id>=total || !is_touch(event)) return;
    selected=id;
    held=visible[id];
    emscripten_async_call(long_press,(void *)(uintptr_t)gesture,500);
}
static void no_menu(Js event,int id)
{
    (void)id;
    if (is_touch(event)) prevent(event);
}
static void paint(Js event, int unused)
{
    (void)event; (void)unused;
    if (mode != LIST) return;
    double y = scroll_top(resource(VIEWPORT));
    int first = (int)(y/HEIGHT)-5;
    if (first < 0) first = 0;
    int end = first + (int)(client_height(resource(VIEWPORT))/HEIGHT) + 12;
    bool narrow = client_width(resource(VIEWPORT)) < 660;
    clear(resource(CONTENT));
    px(resource(CONTENT), "height", total*HEIGHT);
    Js frag = fragment();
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
        on_event(link,"pointerdown",touch_row,i);
        on_event(link,"contextmenu",no_menu,0);
        if (r->folder) append_text(link,"/");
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
    attach(resource(CONTENT),frag);
}

static void reveal(void)
{
    double top = scroll_top(resource(VIEWPORT)), h = client_height(resource(VIEWPORT));
    if (selected*HEIGHT < top) scroll_to(resource(VIEWPORT),selected*HEIGHT);
    else if ((selected+1)*HEIGHT > top) scroll_to(resource(VIEWPORT),(selected+1)*HEIGHT-h);
    paint(NIL,0);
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
    if (directory == ROOT) { home(NIL,0); return; }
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
    filter = strdup(string(input_value(event_target(event))));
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
    if (present(resource(ROOT_DIR))) { append_text(heading,string(file_name(resource(ROOT_DIR)))); append_text(heading,"/"); }
    if (directory != ROOT) { append_text(heading,dir_path()); append_text(heading,"/"); }
    Js tools = bar(main_area);
    Js settings=element(tools,"details",NULL);
    element(settings,"summary","选项");
    button(settings,browser_pdf()?"PDF · 浏览器":"PDF · 内置阅读器",toggle_pdf,0);
    element(settings,"div","j / k 移动 · h 返回 · l 打开 · gg / G 首尾 · 空格或长按预览");
    element(settings,"div","阅读时 t 目录 · / 搜索 · b 添加书签 · B 书签列表");
    if (present(resource(ROOT_DIR))) {
        if (loading) {
            button(tools, paused ? "继续索引" : "暂停索引", index_action, paused ? RESUME : PAUSE);
            button(tools, "取消索引", index_action, CANCEL);
        } else button(tools, "重新扫描", index_action, OPEN);
    }
    button(tools, filter ? "关闭搜索" : directory == ROOT ? "返回首页" : "../", up, 0);
    if (filter) {
        Js input = element(tools, "input", NULL);
        attr(input, "placeholder", "搜索路径、书名或作者");
        set_value_text(input,filter);
        on_event(input, "input", search_input, 0);
        focus_node(input);
    } else button(tools, "搜索 /", search, 0);
    Js head = bar(main_area);
    style(head, "borderBottom", "1px solid #bbc7d9");
    style(button(head, "Name", sort, 0), "flex", "1");
    if (client_width(main_area) >= 660) {
        px(button(head, "Last modified", sort, 1), "width", 186);
        px(button(head, "Size", sort, 2), "width", 110);
    }
    retain(VIEWPORT,element(main_area, "div", NULL));
    style(resource(VIEWPORT), "height", "max(220px, 58vh)");
    style(resource(VIEWPORT), "overflowY", "auto");
    retain(CONTENT,element(resource(VIEWPORT), "div", NULL));
    style(resource(CONTENT), "position", "relative");
    on_event(resource(VIEWPORT), "scroll", paint, 0);
    px(resource(CONTENT), "height", total*HEIGHT);
    reveal();
    if (!total && !loading && !filter) element(resource(CONTENT), "p", "空目录");
}

static void loaded(Js result, bool failed, void *context)
{
    if ((int)(intptr_t)context != session) return;
    busy = false;
    if (present(resource(POPUP))) {
        if (failed) close_tab(resource(POPUP));
        else show_pdf(resource(POPUP),result);
        retain(POPUP,NIL);
        if (!failed) { message(""); return; }
    }
    if (failed) { message("无法读取文件。请检查权限后重试。"); return; }
    size_t i = opening;
    if (i >= count) return;
    message("");
    if (vault_path(items[i].row.path)) unlock_screen(i, result, resource(ROOT_DIR));
    else read_item(i, result, preview);
}

static void got_file(Js result, bool failed, void *context)
{
    if ((int)(intptr_t)context != session) return;
    if (failed) { loaded(result, true, context); return; }
    then(array_buffer(result), loaded, context);
}

static void resolved(Js handle, bool failed, void *ticket)
{
    if ((int)(intptr_t)ticket != session) return;
    if (failed) { loaded(handle, true, ticket); return; }
    size_t index = opening;
    index_file(items[index].row.path,index,handle);
    then(get_file(handle), got_file, ticket);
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
        Js tab=pdf_tab();
        if (!present(tab)) { message("请允许打开 PDF 窗口"); return; }
        retain(POPUP,tab);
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
        opening=index;
        Js handle=item_handle(index);
        void *ticket = (void *)(intptr_t)session;
        if (loading && present(resource(CACHED_BOOK)) && cached_index == index && emscripten_get_now() < cached_until)
            loaded(resource(CACHED_BOOK), false, ticket);
        else if (!present(handle)) resolve_path(resource(ROOT_DIR),it->row.path,false,resolved,ticket);
        else if (is_handle(handle)) then(get_file(handle), got_file, ticket);
        else got_file(handle, false, ticket);
    } else message("暂不支持此文件格式。");
}

static void list_done(void)
{
    loading = false;
    retain(CACHED_BOOK,NIL);
    if (mode == LIST || mode == HOME) {
        if (!navigated && present(resource(ROOT_DIR))) {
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
    int n=list_length(files);
    Js reserved=reserve_paths(files);
    for (int i = 0; i < n; ++i) {
        size_t mark = scope();
        Js file=list_item(files,i);
        const char *path=string(file_path(file));
        if (valid_path(path)) {
            char *copy = strdup(path);
            if (!copy) { message("内存不足"); break; }
            for (char *p = copy; *p; ++p) if (*p == '/') {
                *p = 0;
                if (lookup(copy) == ROOT && !append(copy, NIL, true)) message("内存不足");
                *p = '/';
            }
            const char *ext = strrchr(basename_of(path), '.');
            if (!ext || ext == basename_of(path)) ext = path+strlen(path);
            char *alias = NULL;
            for (int j = 2; lookup(alias ? alias : copy) != ROOT ||
                    (alias && has_path(reserved,alias)); ++j) {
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
    if (!present(resource(INDEX_WORKER))) return;
    bool interrupt=false;
#ifdef SMOKE
    static bool first=true;
    if (kind==OPEN) { interrupt=first; first=false; }
#endif
    if (!send_request(resource(INDEX_WORKER),kind,kind==OPEN ? resource(ROOT_DIR):NIL,
                       kind==PRIORITY ? dir_path():NULL,interrupt)) {
        message("无法向索引线程发送请求");
        loading=false;
    }
}
static void index_action(Js event, int kind)
{
    (void)event;
    if (kind == OPEN) {
        Js dir = resource(ROOT_DIR);
        if (present(dir)) choose_directory(dir);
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
    paint(NIL, 0);
}

static void worker_reply(Js event, int ticket)
{
    if (ticket != session) return;
    Js reply = packet_data(event);
    int kind = packet_kind(reply);
    if (kind == READY) request(OPEN);
    else if (kind == ERROR_NOTICE) message(string(worker_notice(reply)));
    else if (kind == DONE || kind == CANCELLED) {
        if (kind == CANCELLED) message("已取消索引");
        list_done();
    } else if (kind == PAUSED) {
        paused = true;
        if (mode == LIST) show_list();
    } else if (kind == LIST_NAMES || kind == ATTRS || kind == CHECKPOINT) {
        Js rows = packet_items(reply);
#ifdef SMOKE
        if (kind==CHECKPOINT && list_length(rows)) smoke_checkpoint();
#endif
        int n = list_length(rows);
        for (int i = 0; i < n; ++i) {
            size_t mark = scope();
            Js row = list_item(rows,i);
            const char *path = string(packet_path(row));
            if (kind != ATTRS && lookup(path)==ROOT) {
                if (!append(path, row_handle(row), row_folder(row))) {
                    message("目录过大，内存不足。");
                    request(CANCEL);
                }
            }
            if (kind != LIST_NAMES) {
                size_t index = lookup(path);
                if (index != ROOT) {
                    items[index].row.size = file_size(row);
                    items[index].row.modified = row_time(row);
                    if (kind==CHECKPOINT && book_path(path)) {
                        items[index].title=strdup(string(packet_title(row)));
                        items[index].author=strdup(string(packet_author(row)));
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
        size_t index = lookup(string(packet_path(reply)));
        if (index == ROOT || !book_path(items[index].row.path)) return;
        Item *it = items+index;
        free(it->title); free(it->author);
        it->title = strdup(string(packet_title(reply)));
        it->author = strdup(string(packet_author(reply)));
        Js bytes = worker_bytes(reply);
        if (present(bytes)) {
            retain(CACHED_BOOK,bytes);
            cached_index = index;
            cached_until = emscripten_get_now()+30000;
        }
    }
}

void choose_directory(Js handle)
{
    reset();
    retain(ROOT_DIR,handle);
    loading = true;
    state_open(resource(ROOT_DIR));
}
void start_listing(void)
{
    show_list();
    retain(INDEX_WORKER,start_worker());
    if (!present(resource(INDEX_WORKER))) { worker_failed(NIL,session); return; }
    on_event(resource(INDEX_WORKER), "message", worker_reply, session);
    on_event(resource(INDEX_WORKER), "error", worker_failed, session);
}
static void picked(Js result, bool failed, void *context)
{
    (void)context;
    if (!failed) choose_directory(result);
    else if (present(result) && strcmp(string(file_name(result)), "AbortError"))
        message("无法授权目录，可以尝试只读方式。");
}
static void select_files(Js event, int id)
{
    (void)id;
    Js input = event_target(event);
    choose_files(input_files(input));
    set_value_text(input,"");
}
static void pick(Js event, int id)
{
    (void)event;
    if (id == 1) click_node(resource(FILE_INPUT));
    else if (id == 2) click_node(resource(FOLDER_INPUT));
    else {
        then(pick_root(),picked,NULL);
    }
}

static void cache_ready(Js result, bool failed, void *context)
{
    (void)result; (void)context;
    set_text(resource(OFFLINE),failed ? "离线缓存不可用" : "离线缓存就绪");
}

static void home(Js event, int id)
{
    (void)event; (void)id;
    reset();
    element(main_area, "h1", "Index of /");
    bool native = can_pick();
    button(bar(main_area), "[DIR]   打开本地目录…", pick, native ? 0 : 2);
    button(bar(main_area), "[FILE]  打开文件…   只读", pick, 1);
    if (native) button(bar(main_area), "以只读方式选择目录", pick, 2);
    element(main_area, "p", "文件只在本机处理。只读模式下，阅读进度仅在本次打开期间保留。");
}

static bool key_action(const char *key)
{
    static bool g;
    const char *tag=string(active_tag());
    if (mode==PREVIEW) {
        if (!strcmp(key,"Escape") || !strcmp(key,"h") || !strcmp(key," ")) show_list();
        return true;
    }
    if (mode == VAULT) return vault_key(key, !strcmp(tag,"INPUT") || !strcmp(tag,"TEXTAREA") || !strcmp(tag,"SELECT"));
    if (!strcmp(tag, "INPUT") || !strcmp(tag, "TEXTAREA")) {
        if (!strcmp(key, "Escape")) { if (mode == LIST) up(NIL,0); else reader_key(key); }
        else if (!strcmp(key, "Enter") && !strcmp(tag, "INPUT")) blur_active();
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
    else if (!strcmp(key, "h") || !strcmp(key,"Escape")) up(NIL,0);
    else if (!strcmp(key,"/")) search(NIL,0);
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
    if (!present(document_node())) { worker_start(); unwind(0); return 0; }
    Js page = body();
    style(page, "fontFamily", "ui-monospace, Consolas, Microsoft YaHei UI, monospace");
    style(page, "maxWidth", "1080px"); style(page, "margin", "0 auto");
    style(page, "padding", "clamp(14px, 4vw, 52px)");
    style(page, "color", "#192b42"); style(page, "lineHeight", "1.55");
    element(page, "strong", "www-explorer");
    retain(NOTICE,element(page, "div", NULL));
    attr(notice, "role", "status"); style(notice, "color", "#923717");
    retain(MAIN,element(page, "main", NULL));
    attr(main_area,"id","explorer");
    reader_touch_init();
    element(page, "hr", NULL);
    Js footer = bar(page);
    style(footer, "fontSize", "13px");
    attr(element(footer, "a", "Blog"), "href", "https://blog.coh1e.com");
    attr(element(footer, "a", "Source"), "href", "./source.zip");
    attr(element(footer, "a", "AGPL-3.0"), "href", "./LICENSE");
    attr(element(footer,"a","第三方许可"),"href","./THIRD-PARTY.txt");
    element(footer, "span", "Local files only");
    if (cache_supported()) {
        retain(OFFLINE,element(footer,"span","正在准备离线缓存…"));
        then(cache_register(),cache_ready,NULL);
    }
    for (int i = 0; i < 2; ++i) {
        Js input = element(page, "input", NULL);
        attr(input, "type", "file"); attr(input, "multiple", ""); attr(input, "hidden", "");
        if (i) attr(input, "webkitdirectory", "");
        on_event(input, "change", select_files, 0);
        retain(i ? FOLDER_INPUT:FILE_INPUT,input);
    }
    emscripten_set_keydown_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, NULL, false, keydown);
    on_event(page,"pointerup",touch_row,-1);
    on_event(page,"pointercancel",touch_row,-1);
    vault_watch();
    home(NIL,0);
#ifdef SMOKE
    smoke_start();
#endif
    unwind(0);
    return 0;
}
