/* Host-side static asset generator. All element and attribute names are
   build-time constants, never taken from local files or user input. */
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

static FILE *out;
static void begin(const char *name)
{
    out = fopen(name, "wb");
    if (!out) { perror(name); exit(1); }
}
static void end(void)
{
    if (ferror(out) || fclose(out)) { perror("write web asset"); exit(1); }
}

static void tag(const char *name, ...)
{
    va_list ap;
    va_start(ap, name);
    fprintf(out, "<%s", name);
    const char *attr;
    while ((attr = va_arg(ap, const char *))) {
        const char *value = va_arg(ap, const char *);
        fprintf(out, " %s=\"", attr);
        for (; *value; ++value) {
            if (*value == '"') fputs("&quot;", out);
            else if (*value == '&') fputs("&amp;", out);
            else if (*value == '<') fputs("&lt;", out);
            else fputc(*value, out);
        }
        fputc('"', out);
    }
    fputc('>', out);
    va_end(ap);
}
static void close_tag(const char *name) { fprintf(out, "</%s>", name); }
static void page(void)
{
    begin("index.html");
    tag("!DOCTYPE html", NULL);
    tag("html", "lang", "zh-CN", NULL);
    tag("head", NULL);
    tag("meta", "charset", "utf-8", NULL);
    tag("meta", "name", "viewport", "content", "width=device-width, initial-scale=1", NULL);
    tag("meta", "name", "theme-color", "content", "#183c77", NULL);
    tag("meta", "http-equiv", "Content-Security-Policy", "content",
        "default-src 'self'; script-src 'self' 'wasm-unsafe-eval'; worker-src 'self'; "
        "style-src 'self' 'unsafe-inline'; object-src 'none'; base-uri 'none'; form-action 'none'", NULL);
    tag("title", NULL); fputs("www-explorer", out); close_tag("title");
    tag("link", "rel", "manifest", "href", "./manifest.webmanifest", NULL);
    tag("link", "rel", "icon", "href", "./icon-192.png", NULL);
    tag("link", "rel", "apple-touch-icon", "href", "./icon-192.png", NULL);
    close_tag("head");
    tag("body", NULL);
    tag("script", "src", "./app.js", NULL); close_tag("script");
    close_tag("body"); close_tag("html");
    end();
}

static void be32(unsigned char *p, unsigned long n)
{
    p[0] = n >> 24; p[1] = n >> 16; p[2] = n >> 8; p[3] = n;
}
static void chunk(const char *kind, const unsigned char *data, unsigned n)
{
    unsigned char buf[4];
    be32(buf, n);
    fwrite(buf, 1, 4, out);
    fwrite(kind, 1, 4, out);
    uLong crc = crc32(0, (const Bytef *)kind, 4);
    if (n) {
        fwrite(data, 1, n, out);
        crc = crc32(crc, data, n);
    }
    be32(buf, crc);
    fwrite(buf, 1, 4, out);
}

static void icon(unsigned size)
{
    unsigned n = (size*3+1)*size;
    unsigned char *pixels = malloc(n);
    uLongf length = compressBound(n);
    unsigned char *compressed = malloc(length);
    if (!pixels || !compressed) exit(1);
    unsigned char *dst = pixels;
    for (unsigned y = 0; y < size; ++y) {
        *dst++ = 0;
        for (unsigned x = 0; x < size; ++x) {
            unsigned u = x*32/size, v = y*32/size;
            bool tab = u >= 4 && u < 14 && v >= 7 && v < 10;
            bool outer = u >= 4 && u < 28 && v >= 9 && v < 25;
            bool mouth = u >= 6 && u < 26 && v >= 11 && v < 14;
            bool ink = tab || (outer && !mouth);
            *dst++ = ink ? 0x18 : 255;
            *dst++ = ink ? 0x3c : 255;
            *dst++ = ink ? 0x77 : 255;
        }
    }
    if (compress2(compressed, &length, pixels, n, 9) != Z_OK) exit(1);
    free(pixels);
    char filename[64];
    snprintf(filename, sizeof filename, "icon-%u.png", size);
    begin(filename);
    fwrite("\x89PNG\r\n\x1a\n",1,8,out);
    unsigned char header[13] = {0};
    be32(header, size); be32(header+4, size);
    header[8] = 8; header[9] = 2;
    chunk("IHDR", header, sizeof header);
    chunk("IDAT", compressed, length);
    chunk("IEND", NULL, 0);
    free(compressed);
    end();
}

static int pack_font(const char *file, const char *header)
{
    FILE *in = fopen(file, "rb");
    if (!in || fseek(in, 0, SEEK_END)) return 1;
    long size = ftell(in);
    if (size <= 0 || size > 16*1024*1024 || fseek(in, 0, SEEK_SET)) return 1;
    unsigned char *data = malloc(size);
    if (!data || fread(data, 1, size, in) != (size_t)size || fclose(in)) return 1;
    uLongf n = compressBound(size);
    unsigned char *compressed = malloc(n);
    if (!compressed || compress2(compressed, &n, data, size, 9) != Z_OK) return 1;
    begin(header);
    fprintf(out, "const unsigned int _binary_DroidSansFallback_ttf_size = %ld;\n", size);
    fputs("const unsigned char _binary_DroidSansFallback_ttf[] = {\n", out);
    for (uLongf i = 0; i < n; ++i) {
        fprintf(out, "%u,", (unsigned)compressed[i]);
        if (i%32 == 31) fputc('\n', out);
    }
    fputs("};\n", out);
    end();
    free(data); free(compressed);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 3) return pack_font(argv[1], argv[2]);
    if (argc != 1) return 1;
    page();
    icon(192); icon(512);
    begin("manifest.webmanifest");
    fputs("{\"name\":\"www-explorer\",\"short_name\":\"www-explorer\","
          "\"lang\":\"zh-CN\",\"start_url\":\"./\",\"scope\":\"./\","
          "\"display\":\"standalone\",\"background_color\":\"#ffffff\","
          "\"theme_color\":\"#183c77\",\"icons\":["
          "{\"src\":\"icon-192.png\",\"type\":\"image/png\",\"sizes\":\"192x192\"},"
          "{\"src\":\"icon-512.png\",\"type\":\"image/png\",\"sizes\":\"512x512\"}]}\n", out);
    end();
    return 0;
}
