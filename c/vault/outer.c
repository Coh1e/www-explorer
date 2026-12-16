/* KeePass KDBX 3.1 and 4.x envelope. No password or decoded bytes leave
   the caller's memory. Authenticate every v4 block before opening the payload. */
#include "internal.h"
#include <argon2.h>

static const U8 aes_id[16]={0x31,0xc1,0xf2,0xe6,0xbf,0x71,0x43,0x50,0xbe,0x58,0x05,0x21,0x6a,0xfc,0x5a,0xff};
static const U8 chacha_id[16]={0xd6,0x03,0x8a,0x2b,0x8b,0x6f,0x4c,0xb5,0xa5,0x24,0x33,0x9a,0x31,0xdb,0xb5,0x9a};
static const U8 aes_kdf[16]={0xc9,0xd9,0xf3,0x9a,0x62,0x8a,0x44,0x60,0xbf,0x74,0x0d,0x08,0xc1,0x8a,0x4f,0xea};
static const U8 argon_d[16]={0xef,0x63,0x6d,0xdf,0x8c,0x29,0x44,0x4b,0x91,0xf7,0xa9,0xa4,0x03,0xe3,0x0a,0x0c};
static const U8 argon_id[16]={0x9e,0x29,0x8b,0x19,0x56,0xdb,0x47,0x73,0xb2,0x3d,0xfc,0x3e,0xc6,0xf0,0xa1,0xe6};

void hash256(const void *data, size_t n, U8 hash[32])
{
    br_sha256_context ctx;
    br_sha256_init(&ctx); br_sha256_update(&ctx,data,n); br_sha256_out(&ctx,hash);
    wipe(&ctx,sizeof ctx);
}
void hash512(const void *data, size_t n, U8 hash[64])
{
    br_sha512_context ctx;
    br_sha512_init(&ctx); br_sha512_update(&ctx,data,n); br_sha512_out(&ctx,hash);
    wipe(&ctx,sizeof ctx);
}

static int parse_kdf(Header *h)
{
    View v={h->f[11].p,h->f[11].n};
    const U8 *version=take(&v,2);
    if (!version || version[1]!=1) return V_UNSUPPORTED;
    unsigned seen=0;
    while (v.n) {
        U8 type=*take(&v,1);
        if (!type) {
            if (v.n) return V_FORMAT;
            if (h->kdf==AES_KDF) return seen==7 && h->salt.n==32 ? V_OK : V_FORMAT;
            return seen==123 && h->salt.n>=8 ? V_OK : V_FORMAT;
        }
        const U8 *length=take(&v,4);
        if (!length) return V_FORMAT;
        uint32_t n=le32(length);
        const U8 *key=take(&v,n);
        length=take(&v,4);
        if (!key || !length || !n) return V_FORMAT;
        uint32_t size=le32(length);
        const U8 *value=take(&v,size);
        if (!value) return V_FORMAT;
        unsigned flag=0;
        if (n==5 && !memcmp(key,"$UUID",5) && type==0x42 && size==16) {
            if (!memcmp(value,aes_kdf,16)) h->kdf=AES_KDF;
            else if (!memcmp(value,argon_d,16)) h->kdf=ARGON_D;
            else if (!memcmp(value,argon_id,16)) h->kdf=ARGON_ID;
            else return V_UNSUPPORTED;
            flag=1;
        } else if (n!=1) return V_UNSUPPORTED;
        else if (*key=='S' && type==0x42 && size<=256) {
            h->salt=(Field){(U8 *)value,size}; flag=2;
        } else if (type==5 && size==8) {
            if (*key=='R') { h->rounds=le64(value); flag=4; }
            if (*key=='I') { h->rounds=le64(value); flag=8; }
            if (*key=='M') { h->memory=le64(value); flag=16; }
        } else if (type==4 && size==4) {
            if (*key=='P') { h->parallel=le32(value); flag=32; }
            if (*key=='V') { h->revision=le32(value); flag=64; }
        }
        if (!flag || (seen&flag)) return V_UNSUPPORTED;
        seen|=flag;
    }
    return V_FORMAT;
}

static int read_header(Header *h, View *v)
{
    *h=(Header){0};
    const U8 *start=take(v,12);
    if (!start || le32(start)!=0x9aa2d903 || le32(start+4)!=0xb54bfb67) return V_FORMAT;
    h->version=le32(start+8);
    bool old=h->version==0x30001;
    if (!old && h->version!=0x40000 && h->version!=0x40001) return V_UNSUPPORTED;
    for (;;) {
        const U8 *f=take(v,old?3:5);
        if (!f) return V_FORMAT;
        U8 id=f[0];
        size_t size=old ? (size_t)f[1]+256u*f[2] : le32(f+1);
        U8 *p=(U8 *)take(v,size);
        if (!p) return V_FORMAT;
        if (id>=13) h->unknown=true;
        else {
            if (h->f[id].p) return V_FORMAT;
            h->f[id]=(Field){p,size};
        }
        if (!id) break;
    }
    Field *f=h->f;
    if (f[2].n!=16 || f[3].n!=4 || f[4].n!=32 || le32(f[3].p)>1) return V_FORMAT;
    h->aes=!memcmp(f[2].p,aes_id,16);
    if (!h->aes && memcmp(f[2].p,chacha_id,16)) return V_UNSUPPORTED;
    if (f[7].n!=(h->aes ? 16u : 12u)) return V_FORMAT;
    h->gzip=le32(f[3].p)!=0;
    if (old) {
        if (f[5].n!=32 || f[6].n!=8 || f[8].n!=32 || f[9].n!=32 || f[10].n!=4) return V_FORMAT;
        h->salt=f[5]; h->rounds=le64(f[6].p);
        return V_OK;
    }
    if (f[5].p || f[6].p || f[8].p || f[9].p || f[10].p) h->unknown=true;
    return parse_kdf(h);
}
int header_parse(Header *h, Bytes *b)
{
    View data={b->data,b->len};
    int rc=read_header(h,&data);
    return rc ? rc : data.n ? V_FORMAT : V_OK;
}

typedef struct { U8 cipher[32], mac[64]; } Keys;
static int derive(const Header *h, const U8 key[32], Keys *keys)
{
    U8 input[65]={0};
    int rc=V_OK;
    memcpy(input,h->f[4].p,32);
    U8 *transformed=input+32;
    if (h->kdf==AES_KDF) {
        CHECK(h->rounds<=1000000000,V_LIMIT);
        br_aes_ct_cbcenc_keys aes;
        br_aes_ct_cbcenc_init(&aes,h->salt.p,32);
        memcpy(transformed,key,32);
        for (uint64_t i=0;i<h->rounds;i++) {
            U8 iv[16]={0};
            br_aes_ct_cbcenc_run(&aes,iv,transformed,16);
            memset(iv,0,sizeof iv);
            br_aes_ct_cbcenc_run(&aes,iv,transformed+16,16);
            wipe(iv,sizeof iv);
        }
        wipe(&aes,sizeof aes);
        hash256(transformed,32,transformed);
    } else {
        CHECK(h->memory>=8192 && h->memory<=(1ull<<30) && h->memory%1024==0 &&
            h->rounds && h->rounds<=(16ull<<30)/h->memory &&
            h->parallel && h->parallel<=h->memory/8192 &&
            (h->revision==0x10 || h->revision==0x13),V_LIMIT);
        int err=argon2_hash((uint32_t)h->rounds,(uint32_t)(h->memory/1024),h->parallel,
            key,32,h->salt.p,h->salt.n,transformed,32,NULL,0,
            h->kdf==ARGON_D ? Argon2_d : Argon2_id,h->revision);
        CHECK(err==ARGON2_OK,V_LIMIT);
    }
    input[64]=1;
    hash256(input,64,keys->cipher);
    hash512(input,65,keys->mac);
cleanup:
    wipe(input,sizeof input);
    return rc;
}

static void auth(const Keys *keys,uint64_t i,const U8 *p,size_t n,U8 tag[32])
{
    U8 input[72], subkey[64];
    put64(input,i);
    memcpy(input+8,keys->mac,64);
    hash512(input,72,subkey);
    br_hmac_key_context k;
    br_hmac_context mac;
    br_hmac_key_init(&k,&br_sha256_vtable,subkey,64);
    br_hmac_init(&mac,&k,32);
    if (i!=UINT64_MAX) {
        put32(input+8,n);
        br_hmac_update(&mac,input,12);
    }
    if (n) br_hmac_update(&mac,p,n);
    br_hmac_out(&mac,tag);
    wipe(&mac,sizeof mac); wipe(&k,sizeof k);
    wipe(input,sizeof input); wipe(subkey,sizeof subkey);
}

static int crypt_body(const Header *h,const Keys *keys,Bytes *b,bool encode)
{
    if (!h->aes) {
        br_chacha20_ct_run(keys->cipher,h->f[7].p,0,b->data,b->len);
        return V_OK;
    }
    U8 iv[16];
    memcpy(iv,h->f[7].p,16);
    if (encode) {
        unsigned pad=16-b->len%16;
        int rc=reserve(b,pad);
        if (rc) return rc;
        memset(b->data+b->len,pad,pad); b->len+=pad;
        br_aes_ct_cbcenc_keys k;
        br_aes_ct_cbcenc_init(&k,keys->cipher,32);
        br_aes_ct_cbcenc_run(&k,iv,b->data,b->len);
        wipe(&k,sizeof k);
    } else {
        if (!b->len || b->len%16) return V_FORMAT;
        br_aes_ct_cbcdec_keys k;
        br_aes_ct_cbcdec_init(&k,keys->cipher,32);
        br_aes_ct_cbcdec_run(&k,iv,b->data,b->len);
        wipe(&k,sizeof k);
        unsigned pad=b->data[b->len-1];
        unsigned bad=pad==0 || pad>16;
        for (unsigned i=0;i<16;i++) bad|=(i<pad) & (b->data[b->len-1-i]!=pad);
        if (bad) return V_AUTH;
        b->len-=pad;
    }
    return V_OK;
}

static int old_blocks(const Header *h,Bytes *out,View v)
{
    const U8 *start=take(&v,32);
    if (!start || !equal(start,h->f[9].p,32)) return V_AUTH;
    for (uint32_t i=0;;++i) {
        const U8 *block=take(&v,40);
        if (!block || le32(block)!=i) return V_FORMAT;
        size_t n=le32(block+36);
        const U8 *data=take(&v,n);
        if (!data) return V_FORMAT;
        U8 hash[32]={0};
        if (n) hash256(data,n,hash);
        if (!equal(hash,block+4,32)) return V_AUTH;
        if (!n) return v.n ? V_FORMAT : V_OK;
        int rc=append(out,data,n);
        if (rc) return rc;
    }
}

int decode_outer(Vault *v, View src, Bytes *plain)
{
    Header h;
    Keys keys={0};
    Bytes raw={0},body={0};
    U8 hash[32];
    int rc;
    const U8 *start=src.p;
    CHECK(src.n<=MAX_DATA,V_LIMIT);
    TRY(read_header(&h,&src));
    v->readonly=h.unknown;
    v->version=h.version;
    size_t length=(size_t)(src.p-start);
    TRY(append(&v->header,start,length));
    if (h.version==0x30001) {
        TRY(derive(&h,v->key,&keys));
        TRY(append(&raw,src.p,src.n));
        TRY(crypt_body(&h,&keys,&raw,false));
        TRY(old_blocks(&h,&body,(View){raw.data,raw.len}));
    } else {
        const U8 *tags=take(&src,64);
        hash256(start,length,hash);
        CHECK(tags && equal(tags,hash,32),V_FORMAT);
        TRY(derive(&h,v->key,&keys));
        auth(&keys,UINT64_MAX,start,length,hash);
        CHECK(equal(tags+32,hash,32),V_AUTH);
        for (uint64_t i=0;;i++) {
            const U8 *block=take(&src,36);
            CHECK(block,V_FORMAT);
            size_t n=le32(block+32);
            const U8 *data=take(&src,n);
            CHECK(data,V_FORMAT);
            auth(&keys,i,data,n,hash);
            CHECK(equal(block,hash,32),V_AUTH);
            if (!n) break;
            TRY(append(&body,data,n));
        }
        CHECK(!src.n && body.len,V_FORMAT);
        TRY(crypt_body(&h,&keys,&body,false));
    }
    if (h.gzip) TRY(compress_bytes(plain,(View){body.data,body.len},false));
    else { *plain=body; body=(Bytes){0}; }
cleanup:
    bytes_free(&raw); bytes_free(&body); wipe(&keys,sizeof keys);
    return rc;
}

static int upgrade_header(Header *old,Bytes *header)
{
    Bytes dict={0};
    int rc;
    U8 start[12]={3,0xd9,0xa2,0x9a,0x67,0xfb,0x4b,0xb5,0,0,4,0};
    TRY(append(header,start,12));
    for (int i=1;i<=7;i++) {
        if (i==5 || i==6 || !old->f[i].p) continue;
        TRY(field(header,i,old->f[i].p,old->f[i].n));
    }
    TRY(append(&dict,"\0\1",2));
    const char *names[]={"$UUID","R","S"};
    const U8 *values[]={aes_kdf,old->f[6].p,old->f[5].p};
    unsigned lengths[]={16,8,32};
    for (int i=0;i<3;i++) {
        TRY(field(&dict,i==1 ? 5 : 0x42,names[i],strlen(names[i])));
        U8 len[4]; put32(len,lengths[i]);
        TRY(append(&dict,len,4)); TRY(append(&dict,values[i],lengths[i]));
    }
    TRY(append(&dict,"",1));
    TRY(field(header,11,dict.data,dict.len));
    TRY(field(header,0,"\r\n\r\n",4));
cleanup:
    bytes_free(&dict);
    return rc;
}

int new_header(Vault *v,Bytes *header)
{
    Header old;
    int rc=header_parse(&old,&v->header);
    if (rc) return rc;
    if (old.version==0x30001) return upgrade_header(&old,header);
    return append(header,v->header.data,v->header.len);
}

int encode_outer(Vault *v, Bytes *header, const Bytes *plain, Bytes *out)
{
    Header h;
    Bytes body={0};
    Keys keys={0};
    U8 hash[32];
    int rc;
    TRY(header_parse(&h,header));
    CHECK(h.version>=0x40000 && !h.unknown,V_UNSUPPORTED);
    TRY(vault_random(h.f[4].p,32));
    TRY(vault_random(h.f[7].p,h.f[7].n));
    TRY(vault_random(h.salt.p,h.salt.n));
    TRY(derive(&h,v->key,&keys));
    if (h.gzip) TRY(compress_bytes(&body,(View){plain->data,plain->len},true));
    else TRY(append(&body,plain->data,plain->len));
    TRY(crypt_body(&h,&keys,&body,true));
    TRY(append(out,header->data,header->len));
    hash256(header->data,header->len,hash);
    TRY(append(out,hash,32));
    auth(&keys,UINT64_MAX,header->data,header->len,hash);
    TRY(append(out,hash,32));
    for (uint64_t i=0,offset=0;;++i) {
        size_t n=body.len-offset;
        if (n>1048576) n=1048576;
        U8 block[36];
        auth(&keys,i,body.data+offset,n,block);
        put32(block+32,n);
        TRY(append(out,block,36));
        TRY(append(out,body.data+offset,n));
        if (!n) break;
        offset+=n;
    }
cleanup:
    bytes_free(&body); wipe(&keys,sizeof keys);
    return rc;
}
