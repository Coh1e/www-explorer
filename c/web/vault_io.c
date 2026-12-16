#include "vault_ui.h"
#include "internal.h"

/* Only an existing .kdbx handle and an app-private backup handle can reach
   createWritable. File data remains ciphertext throughout this state machine. */
typedef enum {
    SOURCE, SOURCE_BYTES, PRIVATE_DIR, BACKUP_HANDLE, BACKUP_FILE,
    BACKUP_STREAM, BACKUP_LOCKED, BACKUP_WRITTEN, BACKUP_CLOSED, CHECK_BACKUP,
    BACKUP_BYTES, TARGET_STREAM, TARGET_LOCKED, CHECK_TARGET, STAGED, FINAL_FILE,
    FINAL_BYTES, COMMITTED, READBACK, READBACK_BYTES, ABORTED
} Step;
typedef struct {
    Step step;
    Js root, handle, backup, stream, source, payload;
    Vault *draft;
    SaveResult done;
    int error;
} Save;
static Save *active;

bool vault_path(const char *path)
{
    const char *ext=strrchr(path,'.');
    return valid_path(path) && ext && !sqlite3_stricmp(ext,".kdbx");
}
static void advance(Js value,bool failed,void *arg);
static void wait_for(Save *save,Step next,Js promise)
{
    save->step=next;
    then(promise,advance,save);
}
static void finish(Save *s,int error)
{
    drop(s->root); drop(s->handle); drop(s->backup); drop(s->stream);
    drop(s->source); drop(s->payload);
    if (active==s) active=NULL;
    if (error) vault_close(s->draft);
    if (s->done) s->done(error ? NULL : s->draft,error);
    free(s);
}
static void stop(Save *s,int error)
{
    if (s->stream) {
        s->error=error;
        wait_for(s,ABORTED,call(s->stream,"abort"));
    } else finish(s,error);
}
void cancel_write(void)
{
    if (!active) return;
    active->done=NULL;
    vault_close(active->draft);
    active->draft=NULL;
    active=NULL;
}
static Js exclusive(Js file)
{
    Js opts=object();
    set(opts,"mode",str("exclusive"));
    return call(file,"createWritable",opts);
}
static Js creation(void)
{
    Js opts=object();
    set(opts,"create",YES);
    return opts;
}
static int verify(Save *s,Js bytes)
{
    double length=number(get(bytes,"byteLength"));
    if (length<=0 || length>MAX_DATA) return V_CONFLICT;
    size_t n=(size_t)length;
    U8 *buf=malloc(n);
    if (!buf) return V_MEMORY;
    call(module("HEAPU8"),"set",create("Uint8Array",bytes),num((uintptr_t)buf));
    int rc=s->step==READBACK_BYTES ? vault_finish(s->draft,buf,n) :
                                     vault_check_source(s->draft,buf,n);
    free(buf);
    return rc;
}

static void advance(Js value,bool failed,void *arg)
{
    Save *s=arg;
    Step step=s->step;
    if (step==ABORTED) { finish(s,s->error); return; }
    if (step==BACKUP_CLOSED || step==COMMITTED) { drop(s->stream); s->stream=0; }
    if (!s->draft) {
        if (!failed && (step==TARGET_STREAM || step==BACKUP_STREAM)) s->stream=keep(value);
        stop(s,V_INVALID); return;
    }
    if (failed) { stop(s,step>=COMMITTED ? V_READBACK : V_VERIFY); return; }
    int rc;
    switch (step) {
    case SOURCE:
        wait_for(s,SOURCE_BYTES,call(value,"arrayBuffer")); break;
    case SOURCE_BYTES:
        if ((rc=verify(s,value))) { stop(s,rc); break; }
        s->source=keep(value);
        wait_for(s,PRIVATE_DIR,call(s->root,"getDirectoryHandle",str(".www-explorer"),creation()));
        break;
    case PRIVATE_DIR: {
        char name[84]="backup-";
        for (unsigned i=0;i<32;i++) snprintf(name+7+2*i,3,"%02x",s->draft->source[i]);
        memcpy(name+71,".kdbx",6);
        wait_for(s,BACKUP_HANDLE,call(value,"getFileHandle",str(name),creation()));
        break;
    }
    case BACKUP_HANDLE:
        s->backup=keep(value);
        wait_for(s,BACKUP_FILE,call(value,"getFile")); break;
    case BACKUP_FILE:
        if (number(get(value,"size"))) wait_for(s,BACKUP_BYTES,call(value,"arrayBuffer"));
        else wait_for(s,BACKUP_STREAM,exclusive(s->backup));
        break;
    case BACKUP_STREAM:
        s->stream=keep(value);
        wait_for(s,BACKUP_LOCKED,call(s->backup,"getFile")); break;
    case BACKUP_LOCKED:
        if (number(get(value,"size"))) stop(s,V_CONFLICT);
        else wait_for(s,BACKUP_WRITTEN,call(s->stream,"write",s->source));
        break;
    case BACKUP_WRITTEN: wait_for(s,BACKUP_CLOSED,call(s->stream,"close")); break;
    case BACKUP_CLOSED: wait_for(s,CHECK_BACKUP,call(s->backup,"getFile")); break;
    case CHECK_BACKUP: wait_for(s,BACKUP_BYTES,call(value,"arrayBuffer")); break;
    case BACKUP_BYTES:
        if (verify(s,value)) stop(s,V_VERIFY);
        else wait_for(s,TARGET_STREAM,exclusive(s->handle));
        break;
    case TARGET_STREAM:
        s->stream=keep(value);
        wait_for(s,TARGET_LOCKED,call(s->handle,"getFile")); break;
    case TARGET_LOCKED: wait_for(s,CHECK_TARGET,call(value,"arrayBuffer")); break;
    case CHECK_TARGET:
        if ((rc=verify(s,value))) stop(s,rc);
        else wait_for(s,STAGED,call(s->stream,"write",s->payload));
        break;
    case STAGED: wait_for(s,FINAL_FILE,call(s->handle,"getFile")); break;
    case FINAL_FILE: wait_for(s,FINAL_BYTES,call(value,"arrayBuffer")); break;
    case FINAL_BYTES:
        if ((rc=verify(s,value))) stop(s,rc);
        else wait_for(s,COMMITTED,call(s->stream,"close"));
        break;
    case COMMITTED: wait_for(s,READBACK,call(s->handle,"getFile")); break;
    case READBACK: wait_for(s,READBACK_BYTES,call(value,"arrayBuffer")); break;
    case READBACK_BYTES: finish(s,verify(s,value) ? V_READBACK : V_OK); break;
    case ABORTED: break;
    }
}

void write_vault(Js root,Js handle,Vault *draft,SaveResult done)
{
    Save *s=calloc(1,sizeof *s);
    if (!s) { vault_close(draft); done(NULL,V_MEMORY); return; }
    s->draft=draft; s->done=done;
    if (active || !root || !handle || !vault_path(string(get(handle,"name"))) ||
        !truth(get(handle,"createWritable"))) { finish(s,V_UNSUPPORTED); return; }
    Bytes data={0};
    int rc=vault_prepare(draft,&data);
    if (rc) { finish(s,rc); return; }
    uintptr_t addr=(uintptr_t)data.data;
    s->payload=keep(call(module("HEAPU8"),"slice",num(addr),num(addr+data.len)));
    bytes_free(&data);
    s->root=keep(root); s->handle=keep(handle);
    active=s;
    wait_for(s,SOURCE,call(handle,"getFile"));
}
