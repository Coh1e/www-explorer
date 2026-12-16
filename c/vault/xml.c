#include "tree.h"
#include <crypto_core_salsa20.h>
#include <stdio.h>
#include <limits.h>

typedef struct {
    U8 key[64], block[64];
    unsigned offset;
    uint32_t counter;
    bool salsa;
} Protection;

static int init_stream(Protection *s,uint32_t alg,const U8 *key,size_t length)
{
    if (alg!=2 && alg!=3) return V_UNSUPPORTED;
    if (!key || !length) return V_FORMAT;
    s->salsa=alg==2;
    if (s->salsa) hash256(key,length,s->key);
    else hash512(key,length,s->key);
    s->offset=64;
    return V_OK;
}

static void mask(Protection *s,U8 *bytes,size_t length)
{
    for (size_t i=0;i<length;i++) {
        if (s->offset==64) {
            if (s->salsa) {
                U8 nonce[16]={0xe8,0x30,0x09,0x4b,0x97,0x20,0x5d,0x2a};
                put64(nonce+8,s->counter++);
                crypto_core_salsa20(s->block,nonce,s->key,NULL);
            } else {
                memset(s->block,0,64);
                br_chacha20_ct_run(s->key,s->key+32,s->counter++,s->block,64);
            }
            s->offset=0;
        }
        bytes[i]^=s->block[s->offset++];
    }
}

static int protect_value(xmlNode *node,Protection *stream,bool encode)
{
    Bytes bytes={0},encoded={0};
    int rc;
    CHECK(!node->children || (!node->children->next && node->children->type==XML_TEXT_NODE),V_UNSUPPORTED);
    const char *s=text(node);
    if (!*s) return V_OK;
    if (encode) {
        TRY(append(&bytes,s,strlen(s)));
        mask(stream,bytes.data,bytes.len);
        TRY(base64_encode(&encoded,bytes.data,bytes.len));
        TRY(replace(node,(char *)encoded.data));
    } else {
        TRY(base64_decode(&bytes,s));
        mask(stream,bytes.data,bytes.len);
        CHECK(!memchr(bytes.data,0,bytes.len),V_UNSUPPORTED);
        TRY(replace(node,(char *)bytes.data));
    }
cleanup:
    bytes_free(&bytes); bytes_free(&encoded);
    return rc;
}

static int process_tree(xmlNode *node,Protection *stream,bool encode)
{
    for (;node;node=node->next) {
        if (node->type!=XML_ELEMENT_NODE) continue;
        xmlChar *flag=xmlGetProp(node,X("Protected"));
        if (flag) {
            bool yes=xmlStrcasecmp(flag,X("True"))==0;
            bool no=xmlStrcasecmp(flag,X("False"))==0;
            xmlFree(flag);
            if (!yes && !no) return V_UNSUPPORTED;
            if (yes) {
                if (!tag(node,"Value")) return V_UNSUPPORTED;
                int rc=protect_value(node,stream,encode);
                if (rc) return rc;
                continue;
            }
        }
        int rc=process_tree(node->children,stream,encode);
        if (rc) return rc;
    }
    return V_OK;
}

int date_encode(uint64_t seconds,char encoded[13])
{
    U8 raw[8];
    put64(raw,seconds);
    Bytes b={0};
    int rc=base64_encode(&b,raw,8);
    if (!rc) memcpy(encoded,b.data,13);
    bytes_free(&b);
    return rc;
}

static int convert_time(xmlNode *node)
{
    unsigned year,month,day,hour,min,sec;
    const char *s=text(node);
    if (strlen(s)!=20 || sscanf(s,"%4u-%2u-%2uT%2u:%2u:%2uZ",
        &year,&month,&day,&hour,&min,&sec)!=6 || s[19]!='Z' ||
        !year || month<1 || month>12 || !day || hour>=24 || min>=60 || sec>=60) return V_FORMAT;
    unsigned days[]={31,28,31,30,31,30,31,31,30,31,30,31};
    if (!(year%4) && (year%100 || !(year%400))) ++days[1];
    if (day>days[month-1]) return V_FORMAT;
    uint64_t y=year-1;
    uint64_t total=y*365+y/4-y/100+y/400+day-1;
    for (unsigned i=1;i<month;i++) total+=days[i-1];
    char b64[13];
    int rc=date_encode(total*86400+hour*3600+min*60+sec,b64);
    return rc ? rc : replace(node,b64);
}

static int upgrade_times(xmlNode *node)
{
    for (;node;node=node->next) {
        if (node->type!=XML_ELEMENT_NODE) continue;
        if ((tag(node->parent,"Times") && (tag(node,"LastModificationTime") ||
            tag(node,"CreationTime") || tag(node,"LastAccessTime") || tag(node,"ExpiryTime") ||
            tag(node,"LocationChanged"))) || tag(node,"DeletionTime") ||
            (tag(node->parent,"Meta") && (tag(node,"DatabaseNameChanged") ||
            tag(node,"DatabaseDescriptionChanged") || tag(node,"DefaultUserNameChanged") ||
            tag(node,"MasterKeyChanged") || tag(node,"RecycleBinChanged") ||
            tag(node,"EntryTemplatesGroupChanged") || tag(node,"SettingsChanged")))) {
            int rc=convert_time(node);
            if (rc) return rc;
        } else {
            int rc=upgrade_times(node->children);
            if (rc) return rc;
        }
    }
    return V_OK;
}

static bool parse_number(const char *s,unsigned *number)
{
    if (!s || !*s) return false;
    unsigned n=0;
    for (;*s;s++) {
        if (*s<'0' || *s>'9' || n>(UINT_MAX-(unsigned)(*s-'0'))/10) return false;
        n=n*10+(*s-'0');
    }
    *number=n; return true;
}
static int old_binary(xmlNode *node,unsigned id,Bytes *target)
{
    xmlChar *index=xmlGetProp(node,X("ID"));
    xmlChar *compressed=xmlGetProp(node,X("Compressed"));
    unsigned number;
    Bytes data={0},raw={0};
    int rc;
    CHECK(parse_number((char *)index,&number) && number==id,V_UNSUPPORTED);
    TRY(base64_decode(&data,text(node)));
    TRY(append(&raw,"\1",1));
    if (compressed && !xmlStrcasecmp(compressed,X("True")))
        TRY(compress_bytes(&raw,(View){data.data,data.len},false));
    else {
        CHECK(!compressed || !xmlStrcasecmp(compressed,X("False")),V_FORMAT);
        TRY(append(&raw,data.data,data.len));
    }
    TRY(field(target,3,raw.data,raw.len));
cleanup:
    xmlFree(index); xmlFree(compressed);
    bytes_free(&data); bytes_free(&raw);
    return rc;
}

static int upgrade(Vault *v)
{
    xmlNode *hash=child(meta(v),"HeaderHash");
    if (hash) {
        U8 digest[32];
        hash256(v->header.data,v->header.len,digest);
        Bytes actual={0};
        int rc=base64_decode(&actual,text(hash));
        bool ok=!rc && actual.len==32 && equal(actual.data,digest,32);
        bytes_free(&actual);
        if (!ok) return V_AUTH;
        discard(hash);
    }
    xmlNode *binaries=child(meta(v),"Binaries");
    if (binaries) {
        unsigned id=0;
        for (xmlNode *p=binaries->children;p;p=p->next) {
            if (p->type!=XML_ELEMENT_NODE) continue;
            if (!tag(p,"Binary")) return V_UNSUPPORTED;
            int rc=old_binary(p,id++,&v->inner);
            if (rc) return rc;
        }
        discard(binaries);
    }
    return upgrade_times(xmlDocGetRootElement(v->doc));
}

static int parse_inner(Vault *v,View *data,Protection *s)
{
    if (v->version==0x30001) {
        Header h;
        int rc=header_parse(&h,&v->header);
        return rc ? rc : init_stream(s,le32(h.f[10].p),h.f[8].p,h.f[8].n);
    }
    uint32_t alg=0;
    View key={0};
    for (;;) {
        const U8 *f=take(data,5);
        if (!f) return V_FORMAT;
        size_t len=le32(f+1);
        const U8 *p=take(data,len);
        if (!p) return V_FORMAT;
        if (!f[0]) {
            if (len) return V_FORMAT;
            break;
        }
        if (f[0]==1 && len==4 && !alg) alg=le32(p);
        else if (f[0]==2 && !key.p) key=(View){p,len};
        else if (f[0]==3 && len) {
            if (p[0]>1) v->readonly=true;
            int rc=field(&v->inner,3,p,len);
            if (rc) return rc;
        } else v->readonly=true;
    }
    return init_stream(s,alg,key.p,key.n);
}

static bool good_id(const char *id)
{
    Bytes bytes={0};
    bool ok=strlen(id)==24 && !base64_decode(&bytes,id) && bytes.len==16 &&
        !equal(bytes.data,(const U8[16]){0},16);
    bytes_free(&bytes);
    return ok;
}
static int validate_node(xmlNode *node,xmlHashTable *ids,unsigned binaries,const char *past)
{
    const char *id=value(node,"UUID");
    if (!good_id(id) || (past ? strcmp(past,id) : xmlHashAddEntry(ids,X(id),node))) return V_FORMAT;
    for (xmlNode *p=node->children;p;p=p->next) {
        int rc=0;
        if (tag(p,"Group") || tag(p,"Entry")) {
            if (!tag(node,"Group")) return V_FORMAT;
            rc=validate_node(p,ids,binaries,NULL);
        } else if (tag(p,"History")) {
            if (past || !tag(node,"Entry")) return V_FORMAT;
            for (xmlNode *h=p->children;h;h=h->next) if (tag(h,"Entry")) {
                rc=validate_node(h,ids,binaries,id);
                if (rc) return rc;
            }
        } else if (tag(p,"Binary")) {
            xmlNode *data=child(p,"Value");
            xmlChar *ref=data ? xmlGetProp(data,X("Ref")) : NULL;
            unsigned n;
            bool ok=parse_number((char *)ref,&n) && n<binaries;
            xmlFree(ref);
            if (!ok) return V_FORMAT;
        }
        if (rc) return rc;
    }
    return V_OK;
}
int validate_tree(Vault *v)
{
    if (!tag(xmlDocGetRootElement(v->doc),"KeePassFile") || !meta(v) || !root_group(v)) return V_FORMAT;
    if (!strcmp(value(meta(v),"RecycleBinUUID"),value(root_group(v),"UUID"))) return V_FORMAT;
    unsigned count=0;
    View data={v->inner.data,v->inner.len};
    while (data.n) {
        const U8 *f=take(&data,5);
        if (!f || f[0]!=3 || !take(&data,le32(f+1))) return V_FORMAT;
        ++count;
    }
    xmlHashTable *ids=xmlHashCreate(128);
    if (!ids) return V_MEMORY;
    int rc=validate_node(root_group(v),ids,count,NULL);
    xmlHashFree(ids,NULL);
    return rc;
}

int load_document(Vault *v,Bytes *plain)
{
    View data={plain->data,plain->len};
    Protection protection={0};
    int rc;
    TRY(parse_inner(v,&data,&protection));
    CHECK(data.n && !memchr(data.p,0,data.n),V_FORMAT);
    for (size_t i=0;i+9<=data.n;i++)
        if (data.p[i]=='<' && !memcmp(data.p+i,"<!DOCTYPE",9)) { rc=V_FORMAT; goto cleanup; }
    v->doc=xmlReadMemory((const char *)data.p,(int)data.n,NULL,"UTF-8",
        XML_PARSE_NO_XXE|XML_PARSE_NO_SYS_CATALOG|XML_PARSE_NOERROR|XML_PARSE_NOWARNING|XML_PARSE_NONET);
    CHECK(v->doc && !v->doc->intSubset && !v->doc->extSubset,V_FORMAT);
    TRY(process_tree(xmlDocGetRootElement(v->doc),&protection,false));
    if (v->version==0x30001) TRY(upgrade(v));
    TRY(validate_tree(v));
cleanup:
    wipe(&protection,sizeof protection);
    xmlResetLastError();
    return rc;
}

int save_document(Vault *v,Bytes *plain,Bytes *header)
{
    int rc;
    U8 key[64],algorithm[]={3,0,0,0};
    Protection stream={0};
    xmlDoc *copy=NULL;
    xmlChar *xml=NULL;
    int n=0;
    TRY(new_header(v,header));
    if (v->needs_41) put32(header->data+8,0x40001);
    TRY(vault_random(key,sizeof key));
    TRY(field(plain,1,algorithm,4));
    TRY(field(plain,2,key,sizeof key));
    TRY(append(plain,v->inner.data,v->inner.len));
    TRY(field(plain,0,NULL,0));
    TRY(init_stream(&stream,3,key,sizeof key));
    copy=xmlCopyDoc(v->doc,1);
    CHECK(copy,V_MEMORY);
    TRY(process_tree(xmlDocGetRootElement(copy),&stream,true));
    xmlDocDumpMemoryEnc(copy,&xml,&n,"UTF-8");
    CHECK(xml && n>0,V_MEMORY);
    TRY(append(plain,xml,n));
cleanup:
    xmlFree(xml); xmlFreeDoc(copy);
    wipe(&stream,sizeof stream); wipe(key,sizeof key);
    return rc;
}

int verify_document(Vault *v,Vault *copy)
{
    if (v->inner.len!=copy->inner.len || !equal(v->inner.data,copy->inner.data,v->inner.len)) return V_VERIFY;
    xmlChar *a=NULL,*b=NULL;
    int n=0,m=0;
    xmlDocDumpMemoryEnc(v->doc,&a,&n,"UTF-8");
    xmlDocDumpMemoryEnc(copy->doc,&b,&m,"UTF-8");
    bool ok=a && b && n>0 && n==m && equal(a,b,n);
    xmlFree(a); xmlFree(b);
    return ok ? V_OK : V_VERIFY;
}
