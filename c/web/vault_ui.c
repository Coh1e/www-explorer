#include "vault_ui.h"
#include "tree.h"
#include <emscripten.h>
#include <emscripten/html5.h>
#include <stdio.h>
#include <time.h>
#include <emscripten/eventloop.h>

static double wall_clock(void) { return (double)time(NULL)*1000; }

static Vault *db;
EM_JS(bool,confirm_delete,(const char *message),{ return window.confirm(UTF8ToString(message)); })
EM_JS(bool,password_hidden,(Js box),{ return box.type==="password"; })
EM_JS(Js,copy_field,(Js field),{
    try { return navigator.clipboard.writeText(field.value); }
    catch(e) { return Promise.reject(e); }
})
EM_JS(Js,button_value,(Js e),{ return e.currentTarget.value; })
EM_JS(void,option_label,(Js node,const char *prefix,int depth,const char *label),{
    node.append(UTF8ToString(prefix).repeat(depth),UTF8ToString(label));
})
static size_t file;
static xmlNode *current;
static double last;
static bool saving;
static int editing=-1, revision=-1;
static void render(void);
static void act(Js event,int action);
static Js find(const char *selector)
{
    return query_node(main_area,selector);
}
static bool writable(void)
{
    return db && present(resource(VAULT_ROOT)) && !vault_readonly(db) && can_write(item_handle(file));
}
void vault_lock(void)
{
    cancel_write();
    saving=false;
    if (mode==VAULT) clear(main_area);
    vault_close(db); db=NULL; current=NULL;
    retain(VAULT_ROOT,NIL);
    retain(ENCRYPTED,NIL);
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
    if ((db || present(resource(ENCRYPTED))) && (now<last || now-last>=300000)) {
        if (mode==VAULT) { leave(NIL,1); message("密码库已自动锁定"); }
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
static bool visibility(int type,const EmscriptenVisibilityChangeEvent *event,void *data)
{
    (void)type; (void)event;
    tick(data);
    return false;
}
static void activity(Js e,int unused)
{
    (void)e; (void)unused;
    vault_activity();
}
void vault_watch(void)
{
    emscripten_set_interval(tick,1000,NULL);
    emscripten_set_visibilitychange_callback(NULL,false,visibility);
    on_event(main_area,"pointerdown",activity,0);
    on_event(main_area,"input",activity,0);
    on_event(main_area,"wheel",activity,0);
}
static Js input(Js parent,const char *id,const char *type,const char *initial)
{
    Js el=element(parent,type ? "input":"textarea",NULL);
    attr(el,"id",id);
    if (type) attr(el,"type",type);
    attr(el,"autocomplete","off"); attr(el,"spellcheck","false");
    style(el,"font","inherit"); style(el,"width","min(95%, 32em)");
    if (initial) set_value_text(el,initial);
    return el;
}
static void unlock(Js event,int id)
{
    (void)event; (void)id;
    if (!present(resource(ENCRYPTED)) || expired()) return;
    Js box=find("#master");
    const char *password=string(input_value(box));
    set_value_text(box,"");
    size_t n=byte_length(resource(ENCRYPTED));
    U8 *data=n && n<=MAX_DATA ? malloc(n):NULL;
    int rc=V_LIMIT;
    if (data) {
        copy_bytes(data,resource(ENCRYPTED));
        rc=vault_open(&db,data,n,password);
        free(data);
    }
    wipe((void *)password,strlen(password));
    if (rc) {
        message(rc==V_AUTH ? "主密码错误或文件校验失败" : "无法解锁，请检查文件格式、密钥类型或内存限制");
        focus_node(box); return;
    }
    retain(ENCRYPTED,NIL);
    current=root_group(db);
    render();
}
void unlock_screen(size_t index,Js buffer,Js directory)
{
    vault_lock();
    mode=VAULT; file=index; retain(VAULT_ROOT,directory); retain(ENCRYPTED,buffer);
    last=wall_clock();
    clear(main_area);
    button(main_area,"返回文件列表",leave,1);
    element(main_area,"h3",item_at(index)->row.path);
    Js box=input(main_area,"master","password",NULL);
    attr(box,"placeholder","主密码");
    button(main_area,"解锁",unlock,0);
    focus_node(box);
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
            leave(NIL,1);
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
    if (action==ADD_GROUP || action==RENAME_GROUP) c.name=string(input_value(find("#group")));
    if (action==MOVE_ENTRY || action==RESTORE_ENTRY) {
        const char *to=string(input_value(find("#destination")));
        if (*to) c.destination=to;
    }
    if (action==ADD_ENTRY || action==EDIT_ENTRY)
        for (int i=0;i<5;i++) c.fields[i]=string(input_value(find(selectors[i])));
    Vault *draft=NULL;
    int rc=vault_draft(db,&c,&draft);
    if (c.name) wipe((void *)c.name,strlen(c.name));
    for (int i=0;i<5;i++) if (c.fields[i]) wipe((void *)c.fields[i],strlen(c.fields[i]));
    if (rc==V_CONFIRM) {
        if (!confirm_delete("此操作将永久删除条目和历史记录，无法从回收站恢复。确认永久删除？")) return;
        if (expired()) return;
        c.confirmed=true;
        rc=vault_draft(db,&c,&draft);
    }
    if (rc) { message(rc==V_NONEMPTY ? "只能删除空分组" : "无法保存，请检查字段和目标分组。"); return; }
    xmlNode *next=action==REMOVE_GROUP || action==DELETE_ENTRY ? current->parent:current;
    snprintf(after,sizeof after,"%s",value(next,"UUID"));
    saving=true; message("正在验证备份并保存…");
    write_vault(resource(VAULT_ROOT),item_handle(file),draft,saved);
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
        bool hidden=password_hidden(box);
        attr(box,"type",hidden?"text":"password");
    } else if (id==3) {
        char password[17];
        if (!vault_password(password)) set_value_text(box,password);
        else message("无法生成密码");
        wipe(password,sizeof password);
    } else {
        then(copy_field(find(selectors[id])),copied,NULL);
    }
}
static void open_node(Js event,int unused)
{
    (void)unused;
    if (!db || saving || expired()) return;
    xmlNode *node=vault_find(db,string(button_value(event)));
    if (node) { current=node; render(); }
}
static void row(Js list,xmlNode *node)
{
    bool group=tag(node,"Group");
    const char *title=group ? value(node,"Name"):vault_field(node,0);
    Js line=bar(list);
    if (group) element(line,"span","/");
    Js b=button(line,*title ? title:"(无标题)",open_node,0);
    set_value_text(b,value(node,"UUID"));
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
    const char *q=string(input_value(find("#query")));
    rows(list,*q ? root_group(db):current,q);
    wipe((void *)q,strlen(q));
}
static void options(Js select,xmlNode *group,int depth)
{
    if (vault_in_trash(db,group)) return;
    size_t mark=scope();
    Js opt=element(select,"option",NULL);
    option_label(opt,"· ",depth,value(group,"Name"));
    set_value_text(opt,value(group,"UUID"));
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
            if (current==root_group(db)) { leave(NIL,0); return; }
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
        if (editing<0) attr(field,"readonly","");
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
        if (trash) set_value_text(element(select,"option","原分组"),"");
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
        attr(box,"placeholder","分组名称"); focus_node(box);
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
        on_event(query,"input",search,0);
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
    if (!strcmp(key,"Escape")) { if (db) act(NIL,BACK); else leave(NIL,1); }
    else if (present(resource(ENCRYPTED)) && !strcmp(key,"Enter")) unlock(NIL,0);
    else if (typing || !db) return false;
    else if (!strcmp(key,"L")) leave(NIL,1);
    else if (!strcmp(key,"/") && present(find("#query"))) focus_node(find("#query"));
    else if ((!strcmp(key,"u") || !strcmp(key,"p")) && present(find("#password")))
        field_action(NIL,*key=='u'?1:2);
    else return false;
    return true;
}
