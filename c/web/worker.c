#include "worker.h"
#include <emscripten.h>
#include <stdlib.h>
#include <string.h>

#define BATCH 64
static Store *store;
static sqlite3 *db;
static Js root, entries, iterator, batch;
static char *directory, *priority;
static unsigned batch_size;
static bool pause_scan, cancel_scan, waiting, ended, last_batch, skip_dir;
static double last_save;
static FileRow probe;
#ifdef SMOKE
static bool interrupt_scan;
#endif

static Js packet(int kind)
{
    Js obj = object();
    set(obj, "kind", num(kind));
    return obj;
}
static void send_packet(Js value) { call(global("self"), "postMessage", value); }

void worker_error(const char *reason)
{
    Js reply = packet(ERROR_NOTICE);
    set(reply, "text", str(reason));
    send_packet(reply);
}
static void fail(const char *reason)
{
    ended = true;
    worker_error(reason);
    send_packet(packet(DONE));
}

static void next_task(void);
static void scan_step(void *arg)
{
    (void)arg;
    size_t mark = scope();
    next_task();
    unwind(mark);
}
static void schedule(void) { emscripten_async_call(scan_step, NULL, 0); }
static void flush(void)
{
    if (store) store_commit(store);
    last_save = emscripten_get_now();
}
static void wait_saved(void *arg)
{
    size_t mark = scope();
    if (store_pending(store)) emscripten_async_call(wait_saved, arg, 20);
    else send_packet(packet((int)(intptr_t)arg));
    unwind(mark);
}

static void publish_meta(const char *path, const char *title, const char *author, Js data)
{
    Js reply = packet(META);
    set(reply, "path", str(path));
    set(reply, "title", str(title));
    set(reply, "author", str(author));
    if (data && number(get(data,"byteLength")) <= 8*1024*1024) set(reply, "bytes", data);
    send_packet(reply);
}

static void metadata(Js value, bool failed, void *arg)
{
    (void)arg;
    char title[4096] = "", author[4096] = "";
    size_t size = failed ? 0 : (size_t)number(get(value, "byteLength"));
    unsigned char *bytes = size ? malloc(size) : NULL;
    bool ok = false;
    if (bytes && !cancel_scan) {
        call(module("HEAPU8"), "set", create("Uint8Array", value), num((uintptr_t)bytes));
        fz_context *ctx = fz_new_context(NULL, NULL, 4<<20);
        if (ctx) {
            fz_stream *stream = NULL;
            fz_document *doc = NULL;
            fz_var(stream); fz_var(doc); fz_var(ok);
            fz_try(ctx) {
                fz_register_document_handlers(ctx);
                stream = fz_open_memory(ctx, bytes, size);
                doc = fz_open_document_with_stream(ctx, reader_format(probe.path), stream);
                if (!fz_needs_password(ctx, doc)) {
                    if (fz_lookup_metadata(ctx, doc, FZ_META_INFO_TITLE, title, sizeof title) < 0)
                        *title = 0;
                    if (fz_lookup_metadata(ctx, doc, FZ_META_INFO_AUTHOR, author, sizeof author) < 0)
                        *author = 0;
                    ok = true;
                }
            }
            fz_always(ctx) { fz_drop_document(ctx, doc); fz_drop_stream(ctx, stream); }
            fz_catch(ctx) { ok = false; }
            fz_drop_context(ctx);
        }
    }
    free(bytes);
    int rc = db_metadata(db, &probe, ok ? title : NULL, ok ? author : NULL);
    if (ok && !rc) publish_meta(probe.path, title, author, value);
    free((void *)probe.path);
    probe.path = NULL;
    if (rc) fail("无法更新文档元数据");
    else schedule();
}
static void probe_file(Js file, bool failed, void *arg)
{
    if (failed || number(get(file, "size")) != probe.size ||
        number(get(file, "lastModified")) != probe.modified)
        metadata(UNDEFINED, true, arg);
    else then(call(file, "arrayBuffer"), metadata, arg);
}

static void resolved_book(Js handle, bool failed, void *arg)
{
    if (failed) metadata(UNDEFINED,true,arg);
    else then(call(handle,"getFile"),probe_file,arg);
}

static void next_probe(void)
{
    sqlite3_stmt *s = NULL;
    int rc = sqlite3_prepare_v2(db,
        "SELECT path,bytes,modified FROM files WHERE pending=1 AND parent=?1 "
        "UNION ALL SELECT path,bytes,modified FROM files WHERE pending=1 LIMIT 1",
        -1, &s, NULL);
    if (!rc) rc = sqlite3_bind_text(s, 1, priority, -1, SQLITE_TRANSIENT);
    if (!rc) rc = sqlite3_step(s);
    if (rc == SQLITE_ROW) {
        const char *path = (const char *)sqlite3_column_text(s, 0);
        if (valid_path(path) && book_path(path))
            probe = (FileRow){strdup(path), false, sqlite3_column_int64(s,1), sqlite3_column_int64(s,2)};
    }
    sqlite3_finalize(s);
    if (rc == SQLITE_DONE) {
        ended = true;
        flush();
        wait_saved((void *)DONE);
    } else if (rc != SQLITE_ROW || !probe.path) fail("索引元数据队列无效");
    else {
        Js handle = call(entries, "get", str(probe.path));
        if (!truth(handle)) resolve_path(root,probe.path,false,resolved_book,NULL);
        else then(call(handle, "getFile"), probe_file, NULL);
    }
}

static void sizes(Js results, bool failed, void *arg)
{
    (void)arg;
    FileRow rows[BATCH];
    Js reply = packet(ATTRS);
    Js list = create("Array");
    sqlite3_stmt *s = NULL;
    int rc = sqlite3_prepare_v2(db, "SELECT title,author FROM files WHERE path=?1 "
        "AND bytes=?2 AND modified=?3 AND pending=0", -1, &s, NULL);
    for (unsigned i = 0; !rc && i < batch_size; ++i) {
        Js item = call(batch, "at", num(i));
        const char *path = string(get(item,"path"));
        bool folder = truth(get(item,"folder"));
        Js file = failed ? UNDEFINED : get(call(results, "at", num(i)), "value");
        sqlite3_int64 n = folder ? 0 : truth(file) ? number(get(file, "size")) : -1;
        sqlite3_int64 time = truth(file) ? number(get(file,"lastModified")) : 0;
        rows[i] = (FileRow){path, folder, n, time};
        Js info = object();
        set(info, "path", str(path));
        set(info, "size", num(n)); set(info, "modified", num(time));
        if (!folder && book_path(path)) {
            rc = sqlite3_bind_text(s, 1, path, -1, SQLITE_STATIC);
            if (!rc) rc = sqlite3_bind_int64(s, 2, n);
            if (!rc) rc = sqlite3_bind_int64(s, 3, time);
            if (!rc && sqlite3_step(s) == SQLITE_ROW) {
                const char *title = (const char *)sqlite3_column_text(s, 0);
                const char *author = (const char *)sqlite3_column_text(s, 1);
                if (title && author) publish_meta(path, title, author, 0);
            }
            sqlite3_reset(s);
        }
        call(list, "push", info);
    }
    sqlite3_finalize(s);
    if (rc || db_observe(db, rows, batch_size)) { fail("无法保存文件索引"); return; }
    set(reply, "items", list);
    send_packet(reply);
    drop(batch); batch = 0;
    batch_size = 0;
    if (last_batch) {
        if (db_finish(db, directory, skip_dir)) { fail("目录读取失败，已保留原索引"); return; }
        drop(iterator); iterator = 0;
        sqlite3_free(directory); directory = NULL;
#ifdef SMOKE
        if (interrupt_scan && !truth(call(entries,"has",str("bulk")))) {
            ended=true;
            flush();
            wait_saved((void *)DONE);
            return;
        }
#endif
    }
    schedule();
}

static void collected(Js result, bool failed, void *arg)
{
    (void)arg;
    if (failed) worker_error("部分目录无法读取，已保留原索引");
    skip_dir = failed;
    last_batch = failed || truth(get(result, "done"));
    if (!last_batch) {
        Js value = get(result, "value");
        const char *name = string(get(value, "name"));
        char *path = *directory ? sqlite3_mprintf("%s/%s", directory, name) : sqlite3_mprintf("%s", name);
        if (!path) { fail("目录扫描内存不足"); return; }
        if (valid_path(path)) {
            Js row = object();
            Js key = str(path);
            set(row, "path", key);
            bool folder = !strcmp(string(get(value, "kind")), "directory");
            set(row, "folder", folder ? YES : NO);
            set(row, "handle", value);
            call(batch, "push", row);
            if (folder || book_path(path)) call(entries, "set", key, value);
            ++batch_size;
        }
        sqlite3_free(path);
    }
    if (batch_size < BATCH && !last_batch && !pause_scan && !cancel_scan) {
        then(call(iterator, "next"), collected, NULL);
        return;
    }
    Js reply = packet(LIST_NAMES);
    set(reply, "items", batch);
    send_packet(reply);
    Js files = create("Array");
    for (unsigned i = 0; i < batch_size; ++i) {
        Js row = call(batch,"at",num(i));
        Js value = truth(get(row,"folder")) ? NIL : call(get(row,"handle"), "getFile");
        call(files, "push", value);
    }
    then(call(global("Promise"), "allSettled", files), sizes, NULL);
}

static void resolved_directory(Js handle,bool failed,void *arg)
{
    (void)arg;
    if (failed) {
        if (db_finish(db,directory,true)) { fail("无法继续读取目录"); return; }
        sqlite3_free(directory); directory=NULL;
        worker_error("部分目录无法访问，请重新扫描");
    } else iterator=keep(call(handle,"values"));
    schedule();
}

static sqlite3_stmt *checkpoint;
static void replay(void)
{
    Js reply=packet(CHECKPOINT), list=create("Array");
    for (int i=0;i<512;i++) {
        int rc=sqlite3_step(checkpoint);
        if (rc!=SQLITE_ROW) {
            sqlite3_finalize(checkpoint); checkpoint=NULL;
            if (rc!=SQLITE_DONE) { fail("无法恢复上次扫描"); return; }
            break;
        }
        size_t mark=scope();
        const char *path=(const char *)sqlite3_column_text(checkpoint,0);
        if (valid_path(path) && strlen(path)==(size_t)sqlite3_column_bytes(checkpoint,0)) {
            Js row=object();
            set(row,"path",str(path));
            set(row,"folder",sqlite3_column_int(checkpoint,1)?YES:NO);
            set(row,"size",num(sqlite3_column_int64(checkpoint,2)));
            set(row,"modified",num(sqlite3_column_int64(checkpoint,3)));
            if (book_path(path)) {
                set(row,"title",str((const char *)sqlite3_column_text(checkpoint,4)));
                set(row,"author",str((const char *)sqlite3_column_text(checkpoint,5)));
            }
            call(list,"push",row);
        }
        unwind(mark);
    }
    set(reply,"items",list);
    send_packet(reply);
    schedule();
}

static void next_task(void)
{
    if (ended) return;
    if (cancel_scan) {
        ended = true;
        sqlite3_finalize(checkpoint); checkpoint=NULL;
        if (db_cancel(db)) { fail("取消索引失败"); return; }
        flush();
        wait_saved((void *)CANCELLED);
        return;
    }
    if (pause_scan) {
        waiting = true;
        flush();
        send_packet(packet(PAUSED));
        return;
    }
    if (checkpoint) { replay(); return; }
    if (emscripten_get_now()-last_save > 5000 && !store_pending(store)) flush();
    if (!iterator) {
        if (db_next(db, priority, &directory)) { fail("索引目录队列无效"); return; }
        if (!directory) { next_probe(); return; }
        Js handle = *directory ? call(entries, "get", str(directory)) : root;
        if (!truth(handle)) { resolve_path(root,directory,true,resolved_directory,NULL); return; }
        iterator = keep(call(handle, "values"));
    }
    batch = keep(create("Array"));
    then(call(iterator, "next"), collected, NULL);
}

static void ready(Store *s, int ticket)
{
    (void)ticket;
    store = s;
    db = store_db(s);
    if (!db && db_open(&db, INDEX_DB, NULL, 0)) { fail("无法创建临时索引"); return; }
    if (db_begin_scan(db, false) || sqlite3_prepare_v2(db,
        "SELECT path,folder,bytes,modified,title,author FROM files "
        "WHERE seen=(SELECT seq FROM generation) AND parent IN (SELECT path FROM visited)",
        -1,&checkpoint,NULL)) { fail("无法开始索引"); return; }
    last_save = emscripten_get_now();
    next_task();
}

static void receive(Js event, int unused)
{
    (void)unused;
    Js request = get(event, "data");
    int kind = number(get(request, "kind"));
    if (kind == OPEN && !root) {
        root = keep(get(request, "root"));
#ifdef SMOKE
        interrupt_scan=truth(get(request,"interrupt"));
#endif
        entries = keep(create("Map"));
        priority = strdup("");
        if (!priority) { fail("内存不足"); return; }
        store_open(root, INDEX_DB, ready);
    } else if (kind == PRIORITY) {
        char *path = strdup(string(get(request, "path")));
        if (path) { free(priority); priority = path; }
    } else if (kind == PAUSE) pause_scan = true;
    else if (kind == RESUME || kind == CANCEL) {
        if (kind == CANCEL) cancel_scan = true;
        pause_scan = false;
        if (waiting) { waiting = false; schedule(); }
    }
}

void worker_start(void)
{
    listen(global("self"), "message", receive, 0);
    send_packet(packet(READY));
}
