#ifndef EXPLORER_VAULT_UI_H
#define EXPLORER_VAULT_UI_H
#include "app.h"
#include "vault.h"

bool can_write(Js handle);
bool vault_path(const char *path);
void unlock_screen(size_t index, Js buffer, Js root);
bool vault_resume(size_t index);
bool vault_key(const char *key, bool typing);
void vault_lock(void);
void vault_activity(void);
void vault_watch(void);
typedef void (*SaveResult)(Vault *verified, int error);
void write_vault(Js root, Js handle, Vault *draft, SaveResult done);
void cancel_write(void);
#ifdef SMOKE
void smoke_vault(Js root);
#endif
#endif
