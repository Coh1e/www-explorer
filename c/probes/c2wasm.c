// Run only on a fresh loopback origin, never on the public site.
#include <emscripten.h>
#include <emscripten/html5.h>
#include <emscripten/heap.h>
#include <stdio.h>
#include <string.h>
#define C2WASM_ALLOW_ASYNC
#include <c2wasm.c>

typedef c2wasm_js_var V;
#define prop c2wasm_get_object_prop_any
#define set_text c2wasm_set_object_prop_string
#define invoke c2wasm_call_object_prop
#define wait_for await_c2wasm_call_object_prop
#define string c2wasm_create_string
#define win c2wasm_window
#define doc c2wasm_document
#define body c2wasm_body
#define none c2wasm_undefined

static void release(V v) { if (v > c2wasm_error) c2wasm_free(v); }
static int error(V v) { return c2wasm_instance_of(v,c2wasm_error); }
static V node(V parent, const char *tag, const char *text)
{
    V name = string(tag);
    V el = invoke(doc, "createElement", name);
    release(name);
    set_text(el, "textContent", text);
    release(invoke(parent, "appendChild", el));
    return el;
}
static void report(const char *msg)
{
    puts(msg);
    release(node(body,"p",msg));
}
static void describe(const char *what, V v)
{
    char text[160], name[80] = {0};
    if (error(v)) c2wams_object_memcpy_string(v,"name",0,name,sizeof name-1);
    snprintf(text,sizeof text,"%s: %s",what,error(v)?name:"resolved");
    report(text);
}
static V item;
static bool keyboard(int type, const EmscriptenKeyboardEvent *e, void *data)
{
    (void)type; (void)data;
    if (strcmp(e->key,"j")) return false;
    set_text(item,"textContent","DOM KEY PASS");
    return true;
}
static long worker_failed(void)
{
    report("C2 WORKER ERROR");
    return none;
}

static int replied;
static void response(char *data, int length, void *unused)
{
    (void)unused;
    if (length == 5 && !memcmp(data,"hello",5)) {
        replied = 1;
        report("OFFICIAL WORKER PASS");
    }
}

static void sample(int pass, int count, double started)
{
    V perf = prop(win,"performance"), memory = prop(perf,"memory");
    double heap = c2wasm_get_object_prop_double(memory,"usedJSHeapSize");
    char line[192];
    snprintf(line,sizeof line,"pass=%d n=%d elapsed_ms=%.0f js=%.0f wasm=%zu slots=%ld",
             pass,count,emscripten_get_now()-started,heap,emscripten_get_heap_size(),c2wasm_get_stack_size());
    report(line);
    release(memory); release(perf);
}

static V handle(V dir, const char *name, V options)
{
    V args = c2wasm_create_array();
    c2wasm_append_array_string(args,name);
    c2wasm_append_array_any(args,options);
    V file = wait_for(dir,"getFileHandle",args);
    release(args);
    return file;
}

static int file_test(V dir, V options)
{
    V file = handle(dir,"测试.txt",options);
    if (error(file)) return 1;
    V stream = wait_for(file,"createWritable",-1);
    if (error(stream)) return 2;
    V content = string("测试");
    V result = wait_for(stream,"write",content);
    release(content);
    if (error(result) || error(wait_for(stream,"close",-1))) return 3;
    V second = string("must fail");
    V rejected = wait_for(stream,"write",second);
    describe("write after close", rejected);
    if (!error(rejected)) return 4;
    release(second); release(rejected); release(stream);
    V data = wait_for(file,"getFile",-1);
    V text = wait_for(data,"text",-1);
    char buf[32] = {0};
    c2wasm_memcpy_string(text,0,buf,sizeof buf-1);
    if (strcmp(buf,"测试")) return 5;
    char line[96];
    snprintf(line,sizeof line,"READ PASS utf16=%d bytes=%zu",c2wasm_get_var_string_len(text),strlen(buf));
    report(line);
    release(data); release(text); release(file);
    return 0;
}

static int files(V dir, V options, int total)
{
    V promise = prop(win,"Promise");
    double start = emscripten_get_now();
    for (int i = 1; i < total;) {
        V calls = c2wasm_create_array();
        for (int j = 0; j < 128 && i < total; ++j,++i) {
            char name[40];
            snprintf(name,sizeof name,"sample-%06d.txt",i);
            V args = c2wasm_create_array();
            c2wasm_append_array_string(args,name);
            c2wasm_append_array_any(args,options);
            V f = invoke(dir,"getFileHandle",args);
            c2wasm_append_array_any(calls,f);
            release(f); release(args);
        }
        V array = c2wasm_create_array();
        c2wasm_append_array_any(array,calls);
        V values = wait_for(promise,"all",array);
        if (error(values)) { describe("create failed",values); return 1; }
        release(values); release(array); release(calls);
        if (i%10000 < 128) sample(0,i,start);
    }
    release(promise);
    for (int pass = 1; pass <= 2; ++pass) {
        V it = invoke(dir,"values",-1);
        int n = 0;
        start = emscripten_get_now();
        sample(pass,0,start);
        for (;;) {
            V step = wait_for(it,"next",-1);
            if (error(step)) return 2;
            if (c2wasm_get_object_prop_bool(step,"done")) { release(step); break; }
            V entry = prop(step,"value");
            V name = prop(entry,"name");
            char text[128] = {0};
            c2wasm_memcpy_string(name,0,text,sizeof text-1);
            if (!*text) return 3;
            release(name); release(entry); release(step);
            if (++n%10000 == 0) sample(pass,n,start);
        }
        release(it);
        if (n != total) return 4;
    }
    return 0;
}

int main(void)
{
    c2wasm_start();
    V ul = node(body,"ul","");
    item = node(ul,"li","目录");
    V style = prop(item,"style");
    set_text(style,"color","#183c77");
    release(style);
    emscripten_set_keydown_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW,NULL,0,keyboard);
    V picker = wait_for(win,"showDirectoryPicker",-1);
    describe("showDirectoryPicker without activation",picker);
    release(picker);
    V worker_name = string("./worker-c2.js");
    V worker = c2wasm_call_object_constructor(win,"Worker",worker_name);
    c2wasm_set_object_prop_function(worker,"onerror",worker_failed);
    release(worker_name);
    worker_handle h = emscripten_create_worker("./echo.js");
    emscripten_call_worker(h,"echo","hello",5,response,NULL);
    V navigator = prop(win,"navigator"), storage = prop(navigator,"storage");
    V root = wait_for(storage,"getDirectory",-1);
    if (error(root)) { describe("storage",root); return 1; }
    V options = c2wasm_create_object();
    c2wasm_set_object_prop_bool(options,"create",1);
    int rc = file_test(root,options);
    if (rc) { printf("FILE FAILURE %d\n",rc); return 1; }
    rc = files(root,options,100000);
    if (rc) { printf("SCAN FAILURE %d\n",rc); return 1; }
    if (replied) report("PROBE PASS");
    return 0;
}
