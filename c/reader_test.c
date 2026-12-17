#include "reader.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int check(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); return 1; }
    int failed = 1;
    Reader r = {0};
    unsigned char *data = NULL;
    if (fseek(f, 0, SEEK_END)) goto done;
    long size = ftell(f);
    if (size <= 0 || fseek(f, 0, SEEK_SET)) goto done;
    data = malloc(size);
    if (!data || fread(data, 1, size, f) != (size_t)size) goto done;
    if (reader_open(&r, path, data, size, 480, 640, 16)) goto done;
    free(data);
    data = NULL;
    fz_quad hits[8];
    for (int i = 0; i < r.pages; ++i) {
        if (reader_render(&r, i, 1) || !r.pixels || !r.text ||
            r.pixels->w < 1 || r.pixels->h < 1 || r.pixels->n != 4) goto done;
        if (r.pixels->stride != 4 * r.pixels->w) goto done;
        if (strstr(path, "search-demo.pdf") || strstr(path, "vector.svg")) {
            // Both fixtures have unpainted corners. The canvas needs opaque white.
            const unsigned char *p = r.pixels->samples;
            if (memcmp(p, "\xff\xff\xff\xff", 4)) goto done;
            for (int y = 0; y < r.pixels->h; ++y)
                for (int x = 0; x < r.pixels->w; ++x)
                    if (p[y * r.pixels->stride + 4*x + 3] != 255) goto done;
        }
        int count = reader_search(&r, i, "Explorer", hits, 8);
        if (count < 0 || (strstr(path, "search-") && !count)) goto done;
    }
    printf("OK %s %d pages %dx%d\n", path, r.pages, r.pixels->w, r.pixels->h);
    failed = 0;
done:
    if (failed) fprintf(stderr, "FAIL %s %s\n", path, r.error);
    reader_close(&r);
    free(data);
    fclose(f);
    return failed;
}

int main(int argc, char **argv)
{
    int failed = argc < 2;
    for (int i = 1; i < argc; ++i) failed |= check(argv[i]);
    return failed;
}
