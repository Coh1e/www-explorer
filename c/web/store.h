#ifndef EXPLORER_STORE_H
#define EXPLORER_STORE_H
#include "app.h"
typedef struct Store Store;
typedef void (*Ready)(Store *, int session_id);
void resolve_path(Js root, const char *path, bool folder, Callback done, void *context);
void store_open(Js root, int kind, Ready ready);
sqlite3 *store_db(Store *store);
void store_commit(Store *store);
void store_release(Store *store);
bool store_pending(Store *store);
void state_open(Js root);
void state_close(void);
void state_position(const char *path, const char *selected, int order, int direction);
bool browser_pdf(void);
void toggle_pdf(Js event, int unused);
void state_book(Item *item);
void state_restore(Item *item);
const char *state_directory(void);
const char *state_selection(const char *dir, int *order, int *direction);
void start_listing(void);
bool state_pending(void);
#endif
