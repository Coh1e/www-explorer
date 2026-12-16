set(deps "${CMAKE_SOURCE_DIR}/target/vault-deps")
set(BUILD_SHARED_LIBS OFF)
foreach(feature CATALOG DEBUG HTML HTTP ICONV ICU ISO8859X LEGACY MODULES PATTERN PROGRAMS
        PUSH PYTHON READLINE REGEXPS SAX1 TESTS THREADS TLS VALID XINCLUDE XPATH ZLIB
        READER WRITER SCHEMAS SCHEMATRON RELAXNG C14N XPTR)
    set(LIBXML2_WITH_${feature} OFF)
endforeach()
set(LIBXML2_WITH_OUTPUT ON)
add_subdirectory("${deps}/xml" xml EXCLUDE_FROM_ALL)

set(b "${deps}/bear")
set(a "${deps}/argon")
set(s "${deps}/sodium/src/libsodium")
set(z "${MUPDF_SOURCE}/thirdparty/zlib")
file(GLOB codecs "${b}/src/codec/enc*.c" "${b}/src/codec/dec*.c")
add_library(vault_crypto STATIC
    ${codecs}
    ${b}/src/hash/sha2small.c ${b}/src/hash/sha2big.c ${b}/src/mac/hmac.c
    ${b}/src/symcipher/aes_ct.c ${b}/src/symcipher/aes_ct_enc.c
    ${b}/src/symcipher/aes_ct_dec.c ${b}/src/symcipher/aes_ct_cbcenc.c
    ${b}/src/symcipher/aes_ct_cbcdec.c ${b}/src/symcipher/chacha20_ct.c
    ${s}/crypto_core/salsa/ref/core_salsa_ref.c
    ${a}/src/argon2.c ${a}/src/core.c ${a}/src/encoding.c ${a}/src/ref.c ${a}/src/blake2/blake2b.c)
target_include_directories(vault_crypto PUBLIC ${b}/inc ${s}/include/sodium ${a}/include ${z} PRIVATE ${b}/src)
target_compile_definitions(vault_crypto PRIVATE ARGON2_NO_THREADS)
if(NOT EMSCRIPTEN)
    target_sources(vault_crypto PRIVATE ${z}/deflate.c ${z}/inflate.c ${z}/inffast.c
        ${z}/inftrees.c ${z}/trees.c ${z}/zutil.c ${z}/crc32.c ${z}/adler32.c)
endif()
if(EMSCRIPTEN)
    foreach(t LibXml2 vault_crypto)
        target_compile_options(${t} PRIVATE -Oz -flto)
    endforeach()
endif()
add_library(vault STATIC kdbx.c bytes.c outer.c xml.c edit.c)
target_link_libraries(vault PUBLIC LibXml2 vault_crypto)
target_include_directories(vault PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_options(vault PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(vault PRIVATE _POSIX_C_SOURCE=200809L)
if(EMSCRIPTEN)
    target_compile_options(vault PRIVATE -Oz -flto)
    target_link_libraries(vault PUBLIC "${MUPDF_SOURCE}/build/wasm/small-explorer/libmupdf-third.a")
elseif(WIN32)
    target_link_libraries(vault PRIVATE bcrypt)
endif()
if(BUILD_TESTING)
    add_executable(vault_test test.c)
    target_link_libraries(vault_test PRIVATE vault)
    target_compile_options(vault_test PRIVATE -UNDEBUG)
    if(EMSCRIPTEN)
        target_link_options(vault_test PRIVATE -sNODERAWFS -sALLOW_MEMORY_GROWTH -sENVIRONMENT=node)
    endif()
    add_test(NAME vault COMMAND vault_test WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    find_program(VAULT_PYTHON python3 NO_CMAKE_FIND_ROOT_PATH REQUIRED)
    add_test(NAME vault_inputs COMMAND "${VAULT_PYTHON}" c/vault/fixtures.py
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    add_test(NAME vault_independent COMMAND "${VAULT_PYTHON}" c/vault/fixtures.py .saved.kdbx
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    set_tests_properties(vault_inputs PROPERTIES FIXTURES_SETUP inputs)
    set_tests_properties(vault PROPERTIES FIXTURES_REQUIRED inputs FIXTURES_SETUP rewritten)
    set_tests_properties(vault_independent PROPERTIES FIXTURES_REQUIRED rewritten)
endif()
