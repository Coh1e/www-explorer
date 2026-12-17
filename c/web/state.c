#include "store.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

static Store *state;
// The portable state schema is already JSON. Use browser JSON and Map
// conversions so even a filename such as "__proto__" remains an ordinary key.
EM_JS(Js,parse_state,(const char *json),{
    const m=json ? JSON.parse(UTF8ToString(json)) : {};
    return {data:m,positions:new Map(Object.entries(m.positions||{})),books:new Map(Object.entries(m.books||{}))};
})
EM_JS(Js,serialize_state,(Js m),{
    m.data.positions=Object.fromEntries(m.positions);
    m.data.books=Object.fromEntries(m.books);
    return JSON.stringify(m.data);
})
EM_JS(bool,pdf_option,(Js m),{ return !!m.data.browser_pdf; })
EM_JS(void,set_pdf_option,(Js m,bool value),{ m.data.browser_pdf=!!value; })
EM_JS(void,put_position,(Js m,const char *path,const char *selected,const char *order,bool reverse),{
    m.data.directory=UTF8ToString(path);
    m.positions.set(m.data.directory,{selected:UTF8ToString(selected),sort:UTF8ToString(order),reverse:!!reverse});
})
EM_JS(Js,current_dir,(Js m),{return m.data.directory;})
EM_JS(Js,position_at,(Js m,const char *dir),{return m.positions.get(UTF8ToString(dir));})
EM_JS(Js,sort_name,(Js p),{return p.sort;})
EM_JS(bool,reverse_sort,(Js p),{return !!p.reverse;})
EM_JS(Js,selected_path,(Js p),{return p.selected;})
EM_JS(void,put_book,(Js m,const char *path,int page,double zoom,const unsigned *marks,int count),{
    m.books.set(UTF8ToString(path),{page:page,zoom:zoom,
        bookmarks:Array.from(HEAPU32.subarray(marks/4,marks/4+count))});
})
EM_JS(Js,book_at,(Js m,const char *path),{return m.books.get(UTF8ToString(path));})
EM_JS(int,book_page,(Js b),{return b.page;})
EM_JS(double,book_zoom,(Js b),{return b.zoom;})
EM_JS(Js,bookmarks,(Js b),{return b.bookmarks;})
EM_JS(unsigned,bookmark_at,(Js marks,int i),{return marks[i];})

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
    retain(MODEL,parse_state(json));
    sqlite3_free(json);
    start_listing();
}

void state_open(Js root) { store_open(root, STATE_DB, ready); }

void state_close(void)
{
    store_release(state); state = NULL;
    retain(MODEL,NIL);
}
static void save(void)
{
    if (!state) return;
    const char *json=string(serialize_state(resource(MODEL)));
    if (state_write(store_db(state), json)) message("阅读状态校验失败，未写入。");
    else store_commit(state);
}
static bool temporary_pdf;
bool browser_pdf(void)
{
    return present(resource(MODEL)) ? pdf_option(resource(MODEL)):temporary_pdf;
}
void toggle_pdf(Js event,int unused)
{
    (void)event; (void)unused;
    if (present(resource(MODEL))) {
        set_pdf_option(resource(MODEL),!browser_pdf());
        save();
    } else temporary_pdf=!temporary_pdf;
    show_list();
}

void state_position(const char *path, const char *selected, int order, int direction)
{
    if (!present(resource(MODEL))) return;
    put_position(resource(MODEL),path,selected,order==1 ? "Date":order==2 ? "Size":"Name",direction<0);
    save();
}
const char *state_directory(void) { return present(resource(MODEL)) ? string(current_dir(resource(MODEL))) : ""; }
const char *state_selection(const char *dir, int *order, int *direction)
{
    if (!present(resource(MODEL))) return "";
    Js position = position_at(resource(MODEL),dir);
    if (!present(position)) return "";
    const char *sort = string(sort_name(position));
    *order = !strcmp(sort, "Date") ? 1 : !strcmp(sort, "Size") ? 2 : 0;
    *direction = reverse_sort(position) ? -1 : 1;
    return string(selected_path(position));
}
void state_book(Item *item)
{
    if (!present(resource(MODEL))) return;
    put_book(resource(MODEL),item->row.path,item->page,item->zoom,item->marks,item->mark_count);
    save();
}
void state_restore(Item *item)
{
    if (!present(resource(MODEL))) return;
    Js entry=book_at(resource(MODEL),item->row.path);
    if (!present(entry)) return;
    item->page=book_page(entry);
    double zoom=book_zoom(entry);
    if (zoom>0) item->zoom=fmin(4,fmax(.25,zoom));
    Js marks=bookmarks(entry);
    if (!present(marks)) return;
    size_t n=list_length(marks);
    if (!n || n > SIZE_MAX/sizeof(unsigned)) return;
    item->marks = malloc(n*sizeof *item->marks);
    if (!item->marks) return;
    for (size_t i = 0; i < n; ++i) {
        size_t mark = scope();
        unsigned page_no = bookmark_at(marks,i);
        if (!item->mark_count || page_no > item->marks[item->mark_count-1])
            item->marks[item->mark_count++] = page_no;
        unwind(mark);
    }
}
