#include "app.h"
#include "vault_ui.h"
#include <bearssl.h>
#include "store.h"
#include <emscripten.h>
#include <stdio.h>
#include <string.h>

static const char *files[] = {"comic.cbz","page.jbig2","picture.j2k","picture.jp2",
    "picture.jpeg","picture.png","search-demo.pdf","search-demo.TXT","search-story.epub",
    "search-story.fb2","vector.svg"};
static unsigned next, opened;
#include <emscripten/heap.h>
EM_JS(Js,fetch_sample,(const char *url),{ return fetch(UTF8ToString(url)); })
EM_JS(bool,response_ok,(Js response),{ return response.ok; })
EM_JS(Js,test_text,(Js node),{ return node.textContent; })
EM_JS(Js,sample_list,(void),{ return new DataTransfer(); })
EM_JS(Js,add_sample,(Js list,Js bytes,const char *name),{
    const file=new File([bytes],UTF8ToString(name));
    list.items.add(file);
    return file;
})
EM_JS(void,select_samples,(Js list),{
    const input=document.querySelector("input[type=file]");
    input.files=list.files;
    input.dispatchEvent(new Event("change"));
})
EM_JS(bool,canvas_size_ok,(Js canvas),{return canvas.width>0 && canvas.height>0;})
EM_JS(bool,large_test,(void),{return location.search==="?large";})
EM_JS(Js,sample_directory,(void),{return navigator.storage.getDirectory();})
EM_JS(Js,generate_files,(Js dir,int start,int count),{
    return Promise.all(Array.from({length:count},(_,i)=>
        dir.getFileHandle("item"+String(start+i).padStart(6,"0")+".bin",{create:true})));
})
EM_JS(void,press_search,(void),{document.dispatchEvent(new KeyboardEvent("keydown",{key:"/",bubbles:true}));})
EM_JS(void,input_changed,(Js node),{node.dispatchEvent(new Event("input"));})
static int phase;
static bool resumed,large,started,read_during_scan;
static unsigned generated;

static double began;
static void generate(Js result,bool failed,void *arg)
{
    (void)arg;
    if (failed) { element(body(),"output","LARGE SETUP FAILED"); return; }
    if (!present(resource(BULK))) retain(BULK,result);
    if (generated==100000) {
        retain(BULK,NIL);
        phase=4;
        began=emscripten_get_now();
        choose_directory(resource(TEST_ROOT));
        return;
    }
    Js pending=generate_files(resource(BULK),generated,200);
    generated+=200;
    then(pending,generate,NULL);
}
static void find_comic(void *unused)
{
    (void)unused;
    size_t mark=scope();
    press_search();
    Js input=query_node(main_area,"input");
    if (present(input)) {
        set_value_text(input,"cmcz");
        input_changed(input);
        Js row=query_node(main_area,"button[title='comic.cbz']");
        if (present(row)) click_node(row);
        else element(body(),"output","LARGE SEARCH FAILED");
    } else element(body(),"output","LARGE KEY FAILED");
    unwind(mark);
}
void smoke_progress(size_t count)
{
    if (phase==4 && count>=2048 && !started) {
        started=true;
        emscripten_async_call(find_comic,NULL,10);
    }
}
void smoke_checkpoint(void) { resumed=true; }

static void load(void);
static void bytes(Js result, bool failed, void *arg)
{
    (void)arg;
    if (failed) { message("Fixture read error"); return; }
    Js file=add_sample(resource(TRANSFER),result,files[next++]);
    if (next==1) retain(COMIC,file);
    load();
}
static void response(Js result, bool failed, void *arg)
{
    (void)arg;
    if (failed || !response_ok(result)) { message("Fixture fetch error"); return; }
    then(array_buffer(result), bytes, NULL);
}
static void load(void)
{
    if (next == sizeof files/sizeof *files) {
        select_samples(resource(TRANSFER));
        retain(TRANSFER,NIL);
        return;
    }
    char url[128];
    snprintf(url, sizeof url, "./samples/%s.bin", files[next]);
    then(fetch_sample(url), response, NULL);
}
void smoke_start(void)
{
    static const unsigned char expected[] = {
        0xee,0x38,0x81,0x3e,0xa0,0x0c,0x3e,0x32,0xad,0xd4,0x26,0x8f,0xff,0x7f,0xff,0x9e,
        0x39,0x41,0x7b,0x49,0x13,0xcb,0x13,0xbe,0x24,0x15,0x16,0x4a,0x47,0x80,0x7c,0xc2
    };
    int n=0,index=0;
    const unsigned char *font=fz_lookup_cjk_font(NULL,FZ_ADOBE_GB,&n,&index);
    unsigned char hash[32];
    br_sha256_context sha;
    br_sha256_init(&sha);
    if (font && n>0) br_sha256_update(&sha,font,n);
    br_sha256_out(&sha,hash);
    if (memcmp(hash,expected,32)) { element(body(),"output","FONT FAILED"); return; }
    large=large_test();
    retain(TRANSFER,sample_list());
    load();
}
void smoke_list(size_t count)
{
    if (phase==4) {
        printf("Large scan %zu %.0f ms, main WASM %.0f bytes\n",count,emscripten_get_now()-began,(double)emscripten_get_heap_size());
        element(body(),"output",count==100002 && read_during_scan ? "LARGE PASS":"LARGE FAILED");
        return;
    }
    if (phase==3) {
        if (count==2) open_item(vault_path(item_at(0)->row.path)?0:1);
        return;
    }
    if (phase) {
        if (count != 1) { message("Private directory visible"); return; }
        if (phase == 2 && (!resumed || item_at(0)->page != 1 || item_at(0)->mark_count != 1 ||
                           item_at(0)->marks[0] != 1)) {
            message("Wrong restored state"); return;
        }
        open_item(0);
        return;
    }
    if (count != sizeof files/sizeof *files) { message("Wrong file count"); return; }
    open_item(0);
}
static void populate(Js value, bool failed, void *arg)
{
    if (failed) { message("Temporary storage error"); return; }
    switch ((intptr_t)arg) {
    case 0: {
        retain(TEST_ROOT,value);
        then(child_handle(value,"comic.cbz",false,true),populate,(void *)1);
        break;
    }
    case 1: then(exclusive(value), populate, (void *)2); break;
    case 2:
        retain(TEST_STREAM,value);
        then(write_data(resource(TEST_STREAM),resource(COMIC)), populate, (void *)3);
        break;
    case 3: then(close_stream(resource(TEST_STREAM)), populate, (void *)4); break;
    case 4:
        retain(TEST_STREAM,NIL); retain(COMIC,NIL);
        if (large) {
            then(child_handle(resource(TEST_ROOT),"bulk",true,true),generate,NULL);
            return;
        }
        phase = 1;
        choose_directory(resource(TEST_ROOT));
        break;
    }
}
static void reload(void *arg)
{
    (void)arg;
    if (state_pending()) { emscripten_async_call(reload, NULL, 20); return; }
    size_t mark = scope();
    reader_key("Escape");
    phase = 2;
    choose_directory(resource(TEST_ROOT));
    unwind(mark);
}
static void advance(void *arg)
{
    (void)arg;
    size_t mark = scope();
    reader_key("Escape");
    if (++opened == next)
        then(sample_directory(), populate, NULL);
    else open_item(opened);
    unwind(mark);
}
void smoke_page(const Item *item, int page, int pages)
{
    if (phase==4) {
        if (!page) reader_key("j");
        else read_during_scan=pages==2;
        return;
    }
    if (phase) {
        if (phase == 1 && page == 0) { reader_key("j"); return; }
        if (page != 1 || pages != 2) { message("Wrong page"); return; }
        if (phase == 1) {
            reader_key("b");
            emscripten_async_call(reload, NULL, 20);
        } else {
            phase=3;
            smoke_vault(resource(TEST_ROOT));
            retain(TEST_ROOT,NIL);
        }
        return;
    }
    Js canvas = query_node(document_node(),"canvas");
    if (strcmp(item->row.path, files[opened]) || !present(canvas) ||
        !canvas_size_ok(canvas)) {
        message("Wrong canvas or document");
        return;
    }
    if (!opened && pages != 2) { message("Missing CBZ page"); return; }
    if (!page && pages > 1) { reader_key("j"); return; }
    if (strstr(item->row.path, "search-") &&
        !strstr(string(test_text(main_area)), "Explorer")) {
        message("Missing text layer"); return;
    }
    reader_key("b");
    if (item->mark_count != 1) { message("Missing bookmark"); return; }
    emscripten_async_call(advance, NULL, 0);
}
