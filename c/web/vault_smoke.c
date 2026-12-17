#include "vault_ui.h"
#include <emscripten.h>
#include <string.h>

EM_JS(bool,same_bytes,(Js a,Js b),{
    const x=new Uint8Array(a),y=new Uint8Array(b);
    return x.length===y.length && x.every((v,i)=>v===y[i]);
})
static int stage;
static Js query(const char *q) { return query_node(main_area,q); }
static void click(const char *q) { click_node(query(q)); }
static void poll(void *unused);
static void run(Js value,bool failed,void *context)
{
    (void)context;
    if (failed) { element(body(),"output","IO FAILED"); return; }
    Js promise=NIL;
    switch (stage++) {
    case 0: promise=array_buffer(value); break;
    case 1: {
        retain(ORIGINAL,value);
        promise=child_handle(resource(TEST_DIR),"test.kdbx",false,true); break;
    }
    case 2: retain(TEST_HANDLE,value); promise=exclusive(resource(TEST_HANDLE)); break;
    case 3: case 10:
        retain(WRITER,value); promise=write_data(resource(WRITER),resource(ORIGINAL)); break;
    case 4: case 11: promise=close_stream(resource(WRITER)); break;
    case 5:
        retain(WRITER,NIL);
        reader_key("Escape");
        choose_directory(resource(TEST_DIR));
        emscripten_async_call(poll,NULL,50); return;
    case 7: promise=array_buffer(value); break;
    case 8:
        if (byte_length(value)==0) return;
        promise=exclusive(resource(TEST_HANDLE)); stage=10; break;
    case 12:
        retain(WRITER,NIL);
        click("#add-entry");
        set_value_text(query("#title"),"synthetic");
        click("#save");
        emscripten_async_call(poll,NULL,50); return;
    case 14: promise=array_buffer(value); break;
    case 15: {
        if (!same_bytes(value,resource(ORIGINAL))) { element(body(),"output","CONFLICT FAILED"); return; }
        retain(TEST_DIR,NIL); retain(ORIGINAL,NIL); retain(TEST_HANDLE,NIL);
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
    if (stage==6 && present(query("#master"))) {
        char pw[23]={0};
        for (int i=0;i<22;i++) pw[i]=(char)('A'+i);
        set_value_text(query("#master"),pw);
        wipe(pw,sizeof pw);
        vault_key("Enter",true);
        if (!present(query("#add-entry"))) { element(body(),"output","UNLOCK FAILED"); goto done; }
        click("#add-entry");
        set_value_text(query("#title"),"synthetic");
        click("#save");
    }
    if (stage==6 && present(query("#add-entry")) && !strcmp(string(test_text(notice)),"已保存并验证")) {
        stage=7; then(get_file(resource(TEST_HANDLE)),run,NULL);
    } else if (stage==13 && strstr(string(test_text(notice)),"已停止覆盖")) {
        click("#lock");
        if (mode!=LIST) goto done;
        stage=14; then(get_file(resource(TEST_HANDLE)),run,NULL);
    } else emscripten_async_call(poll,NULL,50);
done:
    unwind(mark);
}
void smoke_vault(Js root)
{
    retain(TEST_DIR,root);
    then(fetch_sample("./samples/vault.bin"),run,NULL);
}
