#include "vault_ui.h"
#include <emscripten.h>
#include <string.h>

static Js directory, original, handle, writer;
static int stage;
static Js query(const char *q) { return call(main_area,"querySelector",str(q)); }
static void click(const char *q) { call(query(q),"click"); }
static void poll(void *unused);
static void run(Js value,bool failed,void *context)
{
    (void)context;
    if (failed) { element(body(),"output","IO FAILED"); return; }
    Js promise=0;
    switch (stage++) {
    case 0: promise=call(value,"arrayBuffer"); break;
    case 1: {
        original=keep(value);
        Js opts=object(); set(opts,"create",YES);
        promise=call(directory,"getFileHandle",str("test.kdbx"),opts); break;
    }
    case 2: handle=keep(value); promise=call(handle,"createWritable"); break;
    case 3: case 10:
        writer=keep(value); promise=call(writer,"write",original); break;
    case 4: case 11: promise=call(writer,"close"); break;
    case 5:
        drop(writer);
        reader_key("Escape");
        choose_directory(directory);
        emscripten_async_call(poll,NULL,50); return;
    case 7: promise=call(value,"arrayBuffer"); break;
    case 8:
        if (number(get(value,"byteLength"))==0) return;
        promise=call(handle,"createWritable"); stage=10; break;
    case 12:
        drop(writer);
        click("#add-entry");
        set(query("#title"),"value",str("synthetic"));
        click("#save");
        emscripten_async_call(poll,NULL,50); return;
    case 14: promise=call(value,"arrayBuffer"); break;
    case 15: {
        Js a=create("Uint8Array",value), b=create("Uint8Array",original);
        if (number(get(a,"length"))!=number(get(b,"length"))) return;
        Js compare=get(global("crypto"),"subtle");
        promise=call(compare,"digest",str("SHA-256"),a); break;
    }
    case 16:
        drop(handle); handle=keep(value);
        promise=call(get(global("crypto"),"subtle"),"digest",str("SHA-256"),original); break;
    case 17: {
        Js a=create("Uint8Array",value), b=create("Uint8Array",handle);
        if (strcmp(string(call(a,"join")),string(call(b,"join")))) return;
        drop(directory); drop(original); drop(handle);
        element(body(),"output","VAULT PASS"); return;
    }
    default: return;
    }
    then(promise,run,NULL);
}
static void poll(void *unused)
{
    (void)unused;
    size_t mark=scope();
    if (stage==6 && truth(query("#master"))) {
        char pw[23]={0};
        for (int i=0;i<22;i++) pw[i]=(char)('A'+i);
        set(query("#master"),"value",str(pw));
        wipe(pw,sizeof pw);
        vault_key("Enter",true);
        if (!truth(query("#add-entry"))) { element(body(),"output","UNLOCK FAILED"); goto done; }
        click("#add-entry");
        set(query("#title"),"value",str("synthetic"));
        click("#save");
    }
    if (stage==6 && truth(query("#add-entry")) && !strcmp(string(get(notice,"textContent")),"已保存并验证")) {
        stage=7; then(call(handle,"getFile"),run,NULL);
    } else if (stage==13 && strstr(string(get(notice,"textContent")),"已停止覆盖")) {
        click("#lock");
        if (mode!=LIST) goto done;
        stage=14; then(call(handle,"getFile"),run,NULL);
    } else emscripten_async_call(poll,NULL,50);
done:
    unwind(mark);
}
void smoke_vault(Js root)
{
    directory=keep(root);
    then(call(global("window"),"fetch",str("./samples/vault.bin")),run,NULL);
}
