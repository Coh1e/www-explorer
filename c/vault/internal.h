#ifndef EXPLORER_VAULT_INTERNAL_H
#define EXPLORER_VAULT_INTERNAL_H
#include "vault.h"
#include <stdlib.h>
#include <string.h>
#include <bearssl.h>

typedef unsigned char U8;
typedef struct { const U8 *p; size_t n; } View;
typedef struct { U8 *p; size_t n; } Field;
typedef struct {
    Field f[13], salt;
    uint32_t version, parallel, revision;
    uint64_t rounds, memory;
    bool aes, gzip, unknown;
    enum { AES_KDF, ARGON_D, ARGON_ID } kdf;
} Header;

struct Vault {
    Bytes header, inner;
    xmlDoc *doc;
    U8 key[32], source[32], candidate[32];
    bool pending, readonly, needs_41;
    uint32_t version;
};

#define MAX_DATA ((size_t)512*1024*1024)
#define TRY(expr) do { rc = (expr); if (rc) goto cleanup; } while(0)
#define CHECK(test, err) do { if (!(test)) { rc = (err); goto cleanup; } } while(0)

static inline uint32_t le32(const U8 *p)
{
    return p[0] | (uint32_t)p[1]<<8 | (uint32_t)p[2]<<16 | (uint32_t)p[3]<<24;
}
static inline uint64_t le64(const U8 *p) { return le32(p) | (uint64_t)le32(p+4)<<32; }
static inline void put32(U8 *p, uint32_t x)
{
    for (int i=0;i<4;i++) p[i]=(U8)(x>>(8*i));
}
static inline void put64(U8 *p, uint64_t x)
{
    put32(p,(uint32_t)x); put32(p+4,(uint32_t)(x>>32));
}
static inline const U8 *take(View *v, size_t n)
{
    if (v->n < n) return NULL;
    const U8 *p = v->p;
    v->p += n; v->n -= n;
    return p;
}

int reserve(Bytes *b, size_t extra);
int append(Bytes *b, const void *data, size_t n);
int field(Bytes *b, U8 tag, const void *data, size_t n);
int compress_bytes(Bytes *out, View src, bool encode);
void hash256(const void *data, size_t n, U8 hash[32]);
void hash512(const void *data, size_t n, U8 hash[64]);
bool equal(const void *a, const void *b, size_t n);
int header_parse(Header *h, Bytes *b);
int new_header(Vault *v, Bytes *header);
int decode_outer(Vault *v, View source, Bytes *plain);
int encode_outer(Vault *v, Bytes *header, const Bytes *plain, Bytes *out);
int load_document(Vault *v, Bytes *plain);
int save_document(Vault *v, Bytes *plain, Bytes *header);
int verify_document(Vault *v, Vault *copy);
int validate_tree(Vault *v);
int base64_encode(Bytes *out, const U8 *src, size_t n);
int base64_decode(Bytes *out, const char *text);
#endif
