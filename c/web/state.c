#include "store.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

static Store *state;
static Js model, positions, books;

static Js dictionary(Js source)
{
    Js obj = global("Object");
    Js pairs = truth(source) ? call(obj, "entries", source) : create("Array");
    return create("Map", pairs);
}

bool state_pending(void) { return store_pending(state); }
static void ready(Store *s, int ticket)
{
    if (ticket != session) { store_release(s); return; }
    char *json = NULL;
    if (s && !sqlite3_total_changes(store_db(s))) {
        sqlite3_stmt *check = NULL;
        int rc = sqlite3_prepare_v2(store_db(s), "SELECT 1 FROM state LIMIT 1", -1, &check, NULL);
        if (!rc) rc = sqlite3_step(check);
        sqlite3_finalize(check);
        if (rc != SQLITE_DONE && (rc != SQLITE_ROW || state_read(store_db(s), &json))) {
            message("阅读状态有误，已停用状态写入。");
            store_release(s);
            s = NULL;
        }
    }
    state = s;
    model = keep(json ? call(global("JSON"), "parse", str(json)) : object());
    sqlite3_free(json);
    positions = keep(dictionary(get(model, "positions")));
    books = keep(dictionary(get(model, "books")));
    start_listing();
}

void state_open(Js root) { store_open(root, STATE_DB, ready); }

void state_close(void)
{
    store_release(state); state = NULL;
    drop(model); drop(positions); drop(books);
    model = positions = books = 0;
}
static void save(void)
{
    if (!state) return;
    Js obj = global("Object");
    set(model, "positions", call(obj, "fromEntries", positions));
    set(model, "books", call(obj, "fromEntries", books));
    const char *json = string(call(global("JSON"), "stringify", model));
    if (state_write(store_db(state), json)) message("阅读状态校验失败，未写入。");
    else store_commit(state);
}
static bool temporary_pdf;
bool browser_pdf(void)
{
    return model ? truth(get(model,"browser_pdf")):temporary_pdf;
}
void toggle_pdf(Js event,int unused)
{
    (void)event; (void)unused;
    if (model) {
        set(model,"browser_pdf",browser_pdf() ? NO:YES);
        save();
    } else temporary_pdf=!temporary_pdf;
    show_list();
}

void state_position(const char *path, const char *selected, int order, int direction)
{
    if (!model) return;
    Js position = object();
    set(position, "selected", str(selected));
    set(position, "sort", str(order == 1 ? "Date" : order == 2 ? "Size" : "Name"));
    set(position, "reverse", direction < 0 ? YES : NO);
    call(positions, "set", str(path), position);
    set(model, "directory", str(path));
    save();
}
const char *state_directory(void) { return model ? string(get(model, "directory")) : ""; }
const char *state_selection(const char *dir, int *order, int *direction)
{
    if (!positions) return "";
    Js position = call(positions, "get", str(dir));
    if (!truth(position)) return "";
    const char *sort = string(get(position, "sort"));
    *order = !strcmp(sort, "Date") ? 1 : !strcmp(sort, "Size") ? 2 : 0;
    *direction = truth(get(position, "reverse")) ? -1 : 1;
    return string(get(position, "selected"));
}
void state_book(Item *item)
{
    if (!books) return;
    Js entry = object(), marks = create("Array");
    set(entry, "page", num(item->page));
    set(entry, "zoom", num(item->zoom));
    for (int i = 0; i < item->mark_count; ++i) call(marks, "push", num(item->marks[i]));
    set(entry, "bookmarks", marks);
    call(books, "set", str(item->row.path), entry);
    save();
}
void state_restore(Item *item)
{
    if (!books) return;
    Js entry = call(books, "get", str(item->row.path));
    if (!truth(entry)) return;
    Js page = get(entry, "page"), zoom = get(entry, "zoom");
    if (truth(page)) item->page = fmin(number(page), INT32_MAX);
    if (truth(zoom)) item->zoom = fmin(4, fmax(.25, number(zoom)));
    Js marks = get(entry, "bookmarks");
    if (!truth(marks)) return;
    size_t n = number(get(marks, "length"));
    if (!n || n > SIZE_MAX/sizeof(unsigned)) return;
    item->marks = malloc(n*sizeof *item->marks);
    if (!item->marks) return;
    for (size_t i = 0; i < n; ++i) {
        size_t mark = scope();
        unsigned page_no = number(call(marks, "at", num(i)));
        if (!item->mark_count || page_no > item->marks[item->mark_count-1])
            item->marks[item->mark_count++] = page_no;
        unwind(mark);
    }
}
