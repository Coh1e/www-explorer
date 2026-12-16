# MuPDF 1.28.6 returns static font bytes from two lookup functions.
# Retain the full font and original length, decoding only on the first lookup.
set(font "${MUPDF_SOURCE}/resources/fonts/droid/DroidSansFallback.ttf")
set(fitz "${MUPDF_SOURCE}/source/fitz")
set(table "${CMAKE_BINARY_DIR}/font-table.c")
file(READ "${fitz}/noto.c" upstream)
string(REGEX MATCHALL "return e->data" sites "${upstream}")
list(LENGTH sites count)
if(NOT count EQUAL 2)
    message(FATAL_ERROR "Recheck MuPDF font accessors")
endif()
string(REPLACE "return e->data;" "return font_bytes(e->data, size);" patched "${upstream}")
file(CONFIGURE OUTPUT "${table}" CONTENT "#include \"font.h\"\n${patched}" @ONLY)
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/font-data.h"
    COMMAND "${sitegen}" "${font}" "${CMAKE_BINARY_DIR}/font-data.h"
    DEPENDS "${sitegen}" "${font}" VERBATIM)
set_source_files_properties("${table}" PROPERTIES COMPILE_DEFINITIONS "TOFU;TOFU_CJK_EXT"
    INCLUDE_DIRECTORIES "${CMAKE_SOURCE_DIR}/c;${fitz};${CMAKE_BINARY_DIR}"
    COMPILE_OPTIONS "-Wno-unused-parameter")
target_sources(app PRIVATE "${table}" "${CMAKE_BINARY_DIR}/font-data.h")
