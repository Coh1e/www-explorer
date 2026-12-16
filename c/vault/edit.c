#include "tree.h"
#include <time.h>
#include <errno.h>

const char *const field_names[5]={"Title","UserName","Password","URL","Notes"};
static const char zero_id[]="AAAAAAAAAAAAAAAAAAAAAA==";

static xmlNode *string_field(xmlNode *entry,const char *key)
{
    for (xmlNode *n=entry->children;n;n=n->next)
        if (tag(n,"String") && !strcmp(value(n,"Key"),key)) return n;
    return NULL;
}
const char *vault_field(xmlNode *entry,int index)
{
    if (!entry || index<0 || index>=5) return "";
    return value(string_field(entry,field_names[index]),"Value");
}
static xmlNode *find(xmlNode *n,const char *id)
{
    if (!strcmp(value(n,"UUID"),id)) return n;
    if (tag(n,"Group")) for (xmlNode *p=n->children;p;p=p->next) {
        if (!tag(p,"Entry") && !tag(p,"Group")) continue;
        xmlNode *match=find(p,id);
        if (match) return match;
    }
    return NULL;
}
xmlNode *vault_find(Vault *v,const char *id)
{
    return id && *id ? find(root_group(v),id) : NULL;
}
bool vault_readonly(Vault *v) { return v->readonly; }
bool vault_in_trash(Vault *v,xmlNode *n)
{
    const char *bin=value(meta(v),"RecycleBinUUID");
    if (!*bin) return false;
    for (;n;n=n->parent)
        if (tag(n,"Group") && !strcmp(value(n,"UUID"),bin)) return true;
    return false;
}
bool vault_searchable(Vault *v,xmlNode *node)
{
    if (vault_in_trash(v,node)) return false;
    for (xmlNode *p=node;p;p=p->parent) if (tag(p,"Group")) {
        const xmlChar *enabled=X(value(p,"EnableSearching"));
        if (!xmlStrcasecmp(enabled,X("False"))) return false;
        if (!xmlStrcasecmp(enabled,X("True"))) return true;
    }
    return true;
}

static xmlNode *ensure(xmlNode *parent,const char *name)
{
    xmlNode *node=child(parent,name);
    return node ? node : xmlNewChild(parent,NULL,X(name),NULL);
}
static bool name_valid(const char *name)
{
    return name && name[strspn(name," \r\t\n")]!=0;
}
static int fresh(xmlNode *node,const char *stamp)
{
    U8 id[16];
    int rc=vault_random(id,sizeof id);
    if (rc) return rc;
    id[6]=(id[6]&15)|64; id[8]=(id[8]&63)|128;
    Bytes b={0};
    rc=base64_encode(&b,id,sizeof id);
    if (!rc) rc=set_value(node,"UUID",(const char *)b.data);
    bytes_free(&b);
    if (rc) return rc;
    TRY(set_value(node,"IconID",tag(node,"Group") ? "48" : "0"));
    xmlNode *times=ensure(node,"Times");
    CHECK(times,V_MEMORY);
    const char *fields[]={"CreationTime","LastModificationTime","LastAccessTime","ExpiryTime","LocationChanged"};
    for (unsigned i=0;i<5;i++) TRY(set_value(times,fields[i],stamp));
    TRY(set_value(times,"Expires","False"));
    TRY(set_value(times,"UsageCount","0"));
cleanup:
    return rc;
}

static int apply_fields(Vault *v,xmlNode *entry,const Change *change)
{
    xmlNode *policy=child(meta(v),"MemoryProtection");
    static const char *keys[]={"ProtectTitle","ProtectUserName","ProtectPassword","ProtectURL","ProtectNotes"};
    for (int i=0;i<5;i++) {
        const char *s=change->fields[i];
        if (!s) return V_INVALID;
        xmlNode *field=string_field(entry,field_names[i]);
        if (field && !strcmp(s,value(field,"Value"))) continue;
        if (!field) {
            field=xmlNewChild(entry,NULL,X("String"),NULL);
            if (!field || set_value(field,"Key",field_names[i])) return V_MEMORY;
        }
        int rc=set_value(field,"Value",s);
        if (rc) return rc;
        if (i==2 || xmlStrEqual(X(value(policy,keys[i])),X("True"))) {
            if (!xmlSetProp(child(field,"Value"),X("Protected"),X("True"))) return V_MEMORY;
        }
    }
    return V_OK;
}

static uint64_t utf16(const char *str)
{
    uint64_t size=0;
    for (const U8 *p=(const U8 *)str;*p;p++)
        if ((*p&0xc0)!=0x80) size+=*p>=0xf0 ? 4 : 2;
    return size;
}
static uint64_t binary_size(Vault *v,xmlNode *binary)
{
    xmlNode *content=child(binary,"Value");
    if (!content) return 0;
    xmlChar *ref=xmlGetProp(content,X("Ref"));
    if (!ref) return 0;
    unsigned index=strtoul((char *)ref,NULL,10);
    xmlFree(ref);
    View data={v->inner.data,v->inner.len};
    while (data.n) {
        const U8 *p=take(&data,5);
        if (!p || !take(&data,le32(p+1))) return 0;
        if (!index--) return le32(p+1)-1;
    }
    return 0;
}

static uint64_t history_size(Vault *v,xmlNode *entry)
{
    uint64_t n=276+utf16(value(entry,"OverrideURL"));
    for (xmlNode *p=entry->children;p;p=p->next) {
        if (tag(p,"String")) n+=40+utf16(value(p,"Key"))+utf16(value(p,"Value"));
        if (tag(p,"Binary")) n+=65+utf16(value(p,"Key"))+binary_size(v,p);
        if (tag(p,"CustomData")) for (xmlNode *a=p->children;a;a=a->next)
            if (tag(a,"Item")) n+=16+utf16(value(a,"Key"))+utf16(value(a,"Value"));
        if (tag(p,"AutoType")) {
            n+=utf16(value(p,"DefaultSequence"));
            for (xmlNode *a=p->children;a;a=a->next)
                if (tag(a,"Association")) n+=24+utf16(value(a,"Window"))+utf16(value(a,"KeystrokeSequence"));
        }
    }
    const char *tags=value(entry,"Tags");
    while (*tags) {
        size_t length=strcspn(tags,";,");
        if (length) n+=8+utf16(tags)-utf16(tags+length);
        tags+=length;
        if (*tags) ++tags;
    }
    return n;
}
static int limit(xmlNode *metadata,const char *key,uint64_t fallback,uint64_t *result)
{
    const char *s=value(metadata,key);
    if (!*s) { *result=fallback; return V_OK; }
    errno=0;
    char *end;
    long long num=strtoll(s,&end,10);
    if (*end || errno) return V_UNSUPPORTED;
    *result=num<0 ? UINT64_MAX : (uint64_t)num;
    return V_OK;
}
static int prune(Vault *v,xmlNode *history)
{
    uint64_t count,budget;
    if (limit(meta(v),"HistoryMaxItems",10,&count) ||
        limit(meta(v),"HistoryMaxSize",6291456,&budget)) return V_UNSUPPORTED;
    for (xmlNode *p=history->last,*prev;p;p=prev) {
        prev=p->prev;
        if (!tag(p,"Entry")) continue;
        uint64_t size=history_size(v,p);
        if (!count || size>budget) {
            count=0; discard(p);
        } else {
            --count; budget-=size;
        }
    }
    return V_OK;
}
static int snapshot(Vault *v,xmlNode *entry,xmlNode *history)
{
    xmlNode *copy=xmlCopyNode(entry,1);
    if (!copy) return V_MEMORY;
    discard(child(copy,"History"));
    if (!xmlAddChild(history,copy)) { xmlFreeNode(copy); return V_MEMORY; }
    return prune(v,history);
}
static int revise(Vault *v,xmlNode *entry,const Change *c,const char *stamp)
{
    int rc;
    xmlNode *history=ensure(entry,"History");
    if (!history) return V_MEMORY;
    if (c->action==EDIT_ENTRY) {
        bool changed=false;
        for (int i=0;i<5;i++) {
            if (!c->fields[i]) return V_INVALID;
            changed|=strcmp(vault_field(entry,i),c->fields[i])!=0;
        }
        if (!changed) return V_OK;
        TRY(snapshot(v,entry,history));
        TRY(apply_fields(v,entry,c));
    } else {
        unsigned index=c->revision;
        xmlNode *past=history->children;
        while (past && (!tag(past,"Entry") || index--)) past=past->next;
        if (!past) return V_INVALID;
        xmlNode *restored=xmlCopyNode(past,1);
        if (!restored) return V_MEMORY;
        rc=snapshot(v,entry,history);
        if (rc) { xmlFreeNode(restored); return rc; }
        discard(child(restored,"PreviousParentGroup"));
        const char *from=value(entry,"PreviousParentGroup");
        if (*from && set_value(restored,"PreviousParentGroup",from)) {
            xmlFreeNode(restored); return V_MEMORY;
        }
        const char *location=value(child(entry,"Times"),"LocationChanged");
        xmlNode *times=ensure(restored,"Times");
        if (!times || (*location && set_value(times,"LocationChanged",location))) {
            xmlFreeNode(restored); return V_MEMORY;
        }
        xmlUnlinkNode(history);
        if (!xmlAddChild(restored,history)) { xmlFreeNode(history); xmlFreeNode(restored); return V_MEMORY; }
        if (!xmlReplaceNode(entry,restored)) { xmlFreeNode(restored); return V_MEMORY; }
        xmlFreeNode(entry);
        entry=restored;
    }
    xmlNode *times=ensure(entry,"Times");
    CHECK(times,V_MEMORY);
    TRY(set_value(times,"LastModificationTime",stamp));
    TRY(set_value(times,"LastAccessTime",stamp));
cleanup:
    return rc;
}

static int remove_node(Vault *v,xmlNode *node,const char *stamp)
{
    xmlNode *deleted=ensure(root_node(v),"DeletedObjects");
    if (!deleted) return V_MEMORY;
    xmlNode *record=xmlNewChild(deleted,NULL,X("DeletedObject"),NULL);
    if (!record || set_value(record,"UUID",value(node,"UUID")) ||
        set_value(record,"DeletionTime",stamp)) return V_MEMORY;
    discard(node);
    return V_OK;
}
static int move(Vault *v,xmlNode *entry,xmlNode *group,const char *stamp)
{
    if (!tag(group,"Group")) return V_INVALID;
    if (entry->parent==group) return V_OK;
    xmlNode *times=ensure(entry,"Times");
    if (!times || set_value(times,"LocationChanged",stamp) ||
        set_value(entry,"PreviousParentGroup",value(entry->parent,"UUID"))) return V_MEMORY;
    v->needs_41=true;
    xmlUnlinkNode(entry);
    if (!xmlAddChild(group,entry)) { xmlFreeNode(entry); return V_MEMORY; }
    return V_OK;
}
static int apply(Vault *v,const Change *c)
{
    char stamp[13];
    time_t now=time(NULL);
    if (now<0) return V_INVALID;
    int rc=date_encode(62135596800ull+(uint64_t)now,stamp);
    if (rc) return rc;
    xmlNode *node=vault_find(v,c->id);
    if (!node) return V_INVALID;
    bool trash=vault_in_trash(v,node);
    if (c->action==ADD_GROUP || c->action==RENAME_GROUP) {
        if (trash || !tag(node,"Group") || !name_valid(c->name)) return V_INVALID;
        if (c->action==ADD_GROUP) {
            node=xmlNewChild(node,NULL,X("Group"),NULL);
            CHECK(node,V_MEMORY);
            TRY(fresh(node,stamp));
        } else if (node==root_group(v)) return V_INVALID;
        TRY(set_value(node,"Name",c->name));
        xmlNode *times=ensure(node,"Times");
        CHECK(times,V_MEMORY);
        return set_value(times,"LastModificationTime",stamp);
    }
    if (c->action==REMOVE_GROUP) {
        if (node==root_group(v) || !tag(node,"Group") ||
            !strcmp(value(node,"UUID"),value(meta(v),"RecycleBinUUID"))) return V_INVALID;
        if (child(node,"Group") || child(node,"Entry")) return V_NONEMPTY;
        return remove_node(v,node,stamp);
    }
    if (c->action==ADD_ENTRY) {
        if (trash || !tag(node,"Group")) return V_INVALID;
        node=xmlNewChild(node,NULL,X("Entry"),NULL);
        CHECK(node,V_MEMORY);
        TRY(fresh(node,stamp));
        return apply_fields(v,node,c);
    }
    if (!tag(node,"Entry")) return V_INVALID;
    if (c->action==EDIT_ENTRY || c->action==RESTORE_HISTORY)
        return trash ? V_INVALID : revise(v,node,c,stamp);
    if (c->action==MOVE_ENTRY || c->action==RESTORE_ENTRY) {
        if (trash!=(c->action==RESTORE_ENTRY)) return V_INVALID;
        const char *id=c->destination;
        if (trash && !id) id=value(node,"PreviousParentGroup");
        xmlNode *to=vault_find(v,id);
        if (!to || vault_in_trash(v,to)) return V_INVALID;
        return move(v,node,to,stamp);
    }
    if (c->action!=DELETE_ENTRY) return V_INVALID;
    if (trash || !xmlStrcasecmp(X(value(meta(v),"RecycleBinEnabled")),X("False")))
        return c->confirmed ? remove_node(v,node,stamp) : V_CONFIRM;
    const char *id=value(meta(v),"RecycleBinUUID");
    xmlNode *bin=vault_find(v,id);
    if (!bin) {
        if (*id && strcmp(id,zero_id)) return V_INVALID;
        bin=xmlNewChild(root_group(v),NULL,X("Group"),NULL);
        CHECK(bin,V_MEMORY);
        TRY(fresh(bin,stamp));
        TRY(set_value(bin,"Name","Recycle Bin"));
        TRY(set_value(bin,"IconID","43"));
        TRY(set_value(bin,"EnableSearching","False"));
        TRY(set_value(meta(v),"RecycleBinUUID",value(bin,"UUID")));
        TRY(set_value(meta(v),"RecycleBinChanged",stamp));
    }
    return move(v,node,bin,stamp);
cleanup:
    return rc;
}

int vault_draft(Vault *original,const Change *change,Vault **out)
{
    *out=NULL;
    if (original->readonly) return V_UNSUPPORTED;
    Vault *draft=calloc(1,sizeof *draft);
    if (!draft) return V_MEMORY;
    int rc;
    memcpy(draft->key,original->key,32);
    memcpy(draft->source,original->source,32);
    draft->version=original->version;
    draft->needs_41=original->needs_41;
    draft->doc=xmlCopyDoc(original->doc,1);
    CHECK(draft->doc,V_MEMORY);
    TRY(append(&draft->header,original->header.data,original->header.len));
    TRY(append(&draft->inner,original->inner.data,original->inner.len));
    TRY(verify_document(original,draft));
    TRY(apply(draft,change));
    TRY(validate_tree(draft));
    *out=draft;
    return V_OK;
cleanup:
    vault_close(draft);
    return rc;
}
