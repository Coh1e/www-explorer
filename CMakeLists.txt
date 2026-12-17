cmake_minimum_required(VERSION 3.24)
project(www_explorer VERSION 0.2.2 LANGUAGES C)
set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
include(CTest)
option(EXPLORER_SMOKE "Use synthetic files in an isolated browser profile" OFF)
set(MUPDF_SOURCE "" CACHE PATH "MuPDF 1.28.6 checkout built by c/mupdf.sh")
set(SITE_DIR "${CMAKE_BINARY_DIR}/site" CACHE PATH "Static site to generate or embed")
set(SQLITE_SOURCE "${CMAKE_SOURCE_DIR}/target/sqlite-amalgamation-3540100" CACHE PATH "SQLite source")
if(EMSCRIPTEN OR (BUILD_TESTING AND MUPDF_SOURCE))
    add_subdirectory(c/vault)
endif()

if(EMSCRIPTEN OR BUILD_TESTING)
    if(NOT EXISTS "${SQLITE_SOURCE}/sqlite3.c")
        message(FATAL_ERROR "Run bash c/sqlite.sh first")
    endif()
    file(SHA256 "${SQLITE_SOURCE}/sqlite3.c" sqlite_hash)
    if(NOT sqlite_hash STREQUAL "0c657666d819f261cc4007526ad57e1669de9949df7a8ea847aa284a2bf0ee52")
        message(FATAL_ERROR "SQLite 3.54.1 source hash mismatch")
    endif()
    add_library(sqlite STATIC "${SQLITE_SOURCE}/sqlite3.c")
    target_include_directories(sqlite PUBLIC "${SQLITE_SOURCE}")
    target_compile_definitions(sqlite PRIVATE SQLITE_THREADSAFE=0 SQLITE_OMIT_LOAD_EXTENSION
        SQLITE_TEMP_STORE=3 SQLITE_DEFAULT_MEMSTATUS=0 SQLITE_OMIT_DEPRECATED)
    add_library(catalog STATIC c/catalog.c)
    target_link_libraries(catalog PUBLIC sqlite)
    target_compile_options(catalog PRIVATE -Wall -Wextra -Werror)
    if(UNIX AND NOT EMSCRIPTEN)
        target_link_libraries(sqlite PUBLIC m)
    endif()
    if(BUILD_TESTING)
        add_executable(catalog_test c/catalog_test.c)
        target_compile_options(catalog_test PRIVATE -UNDEBUG)
        target_link_libraries(catalog_test PRIVATE catalog)
        if(EMSCRIPTEN)
            target_link_options(catalog_test PRIVATE -sALLOW_MEMORY_GROWTH -sENVIRONMENT=node -sFILESYSTEM=0)
        endif()
        add_test(NAME catalog COMMAND catalog_test)
    endif()
endif()

if(EMSCRIPTEN)
    set(lib "${MUPDF_SOURCE}/build/wasm/small-explorer")
    if(NOT EXISTS "${lib}/libmupdf.a")
        message(FATAL_ERROR "Run bash c/mupdf.sh and configure MUPDF_SOURCE")
    endif()
    find_program(HOST_CC NAMES cc gcc clang NO_CMAKE_FIND_ROOT_PATH REQUIRED)
    set(z "${MUPDF_SOURCE}/thirdparty/zlib")
    set(host_zlib adler32.c crc32.c compress.c deflate.c trees.c zutil.c)
    list(TRANSFORM host_zlib PREPEND "${z}/")
    set(sitegen "${CMAKE_BINARY_DIR}/sitegen")
    add_custom_command(OUTPUT "${sitegen}"
        COMMAND "${HOST_CC}" -std=c17 -O2 "-I${z}" "${CMAKE_SOURCE_DIR}/c/site.c" ${host_zlib} -o "${sitegen}"
        DEPENDS c/site.c ${host_zlib} VERBATIM)
    file(MAKE_DIRECTORY "${SITE_DIR}")
    add_custom_target(web_assets
        COMMAND "${sitegen}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${CMAKE_SOURCE_DIR}/LICENSE" .
        DEPENDS "${sitegen}" WORKING_DIRECTORY "${SITE_DIR}" VERBATIM)
    add_executable(app c/web/vault_ui.c c/web/vault_io.c c/web/dom.c c/web/app.c c/web/book.c c/web/store.c c/web/state.c
        c/web/worker.c c/reader.c)
    include(c/font.cmake)
    set_target_properties(app PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${SITE_DIR}" SUFFIX ".js")
    target_compile_definitions(app PRIVATE _POSIX_C_SOURCE=200809L EXPLORER_VERSION="${PROJECT_VERSION}")
    target_include_directories(app PRIVATE "${MUPDF_SOURCE}/include")
    target_compile_options(app PRIVATE -mreference-types -Wall -Wextra -Werror -Oz -fwasm-exceptions)
    set_source_files_properties(c/reader.c PROPERTIES COMPILE_OPTIONS "-flto")
    target_compile_options(sqlite PRIVATE -Oz -flto)
    target_compile_options(catalog PRIVATE -Oz -flto)
    target_link_options(app PRIVATE -Oz -flto -fwasm-exceptions -sSUPPORT_LONGJMP=wasm
        -sDYNAMIC_EXECUTION=0 -sENVIRONMENT=web,worker -sFILESYSTEM=0 -sALLOW_MEMORY_GROWTH
        -mreference-types -sEXPORTED_RUNTIME_METHODS=UTF8ToString,stringToNewUTF8)
    target_link_libraries(app PRIVATE vault catalog "${lib}/libmupdf.a" "${lib}/libmupdf-third.a")
    add_dependencies(app web_assets)
    find_program(NODE node NO_CMAKE_FIND_ROOT_PATH REQUIRED)
    set(WORKBOX_CLI "${CMAKE_SOURCE_DIR}/node_modules/workbox-cli/build/bin.js" CACHE FILEPATH "Workbox CLI entry")
    include(c/notices.cmake)
    add_custom_target(source_archive
        COMMAND "${CMAKE_COMMAND}" "-DOUT=${SITE_DIR}/source.zip" -P c/source.cmake
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" VERBATIM)
    add_custom_target(offline ALL
        COMMAND "${CMAKE_COMMAND}" -E env NO_UPDATE_NOTIFIER=1 "${NODE}"
                "${WORKBOX_CLI}"
                generateSW "${CMAKE_SOURCE_DIR}/c/web/workbox.json"
        WORKING_DIRECTORY "${SITE_DIR}" VERBATIM)
    add_dependencies(offline app source_archive)
    if(EXPLORER_SMOKE)
        target_sources(app PRIVATE c/web/smoke.c c/web/vault_smoke.c)
        target_compile_definitions(app PRIVATE SMOKE)
        find_program(PYTHON python3 NO_CMAKE_FIND_ROOT_PATH REQUIRED)
        add_custom_target(samples
            COMMAND "${PYTHON}" c/samples.py
            COMMAND "${PYTHON}" c/vault/fixtures.py
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${SITE_DIR}/samples"
            COMMAND "${CMAKE_COMMAND}" -E copy target/vault-fixtures/argon2id.kdbx "${SITE_DIR}/samples/vault.bin"
            WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" VERBATIM)
        foreach(sample comic.cbz page.jbig2 picture.j2k picture.jp2 picture.jpeg picture.png
                search-demo.pdf search-demo.TXT search-story.epub search-story.fb2 vector.svg)
            add_custom_command(TARGET samples POST_BUILD
                COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                    "${CMAKE_SOURCE_DIR}/target/reader-samples/${sample}" "${SITE_DIR}/samples/${sample}.bin"
                VERBATIM)
        endforeach()
        add_dependencies(app samples)
    endif()
endif()

if(WIN32 AND NOT EMSCRIPTEN)
    if(NOT MINGW)
        message(FATAL_ERROR "Use MinGW-w64 for the Windows launcher")
    endif()
    add_executable(resource_table c/launcher/resources.c)
    target_compile_options(resource_table PRIVATE -Wall -Wextra -Werror)
    target_link_options(resource_table PRIVATE -municode)
    file(GLOB_RECURSE assets CONFIGURE_DEPENDS "${SITE_DIR}/*")
    add_custom_command(OUTPUT site.o assets.inc
        COMMAND resource_table "${SITE_DIR}"
        COMMAND "${CMAKE_RC_COMPILER}" -c 65001 -i site.rc -o site.o -O coff
        DEPENDS resource_table ${assets} VERBATIM)
    add_executable(www-explorer WIN32 c/launcher/launcher.c c/launcher/server.c
        c/launcher/profile.c site.o assets.inc)
    target_include_directories(www-explorer PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    target_compile_definitions(www-explorer PRIVATE UNICODE _UNICODE)
    target_compile_options(www-explorer PRIVATE -Wall -Wextra -Werror)
    target_link_options(www-explorer PRIVATE -municode -s)
    target_link_libraries(www-explorer PRIVATE ws2_32 bcrypt)
    if(BUILD_TESTING)
        add_executable(profile_test c/launcher/profile_test.c c/launcher/profile.c)
        target_link_options(profile_test PRIVATE -municode)
        target_link_libraries(profile_test PRIVATE bcrypt)
        add_test(NAME profile COMMAND profile_test)
    endif()
endif()
