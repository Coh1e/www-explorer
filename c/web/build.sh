#!/usr/bin/env bash
set -euo pipefail
src=$1
lib="$src/build/wasm/small-explorer"
out=target/c-site
extra=()
if [[ ${2:-} == smoke ]]; then
    out=target/c-smoke
    extra=(-DSMOKE c/web/smoke.c)
    python3 c/samples.py
    mkdir -p "$out/samples"
    for f in target/reader-samples/*; do cp "$f" "$out/samples/${f##*/}.bin"; done
fi
python3 c/web/page.py "$out"
cp LICENSE "$out/LICENSE"
emcc -std=gnu17 -O2 -Wall -Wextra -Werror -fwasm-exceptions -sSUPPORT_LONGJMP=wasm \
    -sDYNAMIC_EXECUTION=0 -sENVIRONMENT=web,worker -sFILESYSTEM=0 -sALLOW_MEMORY_GROWTH \
    -sEXPORTED_RUNTIME_METHODS=HEAPU8 -lembind -Itarget/sqlite-amalgamation-3540100 \
    -I"$src/include" c/web/dom.c c/web/app.c c/web/book.c c/web/store.c c/web/state.c c/web/worker.c c/reader.c c/catalog.c \
    "${extra[@]}" target/sqlite-wasm.o "$lib/libmupdf.a" "$lib/libmupdf-third.a" \
    -o "$out/app.js"
