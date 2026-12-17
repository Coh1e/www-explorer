#include "reader.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

const char *reader_format(const char *path)
{
    static const char *const extensions[] = {
        "pdf", "epub", "cbz", "fb2", "txt", "svg", "jpeg", "jpg", "jpe",
        "jfif", "png", "jp2", "jpx", "j2k", "jb2", "jbig2"
    };
    const char *ext = strrchr(path, '.');
    if (!ext) return NULL;
    ++ext;
    if (!fz_strcasecmp(ext, "jpeg2000") || !fz_strcasecmp(ext, "jpf")) return "jp2";
    if (!fz_strcasecmp(ext, "j2c")) return "j2k";
    for (size_t i = 0; i < sizeof extensions / sizeof *extensions; ++i)
        if (!fz_strcasecmp(ext, extensions[i])) return extensions[i];
    return NULL;
}

void reader_close(Reader *r)
{
    if (!r->ctx) return;
    fz_drop_stext_page(r->ctx, r->text);
    fz_drop_pixmap(r->ctx, r->pixels);
    fz_drop_outline(r->ctx, r->outline);
    fz_drop_document(r->ctx, r->doc);
    fz_drop_context(r->ctx);
    *r = (Reader){0};
}

/* Start with a zeroed reader. The stream retains its own copy of the bytes. */
int reader_open(Reader *r, const char *path, const unsigned char *data,
                size_t size, float width, float height, float em)
{
    const char *format = reader_format(path);
    reader_close(r);
    if (!format || !data || !size) {
        snprintf(r->error, sizeof r->error, "Unsupported or empty document");
        return -1;
    }
    fz_context *ctx = fz_new_context(NULL, NULL, 32 << 20);
    if (!ctx) {
        snprintf(r->error, sizeof r->error, "Cannot allocate reader context");
        return -1;
    }
    r->ctx = ctx;
    fz_buffer *buf = NULL;
    fz_stream *stream = NULL;
    fz_var(buf);
    fz_var(stream);
    fz_try(ctx) {
        fz_register_document_handlers(ctx);
        buf = fz_new_buffer_from_copied_data(ctx, data, size);
        stream = fz_open_buffer(ctx, buf);
        r->doc = fz_open_document_with_stream(ctx, format, stream);
        if (fz_needs_password(ctx, r->doc))
            fz_throw(ctx, FZ_ERROR_ARGUMENT, "Password protected document");
        if (fz_is_document_reflowable(ctx, r->doc))
            fz_layout_document(ctx, r->doc, width, height, em);
        r->pages = fz_count_pages(ctx, r->doc);
        if (r->pages < 1) fz_throw(ctx, FZ_ERROR_FORMAT, "No pages");
    }
    fz_always(ctx) {
        fz_drop_stream(ctx, stream);
        fz_drop_buffer(ctx, buf);
    }
    fz_catch(ctx) {
        char message[256];
        snprintf(message, sizeof message, "%s", fz_caught_message(ctx));
        reader_close(r);
        snprintf(r->error, sizeof r->error, "%s", message);
        return -1;
    }
    fz_try(ctx) { r->outline = fz_load_outline(ctx, r->doc); }
    fz_catch(ctx) { fz_report_error(ctx); }
    return 0;
}

int reader_render(Reader *r, int index, float scale)
{
    if (index < 0 || index >= r->pages || !isfinite(scale) || scale <= 0) return -1;
    fz_context *ctx = r->ctx;
    fz_page *page = NULL;
    fz_pixmap *pix = NULL;
    fz_device *dev = NULL;
    fz_var(dev);
    fz_var(page);
    fz_var(pix);
    fz_try(ctx) {
        page = fz_load_page(ctx, r->doc, index);
        fz_rect box = fz_bound_page(ctx, page);
        double w = (box.x1 - box.x0) * scale, h = (box.y1 - box.y0) * scale;
        if (!(w > 0 && h > 0 && w <= 16384 && h <= 16384 && w*h <= 32000000))
            fz_throw(ctx, FZ_ERROR_LIMIT, "Invalid or oversized page");
        // Render onto opaque paper while keeping packed RGBA for ImageData.
        fz_matrix transform = fz_scale(scale, scale);
        fz_irect bounds = fz_round_rect(fz_transform_rect(box, transform));
        pix = fz_new_pixmap_with_bbox(ctx, fz_device_rgb(ctx), bounds, NULL, 1);
        if (pix->n != 4 || pix->stride != pix->w * 4)
            fz_throw(ctx, FZ_ERROR_FORMAT, "Expected packed RGBA pixels");
        fz_clear_pixmap_with_value(ctx, pix, 255);
        dev = fz_new_draw_device(ctx, transform, pix);
        fz_run_page(ctx, page, dev, fz_identity, NULL);
        fz_close_device(ctx, dev);
        fz_stext_page *text = fz_new_stext_page_from_page(ctx, page, NULL);
        fz_drop_stext_page(ctx, r->text);
        fz_drop_pixmap(ctx, r->pixels);
        r->text = text;
        r->pixels = pix;
        pix = NULL;
    }
    fz_always(ctx) {
        fz_drop_device(ctx, dev);
        fz_drop_pixmap(ctx, pix);
        fz_drop_page(ctx, page);
    }
    fz_catch(ctx) {
        snprintf(r->error, sizeof r->error, "%s", fz_caught_message(ctx));
        return -1;
    }
    return 0;
}

int reader_search(Reader *r, int index, const char *query, fz_quad *hits, int capacity)
{
    if (index < 0 || index >= r->pages || !query || !hits || capacity <= 0) return -1;
    fz_context *ctx = r->ctx;
    int count;
    fz_try(ctx) { count = fz_search_page_number(ctx, r->doc, index, query, NULL, hits, capacity); }
    fz_catch(ctx) {
        snprintf(r->error, sizeof r->error, "%s", fz_caught_message(ctx));
        return -1;
    }
    return count;
}
