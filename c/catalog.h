#ifndef EXPLORER_CATALOG_H
#define EXPLORER_CATALOG_H
#include <stdbool.h>
#include <sqlite3.h>

enum { INDEX_DB = 0x57574931, STATE_DB = 0x57575331 };
typedef struct {
    const char *path;
    bool folder;
    sqlite3_int64 size, modified;
} FileRow;

bool valid_path(const char *path);
bool book_path(const char *path);
bool fuzzy(const char *text, const char *query);
int db_open(sqlite3 **out, int kind, const void *bytes, sqlite3_int64 size);
int db_begin_scan(sqlite3 *db, bool restart);
int db_cancel(sqlite3 *db);
int db_observe(sqlite3 *db, const FileRow *rows, int count);
int db_finish(sqlite3 *db, const char *directory, bool unreadable);
int db_prioritize(sqlite3 *db, const char *directory);
int db_next(sqlite3 *db, const char *priority, char **directory);
int db_metadata(sqlite3 *db, const FileRow *row, const char *title, const char *author);
int db_search(sqlite3 *db, const char *query, sqlite3_int64 *cursor, int limit,
              int (*emit)(void *, const FileRow *, const char *, const char *), void *arg);
int state_read(sqlite3 *db, char **json);
int state_write(sqlite3 *db, const char *json);
#endif
