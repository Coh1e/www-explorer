#ifndef EXPLORER_DOM_H
#define EXPLORER_DOM_H
#include <emscripten.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Native WebAssembly references travel directly through EM_JS and callbacks.
// Only the named resources below need to survive across browser events.
typedef __externref_t Js;
#define NIL __builtin_wasm_ref_null_extern()
enum Resource {
    MAIN, NOTICE, FILE_INPUT, FOLDER_INPUT, VIEWPORT, CONTENT, ROOT_DIR, POPUP,
    INDEX_WORKER, CACHED_BOOK, OFFLINE, SHEET, PANEL, PAGE_LABEL, BOOKMARK_BUTTON,
    VAULT_ROOT, ENCRYPTED, WORKER_ROOT, ENTRIES, ITERATOR, BATCH_ROWS, MODEL,
    SAVE_ROOT, SAVE_HANDLE, SAVE_BACKUP, SAVE_STREAM, SAVE_SOURCE, SAVE_PAYLOAD,
#ifdef SMOKE
    TRANSFER, TEST_ROOT, TEST_STREAM, COMIC, BULK, TEST_DIR, ORIGINAL, TEST_HANDLE, WRITER,
#endif
    RESOURCE_COUNT
};
void dom_init(void);
Js resource(enum Resource slot);
void retain(enum Resource slot, Js value);
bool present(Js value);
size_t scope(void);
void unwind(size_t mark);
const char *string(Js value);

typedef void (*Handler)(Js event, int id);
typedef void (*Callback)(Js result, bool failed, void *context);
void on_event(Js target, const char *event, Handler fn, int id);
void then(Js promise, Callback done, void *context);
Js document_node(void);
Js body(void);
Js element(Js parent, const char *tag, const char *text);
void style(Js node, const char *property, const char *value);
void attr(Js node, const char *property, const char *value);
void set_text(Js node,const char *value);
void set_value_text(Js node,const char *value);
Js input_value(Js node);
Js event_target(Js event);
Js query_node(Js node,const char *selector);
void focus_node(Js node);
void click_node(Js node);

Js child_handle(Js dir,const char *name,bool folder,bool create);
Js get_file(Js handle);
Js array_buffer(Js file);
Js exclusive(Js handle);
Js write_data(Js stream,Js bytes);
Js close_stream(Js stream);
Js abort_stream(Js stream);
Js file_name(Js file);
double file_size(Js file);
double modified(Js file);
double byte_length(Js buffer);
void copy_bytes(void *dst,Js buffer);
Js snapshot_bytes(const void *data,size_t length);
Js item_handle(size_t index);
Js directory_entries(Js dir);
Js next_entry(Js iterator);

Js worker_packet(int kind);
Js packet_data(Js event);
int packet_kind(Js packet);
Js packet_path(Js packet);
Js packet_items(Js packet);
Js packet_root(Js packet);
Js packet_title(Js packet);
Js packet_author(Js packet);
Js row_handle(Js row);
bool row_folder(Js row);
int list_length(Js list);
Js list_item(Js list,int index);
#endif
