/* Included by the generated copy of MuPDF's font table. The original archive
   member stays unlinked. Each single-threaded WASM instance owns its cache. */
#include <stdlib.h>
#include <zlib.h>
#include "font-data.h"

static const unsigned char *font_bytes(const unsigned char *data, int *size)
{
    if (data != _binary_DroidSansFallback_ttf) return data;
    static unsigned char *cache;
    if (!cache) {
        uLongf n = _binary_DroidSansFallback_ttf_size;
        unsigned char *buffer = malloc(n);
        if (!buffer || uncompress(buffer, &n, data, sizeof _binary_DroidSansFallback_ttf) != Z_OK ||
            n != _binary_DroidSansFallback_ttf_size) {
            free(buffer);
            *size = 0;
            return NULL;
        }
        cache = buffer;
    }
    return cache;
}
