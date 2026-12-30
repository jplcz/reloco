# SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
#
# SPDX-License-Identifier: BSD-2-Clause

# Fuzz harnesses for reloco's parsers (see docs/fuzzing.md). Included from the top-level CMakeLists.txt when
# JPLCZ_RELOCO_BUILD_FUZZERS is ON.
#
# JPLCZ_RELOCO_FUZZ_ENGINE picks how each harness is linked:
#   libfuzzer:  with -fsanitize=fuzzer (Clang only), for real fuzzing; add sanitizers with
#               JPLCZ_RELOCO_FUZZ_SANITIZERS.
#   standalone: with standalone_main.cpp, which only replays the inputs it is given. Works with any compiler.
# Either way, each harness is registered with CTest to replay its seed corpus (fuzz/corpus/<name>), so the seeds
# and every crash reproducer added there run as regression tests.

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    set(_reloco_default_fuzz_engine libfuzzer)
else()
    set(_reloco_default_fuzz_engine standalone)
endif()
set(JPLCZ_RELOCO_FUZZ_ENGINE "${_reloco_default_fuzz_engine}" CACHE STRING
    "How fuzz harnesses are linked: libfuzzer (Clang) or standalone (replays inputs only)")
set_property(CACHE JPLCZ_RELOCO_FUZZ_ENGINE PROPERTY STRINGS libfuzzer standalone)
set(JPLCZ_RELOCO_FUZZ_SANITIZERS "address,undefined" CACHE STRING
    "Sanitizers for the libfuzzer engine (-fsanitize=fuzzer,<these>); empty for none")

if(JPLCZ_RELOCO_FUZZ_ENGINE STREQUAL "libfuzzer" AND NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR "JPLCZ_RELOCO_FUZZ_ENGINE=libfuzzer needs Clang; use standalone with ${CMAKE_CXX_COMPILER_ID}")
endif()

# The reference libraries, when installed, turn the inflate and LZ4 harnesses into differential fuzzers.
find_package(ZLIB QUIET)
find_path(JPLCZ_RELOCO_FUZZ_LZ4_INCLUDE_DIR NAMES lz4frame.h)
find_library(JPLCZ_RELOCO_FUZZ_LZ4_LIBRARY NAMES lz4)
find_path(JPLCZ_RELOCO_FUZZ_XXHASH_INCLUDE_DIR NAMES xxhash.h)
find_library(JPLCZ_RELOCO_FUZZ_XXHASH_LIBRARY NAMES xxhash)

if(JPLCZ_RELOCO_FUZZ_ENGINE STREQUAL "standalone")
    add_library(jplcz_reloco_fuzz_standalone_main OBJECT standalone_main.cpp)
    set_target_properties(jplcz_reloco_fuzz_standalone_main PROPERTIES
        CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
endif()

set(JPLCZ_RELOCO_FUZZ_TARGETS "")

# add_jplcz_reloco_fuzzer(<name> <source> [DEFINITIONS ...] [CORPUS <dir name>])
function(add_jplcz_reloco_fuzzer NAME SOURCE)
    cmake_parse_arguments(ARG "" "CORPUS" "DEFINITIONS" ${ARGN})
    if(NOT ARG_CORPUS)
        set(ARG_CORPUS ${NAME})
    endif()
    file(GLOB seeds "${CMAKE_CURRENT_SOURCE_DIR}/corpus/${ARG_CORPUS}/*")
    if(NOT seeds)
        message(FATAL_ERROR "${NAME} needs at least one input in fuzz/corpus/${ARG_CORPUS}")
    endif()
    set(target jplcz_reloco_${NAME})

    add_executable(${target} ${SOURCE})
    target_link_libraries(${target} PRIVATE jplcz_reloco)
    target_compile_definitions(${target} PRIVATE ${ARG_DEFINITIONS})
    jplcz_reloco_enable_warnings(${target})
    set_target_properties(${target} PROPERTIES
        CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF
        OUTPUT_NAME ${NAME}
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/fuzz")

    if(JPLCZ_RELOCO_FUZZ_ENGINE STREQUAL "libfuzzer")
        if(JPLCZ_RELOCO_FUZZ_SANITIZERS)
            set(flags "-fsanitize=fuzzer,${JPLCZ_RELOCO_FUZZ_SANITIZERS}")
        else()
            set(flags "-fsanitize=fuzzer")
        endif()
        target_compile_options(${target} PRIVATE ${flags} -fno-omit-frame-pointer -fno-sanitize-recover=all)
        target_link_options(${target} PRIVATE ${flags})
        # Replay the corpus and stop: -runs=0 runs every input once and fuzzes nothing.
        set(replay_args -runs=0)
    else()
        target_sources(${target} PRIVATE $<TARGET_OBJECTS:jplcz_reloco_fuzz_standalone_main>)
        set(replay_args "")
    endif()

    set(corpus "${CMAKE_CURRENT_SOURCE_DIR}/corpus/${ARG_CORPUS}")
    add_test(NAME Fuzz.${NAME}.corpus COMMAND ${target} ${replay_args} "${corpus}")

    set(JPLCZ_RELOCO_FUZZ_TARGETS ${JPLCZ_RELOCO_FUZZ_TARGETS} ${target} PARENT_SCOPE)
endfunction()

add_jplcz_reloco_fuzzer(fuzz_inflate fuzz_inflate.cpp)
if(ZLIB_FOUND)
    target_link_libraries(jplcz_reloco_fuzz_inflate PRIVATE ZLIB::ZLIB)
    target_compile_definitions(jplcz_reloco_fuzz_inflate PRIVATE RELOCO_FUZZ_HAVE_ZLIB=1)
endif()

add_jplcz_reloco_fuzzer(fuzz_deflate fuzz_deflate.cpp)
if(ZLIB_FOUND)
    target_link_libraries(jplcz_reloco_fuzz_deflate PRIVATE ZLIB::ZLIB)
    target_compile_definitions(jplcz_reloco_fuzz_deflate PRIVATE RELOCO_FUZZ_HAVE_ZLIB=1)
endif()

add_jplcz_reloco_fuzzer(fuzz_lz4 fuzz_lz4.cpp)
if(JPLCZ_RELOCO_FUZZ_LZ4_INCLUDE_DIR AND JPLCZ_RELOCO_FUZZ_LZ4_LIBRARY)
    target_include_directories(jplcz_reloco_fuzz_lz4 SYSTEM PRIVATE ${JPLCZ_RELOCO_FUZZ_LZ4_INCLUDE_DIR})
    target_link_libraries(jplcz_reloco_fuzz_lz4 PRIVATE ${JPLCZ_RELOCO_FUZZ_LZ4_LIBRARY})
    target_compile_definitions(jplcz_reloco_fuzz_lz4 PRIVATE RELOCO_FUZZ_HAVE_LZ4=1)
endif()

add_jplcz_reloco_fuzzer(fuzz_data_stream fuzz_data_stream.cpp)
add_jplcz_reloco_fuzzer(fuzz_json_value fuzz_json_value.cpp)
# RELOCO_ENABLE_FLOAT must match in every translation unit, so the float path is its own executable.
add_jplcz_reloco_fuzzer(fuzz_json_value_float fuzz_json_value.cpp
    DEFINITIONS RELOCO_ENABLE_FLOAT CORPUS fuzz_json_value)
add_jplcz_reloco_fuzzer(fuzz_text_codecs fuzz_text_codecs.cpp)
add_jplcz_reloco_fuzzer(fuzz_toml fuzz_toml.cpp)
add_jplcz_reloco_fuzzer(fuzz_net_address fuzz_net_address.cpp)
add_jplcz_reloco_fuzzer(fuzz_url fuzz_url.cpp)
add_jplcz_reloco_fuzzer(fuzz_path fuzz_path.cpp)
add_jplcz_reloco_fuzzer(fuzz_framing fuzz_framing.cpp)
add_jplcz_reloco_fuzzer(fuzz_http fuzz_http.cpp)
add_jplcz_reloco_fuzzer(fuzz_websocket fuzz_websocket.cpp)
add_jplcz_reloco_fuzzer(fuzz_cobs fuzz_cobs.cpp)
add_jplcz_reloco_fuzzer(fuzz_flash_store fuzz_flash_store.cpp)
add_jplcz_reloco_fuzzer(fuzz_error_codes fuzz_error_codes.cpp)
add_jplcz_reloco_fuzzer(fuzz_serial_link fuzz_serial_link.cpp)
add_jplcz_reloco_fuzzer(fuzz_dns fuzz_dns.cpp)
add_jplcz_reloco_fuzzer(fuzz_mqtt fuzz_mqtt.cpp)
add_jplcz_reloco_fuzzer(fuzz_coap fuzz_coap.cpp)
add_jplcz_reloco_fuzzer(fuzz_fieldbus fuzz_fieldbus.cpp)
add_jplcz_reloco_fuzzer(fuzz_protobuf fuzz_protobuf.cpp)
add_jplcz_reloco_fuzzer(fuzz_zstd fuzz_zstd.cpp)
add_jplcz_reloco_fuzzer(fuzz_zstd_compress fuzz_zstd_compress.cpp)
add_jplcz_reloco_fuzzer(fuzz_jpeg fuzz_jpeg.cpp)
add_jplcz_reloco_fuzzer(fuzz_bpf fuzz_bpf.cpp)
add_jplcz_reloco_fuzzer(fuzz_x509 fuzz_x509.cpp)
add_jplcz_reloco_fuzzer(fuzz_big_uint fuzz_big_uint.cpp)
add_jplcz_reloco_fuzzer(fuzz_cose fuzz_cose.cpp)
add_jplcz_reloco_fuzzer(fuzz_suit fuzz_suit.cpp)
add_jplcz_reloco_fuzzer(fuzz_cron fuzz_cron.cpp)
add_jplcz_reloco_fuzzer(fuzz_mdns fuzz_mdns.cpp)
add_jplcz_reloco_fuzzer(fuzz_image_files fuzz_image_files.cpp)
add_jplcz_reloco_fuzzer(fuzz_interval_map fuzz_interval_map.cpp)
add_jplcz_reloco_fuzzer(fuzz_merkle_tree fuzz_merkle_tree.cpp)
add_jplcz_reloco_fuzzer(fuzz_database fuzz_database.cpp)
add_jplcz_reloco_fuzzer(fuzz_flash_log fuzz_flash_log.cpp)
add_jplcz_reloco_fuzzer(fuzz_flash_files fuzz_flash_files.cpp)
add_jplcz_reloco_fuzzer(fuzz_heatshrink fuzz_heatshrink.cpp)
add_jplcz_reloco_fuzzer(fuzz_patterns fuzz_patterns.cpp)
add_jplcz_reloco_fuzzer(fuzz_dtls fuzz_dtls.cpp)
add_jplcz_reloco_fuzzer(fuzz_noise fuzz_noise.cpp)
add_jplcz_reloco_fuzzer(fuzz_http_parts fuzz_http_parts.cpp)
add_jplcz_reloco_fuzzer(fuzz_jwt fuzz_jwt.cpp)
add_jplcz_reloco_fuzzer(fuzz_vehicle fuzz_vehicle.cpp)
add_jplcz_reloco_fuzzer(fuzz_nmea fuzz_nmea.cpp)
add_jplcz_reloco_fuzzer(fuzz_text_tables fuzz_text_tables.cpp)
add_jplcz_reloco_fuzzer(fuzz_semver fuzz_semver.cpp)
add_jplcz_reloco_fuzzer(fuzz_sse fuzz_sse.cpp)
add_jplcz_reloco_fuzzer(fuzz_dfu fuzz_dfu.cpp)
add_jplcz_reloco_fuzzer(fuzz_canbus fuzz_canbus.cpp)
add_jplcz_reloco_fuzzer(fuzz_password fuzz_password.cpp)
add_jplcz_reloco_fuzzer(fuzz_delta fuzz_delta.cpp)
add_jplcz_reloco_fuzzer(fuzz_sntp fuzz_sntp.cpp)
add_jplcz_reloco_fuzzer(fuzz_ssh fuzz_ssh.cpp)
add_jplcz_reloco_fuzzer(fuzz_smtp fuzz_smtp.cpp)
add_jplcz_reloco_fuzzer(fuzz_pictures fuzz_pictures.cpp)
add_jplcz_reloco_fuzzer(fuzz_lms fuzz_lms.cpp)
add_jplcz_reloco_fuzzer(fuzz_cms fuzz_cms.cpp)
add_jplcz_reloco_fuzzer(fuzz_yaml fuzz_yaml.cpp)
add_jplcz_reloco_fuzzer(fuzz_unpack fuzz_unpack.cpp)
add_jplcz_reloco_fuzzer(fuzz_archives fuzz_archives.cpp)
add_jplcz_reloco_fuzzer(fuzz_stun fuzz_stun.cpp)
add_jplcz_reloco_fuzzer(fuzz_byte_cursor fuzz_byte_cursor.cpp)
add_jplcz_reloco_fuzzer(fuzz_maps fuzz_maps.cpp)
add_jplcz_reloco_fuzzer(fuzz_sequences fuzz_sequences.cpp)

add_jplcz_reloco_fuzzer(fuzz_allocators fuzz_allocators.cpp)
add_jplcz_reloco_fuzzer(fuzz_json_serialize fuzz_json_serialize.cpp)
add_jplcz_reloco_fuzzer(fuzz_json_serialize_float fuzz_json_serialize.cpp
    DEFINITIONS RELOCO_ENABLE_FLOAT CORPUS fuzz_json_serialize)
add_jplcz_reloco_fuzzer(fuzz_numbers fuzz_numbers.cpp)
add_jplcz_reloco_fuzzer(fuzz_strings fuzz_strings.cpp)
add_jplcz_reloco_fuzzer(fuzz_sets fuzz_sets.cpp)
add_jplcz_reloco_fuzzer(fuzz_collections fuzz_collections.cpp)
add_jplcz_reloco_fuzzer(fuzz_intrusive fuzz_intrusive.cpp)
add_jplcz_reloco_fuzzer(fuzz_lists fuzz_lists.cpp)
add_jplcz_reloco_fuzzer(fuzz_time fuzz_time.cpp)
add_jplcz_reloco_fuzzer(fuzz_reactor fuzz_reactor.cpp)
add_jplcz_reloco_fuzzer(fuzz_secure fuzz_secure.cpp)
add_jplcz_reloco_fuzzer(fuzz_shared fuzz_shared.cpp)
add_jplcz_reloco_fuzzer(fuzz_owners fuzz_owners.cpp)
add_jplcz_reloco_fuzzer(fuzz_bytes fuzz_bytes.cpp)
add_jplcz_reloco_fuzzer(fuzz_rings fuzz_rings.cpp)
add_jplcz_reloco_fuzzer(fuzz_mpmc fuzz_mpmc.cpp)
add_jplcz_reloco_fuzzer(fuzz_spsc fuzz_spsc.cpp)
add_jplcz_reloco_fuzzer(fuzz_c_lists fuzz_c_lists.cpp)
add_jplcz_reloco_fuzzer(fuzz_checksums fuzz_checksums.cpp)
if(ZLIB_FOUND)
    target_link_libraries(jplcz_reloco_fuzz_checksums PRIVATE ZLIB::ZLIB)
    target_compile_definitions(jplcz_reloco_fuzz_checksums PRIVATE RELOCO_FUZZ_HAVE_ZLIB=1)
endif()
if(JPLCZ_RELOCO_FUZZ_XXHASH_INCLUDE_DIR AND JPLCZ_RELOCO_FUZZ_XXHASH_LIBRARY)
    target_include_directories(jplcz_reloco_fuzz_checksums SYSTEM PRIVATE ${JPLCZ_RELOCO_FUZZ_XXHASH_INCLUDE_DIR})
    target_link_libraries(jplcz_reloco_fuzz_checksums PRIVATE ${JPLCZ_RELOCO_FUZZ_XXHASH_LIBRARY})
    target_compile_definitions(jplcz_reloco_fuzz_checksums PRIVATE RELOCO_FUZZ_HAVE_XXHASH=1)
endif()

add_custom_target(jplcz_reloco_fuzzers DEPENDS ${JPLCZ_RELOCO_FUZZ_TARGETS})
