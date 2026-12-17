#include "app.h"
#include "store.h"
#include <emscripten.h>
#include <emscripten/html5.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static Reader reader;
static size_t current;
EM_JS(Js,canvas_context,(Js canvas),{return canvas.getContext("2d");})
EM_JS(void,draw_pixels,(Js ctx,const unsigned char *pixels,int w,int h),{
    const image=ctx.createImageData(w,h);
    image.data.set(HEAPU8.subarray(pixels,pixels+w*h*4));
    ctx.putImageData(image,0,0);
})
EM_JS(void,canvas_font,(Js ctx,const char *font),{ctx.font=UTF8ToString(font);})
EM_JS(double,text_width,(Js ctx,const char *text),{return ctx.measureText(UTF8ToString(text)).width;})
EM_JS(void,keep_input,(Js parent,Js input),{parent.replaceChildren(input);})
EM_JS(bool,has_children,(Js node),{return !!node.firstChild;})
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
    retain(SHEET,NIL); retain(PANEL,NIL);
    retain(PAGE_LABEL,NIL); retain(BOOKMARK_BUTTON,NIL);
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
    set_text(resource(BOOKMARK_BUTTON),marked() ? "★ 已收藏" : "☆ 书签");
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
    canvas_font(ctx,"16px sans-serif");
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
            double width = text_width(ctx,buf);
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
    double available = client_width(main_area);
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
    set_text(resource(PAGE_LABEL),info);
    clear(resource(SHEET));
    fz_pixmap *pix = reader.pixels;
    Js layer = element(resource(SHEET), "div", NULL);
    style(layer, "position", "relative"); style(layer, "margin", "0 auto");
    px(layer, "width", pix->w); px(layer, "height", pix->h);
    Js canvas = element(layer, "canvas", NULL);
    attr(canvas,"id","page-canvas");
    emscripten_set_canvas_element_size("#page-canvas",pix->w,pix->h);
    style(canvas, "display", "block"); style(canvas, "background", "white");
    Js ctx=canvas_context(canvas);
    // MuPDF stores premultiplied alpha. Composite against paper before copying.
    for (int y = 0; y < pix->h; ++y) {
        unsigned char *sample = pix->samples + y*pix->stride;
        for (int x = 0; x < pix->w; ++x, sample += 4) {
            unsigned white = 255-sample[3];
            sample[0] += white; sample[1] += white; sample[2] += white; sample[3] = 255;
        }
    }
    draw_pixels(ctx,pix->samples,pix->w,pix->h);
    Js overlay = element(layer, "div", NULL);
    style(overlay, "position", "absolute"); style(overlay, "inset", "0");
    style(overlay, "font", "16px/16px sans-serif");
    style(overlay, "color", "transparent"); style(overlay, "whiteSpace", "pre");
    style(overlay, "userSelect", "text");
    text_layer(overlay, ctx, scale);
    scroll_to(resource(SHEET),0);
#ifdef SMOKE
    smoke_page(b, index, reader.pages);
#endif
}
static void go(Js e, int index)
{
    (void)e;
    clear(resource(PANEL));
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
    clear(resource(PANEL));
    Item *b = book();
    if (!b->mark_count) element(resource(PANEL), "span", "暂无书签");
    for (int i = 0; i < b->mark_count; ++i) {
        char label[48];
        snprintf(label, sizeof label, "第 %u 页", b->marks[i]+1);
        button(resource(PANEL), label, go, b->marks[i]);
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
    clear(resource(PANEL));
    if (!reader.outline) { element(resource(PANEL), "span", "文档没有目录"); return; }
    fz_try(reader.ctx) { outline(element(resource(PANEL), "div", NULL), reader.outline, 0); }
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
            button(resource(PANEL), label, go, s->next);
            ++s->found;
        }
        if (n < 0) message(reader.error);
        ++s->next;
        emscripten_async_call(search_next, s, 0);
    } else {
        if (s->id == search_id && !s->found) element(resource(PANEL), "span", "未找到");
        free(s);
    }
    unwind(mark);
}
static void find_input(Js event, int id)
{
    (void)id;
    ++search_id;
    Js input = event_target(event);
    const char *query = string(input_value(input));
    keep_input(resource(PANEL),input);
    focus_node(input);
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
    clear(resource(PANEL));
    Js input = element(resource(PANEL), "input", NULL);
    attr(input, "placeholder", "搜索文档");
    on_event(input, "input", find_input, 0);
    focus_node(input);
}
void reader_key(const char *key)
{
    if (!strcmp(key, "Escape") || !strcmp(key, "h")) {
        if (has_children(resource(PANEL))) { ++search_id; clear(resource(PANEL)); }
        else back(NIL,0);
    } else if (!strcmp(key,"j") || !strcmp(key,"ArrowRight")) step(NIL,1);
    else if (!strcmp(key,"k") || !strcmp(key,"ArrowLeft")) step(NIL,-1);
    else if (!strcmp(key,"+")) zoom(NIL,1);
    else if (!strcmp(key,"-")) zoom(NIL,-1);
    else if (!strcmp(key,"b")) mark_page(NIL,0);
    else if (!strcmp(key,"B")) marks(NIL,0);
    else if (!strcmp(key,"t")) toc(NIL,0);
    else if (!strcmp(key,"/")) find(NIL,0);
}
static bool touch(int type,const EmscriptenTouchEvent *event,void *unused)
{
    (void)unused;
    if (mode!=READING || !event->numTouches) return false;
    const EmscriptenTouchPoint *a=event->touches;
    double x=a[0].clientX,y=a[0].clientY;
    if (event->numTouches==2 && type!=EMSCRIPTEN_EVENT_TOUCHEND) {
        double d=hypot(a[1].clientX-x,a[1].clientY-y);
        if (type==EMSCRIPTEN_EVENT_TOUCHSTART) { pinch=d; start_zoom=book()->zoom; }
        else if (pinch>0) book()->zoom=fmin(4,fmax(.25,start_zoom*d/pinch));
    } else if (type==EMSCRIPTEN_EVENT_TOUCHSTART) { swipe_x=x; swipe_y=y; pinch=0; }
    else if (type==EMSCRIPTEN_EVENT_TOUCHEND) {
        size_t mark=scope();
        if (pinch) render(book()->page);
        else if (fabs(x-swipe_x)>60 && fabs(y-swipe_y)<45 && book()->zoom<=1)
            step(NIL,x<swipe_x ? 1:-1);
        unwind(mark);
    }
    return false;
}
void reader_touch_init(void)
{
    emscripten_set_touchstart_callback("#explorer",NULL,false,touch);
    emscripten_set_touchmove_callback("#explorer",NULL,false,touch);
    emscripten_set_touchend_callback("#explorer",NULL,false,touch);
}
void read_item(size_t index, Js buffer, bool transient)
{
    size_t length = byte_length(buffer);
    unsigned char *bytes = malloc(length);
    if (!bytes || !length) { free(bytes); message("文件为空或内存不足"); return; }
    copy_bytes(bytes,buffer);
    current = index;
    preview=transient;
    if (preview) temporary=*item_at(index);
    double width = client_width(main_area);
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
    retain(PAGE_LABEL,element(tools, "span", NULL));
    button(tools, "下一页", step, 1);
    button(tools, "−", zoom, -1); button(tools, "+", zoom, 1);
    button(tools, "目录", toc, 0); button(tools, "搜索", find, 0);
    if (!preview) retain(BOOKMARK_BUTTON,button(tools, "☆ 书签", mark_page, 0));
    button(tools, "书签列表", marks, 0);
    retain(PANEL,bar(main_area));
    style(resource(PANEL), "maxHeight", "28vh"); style(resource(PANEL), "overflow", "auto");
    retain(SHEET,element(main_area, "div", NULL));
    style(resource(SHEET), "overflow", "auto"); style(resource(SHEET), "maxHeight", "72vh");
    style(resource(SHEET), "touchAction", "pan-y");
    render(book()->page < reader.pages ? book()->page : reader.pages-1);
}
