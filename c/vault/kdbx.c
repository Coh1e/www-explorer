#include "tree.h"
#include <libxml/xmlmemory.h>

/* The vault is the sole libxml2 consumer. Its document trees, string buffers
   and parser allocations must be erased even on an error path. */
typedef union { size_t size; max_align_t alignment; } Prefix;
static void *secure_alloc(size_t n)
{
    if (n>SIZE_MAX-sizeof(Prefix)) return NULL;
    Prefix *p=malloc(sizeof *p+n);
    if (!p) return NULL;
    p->size=n;
    return p+1;
}
static void secure_free(void *ptr)
{
    if (!ptr) return;
    Prefix *p=(Prefix *)ptr-1;
    wipe(ptr,p->size); free(p);
}
static void *secure_resize(void *ptr,size_t n)
{
    if (!ptr) return secure_alloc(n);
    if (!n) { secure_free(ptr); return NULL; }
    size_t old=((Prefix *)ptr)[-1].size;
    void *out=secure_alloc(n);
    if (out) {
        memcpy(out,ptr,n<old?n:old);
        secure_free(ptr);
    }
    return out;
}
static char *secure_copy(const char *p)
{
    size_t len=strlen(p)+1;
    char *out=secure_alloc(len);
    if (out) memcpy(out,p,len);
    return out;
}

static int open_key(Vault **out,const void *data,size_t n,const U8 key[32])
{
    static bool initialized;
    *out=NULL;
    if (!data || n<12) return V_FORMAT;
    if (!initialized) {
        if (xmlMemSetup(secure_free,secure_alloc,secure_resize,secure_copy)) return V_MEMORY;
        xmlInitParser();
        initialized=true;
    }
    Vault *v=calloc(1,sizeof *v);
    if (!v) return V_MEMORY;
    memcpy(v->key,key,32);
    Bytes plain={0};
    int rc=decode_outer(v,(View){data,n},&plain);
    if (!rc) rc=load_document(v,&plain);
    bytes_free(&plain);
    if (rc) { vault_close(v); return rc; }
    hash256(data,n,v->source);
    *out=v;
    return V_OK;
}

int vault_open(Vault **out,const void *data,size_t n,const char *password)
{
    U8 key[32];
    hash256(password,strlen(password),key);
    hash256(key,sizeof key,key);
    int rc=open_key(out,data,n,key);
    wipe(key,sizeof key);
    return rc;
}
void vault_close(Vault *v)
{
    if (!v) return;
    xmlFreeDoc(v->doc);
    bytes_free(&v->header); bytes_free(&v->inner);
    wipe(v,sizeof *v); free(v);
}
xmlDoc *vault_doc(Vault *v) { return v->doc; }

int vault_prepare(Vault *v,Bytes *out)
{
    v->pending=false;
    if (out->len || v->readonly) return V_UNSUPPORTED;
    Bytes header={0},plain={0};
    Vault *check=NULL;
    int rc;
    TRY(validate_tree(v));
    TRY(save_document(v,&plain,&header));
    TRY(encode_outer(v,&header,&plain,out));
    bytes_free(&plain);
    TRY(open_key(&check,out->data,out->len,v->key));
    CHECK(check->header.len==header.len && equal(check->header.data,header.data,header.len),V_VERIFY);
    TRY(verify_document(v,check));
    memcpy(v->candidate,check->source,32);
    v->pending=true;
cleanup:
    vault_close(check); bytes_free(&header); bytes_free(&plain);
    if (rc) bytes_free(out);
    return rc;
}

int vault_check_source(Vault *v,const void *bytes,size_t n)
{
    U8 hash[32];
    hash256(bytes,n,hash);
    return equal(hash,v->source,32) ? V_OK : V_CONFLICT;
}
int vault_finish(Vault *v,const void *bytes,size_t n)
{
    if (!v->pending) return V_READBACK;
    U8 hash[32];
    hash256(bytes,n,hash);
    if (!equal(hash,v->candidate,32)) return V_READBACK;
    memcpy(v->source,hash,32);
    v->pending=false;
    return V_OK;
}
