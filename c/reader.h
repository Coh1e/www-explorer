#ifndef EXPLORER_READER_H
#define EXPLORER_READER_H
#include <mupdf/fitz.h>

typedef struct {
    fz_context *ctx;
    fz_document *doc;
    fz_pixmap *pixels;
    fz_stext_page *text;
    fz_outline *outline;
    int pages;
    char error[256];
} Reader;

const char *reader_format(const char *path);
int reader_open(Reader *reader, const char *path, const unsigned char *data,
                size_t size, float width, float height, float em);
int reader_render(Reader *reader, int page, float scale);
int reader_search(Reader *reader, int page, const char *query, fz_quad *hits, int capacity);
void reader_close(Reader *reader);
#endif
