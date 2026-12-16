#!/usr/bin/env bash
set -euo pipefail
sql=target/sqlite-amalgamation-3540100
bash c/sqlite.sh
emcc -std=c17 -Oz -flto -DSQLITE_THREADSAFE=0 -DSQLITE_OMIT_LOAD_EXTENSION \
    -DSQLITE_TEMP_STORE=3 -DSQLITE_DEFAULT_MEMSTATUS=0 -DSQLITE_OMIT_DEPRECATED \
    -c "$sql/sqlite3.c" -o target/sqlite-wasm.o
emcc -std=c17 -Oz -flto -Wall -Wextra -Werror -I"$sql" -sALLOW_MEMORY_GROWTH \
    -sENVIRONMENT=node -sFILESYSTEM=0 c/catalog.c c/catalog_test.c target/sqlite-wasm.o \
    -o target/catalog-test.js
node target/catalog-test.js
