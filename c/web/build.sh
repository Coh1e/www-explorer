#!/usr/bin/env bash
set -euo pipefail
src=${1:?MuPDF checkout}
build=target/cmake-web
site=target/c-site
smoke=OFF
if [[ ${2:-} == smoke ]]; then
    build=target/cmake-smoke
    site=target/c-smoke
    smoke=ON
fi
bash c/sqlite.sh
bash c/vault/deps.sh
emcmake cmake -S . -B "$build" -DCMAKE_BUILD_TYPE=Release -DMUPDF_SOURCE="$src" \
    -DSITE_DIR="$PWD/$site" -DEXPLORER_SMOKE="$smoke" -DBUILD_TESTING="$smoke"
cmake --build "$build" --parallel 6
if [[ "$smoke" == ON ]]; then ctest --test-dir "$build" --output-on-failure; fi
