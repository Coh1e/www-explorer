#!/usr/bin/env bash
set -euo pipefail
src=${1:?MuPDF source path}
lib="$src/build/wasm/small-explorer"
python3 c/samples.py
emcc -std=c17 -Wall -Wextra -Werror -Oz -flto -fwasm-exceptions \
    -sSUPPORT_LONGJMP=wasm -sALLOW_MEMORY_GROWTH -sENVIRONMENT=node \
    -sNODERAWFS -I"$src/include" c/reader.c c/reader_test.c \
    "$lib/libmupdf.a" "$lib/libmupdf-third.a" -o target/reader-test.js
wc -c target/reader-test.wasm
node target/reader-test.js target/reader-samples/{comic.cbz,page.jbig2,picture.{j2k,jp2,jpeg,png},search-demo.{pdf,TXT},search-story.{epub,fb2},vector.svg}
