#ifndef EXPLORER_APP_H
#define EXPLORER_APP_H
#include "dom.h"
#include "../catalog.h"
#include "../reader.h"

typedef struct {
    FileRow row;
    char *title, *author;
    int page;
    float zoom;
    unsigned *marks;
    int mark_count;
} Item;

enum Mode { HOME, LIST, READING, VAULT, PREVIEW };
extern enum Mode mode;
#define main_area resource(MAIN)
#define notice resource(NOTICE)
extern int session;

Js bar(Js parent);
Js button(Js parent, const char *label, Handler action, int id);
void message(const char *s);
void clear(Js el);
void px(Js el, const char *prop, double value);
void show_list(void);
void open_item(size_t index);
void close_reader(void);
Item *item_at(size_t index);
void read_item(size_t index, Js bytes, bool preview);
void reader_touch_init(void);
double client_width(Js node);
void scroll_to(Js node,double top);
void reader_key(const char *key);
void choose_directory(Js handle);
void choose_files(Js files);
#ifdef SMOKE
Js fetch_sample(const char *url);
Js test_text(Js node);
void smoke_start(void);
void smoke_checkpoint(void);
void smoke_progress(size_t count);
void smoke_list(size_t count);
void smoke_page(const Item *item, int page, int pages);
#endif
#endif
