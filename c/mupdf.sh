#!/usr/bin/env bash
# Run with Emscripten 4.0.8 activated. Keep build products out of the checkout.
set -euo pipefail
src=${1:?pass the MuPDF checkout directory}
rev=da5f5eb890d7b3fb76903160b5f7f48ba1301492
if [[ ! -d "$src" ]]; then
    git clone --depth 1 --branch 1.28.6 https://github.com/ArtifexSoftware/mupdf.git "$src"
fi
cd "$src"
[[ $(git rev-parse HEAD) == "$rev" ]] || { echo "Expected MuPDF 1.28.6" >&2; exit 1; }
git submodule update --init --jobs 6 thirdparty/{jbig2dec,freetype,gumbo-parser,harfbuzz,libjpeg,lcms2,openjpeg,zlib}
flags="-DTOFU -DTOFU_CJK_EXT -DFZ_ENABLE_HYPHEN=0"
flags+=" -DFZ_ENABLE_OFFICE=0 -DFZ_ENABLE_MD=0 -DFZ_ENABLE_MOBI=0"
flags+=" -DFZ_ENABLE_HTML=0 -Oz -flto"
emmake make -j"${JOBS:-6}" OS=wasm build=small build_suffix=-explorer \
    XCFLAGS="$flags" USE_CMARK_GFM=no brotli=no mujs=no extract=no xps=no libs
