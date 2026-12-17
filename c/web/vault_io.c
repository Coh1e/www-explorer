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
    if (active==s) {
        for (int i=SAVE_ROOT;i<=SAVE_PAYLOAD;i++) retain(i,NIL);
        active=NULL;
    }
    if (error) vault_close(s->draft);
    if (s->done) s->done(error ? NULL : s->draft,error);
    free(s);
}
static void stop(Save *s,int error)
{
    if (present(resource(SAVE_STREAM))) {
        s->error=error;
        wait_for(s,ABORTED,abort_stream(resource(SAVE_STREAM)));
    } else finish(s,error);
}
void cancel_write(void)
{
    if (!active) return;
    active->done=NULL;
    vault_close(active->draft);
    active->draft=NULL;
}
EM_JS(bool,can_write,(Js handle),{ return !!handle.createWritable; })
static int verify(Save *s,Js bytes)
{
    double length=byte_length(bytes);
    if (length<=0 || length>MAX_DATA) return V_CONFLICT;
    size_t n=(size_t)length;
    U8 *buf=malloc(n);
    if (!buf) return V_MEMORY;
    copy_bytes(buf,bytes);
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
    if (step==BACKUP_CLOSED || step==COMMITTED) { retain(SAVE_STREAM,NIL); }
    if (!s->draft) {
        if (!failed && (step==TARGET_STREAM || step==BACKUP_STREAM)) retain(SAVE_STREAM,value);
        stop(s,V_INVALID); return;
    }
    if (failed) { stop(s,step>=COMMITTED ? V_READBACK : V_VERIFY); return; }
    int rc;
    switch (step) {
    case SOURCE:
        wait_for(s,SOURCE_BYTES,array_buffer(value)); break;
    case SOURCE_BYTES:
        if ((rc=verify(s,value))) { stop(s,rc); break; }
        retain(SAVE_SOURCE,value);
        wait_for(s,PRIVATE_DIR,child_handle(resource(SAVE_ROOT),".www-explorer",true,true));
        break;
    case PRIVATE_DIR: {
        char name[84]="backup-";
        for (unsigned i=0;i<32;i++) snprintf(name+7+2*i,3,"%02x",s->draft->source[i]);
        memcpy(name+71,".kdbx",6);
        wait_for(s,BACKUP_HANDLE,child_handle(value,name,false,true));
        break;
    }
    case BACKUP_HANDLE:
        retain(SAVE_BACKUP,value);
        wait_for(s,BACKUP_FILE,get_file(value)); break;
    case BACKUP_FILE:
        if (file_size(value)) wait_for(s,BACKUP_BYTES,array_buffer(value));
        else wait_for(s,BACKUP_STREAM,exclusive(resource(SAVE_BACKUP)));
        break;
    case BACKUP_STREAM:
        retain(SAVE_STREAM,value);
        wait_for(s,BACKUP_LOCKED,get_file(resource(SAVE_BACKUP))); break;
    case BACKUP_LOCKED:
        if (file_size(value)) stop(s,V_CONFLICT);
        else wait_for(s,BACKUP_WRITTEN,write_data(resource(SAVE_STREAM),resource(SAVE_SOURCE)));
        break;
    case BACKUP_WRITTEN: wait_for(s,BACKUP_CLOSED,close_stream(resource(SAVE_STREAM))); break;
    case BACKUP_CLOSED: wait_for(s,CHECK_BACKUP,get_file(resource(SAVE_BACKUP))); break;
    case CHECK_BACKUP: wait_for(s,BACKUP_BYTES,array_buffer(value)); break;
    case BACKUP_BYTES:
        if (verify(s,value)) stop(s,V_VERIFY);
        else wait_for(s,TARGET_STREAM,exclusive(resource(SAVE_HANDLE)));
        break;
    case TARGET_STREAM:
        retain(SAVE_STREAM,value);
        wait_for(s,TARGET_LOCKED,get_file(resource(SAVE_HANDLE))); break;
    case TARGET_LOCKED: wait_for(s,CHECK_TARGET,array_buffer(value)); break;
    case CHECK_TARGET:
        if ((rc=verify(s,value))) stop(s,rc);
        else wait_for(s,STAGED,write_data(resource(SAVE_STREAM),resource(SAVE_PAYLOAD)));
        break;
    case STAGED: wait_for(s,FINAL_FILE,get_file(resource(SAVE_HANDLE))); break;
    case FINAL_FILE: wait_for(s,FINAL_BYTES,array_buffer(value)); break;
    case FINAL_BYTES:
        if ((rc=verify(s,value))) stop(s,rc);
        else wait_for(s,COMMITTED,close_stream(resource(SAVE_STREAM)));
        break;
    case COMMITTED: wait_for(s,READBACK,get_file(resource(SAVE_HANDLE))); break;
    case READBACK: wait_for(s,READBACK_BYTES,array_buffer(value)); break;
    case READBACK_BYTES: finish(s,verify(s,value) ? V_READBACK : V_OK); break;
    case ABORTED: break;
    }
}

void write_vault(Js root,Js handle,Vault *draft,SaveResult done)
{
    Save *s=calloc(1,sizeof *s);
    if (!s) { vault_close(draft); done(NULL,V_MEMORY); return; }
    s->draft=draft; s->done=done;
    if (active || !present(root) || !present(handle) || !vault_path(string(file_name(handle))) ||
        !can_write(handle)) { finish(s,V_UNSUPPORTED); return; }
    Bytes data={0};
    int rc=vault_prepare(draft,&data);
    if (rc) { finish(s,rc); return; }
    retain(SAVE_PAYLOAD,snapshot_bytes(data.data,data.len));
    bytes_free(&data);
    retain(SAVE_ROOT,root); retain(SAVE_HANDLE,handle);
    active=s;
    wait_for(s,SOURCE,get_file(handle));
}
