#ifndef EXPLORER_DOM_H
#define EXPLORER_DOM_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Handles and strings are scoped to the current event. Keep explicit references
// for asynchronous work, and release them when the operation ends.
typedef unsigned Js;
enum { UNDEFINED=2, NIL=4, YES=6, NO=8 };
void dom_init(void);
size_t scope(void);
void unwind(size_t mark);
Js keep(Js v);
void drop(Js v);
Js global(const char *key);
Js module(const char *key);
Js get(Js obj, const char *key);
void set(Js obj, const char *key, Js value);
Js str(const char *s);
Js num(double n);
Js object(void);
double number(Js v);
bool truth(Js v);
const char *string(Js v);
Js invoke(Js obj, const char *key, bool construct, const Js *args, size_t count);
#define ARGS(...) ((Js[]){0, __VA_ARGS__})
#define call(obj,key,...) invoke(obj,key,false,ARGS(__VA_ARGS__)+1,sizeof(ARGS(__VA_ARGS__))/sizeof(Js)-1)
#define create(key,...) invoke(global(key),NULL,true,ARGS(__VA_ARGS__)+1,sizeof(ARGS(__VA_ARGS__))/sizeof(Js)-1)
Js element(Js parent, const char *tag, const char *text);
void style(Js node, const char *property, const char *value);
void attr(Js node, const char *property, const char *value);
typedef void (*Handler)(Js event, int id);
typedef void (*Callback)(Js result, bool failed, void *context);
void listen(Js target, const char *event, Handler fn, int id);
void then(Js promise, Callback done, void *context);
Js body(void);
#endif
