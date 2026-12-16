#include "tree.h"
#include <assert.h>
#include <stdio.h>

static void apply(Vault **v,Change change)
{
    Vault *draft=NULL;
    int rc=vault_draft(*v,&change,&draft);
    if (rc) fprintf(stderr,"Draft action %d failed (%d)\n",change.action,rc);
    assert(!rc && draft);
    vault_close(*v);
    *v=draft;
}
static void test_edits(Vault **v)
{
    xmlNode *root=root_group(*v);
    xmlNode *parent=child(root,"Group");
    if (!parent) parent=root;
    xmlNode *entry=child(parent,"Entry");
    assert(entry);
    char id[25],group[25],destination[25];
    strcpy(id,value(entry,"UUID"));
    strcpy(group,value(parent,"UUID"));
    unsigned past=0;
    xmlNode *history=child(entry,"History");
    if (history) for (xmlNode *p=history->children;p;p=p->next) if (tag(p,"Entry")) past++;
    Vault *draft=NULL;
    Change edit={.action=EDIT_ENTRY,.id=id,.fields={"modified","other","different","a&b","<text>"}};
    assert(!vault_draft(*v,&edit,&draft));
    assert(!strcmp(vault_field(entry,0),"Sample"));
    assert(!strcmp(vault_field(vault_find(draft,id),4),"<text>"));
    vault_close(*v); *v=draft;
    apply(v,(Change){.action=RESTORE_HISTORY,.id=id,.revision=past});
    assert(!strcmp(vault_field(vault_find(*v,id),0),"Sample"));
    apply(v,(Change){.action=ADD_GROUP,.id=group,.name="New"});
    xmlNode *folder=child(vault_find(*v,group),"Group");
    assert(folder);
    strcpy(destination,value(folder,"UUID"));
    apply(v,(Change){.action=RENAME_GROUP,.id=destination,.name="Renamed"});
    apply(v,(Change){.action=MOVE_ENTRY,.id=id,.destination=destination});
    assert(vault_draft(*v,&(Change){.action=REMOVE_GROUP,.id=destination},&draft)==V_NONEMPTY);
    apply(v,(Change){.action=DELETE_ENTRY,.id=id});
    assert(vault_in_trash(*v,vault_find(*v,id)));
    assert(!vault_searchable(*v,vault_find(*v,id)));
    assert(vault_draft(*v,&(Change){.action=DELETE_ENTRY,.id=id},&draft)==V_CONFIRM);
    apply(v,(Change){.action=RESTORE_ENTRY,.id=id});
    assert(vault_find(*v,id)->parent==vault_find(*v,destination));
    apply(v,(Change){.action=MOVE_ENTRY,.id=id,.destination=group});
    apply(v,(Change){.action=ADD_ENTRY,.id=destination,.fields={"temp","user","generated","",""}});
    Vault *blank=NULL;
    Change empty={.action=ADD_ENTRY,.id=destination,.fields={"empty","","","",""}};
    assert(!vault_draft(*v,&empty,&blank));
    Bytes encoded={0};
    assert(!vault_prepare(blank,&encoded));
    assert(!vault_finish(blank,encoded.data,encoded.len));
    bytes_free(&encoded);
    vault_close(blank);
    char temp[25];
    strcpy(temp,value(child(vault_find(*v,destination),"Entry"),"UUID"));
    apply(v,(Change){.action=DELETE_ENTRY,.id=temp});
    apply(v,(Change){.action=DELETE_ENTRY,.id=temp,.confirmed=true});
    assert(!vault_find(*v,temp));
    apply(v,(Change){.action=REMOVE_GROUP,.id=destination});
    assert(!vault_find(*v,destination));
}

static void check(const char *name)
{
    char path[128];
    snprintf(path,sizeof path,"target/vault-fixtures/%s.kdbx",name);
    FILE *f=fopen(path,"rb");
    assert(f);
    assert(!fseek(f,0,SEEK_END));
    long n=ftell(f);
    assert(n>0 && !fseek(f,0,SEEK_SET));
    U8 *data=malloc(n);
    assert(data && fread(data,1,n,f)==(size_t)n);
    fclose(f);
    Vault *v=NULL;
    char pw[23]={0};
    for (int i=0;i<22;i++) pw[i]=(char)('A'+i);
    assert(vault_open(&v,data,n,"invalid") && !v);
    assert(vault_open(&v,data,n-1,pw) && !v);
    int rc=vault_open(&v,data,n,pw);
    if (rc) fprintf(stderr,"Open fixture %s failed (%d)\n",name,rc);
    assert(!rc && v);
    assert(!vault_check_source(v,data,n));
    data[n-1]^=1;
    assert(vault_check_source(v,data,n)==V_CONFLICT);
    data[n-1]^=1;
    test_edits(&v);
    Bytes out={0},again={0};
    rc=vault_prepare(v,&out);
    if (rc) fprintf(stderr,"Prepare fixture %s failed (%d)\n",name,rc);
    assert(!rc);
    assert(vault_finish(v,data,n)==V_READBACK);
    assert(!vault_finish(v,out.data,out.len));
    assert(vault_finish(v,out.data,out.len)==V_READBACK);
    assert(!vault_check_source(v,out.data,out.len));
    assert(!vault_prepare(v,&again));
    assert(again.len!=out.len || !equal(again.data,out.data,out.len));
    vault_close(v);
    snprintf(path,sizeof path,"target/vault-fixtures/%s.saved.kdbx",name);
    f=fopen(path,"wb");
    assert(f && fwrite(out.data,1,out.len,f)==out.len && !fclose(f));
    out.data[out.len-1]^=1;
    assert(vault_open(&v,out.data,out.len,pw) && !v);
    bytes_free(&out); bytes_free(&again);
    free(data); wipe(pw,sizeof pw);
    printf("OK authenticated round trip: %s\n",name);
}
int main(void)
{
    for (int i=0;i<128;i++) {
        char password[17];
        assert(!vault_password(password));
        assert(strlen(password)==16 && !strpbrk(password,"0Oo1Il"));
        unsigned specials=0;
        for (int j=0;j<16;j++) if (strchr("!@#",password[j])) ++specials;
        assert(specials==1 && strpbrk(password,"23456789") &&
            strpbrk(password,"ABCDEFGHIJKLMNOPQRSTUVWXYZ") && strpbrk(password,"abcdefghijklmnopqrstuvwxyz"));
        wipe(password,sizeof password);
    }
    check("old"); check("argon2"); check("argon2id");
    return 0;
}
