#include "store.h"
#include <stdlib.h>
#include <string.h>

typedef struct {
    char *path, *rest;
    bool folder;
    Callback done;
    void *context;
} Lookup;

static void descend(Js handle, bool failed, void *arg)
{
    Lookup *l = arg;
    if (failed || !l->rest) {
        l->done(handle, failed, l->context);
        free(l->path);
        free(l);
        return;
    }
    char *part = l->rest;
    char *slash = strchr(part, '/');
    if (slash) *slash++ = 0;
    l->rest = slash;
    then(call(handle, slash || l->folder ? "getDirectoryHandle" : "getFileHandle", str(part)), descend, l);
}

// A resumed index stores paths, never persistent browser capabilities.
void resolve_path(Js root, const char *path, bool folder, Callback done, void *context)
{
    Lookup *l = valid_path(path) ? calloc(1, sizeof *l) : NULL;
    if (!l || !(l->path = strdup(path))) {
        free(l);
        done(UNDEFINED, true, context);
        return;
    }
    l->rest = l->path;
    l->folder = folder;
    l->done = done;
    l->context = context;
    descend(root, false, l);
}

struct Store {
    int ticket, kind, refs;
    Js dir, handle, stream;
    sqlite3 *db;
    Ready on_ready;
    bool saving, dirty, blocked;
    unsigned char previous[32], next[32];
    unsigned char *snapshot;
    sqlite3_int64 length;
};

sqlite3 *store_db(Store *s) { return s ? s->db : NULL; }
bool store_pending(Store *s) { return s && (s->saving || s->dirty); }

void store_release(Store *s)
{
    if (!s || --s->refs) return;
    drop(s->dir); drop(s->handle); drop(s->stream);
    sqlite3_free(s->snapshot);
    sqlite3_close(s->db);
    free(s);
}

static const char *filename(Store *s)
{
    return s->kind == STATE_DB ? "state.sqlite3" : "index.sqlite3";
}

static void digest(const unsigned char *bytes, size_t n, unsigned char hash[32])
{
    fz_sha256 ctx;
    fz_sha256_init(&ctx);
    if (n) fz_sha256_update(&ctx, bytes, n);
    fz_sha256_final(&ctx, hash);
}

static void report(Store *s, const char *error)
{
    if (s->ticket != session) return;
    char text[256];
    snprintf(text, sizeof text, "%s · %s", filename(s), error);
    message(text);
}

static void opened(Store *s, const unsigned char *data, size_t n, bool failed)
{
    if (s->ticket != session) { store_release(s); return; }
    Ready ready = s->on_ready;
    int ticket = s->ticket;
    if (failed || db_open(&s->db, s->kind, data, n)) {
        report(s, failed ? "读取失败，已停用写入" : "格式或版本错误，已停用写入");
        store_release(s);
        ready(NULL, ticket);
    } else {
        digest(data, n, s->previous);
        ready(s, ticket);
    }
}

static void saved(Js result, bool failed, void *arg)
{
    (void)result;
    Store *s = arg;
    if (failed) {
        s->blocked = true;
        s->dirty = false;
        report(s, "写入失败，请检查权限并重新授权");
    }
    if (!s->blocked) memcpy(s->previous, s->next, sizeof s->previous);
    drop(s->stream); s->stream = 0;
    sqlite3_free(s->snapshot); s->snapshot = NULL;
    s->saving = false;
    if (s->dirty) store_commit(s);
    store_release(s);
}

static void stop_save(Store *s, const char *reason)
{
    s->blocked = true;
    s->dirty = false;
    report(s, reason);
    if (s->stream) then(call(s->stream, "abort"), saved, s);
    else saved(UNDEFINED, false, s);
}

static void written(Js value, bool failed, void *arg)
{
    (void)value;
    Store *s = arg;
    if (failed) stop_save(s, "写入流失败");
    else then(call(s->stream, "close"), saved, s);
}

static void loaded(Js result, bool failed, void *arg)
{
    Store *s = arg;
    double length = failed ? 0 : number(get(result, "byteLength"));
    if (length > 0x7fffffff) failed = true;
    size_t n = failed ? 0 : (size_t)length;
    unsigned char *bytes = n ? malloc(n) : NULL;
    if (n && !bytes) failed = true;
    if (bytes) call(module("HEAPU8"), "set", create("Uint8Array", result), num((uintptr_t)bytes));
    if (!s->saving) {
        opened(s, bytes, n, failed);
        free(bytes);
        return;
    }
    unsigned char hash[32];
    if (!failed) digest(bytes, n, hash);
    free(bytes);
    if (failed || memcmp(hash, s->previous, sizeof hash)) {
        stop_save(s, "原文件已更改或无法复查，已停止覆盖");
        return;
    }
    uintptr_t base = (uintptr_t)s->snapshot;
    Js payload = call(module("HEAPU8"), "slice", num(base), num(base+s->length));
    then(call(s->stream, "write", payload), written, s);
}
static void got_file(Js file, bool failed, void *arg)
{
    if (failed) loaded(UNDEFINED, true, arg);
    else then(call(file, "arrayBuffer"), loaded, arg);
}
static void got_stream(Js stream, bool failed, void *arg)
{
    Store *s = arg;
    if (failed) { stop_save(s, "无法独占打开写入流"); return; }
    s->stream = keep(stream);
    then(call(s->handle, "getFile"), got_file, s);
}
static void got_handle(Js handle, bool failed, void *arg)
{
    Store *s = arg;
    if (failed) {
        if (s->saving) stop_save(s, "无法打开目标文件");
        else opened(s, NULL, 0, !truth(handle) || strcmp(string(get(handle,"name")), "NotFoundError"));
        return;
    }
    drop(s->handle);
    s->handle = keep(handle);
    if (s->saving) {
        Js options = object();
        set(options, "mode", str("exclusive"));
        then(call(handle, "createWritable", options), got_stream, s);
    } else then(call(handle, "getFile"), got_file, s);
}
static void got_dir(Js dir, bool failed, void *arg)
{
    Store *s = arg;
    if (failed) { opened(s, NULL, 0, true); return; }
    s->dir = keep(dir);
    then(call(dir, "getFileHandle", str(filename(s))), got_handle, s);
}
void store_open(Js root, int kind, Ready ready)
{
    Store *s = calloc(1, sizeof *s);
    if (!s) { message("内存不足，无法读取数据库"); ready(NULL, session); return; }
    s->ticket = session;
    s->refs = 1;
    s->kind = kind;
    s->on_ready = ready;
    Js options = object();
    set(options, "create", YES);
    then(call(root, "getDirectoryHandle", str(".www-explorer"), options), got_dir, s);
}
void store_commit(Store *s)
{
    if (!s || s->blocked) return;
    if (s->saving) { s->dirty = true; return; }
    s->dirty = false;
    s->snapshot = sqlite3_serialize(s->db, "main", &s->length, 0);
    if (!s->snapshot) { report(s, "无法创建数据库快照"); return; }
    digest(s->snapshot, s->length, s->next);
    if (!memcmp(s->next, s->previous, sizeof s->next)) {
        sqlite3_free(s->snapshot); s->snapshot = NULL;
        return;
    }
    ++s->refs;
    s->saving = true;
    Js options = object();
    set(options, "create", YES);
    then(call(s->dir, "getFileHandle", str(filename(s)), options), got_handle, s);
}
