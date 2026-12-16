#include "dom.h"
#include <string.h>
static void ready(Js value, bool failed, void *context)
{
    (void)context;
    element(body(), "output", !failed && !strcmp(string(value), "异步") ? "PASS" : "FAIL");
}
static void clicked(Js event, int id)
{
    if (id == 42 && !strcmp(string(get(event, "type")), "click"))
        then(call(global("Promise"), "resolve", str("异步")), ready, NULL);
}
int main(void)
{
    dom_init();
    Js button = element(body(), "button", "测试");
    listen(button, "click", clicked, 42);
    call(button, "click");
    unwind(0);
    return 0;
}
