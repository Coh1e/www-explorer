#include <emscripten.h>
#include <emscripten/html5.h>
#include <stdio.h>
#include <string.h>
#include <c2wasm.c>

static long status;
static void say(const char *s)
{
    c2wasm_set_object_prop_string(status, "textContent", s);
    puts(s);
}

static long picked(void)
{
    // Never inspect a selected directory in this binding probe.
    say("PICKER resolved");
    return c2wasm_undefined;
}

static long rejected(void)
{
    long reason = c2wasm_get_array_any_by_index(c2wasm_arguments, 0);
    char name[96] = {0}, line[160];
    c2wams_object_memcpy_string(reason, "name", 0, name, sizeof name-1);
    snprintf(line, sizeof line, "PICKER rejected %s", name);
    say(line);
    if (reason > c2wasm_error) c2wasm_free(reason);
    return c2wasm_undefined;
}

static bool key(int type, const EmscriptenKeyboardEvent *event, void *arg)
{
    (void)type; (void)arg;
    if (strcmp(event->key,"j")) return false;
    say("DOM KEY PASS");
    long opts = c2wasm_create_object();
    c2wasm_set_object_prop_string(opts, "mode", "read");
    long promise = c2wasm_call_object_prop(c2wasm_window, "showDirectoryPicker", opts);
    long args = c2wasm_create_array();
    long yes = c2wasm_create_function(picked), no = c2wasm_create_function(rejected);
    c2wasm_append_array_any(args, yes);
    c2wasm_append_array_any(args, no);
    long next = c2wasm_call_object_prop(promise, "then", args);
    if (next > c2wasm_error) c2wasm_free(next);
    c2wasm_free(args); c2wasm_free(opts); c2wasm_free(promise);
    c2wasm_free(yes); c2wasm_free(no);
    return true;
}
int main(void)
{
    c2wasm_start();
    long tag = c2wasm_create_string("p");
    status = c2wasm_call_object_prop(c2wasm_document, "createElement", tag);
    c2wasm_call_object_prop(c2wasm_body, "append", status);
    say("showDirectoryPicker ready");
    emscripten_set_keydown_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, NULL, 0, key);
    return 0;
}
