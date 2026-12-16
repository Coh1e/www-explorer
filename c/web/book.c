#include "app.h"
#include "store.h"
#include <emscripten.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static Reader reader;
static size_t current;
static Js sheet, panel, page_label, bookmark_button;
static double swipe_x, swipe_y, pinch, start_zoom;
static unsigned search_id;
static Item temporary;
static bool preview;
static Item *book(void) { return preview ? &temporary:item_at(current); }

void close_reader(void)
{
    ++search_id;
    reader_close(&reader);
    preview=false;
    drop(sheet); drop(panel); drop(page_label); drop(bookmark_button);
    sheet = panel = page_label = bookmark_button = 0;
}

static void back(Js e, int id)
{
    (void)e; (void)id;
    close_reader();
    message("");
    show_list();
}

static bool marked(void)
{
    Item *b = book();
    for (int i = 0; i < b->mark_count; ++i)
        if (b->marks[i] == (unsigned)b->page) return true;
    return false;
}
static void update_mark(void)
{
    if (preview) return;
    set(bookmark_button, "textContent", str(marked() ? "★ 已收藏" : "☆ 书签"));
}

static void mark_page(Js e, int id)
{
    (void)e; (void)id;
    if (preview) return;
    Item *b = book();
    int i = 0;
    while (i < b->mark_count && b->marks[i] < (unsigned)b->page) ++i;
    if (i < b->mark_count && b->marks[i] == (unsigned)b->page) {
        --b->mark_count;
        memmove(b->marks+i, b->marks+i+1, (b->mark_count-i)*sizeof *b->marks);
    } else {
        unsigned *marks = realloc(b->marks, (b->mark_count+1)*sizeof *marks);
        if (!marks) { message("内存不足"); return; }
        b->marks = marks;
        memmove(marks+i+1, marks+i, (b->mark_count-i)*sizeof *marks);
        marks[i] = b->page;
        ++b->mark_count;
    }
    update_mark();
    state_book(b);
}

static void text_layer(Js layer, Js ctx, float scale)
{
    set(ctx, "font", str("16px sans-serif"));
    for (fz_stext_block *block = reader.text->first_block; block; block = block->next) {
        if (block->type != FZ_STEXT_BLOCK_TEXT) continue;
        for (fz_stext_line *line = block->u.t.first_line; line; line = line->next) {
            size_t len = 0;
            for (fz_stext_char *ch = line->first_char; ch; ch = ch->next) ++len;
            if (!len || len > 1000000) continue;
            char *buf = malloc(len*4+1);
            if (!buf) return;
            char *dst = buf;
            for (fz_stext_char *ch = line->first_char; ch; ch = ch->next)
                dst += fz_runetochar(dst, ch->c);
            *dst = 0;
            size_t mark = scope();
            Js span = element(layer, "span", buf);
            double width = number(get(call(ctx, "measureText", str(buf)), "width"));
            free(buf);
            fz_rect box = line->bbox;
            px(span, "left", box.x0*scale-reader.pixels->x);
            px(span, "top", box.y0*scale-reader.pixels->y);
            style(span, "position", "absolute");
            style(span, "transformOrigin", "0 0");
            char transform[112];
            snprintf(transform, sizeof transform, "scale(%.6f,%.6f)",
                (box.x1-box.x0)*scale/fmax(width, 1), (box.y1-box.y0)*scale/16);
            style(span, "transform", transform);
            unwind(mark);
        }
    }
}

static float fit(int index)
{
    fz_context *ctx = reader.ctx;
    fz_page *page = NULL;
    float width = 0;
    fz_var(page);
    fz_try(ctx) {
        page = fz_load_page(ctx, reader.doc, index);
        fz_rect rect = fz_bound_page(ctx, page);
        width = rect.x1-rect.x0;
    }
    fz_always(ctx) { fz_drop_page(ctx, page); }
    fz_catch(ctx) { return 1; }
    double available = number(get(main_area, "clientWidth"));
    return width > 0 ? fmin(available/width, 4) : 1;
}

static void render(int index)
{
    if (mode != READING || index < 0 || index >= reader.pages) return;
    Item *b = book();
    float scale = fit(index)*b->zoom;
    if (reader_render(&reader, index, scale)) { message(reader.error); return; }
    b->page = index;
    if (!preview) state_book(b);
    message("");
    update_mark();
    char info[80];
    snprintf(info, sizeof info, "%d / %d · %.0f%%", index+1, reader.pages, b->zoom*100);
    set(page_label, "textContent", str(info));
    clear(sheet);
    fz_pixmap *pix = reader.pixels;
    Js layer = element(sheet, "div", NULL);
    style(layer, "position", "relative"); style(layer, "margin", "0 auto");
    px(layer, "width", pix->w); px(layer, "height", pix->h);
    Js canvas = element(layer, "canvas", NULL);
    set(canvas, "width", num(pix->w)); set(canvas, "height", num(pix->h));
    style(canvas, "display", "block"); style(canvas, "background", "white");
    Js ctx = call(canvas, "getContext", str("2d"));
    Js image = call(ctx, "createImageData", num(pix->w), num(pix->h));
    Js data = get(image, "data");
    uintptr_t start = (uintptr_t)pix->samples;
    // MuPDF stores premultiplied alpha. Composite against paper before copying.
    for (int y = 0; y < pix->h; ++y) {
        unsigned char *sample = pix->samples + y*pix->stride;
        for (int x = 0; x < pix->w; ++x, sample += 4) {
            unsigned white = 255-sample[3];
            sample[0] += white; sample[1] += white; sample[2] += white; sample[3] = 255;
        }
    }
    Js bytes = call(module("HEAPU8"), "subarray", num(start), num(start+pix->h*pix->stride));
    call(data, "set", bytes);
    call(ctx, "putImageData", image, num(0), num(0));
    Js overlay = element(layer, "div", NULL);
    style(overlay, "position", "absolute"); style(overlay, "inset", "0");
    style(overlay, "font", "16px/16px sans-serif");
    style(overlay, "color", "transparent"); style(overlay, "whiteSpace", "pre");
    style(overlay, "userSelect", "text");
    text_layer(overlay, ctx, scale);
    set(sheet, "scrollTop", num(0));
#ifdef SMOKE
    smoke_page(b, index, reader.pages);
#endif
}
static void go(Js e, int index)
{
    (void)e;
    clear(panel);
    render(index);
}
static void step(Js e, int delta) { (void)e; render(book()->page+delta); }
static void zoom(Js e, int delta)
{
    (void)e;
    book()->zoom = fmin(4, fmax(.25, book()->zoom + .25*delta));
    render(book()->page);
}
static void marks(Js e, int id)
{
    (void)e; (void)id;
    clear(panel);
    Item *b = book();
    if (!b->mark_count) element(panel, "span", "暂无书签");
    for (int i = 0; i < b->mark_count; ++i) {
        char label[48];
        snprintf(label, sizeof label, "第 %u 页", b->marks[i]+1);
        button(panel, label, go, b->marks[i]);
    }
}
static void outline(Js parent, fz_outline *entry, int depth)
{
    if (depth > 64) return;
    for (; entry; entry = entry->next) {
        size_t mark = scope();
        int page = fz_page_number_from_location(reader.ctx, reader.doc, entry->page);
        Js row = element(parent, "div", NULL);
        px(row, "paddingLeft", depth*16);
        const char *label = entry->title ? entry->title : "…";
        if (page >= 0 && page < reader.pages) button(row, label, go, page);
        else element(row, "span", label);
        if (entry->down) outline(parent, entry->down, depth+1);
        unwind(mark);
    }
}
static void toc(Js e, int id)
{
    (void)e; (void)id;
    clear(panel);
    if (!reader.outline) { element(panel, "span", "文档没有目录"); return; }
    fz_try(reader.ctx) { outline(element(panel, "div", NULL), reader.outline, 0); }
    fz_catch(reader.ctx) { message(fz_caught_message(reader.ctx)); }
}

typedef struct { unsigned id; int next, found; char query[]; } Search;
static void search_next(void *opaque)
{
    Search *s = opaque;
    size_t mark = scope();
    if (s->id == search_id && mode == READING && s->next < reader.pages) {
        fz_quad hits[16];
        int n = reader_search(&reader, s->next, s->query, hits, 16);
        if (n > 0) {
            char label[48];
            snprintf(label, sizeof label, "第 %d 页", s->next+1);
            button(panel, label, go, s->next);
            ++s->found;
        }
        if (n < 0) message(reader.error);
        ++s->next;
        emscripten_async_call(search_next, s, 0);
    } else {
        if (s->id == search_id && !s->found) element(panel, "span", "未找到");
        free(s);
    }
    unwind(mark);
}
static void find_input(Js event, int id)
{
    (void)id;
    ++search_id;
    Js input = get(event, "target");
    const char *query = string(get(input, "value"));
    call(panel, "replaceChildren", input);
    call(input, "focus");
    if (!*query) return;
    Search *s = calloc(1, sizeof *s+strlen(query)+1);
    if (!s) { message("内存不足"); return; }
    s->id = search_id;
    strcpy(s->query, query);
    emscripten_async_call(search_next, s, 150);
}
static void find(Js e, int id)
{
    (void)e; (void)id;
    ++search_id;
    clear(panel);
    Js input = element(panel, "input", NULL);
    attr(input, "placeholder", "搜索文档");
    listen(input, "input", find_input, 0);
    call(input, "focus");
}
void reader_key(const char *key)
{
    if (!strcmp(key, "Escape") || !strcmp(key, "h")) {
        if (truth(get(panel, "firstChild"))) { ++search_id; clear(panel); }
        else back(0,0);
    } else if (!strcmp(key,"j") || !strcmp(key,"ArrowRight")) step(0,1);
    else if (!strcmp(key,"k") || !strcmp(key,"ArrowLeft")) step(0,-1);
    else if (!strcmp(key,"+")) zoom(0,1);
    else if (!strcmp(key,"-")) zoom(0,-1);
    else if (!strcmp(key,"b")) mark_page(0,0);
    else if (!strcmp(key,"B")) marks(0,0);
    else if (!strcmp(key,"t")) toc(0,0);
    else if (!strcmp(key,"/")) find(0,0);
}
static void touch(Js event, int action)
{
    Js touches = get(event, action == 2 ? "changedTouches" : "touches");
    int n = number(get(touches,"length"));
    if (!n) return;
    Js a = get(touches,"0");
    double x = number(get(a,"clientX")), y = number(get(a,"clientY"));
    if (n == 2 && action != 2) {
        Js b = get(touches,"1");
        double d = hypot(number(get(b,"clientX"))-x, number(get(b,"clientY"))-y);
        if (!action) { pinch = d; start_zoom = book()->zoom; }
        else if (pinch > 0) book()->zoom = fmin(4, fmax(.25, start_zoom*d/pinch));
    } else if (!action) { swipe_x=x; swipe_y=y; pinch=0; }
    else if (action == 2) {
        if (pinch) { render(book()->page); return; }
        if (fabs(x-swipe_x) > 60 && fabs(y-swipe_y) < 45 && book()->zoom <= 1)
            step(0, x < swipe_x ? 1 : -1);
    }
}
void read_item(size_t index, Js buffer, bool transient)
{
    size_t length = number(get(buffer, "byteLength"));
    unsigned char *bytes = malloc(length);
    if (!bytes || !length) { free(bytes); message("文件为空或内存不足"); return; }
    call(module("HEAPU8"), "set", create("Uint8Array", buffer), num((uintptr_t)bytes));
    current = index;
    preview=transient;
    if (preview) temporary=*item_at(index);
    double width = number(get(main_area, "clientWidth"));
    int rc = reader_open(&reader, book()->row.path, bytes, length, fmin(width, 780), 860, 18);
    free(bytes);
    if (rc) { message(reader.error); return; }
    while (book()->mark_count && book()->marks[book()->mark_count-1] >= (unsigned)reader.pages)
        --book()->mark_count;
    mode = READING;
    clear(main_area);
    Js title = element(main_area, "h2", book()->row.path);
    style(title, "overflowWrap", "anywhere");
    Js tools = bar(main_area);
    button(tools, preview ? "退出预览":"返回", back, 0);
    button(tools, "上一页", step, -1);
    page_label = keep(element(tools, "span", NULL));
    button(tools, "下一页", step, 1);
    button(tools, "−", zoom, -1); button(tools, "+", zoom, 1);
    button(tools, "目录", toc, 0); button(tools, "搜索", find, 0);
    if (!preview) bookmark_button = keep(button(tools, "☆ 书签", mark_page, 0));
    button(tools, "书签列表", marks, 0);
    panel = keep(bar(main_area));
    style(panel, "maxHeight", "28vh"); style(panel, "overflow", "auto");
    sheet = keep(element(main_area, "div", NULL));
    style(sheet, "overflow", "auto"); style(sheet, "maxHeight", "72vh");
    style(sheet, "touchAction", "pan-y");
    listen(sheet, "touchstart", touch, 0); listen(sheet, "touchmove", touch, 1);
    listen(sheet, "touchend", touch, 2);
    render(book()->page < reader.pages ? book()->page : reader.pages-1);
}
