#include "catalog.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static int tally(void *arg, const FileRow *row, const char *title, const char *author)
{
    if (!book_path(row->path)) assert(!*title && !*author);
    ++*(int *)arg;
    return 0;
}

static int matches(sqlite3 *db, const char *query)
{
    int count = 0;
    sqlite3_int64 cursor = 0;
    do {
        assert(!db_search(db, query, &cursor, 512, tally, &count));
    } while (cursor);
    return count;
}

static sqlite3 *round_trip(sqlite3 *db, int kind)
{
    sqlite3_int64 n;
    unsigned char *data = sqlite3_serialize(db, "main", &n, 0);
    assert(data && n >= 512);
    assert(!sqlite3_close(db));
    assert(db_open(&db, kind == INDEX_DB ? STATE_DB : INDEX_DB, data, n) == SQLITE_NOTADB);
    assert(!db_open(&db, kind, data, n));
    sqlite3_free(data);
    return db;
}

int main(void)
{
    sqlite3 *db;
    assert(!valid_path("../x") && !valid_path("a//b") && !valid_path("/x"));
    assert(!valid_path(".WWW-Explorer/state.sqlite3") && !valid_path("C:/x"));
    assert(!valid_path("a\\x") && valid_path("目录/书.pdf"));
    assert(fuzzy("文档/我的书.pdf", "文书") && !fuzzy("甲乙", "乙甲"));
    assert(db_open(&db, INDEX_DB, "invalid", 7) == SQLITE_NOTADB);
    assert(!db_open(&db, STATE_DB, NULL, 0));
    const char *state = "{\"directory\":\"书\",\"positions\":{\"\":{\"sort\":\"Name\","
        "\"selected\":\"书\",\"reverse\":false}},\"books\":{\"书/a.pdf\":{\"page\":3,"
        "\"bookmarks\":[0,3],\"zoom\":1.5}},\"browser_pdf\":true}";
    assert(!state_write(db, state));
    assert(state_write(db, "{\"directory\":\"../x\"}"));
    assert(state_write(db, "{\"books\":{\"/absolute\":{}}}"));
    assert(state_write(db, "{\"positions\":{\"\":{\"selected\":\"../x\"}}}"));
    assert(state_write(db, "{\"books\":{\"x.pdf\":{\"bookmarks\":[-1]}}}"));
    db = round_trip(db, STATE_DB);
    char *json;
    assert(!state_read(db, &json) && !strcmp(state, json));
    sqlite3_free(json);
    assert(!sqlite3_close(db));
    assert(!db_open(&db, INDEX_DB, NULL, 0));
    assert(!db_begin_scan(db, false));
    FileRow root[] = {{"书", true, 0, 0}, {"personal.kdbx", false, 10, 20}};
    assert(!db_observe(db, root, 2));
    assert(db_metadata(db, root+1, "synthetic", "synthetic") == SQLITE_CONSTRAINT);
    assert(!db_finish(db, "", false));
    FileRow book = {"书/one.PDF", false, 22, 7};
    assert(!db_observe(db, &book, 1));
    assert(!db_metadata(db, &book, "Programming", "Author"));
    db = round_trip(db, INDEX_DB);
    assert(!db_begin_scan(db, false));
    char *path;
    assert(!db_next(db, "", &path) && !strcmp(path, "书"));
    sqlite3_free(path);
    assert(!db_observe(db, &book, 1));
    assert(matches(db, "prgm") == 1 && matches(db, "athr") == 1);
    FileRow batch[250];
    char names[250][48];
    for (int i = 0; i < 100000; i += 250) {
        for (int j = 0; j < 250; ++j) {
            snprintf(names[j], sizeof names[j], "书/synthetic-%06d.txt", i+j);
            batch[j] = (FileRow){names[j], false, i+j, 1};
        }
        assert(!db_observe(db, batch, 250));
    }
    assert(!db_finish(db, "书", false));
    assert(matches(db, "snttc") == 100000);
    assert(!db_begin_scan(db, true));
    assert(!db_observe(db, root, 2));
    assert(!db_finish(db, "", false));
    assert(!db_finish(db, "书", true));
    assert(matches(db, "") == 100003);
    assert(!db_begin_scan(db, true));
    assert(!db_cancel(db));
    assert(!db_next(db, "", &path) && !path && matches(db, "") == 100003);
    assert(!db_begin_scan(db, true));
    assert(!db_observe(db, root, 1));
    assert(!db_finish(db, "", false));
    ++book.modified;
    assert(!db_observe(db, &book, 1));
    assert(!db_finish(db, "书", false));
    assert(matches(db, "prgm") == 0 && matches(db, "") == 2);
    assert(!sqlite3_close(db));
    puts("OK SQLite snapshots, protected paths, state, metadata, resume, cancellation, 100k search");
    return 0;
}
