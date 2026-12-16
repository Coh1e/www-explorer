#ifndef EXPLORER_VAULT_H
#define EXPLORER_VAULT_H
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <libxml/tree.h>

typedef struct Vault Vault;
typedef struct { unsigned char *data; size_t len, cap; } Bytes;
enum VaultResult {
    V_OK, V_FORMAT, V_AUTH, V_LIMIT, V_MEMORY, V_RANDOM, V_VERIFY, V_CONFLICT,
    V_UNSUPPORTED, V_INVALID, V_CONFIRM, V_NONEMPTY, V_READBACK
};
int vault_open(Vault **out, const void *bytes, size_t len, const char *password);
void vault_close(Vault *v);
xmlDoc *vault_doc(Vault *v);
int vault_prepare(Vault *v, Bytes *ciphertext);
int vault_check_source(Vault *v, const void *bytes, size_t len);
int vault_finish(Vault *v, const void *bytes, size_t len);
void wipe(void *data, size_t size);
void bytes_free(Bytes *bytes);
int vault_random(void *out, size_t size);
int vault_password(char password[17]);
typedef enum {
    ADD_GROUP, RENAME_GROUP, REMOVE_GROUP, ADD_ENTRY, EDIT_ENTRY, RESTORE_HISTORY,
    MOVE_ENTRY, DELETE_ENTRY, RESTORE_ENTRY
} Action;
typedef struct {
    Action action;
    const char *id, *destination, *name, *fields[5];
    unsigned revision;
    bool confirmed;
} Change;
extern const char *const field_names[5];
const char *vault_field(xmlNode *entry, int index);
xmlNode *vault_find(Vault *vault, const char *id);
bool vault_in_trash(Vault *vault, xmlNode *node);
bool vault_searchable(Vault *vault, xmlNode *node);
bool vault_readonly(Vault *vault);
int vault_draft(Vault *original, const Change *change, Vault **draft);
#endif
