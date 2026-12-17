#include "worker.h"
#include <emscripten.h>
#include <stdlib.h>
#include <string.h>

#define BATCH 64
static Store *store;
static sqlite3 *db;

static char *directory, *priority;
static unsigned batch_size;
static bool pause_scan, cancel_scan, waiting, ended, last_batch, skip_dir;
static double last_save;
static FileRow probe;
#ifdef SMOKE
static bool interrupt_scan;
#endif

EM_JS(Js,worker_self,(void),{return self;})
EM_JS(void,send_packet,(Js packet),{self.postMessage(packet);})
EM_JS(void,send_error,(int kind,const char *reason),{self.postMessage({kind:kind,text:UTF8ToString(reason)});})
EM_JS(void,send_rows,(int kind,Js rows),{self.postMessage({kind:kind,items:rows});})
EM_JS(void,send_meta,(int kind,const char *path,const char *title,const char *author,Js bytes),{
    self.postMessage({kind:kind,path:UTF8ToString(path),title:UTF8ToString(title),author:UTF8ToString(author),bytes:bytes});
})
EM_JS(Js,row_list,(void),{return [];})
EM_JS(Js,entry_cache,(void),{return new Map();})
EM_JS(Js,entry_at,(Js cache,const char *path),{return cache.get(UTF8ToString(path));})
EM_JS(void,cache_entry,(Js cache,const char *path,Js handle),{cache.set(UTF8ToString(path),handle);})
EM_JS(bool,directory_handle,(Js handle),{return handle.kind==="directory";})
EM_JS(bool,iteration_done,(Js result),{return result.done;})
EM_JS(Js,iteration_value,(Js result),{return result.value;})
EM_JS(void,add_entry,(Js rows,const char *path,bool folder,Js handle),{
    rows.push({path:UTF8ToString(path),folder:!!folder,handle:handle});
})
EM_JS(void,add_info,(Js rows,const char *path,bool folder,double size,double time,const char *title,const char *author),{
    rows.push({path:UTF8ToString(path),folder:!!folder,size:size,modified:time,
        title:title ? UTF8ToString(title):"",author:author ? UTF8ToString(author):""});
})
EM_JS(Js,batch_files,(Js rows),{
    return Promise.allSettled(rows.map(async row=>row.folder ? null:row.handle.getFile()));
})
EM_JS(Js,settled_file,(Js results,int i),{return results[i].value;})
#ifdef SMOKE
EM_JS(bool,interrupted,(Js request),{return request.interrupt;})
#endif
void worker_error(const char *reason) { send_error(ERROR_NOTICE,reason); }
static void fail(const char *reason)
{
    ended = true;
    worker_error(reason);
    send_packet(worker_packet(DONE));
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
    else send_packet(worker_packet((int)(intptr_t)arg));
    unwind(mark);
}

static void publish_meta(const char *path, const char *title, const char *author, Js data)
{
    send_meta(META,path,title,author,present(data) && byte_length(data)<=8*1024*1024 ? data:NIL);
}

static void metadata(Js value, bool failed, void *arg)
{
    (void)arg;
    char title[4096] = "", author[4096] = "";
    size_t size = failed ? 0 : (size_t)byte_length(value);
    unsigned char *bytes = size ? malloc(size) : NULL;
    bool ok = false;
    if (bytes && !cancel_scan) {
        copy_bytes(bytes,value);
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
    if (failed || file_size(file) != probe.size ||
        modified(file) != probe.modified)
        metadata(NIL, true, arg);
    else then(array_buffer(file), metadata, arg);
}

static void resolved_book(Js handle, bool failed, void *arg)
{
    if (failed) metadata(NIL,true,arg);
    else then(get_file(handle),probe_file,arg);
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
        Js handle = entry_at(resource(ENTRIES),probe.path);
        if (!present(handle)) resolve_path(resource(WORKER_ROOT),probe.path,false,resolved_book,NULL);
        else then(get_file(handle), probe_file, NULL);
    }
}

static void sizes(Js results, bool failed, void *arg)
{
    (void)arg;
    FileRow rows[BATCH];
    Js list = row_list();
    sqlite3_stmt *s = NULL;
    int rc = sqlite3_prepare_v2(db, "SELECT title,author FROM files WHERE path=?1 "
        "AND bytes=?2 AND modified=?3 AND pending=0", -1, &s, NULL);
    for (unsigned i = 0; !rc && i < batch_size; ++i) {
        Js item = list_item(resource(BATCH_ROWS),i);
        const char *path = string(packet_path(item));
        bool folder = row_folder(item);
        Js file = failed ? NIL : settled_file(results,i);
        sqlite3_int64 n = folder ? 0 : present(file) ? file_size(file) : -1;
        sqlite3_int64 time = present(file) ? modified(file) : 0;
        rows[i] = (FileRow){path, folder, n, time};
        add_info(list,path,folder,n,time,NULL,NULL);
        if (!folder && book_path(path)) {
            rc = sqlite3_bind_text(s, 1, path, -1, SQLITE_STATIC);
            if (!rc) rc = sqlite3_bind_int64(s, 2, n);
            if (!rc) rc = sqlite3_bind_int64(s, 3, time);
            if (!rc && sqlite3_step(s) == SQLITE_ROW) {
                const char *title = (const char *)sqlite3_column_text(s, 0);
                const char *author = (const char *)sqlite3_column_text(s, 1);
                if (title && author) publish_meta(path, title, author, NIL);
            }
            sqlite3_reset(s);
        }
    }
    sqlite3_finalize(s);
    if (rc || db_observe(db, rows, batch_size)) { fail("无法保存文件索引"); return; }
    send_rows(ATTRS,list);
    retain(BATCH_ROWS,NIL);
    batch_size = 0;
    if (last_batch) {
        if (db_finish(db, directory, skip_dir)) { fail("目录读取失败，已保留原索引"); return; }
        retain(ITERATOR,NIL);
        sqlite3_free(directory); directory = NULL;
#ifdef SMOKE
        if (interrupt_scan && !present(entry_at(resource(ENTRIES),"bulk"))) {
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
    last_batch = failed || iteration_done(result);
    if (!last_batch) {
        Js value = iteration_value(result);
        const char *name = string(file_name(value));
        char *path = *directory ? sqlite3_mprintf("%s/%s", directory, name) : sqlite3_mprintf("%s", name);
        if (!path) { fail("目录扫描内存不足"); return; }
        if (valid_path(path)) {
            bool folder=directory_handle(value);
            add_entry(resource(BATCH_ROWS),path,folder,value);
            if (folder || book_path(path)) cache_entry(resource(ENTRIES),path,value);
            ++batch_size;
        }
        sqlite3_free(path);
    }
    if (batch_size < BATCH && !last_batch && !pause_scan && !cancel_scan) {
        then(next_entry(resource(ITERATOR)), collected, NULL);
        return;
    }
    send_rows(LIST_NAMES,resource(BATCH_ROWS));
    then(batch_files(resource(BATCH_ROWS)),sizes,NULL);
}

static void resolved_directory(Js handle,bool failed,void *arg)
{
    (void)arg;
    if (failed) {
        if (db_finish(db,directory,true)) { fail("无法继续读取目录"); return; }
        sqlite3_free(directory); directory=NULL;
        worker_error("部分目录无法访问，请重新扫描");
    } else retain(ITERATOR,directory_entries(handle));
    schedule();
}

static sqlite3_stmt *checkpoint;
static void replay(void)
{
    Js list=row_list();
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
            bool book=book_path(path);
            add_info(list,path,sqlite3_column_int(checkpoint,1),
                     sqlite3_column_int64(checkpoint,2),sqlite3_column_int64(checkpoint,3),
                     book ? (const char *)sqlite3_column_text(checkpoint,4):NULL,
                     book ? (const char *)sqlite3_column_text(checkpoint,5):NULL);
        }
        unwind(mark);
    }
    send_rows(CHECKPOINT,list);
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
        send_packet(worker_packet(PAUSED));
        return;
    }
    if (checkpoint) { replay(); return; }
    if (emscripten_get_now()-last_save > 5000 && !store_pending(store)) flush();
    if (!present(resource(ITERATOR))) {
        if (db_next(db, priority, &directory)) { fail("索引目录队列无效"); return; }
        if (!directory) { next_probe(); return; }
        Js handle = *directory ? entry_at(resource(ENTRIES),directory) : resource(WORKER_ROOT);
        if (!present(handle)) { resolve_path(resource(WORKER_ROOT),directory,true,resolved_directory,NULL); return; }
        retain(ITERATOR,directory_entries(handle));
    }
    retain(BATCH_ROWS,row_list());
    then(next_entry(resource(ITERATOR)), collected, NULL);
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
    Js request = packet_data(event);
    int kind = packet_kind(request);
    if (kind == OPEN && !present(resource(WORKER_ROOT))) {
        retain(WORKER_ROOT,packet_root(request));
#ifdef SMOKE
        interrupt_scan=interrupted(request);
#endif
        retain(ENTRIES,entry_cache());
        priority = strdup("");
        if (!priority) { fail("内存不足"); return; }
        store_open(resource(WORKER_ROOT), INDEX_DB, ready);
    } else if (kind == PRIORITY) {
        char *path = strdup(string(packet_path(request)));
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
    on_event(worker_self(), "message", receive, 0);
    send_packet(worker_packet(READY));
}
