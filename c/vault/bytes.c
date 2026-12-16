#include "internal.h"
#include <zlib.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bcrypt.h>
#else
#include <unistd.h>
extern int getentropy(void *, size_t);
#endif

void wipe(void *data, size_t n)
{
    volatile U8 *p = data;
    while (n--) *p++ = 0;
}
bool equal(const void *a, const void *b, size_t n)
{
    const U8 *x=a, *y=b;
    volatile unsigned diff = 0;
    for (size_t i=0;i<n;i++) diff |= x[i]^y[i];
    return diff == 0;
}
void bytes_free(Bytes *b)
{
    wipe(b->data,b->cap); free(b->data);
    *b = (Bytes){0};
}
int reserve(Bytes *b,size_t n)
{
    if (n > MAX_DATA-b->len) return V_LIMIT;
    if (n <= b->cap-b->len) return V_OK;
    size_t cap = b->cap ? b->cap : 64;
    while (cap < b->len+n) cap *= 2;
    U8 *data=malloc(cap);
    if (!data) return V_MEMORY;
    if (b->len) memcpy(data,b->data,b->len);
    wipe(b->data,b->cap); free(b->data);
    b->data=data; b->cap=cap;
    return V_OK;
}
int append(Bytes *b, const void *data, size_t n)
{
    int rc=reserve(b,n);
    if (rc) return rc;
    if (n) memcpy(b->data+b->len,data,n);
    b->len+=n;
    return V_OK;
}
int field(Bytes *b, U8 tag, const void *data, size_t n)
{
    if (n>MAX_DATA) return V_LIMIT;
    U8 hdr[5]={tag};
    put32(hdr+1,n);
    int rc=append(b,hdr,5);
    return rc ? rc : append(b,data,n);
}
int vault_random(void *out, size_t n)
{
    if (n > 256) return V_LIMIT;
#ifdef _WIN32
    return BCryptGenRandom(NULL,out,(ULONG)n,BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0 ? V_RANDOM : V_OK;
#else
    return getentropy(out,n) ? V_RANDOM : V_OK;
#endif
}

static int choose(unsigned range,unsigned *out)
{
    U8 value;
    do {
        if (vault_random(&value,1)) return V_RANDOM;
    } while (value >= 256/range*range);
    *out=value%range;
    wipe(&value,1);
    return V_OK;
}
int vault_password(char pw[17])
{
    const char alnum[]="ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnpqrstuvwxyz23456789";
    int rc;
    for (;;) {
        unsigned special, classes=0;
        TRY(choose(16,&special));
        for (unsigned i=0;i<16;i++) {
            unsigned pos;
            TRY(choose(i==special ? 3 : sizeof alnum-1,&pos));
            char c = i==special ? "!@#"[pos] : alnum[pos];
            if (c>='A' && c<='Z') classes|=1;
            if (c>='a' && c<='z') classes|=2;
            if (c>='2' && c<='9') classes|=4;
            pw[i]=c;
        }
        if (classes==7) { pw[16]=0; return V_OK; }
    }
cleanup:
    wipe(pw,17); return rc;
}

int compress_bytes(Bytes *out, View src, bool encode)
{
    z_stream z={0};
    if (src.n > MAX_DATA) return V_LIMIT;
    int status = encode ? deflateInit2(&z,6,Z_DEFLATED,15+16,8,Z_DEFAULT_STRATEGY)
                        : inflateInit2(&z,15+16);
    if (status!=Z_OK) return V_MEMORY;
    z.next_in=(Bytef *)src.p; z.avail_in=(uInt)src.n;
    int rc=V_OK;
    do {
        TRY(reserve(out,16384));
        z.next_out=out->data+out->len;
        z.avail_out=16384;
        status=encode ? deflate(&z,Z_FINISH) : inflate(&z,Z_NO_FLUSH);
        out->len+=16384-z.avail_out;
    } while (status==Z_OK);
    CHECK(status==Z_STREAM_END && !z.avail_in,V_FORMAT);
cleanup:
    if (encode) deflateEnd(&z); else inflateEnd(&z);
    return rc;
}

static const char alphabet[]="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
int base64_encode(Bytes *out, const U8 *src, size_t n)
{
    if (n > MAX_DATA) return V_LIMIT;
    int rc=reserve(out,((n+2)/3)*4+1);
    if (rc) return rc;
    for (size_t i=0;i<n;i+=3) {
        unsigned v = (unsigned)src[i]<<16;
        if (i+1<n) v |= (unsigned)src[i+1]<<8;
        if (i+2<n) v |= src[i+2];
        out->data[out->len++]=alphabet[v>>18];
        out->data[out->len++]=alphabet[(v>>12)&63];
        out->data[out->len++]=i+1<n ? alphabet[(v>>6)&63] : '=';
        out->data[out->len++]=i+2<n ? alphabet[v&63] : '=';
    }
    out->data[out->len]=0;
    return V_OK;
}
int base64_decode(Bytes *out, const char *text)
{
    unsigned bits=0, acc=0, pad=0;
    int rc=reserve(out,strlen(text)+1);
    if (rc) return rc;
    for (const char *p=text; *p; ++p) {
        if (strchr(" \t\r\n",*p)) continue;
        if (*p=='=') { if (++pad>2) return V_FORMAT; continue; }
        const char *hit=strchr(alphabet,*p);
        if (!hit || pad) return V_FORMAT;
        acc=acc<<6 | (unsigned)(hit-alphabet);
        bits+=6;
        if (bits>=8) {
            bits-=8;
            out->data[out->len++]=(U8)(acc>>bits);
        }
    }
    out->data[out->len]=0;
    return bits==pad*2 && !(acc&((1u<<bits)-1)) ? V_OK : V_FORMAT;
}
