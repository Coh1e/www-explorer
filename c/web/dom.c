// Emscripten 4.0.8 emval wire ABI. All browser glue is emitted by emcc.
// A signature consists exclusively of emval handles in 8-byte wire slots.
#include "dom.h"
#include <emscripten.h>
#include <stdlib.h>
#include <string.h>

extern void _embind_register_emval(const void *);
extern void _embind_register_std_string(const void *, const char *);
extern void _embind_register_float(const void *, const char *, int);
extern Js _emval_new_object(void);
extern Js _emval_new_u8string(const char *);
extern Js _emval_take_value(const void *, const void *);
extern Js _emval_get_global(const char *);
extern Js _emval_get_module_property(const char *);
extern Js _emval_get_property(Js, Js);
extern void _emval_set_property(Js, Js, Js);
extern void _emval_incref(Js);
extern void _emval_decref(Js);
extern bool _emval_not(Js);
extern double _emval_as(Js, const void *, Js *);
extern void _emval_run_destructors(Js);
extern int _emval_get_method_caller(unsigned, const void **, int);
extern double _emval_call(int, Js, Js *, const void *);
extern double _emval_call_method(int, Js, const char *, Js *, const void *);

static char handle_type, number_type, string_type;
static int signatures[2][9];
typedef struct { Js value; bool destructor; } Ref;
static Ref *refs;
static size_t used, capacity;
static Js events;

static Js track(Js value, bool destructor)
{
    if (!value) return value;
    if (used == capacity) {
        capacity = capacity ? 2*capacity : 512;
        Ref *next = realloc(refs, capacity*sizeof *refs);
        if (!next) abort();
        refs = next;
    }
    refs[used++] = (Ref){value, destructor};
    return value;
}

size_t scope(void) { return used; }
void unwind(size_t mark)
{
    while (used > mark) {
        Ref r = refs[--used];
        if (r.destructor) _emval_run_destructors(r.value);
        else drop(r.value);
    }
}
Js keep(Js v) { if (v > NO) _emval_incref(v); return v; }
void drop(Js v) { if (v > NO) _emval_decref(v); }

Js global(const char *key) { return track(_emval_get_global(key), false); }
Js module(const char *key) { return track(_emval_get_module_property(key), false); }
Js str(const char *s) { return track(_emval_new_u8string(s), false); }
Js num(double n) { return track(_emval_take_value(&number_type, &n), false); }
Js object(void) { return track(_emval_new_object(), false); }
Js get(Js obj, const char *key) { return track(_emval_get_property(obj, str(key)), false); }
void set(Js obj, const char *key, Js val) { _emval_set_property(obj, str(key), val); }
bool truth(Js v) { return v && !_emval_not(v); }

static double convert(Js v, const void *type)
{
    Js d = 0;
    double result = _emval_as(v, type, &d);
    track(d, true);
    return result;
}
double number(Js v) { return convert(v, &number_type); }
const char *string(Js v)
{
    if (v <= NIL) return "";
    uintptr_t base = (uintptr_t)convert(v, &string_type);
    return (const char *)(base + sizeof(size_t));
}

Js invoke(Js obj, const char *key, bool construct, const Js *args, size_t count)
{
    uint64_t wire[8];
    if (count > 8) abort();
    int *sig = &signatures[construct][count];
    if (!*sig) {
        const void *types[9];
        for (size_t i = 0; i <= count; ++i) types[i] = &handle_type;
        *sig = _emval_get_method_caller(count+1, types, construct);
    }
    for (size_t i = 0; i < count; ++i) wire[i] = keep(args[i]);
    Js d = 0;
    double result = key ? _emval_call_method(*sig, obj, key, &d, wire)
                        : _emval_call(*sig, obj, &d, wire);
    track(d, true);
    return track((Js)result, false);
}

void dom_init(void)
{
    _embind_register_emval(&handle_type);
    _embind_register_float(&number_type, "double", 8);
    _embind_register_std_string(&string_type, "std::string");
    events = keep(create("Map"));
}

Js body(void) { return get(global("document"), "body"); }
Js element(Js parent, const char *tag, const char *text)
{
    Js el = call(global("document"), "createElement", str(tag));
    if (text) set(el, "textContent", str(text));
    if (parent) call(parent, "appendChild", el);
    return el;
}
void style(Js node, const char *property, const char *value)
{
    set(get(node, "style"), property, str(value));
}
void attr(Js node, const char *property, const char *value)
{
    call(node, "setAttribute", str(property), str(value));
}

// Browser listeners cannot pass objects through a numeric WASM export. Store
// the event first, then dispatch synchronously. Nested calls own their handles.
EMSCRIPTEN_KEEPALIVE void dispatch(Handler fn, int id)
{
    size_t mark = scope();
    Js event = call(events, "get", num(0));
    call(events, "delete", num(0));
    fn(event, id);
    unwind(mark);
}
void listen(Js target, const char *event, Handler fn, int id)
{
    Js capture = call(get(events, "set"), "bind", events, num(0));
    Js dispatch_fn = call(module("_dispatch"), "bind", NIL, num((uintptr_t)fn), num(id));
    call(target, "addEventListener", str(event), capture);
    call(target, "addEventListener", str(event), dispatch_fn);
}

typedef struct { Callback done; void *context; Js box; } Pending;
EMSCRIPTEN_KEEPALIVE void settled(Pending *p)
{
    size_t mark = scope();
    bool failed = truth(call(p->box, "has", YES));
    Js value = call(p->box, "get", failed ? YES : NO);
    drop(p->box);
    p->done(value, failed, p->context);
    free(p);
    unwind(mark);
}
void then(Js promise, Callback done, void *context)
{
    Pending *p = malloc(sizeof *p);
    if (!p) { done(UNDEFINED, true, context); return; }
    Js box = create("Map");
    *p = (Pending){done, context, keep(box)};
    Js put = get(box, "set");
    Js next = call(promise, "then", call(put, "bind", box, NO), call(put, "bind", box, YES));
    call(next, "then", call(module("_settled"), "bind", NIL, num((uintptr_t)p)));
}
