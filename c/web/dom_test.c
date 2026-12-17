#include "dom.h"
#include <string.h>

static int checks;
static void verify(Js error,bool failed,void *context)
{
    (void)context;
    if (failed && present(error)) ++checks;
    if (checks==5) element(body(),"output","PASS");
    else element(body(),"output","FAILED");
}
static void denied(Js error,bool failed,void *context)
{
    (void)context;
    if (failed && !strcmp(string(file_name(error)),"NotAllowedError")) ++checks;
    then(get_file(NIL),verify,NULL);
}
EM_JS(Js,revoked,(void),{
    return {values(){throw new DOMException("revoked","NotAllowedError");}};
})
static void write_failed(Js error,bool failed,void *context)
{
    (void)context;
    if (failed && !strcmp(string(file_name(error)),"TypeError")) ++checks;
    then(next_entry(directory_entries(revoked())),denied,NULL);
}
static void closed(Js result,bool failed,void *context)
{
    (void)result; (void)context;
    if (!failed) then(write_data(resource(SAVE_STREAM),snapshot_bytes("x",1)),write_failed,NULL);
}
static void opened(Js stream,bool failed,void *context)
{
    (void)context;
    if (failed) return;
    retain(SAVE_STREAM,stream);
    then(close_stream(stream),closed,NULL);
}
static void created(Js file,bool failed,void *context)
{
    (void)context;
    if (!failed) then(exclusive(file),opened,NULL);
}
static void missing(Js error,bool failed,void *context)
{
    (void)context;
    if (failed && !strcmp(string(file_name(error)),"NotFoundError")) ++checks;
    then(child_handle(resource(ROOT_DIR),"closed",false,true),created,NULL);
}
EM_JS(Js,test_dir,(void),{return navigator.storage.getDirectory();})
static void ready(Js dir,bool failed,void *context)
{
    (void)context;
    retain(ROOT_DIR,dir);
    if (!failed) then(child_handle(dir,"absent",false,false),missing,NULL);
}
static void clicked(Js event,int id)
{
    if (id==42 && !strcmp(string(input_value(event_target(event))),"异步")) {
        ++checks;
        then(test_dir(),ready,NULL);
    }
}
int main(void)
{
    dom_init();
    Js button=element(body(),"button","测试");
    set_value_text(button,"异步");
    on_event(button,"click",clicked,42);
    click_node(button);
    unwind(0);
    return 0;
}
