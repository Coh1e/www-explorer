#include "vault_ui.h"
#include "tree.h"
#include <emscripten.h>
#include <stdio.h>
#include <time.h>
#include <emscripten/eventloop.h>

static double wall_clock(void) { return (double)time(NULL)*1000; }

static Vault *db;
static Js root, encrypted;
static size_t file;
static xmlNode *current;
static double last;
static bool saving;
static int editing=-1, revision=-1;
static void render(void);
static void act(Js event,int action);
static Js find(const char *selector)
{
    return call(main_area,"querySelector",str(selector));
}
static bool writable(void)
{
    return db && root && !vault_readonly(db) && truth(get(item_at(file)->handle,"createWritable"));
}
void vault_lock(void)
{
    cancel_write();
    saving=false;
    if (mode==VAULT) clear(main_area);
    vault_close(db); db=NULL; current=NULL;
    drop(root); root=0;
    drop(encrypted); encrypted=0;
    editing=revision=-1;
}
static void leave(Js event,int lock)
{
    (void)event;
    if (saving && !lock) return;
    if (lock || !db) vault_lock();
    editing=revision=-1;
    message(""); show_list();
}
static bool expired(void)
{
    double now=wall_clock();
    if ((db || encrypted) && (now<last || now-last>=300000)) {
        if (mode==VAULT) { leave(0,1); message("密码库已自动锁定"); }
        else vault_lock();
        return true;
    }
    return false;
}
void vault_activity(void)
{
    if (!expired() && mode==VAULT) last=wall_clock();
}
static void tick(void *unused)
{
    (void)unused;
    size_t mark=scope();
    expired();
    unwind(mark);
}
static void activity(Js e,int check)
{
    (void)e;
    if (check) expired(); else vault_activity();
}
void vault_watch(void)
{
    emscripten_set_interval(tick,1000,NULL);
    listen(global("document"),"visibilitychange",activity,1);
    listen(main_area,"pointerdown",activity,0);
    listen(main_area,"input",activity,0);
    listen(main_area,"wheel",activity,0);
}
static Js input(Js parent,const char *id,const char *type,const char *initial)
{
    Js el=element(parent,type ? "input":"textarea",NULL);
    attr(el,"id",id);
    if (type) attr(el,"type",type);
    attr(el,"autocomplete","off"); attr(el,"spellcheck","false");
    style(el,"font","inherit"); style(el,"width","min(95%, 32em)");
    if (initial) set(el,"value",str(initial));
    return el;
}
static void unlock(Js event,int id)
{
    (void)event; (void)id;
    if (!encrypted || expired()) return;
    Js box=find("#master");
    const char *password=string(get(box,"value"));
    set(box,"value",str(""));
    size_t n=number(get(encrypted,"byteLength"));
    U8 *data=n && n<=MAX_DATA ? malloc(n):NULL;
    int rc=V_LIMIT;
    if (data) {
        call(module("HEAPU8"),"set",create("Uint8Array",encrypted),num((uintptr_t)data));
        rc=vault_open(&db,data,n,password);
        free(data);
    }
    wipe((void *)password,strlen(password));
    if (rc) {
        message(rc==V_AUTH ? "主密码错误或文件校验失败" : "无法解锁，请检查文件格式、密钥类型或内存限制");
        call(box,"focus"); return;
    }
    drop(encrypted); encrypted=0;
    current=root_group(db);
    render();
}
void unlock_screen(size_t index,Js buffer,Js directory)
{
    vault_lock();
    mode=VAULT; file=index; root=keep(directory); encrypted=keep(buffer);
    last=wall_clock();
    clear(main_area);
    button(main_area,"返回文件列表",leave,1);
    element(main_area,"h3",item_at(index)->row.path);
    Js box=input(main_area,"master","password",NULL);
    attr(box,"placeholder","主密码");
    button(main_area,"解锁",unlock,0);
    call(box,"focus");
}
bool vault_resume(size_t index)
{
    if (expired() || !db || file!=index) return false;
    mode=VAULT; vault_activity(); render(); return true;
}
static char after[25];
static void saved(Vault *verified,int error)
{
    saving=false;
#ifdef SMOKE
    if (error && error!=V_CONFLICT) {
        char code[32]; snprintf(code,sizeof code,"SAVE FAILED %d",error);
        element(body(),"output",code);
    }
#endif
    if (error) {
        if (error==V_READBACK) {
            leave(0,1);
            message("写回状态不确定，请检查原文件和 .www-explorer 内的加密备份。");
        } else message(error==V_CONFLICT ? "原库有变化，已停止覆盖。请锁定后重新打开。" :
                                          "保存失败，请检查写入权限、磁盘空间和备份。");
        return;
    }
    vault_close(db); db=verified;
    current=vault_find(db,after);
    if (!current) current=root_group(db);
    editing=revision=-1;
    render(); message("已保存并验证");
}
static const char *const selectors[]={"#title","#user","#password","#url","#notes"};
static void save(int action)
{
    if (!writable() || saving) return;
    Change c={.action=action,.id=value(current,"UUID"),.revision=(unsigned)revision};
    if (action==ADD_GROUP || action==RENAME_GROUP) c.name=string(get(find("#group"),"value"));
    if (action==MOVE_ENTRY || action==RESTORE_ENTRY) {
        const char *to=string(get(find("#destination"),"value"));
        if (*to) c.destination=to;
    }
    if (action==ADD_ENTRY || action==EDIT_ENTRY)
        for (int i=0;i<5;i++) c.fields[i]=string(get(find(selectors[i]),"value"));
    Vault *draft=NULL;
    int rc=vault_draft(db,&c,&draft);
    if (c.name) wipe((void *)c.name,strlen(c.name));
    for (int i=0;i<5;i++) if (c.fields[i]) wipe((void *)c.fields[i],strlen(c.fields[i]));
    if (rc==V_CONFIRM) {
        if (!truth(call(global("window"),"confirm",str("此操作将永久删除条目和历史记录，无法从回收站恢复。确认永久删除？")))) return;
        if (expired()) return;
        c.confirmed=true;
        rc=vault_draft(db,&c,&draft);
    }
    if (rc) { message(rc==V_NONEMPTY ? "只能删除空分组" : "无法保存，请检查字段和目标分组。"); return; }
    xmlNode *next=action==REMOVE_GROUP || action==DELETE_ENTRY ? current->parent:current;
    snprintf(after,sizeof after,"%s",value(next,"UUID"));
    saving=true; message("正在验证备份并保存…");
    write_vault(root,item_at(file)->handle,draft,saved);
}
static void copied(Js result,bool failed,void *arg)
{
    (void)result; (void)arg;
    if (mode==VAULT && db) message(failed ? "剪贴板不可用" : "已复制");
}
static void field_action(Js e,int id)
{
    (void)e;
    if (!db || expired()) return;
    Js box=find("#password");
    if (id==0) {
        bool hidden=!strcmp(string(get(box,"type")),"password");
        set(box,"type",str(hidden?"text":"password"));
    } else if (id==3) {
        char password[17];
        if (!vault_password(password)) set(box,"value",str(password));
        else message("无法生成密码");
        wipe(password,sizeof password);
    } else {
        Js clipboard=get(global("navigator"),"clipboard");
        if (!truth(clipboard)) { message("剪贴板不可用"); return; }
        then(call(clipboard,"writeText",get(find(selectors[id]),"value")),copied,NULL);
    }
}
static void open_node(Js event,int unused)
{
    (void)unused;
    if (!db || saving || expired()) return;
    xmlNode *node=vault_find(db,string(get(get(event,"currentTarget"),"value")));
    if (node) { current=node; render(); }
}
static void row(Js list,xmlNode *node)
{
    bool group=tag(node,"Group");
    const char *title=group ? value(node,"Name"):vault_field(node,0);
    Js line=bar(list);
    if (group) element(line,"span","/");
    Js b=button(line,*title ? title:"(无标题)",open_node,0);
    set(b,"value",str(value(node,"UUID")));
    if (!group) element(line,"small",vault_field(node,1));
}
static bool contains(const char *s,const char *needle)
{
    int n=(int)strlen(needle);
    for (;*s;s++) if (!sqlite3_strnicmp(s,needle,n)) return true;
    return false;
}
static void rows(Js list,xmlNode *group,const char *query)
{
    for (xmlNode *p=group->children;p;p=p->next) {
        size_t mark=scope();
        if (tag(p,"Group")) {
            if (!*query) row(list,p);
            else if (!vault_in_trash(db,p)) rows(list,p,query);
        } else if (tag(p,"Entry") && (!*query || (vault_searchable(db,p) &&
            !vault_in_trash(db,p) && (contains(vault_field(p,0),query) ||
            contains(vault_field(p,1),query) || contains(vault_field(p,3),query))))) row(list,p);
        unwind(mark);
    }
}
static void search(Js e,int id)
{
    (void)e; (void)id;
    if (!db || expired()) return;
    Js list=find("#entries");
    clear(list);
    const char *q=string(get(find("#query"),"value"));
    rows(list,*q ? root_group(db):current,q);
    wipe((void *)q,strlen(q));
}
static void options(Js select,xmlNode *group,int depth)
{
    if (vault_in_trash(db,group)) return;
    size_t mark=scope();
    Js opt=element(select,"option",NULL);
    call(opt,"append",call(str("· "),"repeat",num(depth)),str(value(group,"Name")));
    set(opt,"value",str(value(group,"UUID")));
    unwind(mark);
    for (xmlNode *p=group->children;p;p=p->next) if (tag(p,"Group")) options(select,p,depth+1);
}
enum { BACK=20, SUBMIT, CANCEL };
static void act(Js event,int action)
{
    (void)event;
    if (!db || saving || expired()) return;
    if (action==BACK) {
        if (revision<0 && editing<0) {
            if (current==root_group(db)) { leave(0,0); return; }
            current=current->parent;
        }
        revision=editing=-1;
    } else if (action==CANCEL) revision=editing=-1;
    else if (action==SUBMIT) { if (editing>=0) save(editing); return; }
    else if (action>=100) revision=action-100;
    else if (action==ADD_GROUP || action==RENAME_GROUP || action==ADD_ENTRY || action==EDIT_ENTRY)
        editing=action;
    else { save(action); return; }
    render();
}
static void editor(bool trash)
{
    static const char *const labels[]={"标题","用户名","密码","网址","备注"};
    xmlNode *entry=editing==ADD_ENTRY ? NULL:current;
    xmlNode *history=child(entry,"History");
    int index=0;
    if (revision>=0 && history) {
        element(main_area,"strong","历史版本");
        for (xmlNode *p=history->children;p;p=p->next)
            if (tag(p,"Entry") && index++==revision) { entry=p; break; }
    }
    for (int i=0;i<5;i++) {
        Js line=bar(main_area);
        element(line,"span",labels[i]);
        Js field=input(line,selectors[i]+1,i==4 ? NULL:i==2 ? "password":"text",entry?vault_field(entry,i):"");
        if (editing<0) set(field,"readOnly",YES);
        if (i==1 || i==2) button(line,"复制",field_action,i);
        if (i==2) {
            button(line,"显示 / 隐藏",field_action,0);
            if (editing>=0) button(line,"生成密码",field_action,3);
        }
    }
    if (editing>=0) return;
    Js actions=bar(main_area);
    if (revision>=0) {
        if (writable() && !trash) button(actions,"恢复此版本",act,RESTORE_HISTORY);
        return;
    }
    if (writable()) {
        if (!trash) button(actions,"编辑",act,EDIT_ENTRY);
        Js select=element(actions,"select",NULL);
        attr(select,"id","destination");
        if (trash) set(element(select,"option","原分组"),"value",str(""));
        options(select,root_group(db),0);
        button(actions,trash?"恢复":"移动到所选分组",act,trash?RESTORE_ENTRY:MOVE_ENTRY);
        button(actions,"删除",act,DELETE_ENTRY);
    }
    if (history) for (xmlNode *p=history->children;p;p=p->next) if (tag(p,"Entry")) {
        char label[40];
        snprintf(label,sizeof label,"历史版本 %d",index+1);
        button(actions,label,act,100+index++);
    }
}
static void render(void)
{
    clear(main_area); message("");
    Js tools=bar(main_area);
    button(tools,"返回",act,BACK);
    button(tools,"文件列表",leave,0);
    attr(button(tools,"锁定 [L]",leave,1),"id","lock");
    if (!writable()) element(tools,"small","只读");
    bool trash=vault_in_trash(db,current);
    if (editing==ADD_GROUP || editing==RENAME_GROUP) {
        Js box=input(main_area,"group","text",editing==ADD_GROUP ? "":value(current,"Name"));
        attr(box,"placeholder","分组名称"); call(box,"focus");
    } else if (tag(current,"Entry") || editing==ADD_ENTRY) editor(trash);
    else {
        element(main_area,"h3",value(current,"Name"));
        if (writable() && !trash) {
            Js buttons=bar(main_area);
            attr(button(buttons,"新建条目",act,ADD_ENTRY),"id","add-entry");
            button(buttons,"新建分组",act,ADD_GROUP);
            if (current!=root_group(db)) {
                button(buttons,"重命名",act,RENAME_GROUP);
                button(buttons,"删除空分组",act,REMOVE_GROUP);
            }
        }
        Js query=input(main_area,"query","search",NULL);
        attr(query,"placeholder","搜索标题、用户名、网址");
        listen(query,"input",search,0);
        Js list=element(main_area,"div",NULL);
        attr(list,"id","entries");
        rows(list,current,"");
    }
    if (editing>=0) {
        Js controls=bar(main_area);
        attr(button(controls,"保存",act,SUBMIT),"id","save");
        button(controls,"取消",act,CANCEL);
    }
}
bool vault_key(const char *key,bool typing)
{
    vault_activity();
    if (mode!=VAULT) return true;
    if (!strcmp(key,"Escape")) { if (db) act(0,BACK); else leave(0,1); }
    else if (encrypted && !strcmp(key,"Enter")) unlock(0,0);
    else if (typing || !db) return false;
    else if (!strcmp(key,"L")) leave(0,1);
    else if (!strcmp(key,"/") && truth(find("#query"))) call(find("#query"),"focus");
    else if ((!strcmp(key,"u") || !strcmp(key,"p")) && truth(find("#password")))
        field_action(0,*key=='u'?1:2);
    else return false;
    return true;
}
