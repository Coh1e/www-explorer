#!/usr/bin/env bash
set -euo pipefail
out=target/dom-smoke
mkdir -p "$out"
(cd "$out"; ../cmake-smoke/sitegen)
emcc -std=c17 -Wall -Wextra -Werror -O1 -sDYNAMIC_EXECUTION=0 -sENVIRONMENT=web \
    -mreference-types -sEXPORTED_RUNTIME_METHODS=UTF8ToString,stringToNewUTF8 -sALLOW_MEMORY_GROWTH \
    c/web/dom.c c/web/dom_test.c -o "$out/app.js"
