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
static Js transfer, test_root, stream, comic;
static int phase;
static bool resumed,large,started,read_during_scan;
static unsigned generated;
static Js bulk;
static double began;
static void generate(Js result,bool failed,void *arg)
{
    (void)arg;
    if (failed) { element(body(),"output","LARGE SETUP FAILED"); return; }
    if (!bulk) bulk=keep(result);
    if (generated==100000) {
        drop(bulk);
        phase=4;
        began=emscripten_get_now();
        choose_directory(test_root);
        return;
    }
    Js calls=create("Array"),opts=object();
    set(opts,"create",YES);
    for (unsigned i=0;i<200;i++) {
        size_t mark=scope();
        char filename[32]; snprintf(filename,sizeof filename,"item%06u.bin",generated++);
        call(calls,"push",call(bulk,"getFileHandle",str(filename),opts));
        unwind(mark);
    }
    then(call(global("Promise"),"all",calls),generate,NULL);
}
static void find_comic(void *unused)
{
    (void)unused;
    size_t mark=scope();
    Js doc=global("document");
    Js options=object();
    set(options,"key",str("/")); set(options,"bubbles",YES);
    call(doc,"dispatchEvent",create("KeyboardEvent",str("keydown"),options));
    Js input=call(main_area,"querySelector",str("input"));
    if (truth(input)) {
        set(input,"value",str("cmcz"));
        call(input,"dispatchEvent",create("Event",str("input")));
        Js row=call(main_area,"querySelector",str("button[title='comic.cbz']"));
        if (truth(row)) call(row,"click");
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
    Js parts = create("Array");
    call(parts, "push", result);
    Js file = create("File", parts, str(files[next++]));
    if (next == 1) comic = keep(file);
    call(get(transfer, "items"), "add", file);
    load();
}
static void response(Js result, bool failed, void *arg)
{
    (void)arg;
    if (failed || !truth(get(result,"ok"))) { message("Fixture fetch error"); return; }
    then(call(result, "arrayBuffer"), bytes, NULL);
}
static void load(void)
{
    if (next == sizeof files/sizeof *files) {
        Js input = call(global("document"), "querySelector", str("input[type=file]"));
        set(input, "files", get(transfer,"files"));
        call(input, "dispatchEvent", create("Event", str("change")));
        drop(transfer);
        return;
    }
    char url[128];
    snprintf(url, sizeof url, "./samples/%s.bin", files[next]);
    then(call(global("window"), "fetch", str(url)), response, NULL);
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
    large=!strcmp(string(get(global("location"),"search")),"?large");
    transfer = keep(create("DataTransfer"));
    load();
}
void smoke_list(size_t count)
{
    if (phase==4) {
        printf("Large scan %zu %.0f ms, main WASM %.0f bytes\n",count,emscripten_get_now()-began,number(get(module("HEAPU8"),"byteLength")));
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
        test_root = keep(value);
        Js options = object();
        set(options, "create", YES);
        then(call(value, "getFileHandle", str("comic.cbz"), options), populate, (void *)1);
        break;
    }
    case 1: then(call(value, "createWritable"), populate, (void *)2); break;
    case 2:
        stream = keep(value);
        then(call(stream, "write", comic), populate, (void *)3);
        break;
    case 3: then(call(stream, "close"), populate, (void *)4); break;
    case 4:
        drop(stream); drop(comic);
        if (large) {
            Js opts=object(); set(opts,"create",YES);
            then(call(test_root,"getDirectoryHandle",str("bulk"),opts),generate,NULL);
            return;
        }
        phase = 1;
        choose_directory(test_root);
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
    choose_directory(test_root);
    unwind(mark);
}
static void advance(void *arg)
{
    (void)arg;
    size_t mark = scope();
    reader_key("Escape");
    if (++opened == next)
        then(call(get(global("navigator"), "storage"), "getDirectory"), populate, NULL);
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
            smoke_vault(test_root);
            drop(test_root);
        }
        return;
    }
    Js canvas = call(global("document"), "querySelector", str("canvas"));
    if (strcmp(item->row.path, files[opened]) || !truth(canvas) ||
        number(get(canvas, "width")) < 1 || number(get(canvas, "height")) < 1) {
        message("Wrong canvas or document");
        return;
    }
    if (!opened && pages != 2) { message("Missing CBZ page"); return; }
    if (!page && pages > 1) { reader_key("j"); return; }
    if (strstr(item->row.path, "search-") &&
        !strstr(string(get(main_area, "textContent")), "Explorer")) {
        message("Missing text layer"); return;
    }
    reader_key("b");
    if (item->mark_count != 1) { message("Missing bookmark"); return; }
    emscripten_async_call(advance, NULL, 0);
}
