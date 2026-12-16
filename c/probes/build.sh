#!/usr/bin/env bash
set -euo pipefail
out=target/c2-probe
mkdir -p "$out"
if [[ ! -f target/c2wasm.c ]]; then
    curl -fLsS https://github.com/OUIsolutions/C2Wasm/releases/download/0.13.0/c2wasm.c -o target/c2wasm.c
fi
echo "d3692632fc36dd42c4969d83ba415dacd9d88844ce12602fc7003f7ebc267973  target/c2wasm.c" | sha256sum -c -
(cd "$out"; ../cmake-smoke/sitegen)
flags=(-std=c17 -Itarget -O1 -sDYNAMIC_EXECUTION=0 -sALLOW_MEMORY_GROWTH)
emcc "${flags[@]}" -sENVIRONMENT=worker -o "$out/worker-c2.js" c/probes/worker-c2.c
emcc "${flags[@]}" -sBUILD_AS_WORKER=1 -o "$out/echo.js" c/probes/echo.c
emcc "${flags[@]}" -sASYNCIFY -o "$out/app.js" c/probes/c2wasm.c
mkdir -p target/c2-picker
(cd target/c2-picker; ../cmake-smoke/sitegen)
emcc "${flags[@]}" -o target/c2-picker/app.js c/probes/picker.c
