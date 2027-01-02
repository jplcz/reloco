# SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
#
# SPDX-License-Identifier: BSD-2-Clause

cmake_minimum_required(VERSION 3.20)
project(jplcz_reloco VERSION 0.17.0 LANGUAGES CXX)

if(CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR)
    set(JPLCZ_RELOCO_IS_TOP_LEVEL ON)
else()
    set(JPLCZ_RELOCO_IS_TOP_LEVEL OFF)
endif()

set(JPLCZ_RELOCO_DEVELOPMENT_DEFAULT ${JPLCZ_RELOCO_IS_TOP_LEVEL})

option(JPLCZ_RELOCO_ENABLE_STRICT_WARNINGS
    "Enable comprehensive GCC and Clang warnings" ${JPLCZ_RELOCO_DEVELOPMENT_DEFAULT})
option(JPLCZ_RELOCO_ENABLE_WERROR
    "Enable build with -Werror" ${JPLCZ_RELOCO_DEVELOPMENT_DEFAULT})
option(JPLCZ_RELOCO_TRAP_UB
    "Make the arithmetic C++ leaves undefined trap, as Rust panics on it: signed overflow, out-of-range shifts, \
division by zero and out-of-range float-to-int conversions (UBSan in trap mode, no runtime library; GCC and \
Clang). Passed on to every target linking jplcz_reloco" ON)
option(JPLCZ_RELOCO_BUILD_TESTS
    "Build test suite" ${JPLCZ_RELOCO_DEVELOPMENT_DEFAULT})
option(JPLCZ_RELOCO_BUILD_HEADER_CHECKS
    "Compile all public headers under each supported C++ standard"
    ${JPLCZ_RELOCO_DEVELOPMENT_DEFAULT})
option(JPLCZ_RELOCO_CHECK_NO_STD_TYPES
    "Hard build-time check that public headers avoid allocating/throwing/\
glibc-dependent std:: facilities outside explicitly marked interop points \
(see scripts/check-no-std-types.py)"
    ${JPLCZ_RELOCO_DEVELOPMENT_DEFAULT})
option(JPLCZ_RELOCO_BUILD_TIDY
    "Build the reloco-tidy clang-tidy plugin (reloco-tidy/) and the jplcz_reloco_tidy target that checks the \
public headers with it (needs libclang-N-dev / llvm-N-dev matching clang-tidy-N)"
    OFF)
option(JPLCZ_RELOCO_BUILD_BENCHMARKS
       "Build the kernel framework benchmarks (benchmarks/kernel, C++20)" OFF)
option(JPLCZ_RELOCO_BUILD_FUZZERS
    "Build the fuzz harnesses (fuzz/, see docs/fuzzing.md): libFuzzer targets with Clang, corpus replay \
executables otherwise; each replays its seed corpus as a CTest test" OFF)
option(JPLCZ_RELOCO_BUILD_DEMOS
    "Build demos/ (small standalone example programs)" ${JPLCZ_RELOCO_DEVELOPMENT_DEFAULT})
option(JPLCZ_RELOCO_INSTALL
    "Install jplcz_reloco headers and CMake package metadata"
    ${JPLCZ_RELOCO_IS_TOP_LEVEL})
option(JPLCZ_RELOCO_INSTALL_HEADERS_ONLY
    "When JPLCZ_RELOCO_INSTALL is enabled, install only the public headers \
(plus any JPLCZ_RELOCO_PORTING_HEADERS) and skip everything else this \
project would otherwise install: README/LICENSE/docs/, the CMake package \
(install(TARGETS ... EXPORT ...), install(EXPORT ...), Config/\
ConfigVersion files). Needed when reloco is pulled in via FetchContent/\
add_subdirectory by a larger build (e.g. an embedded/kernel tree) that \
defines its own targets depending on jplcz_reloco and performs its own \
single, consolidated install(EXPORT) for all of them -- CMake forbids an \
exported target from depending on another target that is itself exported \
under more than one export set/namespace, so reloco must not also export \
jplcz_reloco on its own in that situation; the caller remains responsible \
for installing/exporting the jplcz_reloco target (and its CMake package) \
itself." OFF)

# Included unconditionally (not only under JPLCZ_RELOCO_INSTALL), and
# harmlessly idempotent if a parent build already included it, purely to
# make GNUInstallDirs' CMAKE_INSTALL_* cache variables available as
# defaults for the JPLCZ_RELOCO_INSTALL_* overrides immediately below --
# these are consulted by every install() destination further down,
# regardless of JPLCZ_RELOCO_INSTALL's own value at this point in the
# file (option() processing order).
include(GNUInstallDirs)

# Each defaults to the plain GNUInstallDirs value, but can be overridden
# independently of CMAKE_INSTALL_PREFIX/CMAKE_INSTALL_*, e.g. by a custom
# RTOS/DDK/SDK build tree that already repurposes the standard
# CMAKE_INSTALL_INCLUDEDIR/CMAKE_INSTALL_DATADIR cache variables for its
# own unrelated headers/CMake packages and needs reloco installed under a
# distinct path instead (a vendored third_party/ subtree, a
# board-support-package-specific include root, ...).
#
# Cache type STRING, not PATH, deliberately: these are destination
# specifiers meant to stay *relative* to CMAKE_INSTALL_PREFIX (exactly
# like GNUInstallDirs' own CMAKE_INSTALL_INCLUDEDIR/CMAKE_INSTALL_DOCDIR),
# not literal filesystem paths to browse to. A PATH-typed cache entry
# whose value was first supplied as a plain `-DVAR=value` (no `:TYPE=`)
# on the CMake command line gets silently collapsed to an *absolute*
# path relative to the current working directory the moment a `set(...
# CACHE PATH ...)` call establishes its type -- turning e.g. "include"
# into "<cwd>/include" and breaking the relative $<INSTALL_INTERFACE:...>
# usage below. GNUInstallDirs sidesteps this same trap for its own
# CMAKE_INSTALL_* variables via a hand-written cache-type-conversion
# helper (see _GNUInstallDirs_cache_convert_to_path in
# GNUInstallDirs.cmake); STRING type avoids the whole class of problem
# here without needing that machinery.
set(JPLCZ_RELOCO_INSTALL_INCLUDEDIR "${CMAKE_INSTALL_INCLUDEDIR}" CACHE STRING
    "Install destination for reloco's public headers (relative to \
CMAKE_INSTALL_PREFIX unless absolute)")
set(JPLCZ_RELOCO_INSTALL_DOCDIR "${CMAKE_INSTALL_DOCDIR}" CACHE STRING
    "Install destination for reloco's README/LICENSE/docs/ (relative to \
CMAKE_INSTALL_PREFIX unless absolute)")
set(JPLCZ_RELOCO_INSTALL_CMAKEDIR "${CMAKE_INSTALL_DATADIR}/cmake/jplcz_reloco" CACHE STRING
    "Install destination for jplcz_reloco's CMake package config/targets/\
version files (relative to CMAKE_INSTALL_PREFIX unless absolute)")

set(JPLCZ_RELOCO_PORTING_HEADERS "" CACHE PATH
    "Directory containing reloco_user_config.hpp and target-specific \
override headers (any of mutex.hpp/thread.hpp/spin_lock.hpp/\
tls_provider.hpp/futex.hpp/time_backend.hpp/per_cpu_provider.hpp) copied \
into include/reloco/detail/porting/ and installed alongside reloco's own \
headers, plus the matching RELOCO_*_BACKEND_CUSTOM/RELOCO_TLS_MODEL macro \
baked into a generated detail/porting/reloco_generated_config.hpp for every \
consumer. See include/reloco/detail/porting/*.template.hpp and \
include/reloco/detail/porting/README.md for the exact shape each file \
must have.")

if(JPLCZ_RELOCO_ENABLE_STRICT_WARNINGS OR
   JPLCZ_RELOCO_BUILD_HEADER_CHECKS OR JPLCZ_RELOCO_BUILD_TESTS)
    include(CheckCXXCompilerFlag)

    if(MSVC)
        check_cxx_compiler_flag("/std:c++latest"
            JPLCZ_RELOCO_COMPILER_SUPPORTS_CXX23)
    else()
        check_cxx_compiler_flag("-std=c++23"
            JPLCZ_RELOCO_COMPILER_SUPPORTS_CXX23)
    endif()

    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        check_cxx_compiler_flag("-Wdangling"
            JPLCZ_RELOCO_COMPILER_SUPPORTS_WDANGLING)
        check_cxx_compiler_flag("-Wdangling-gsl"
            JPLCZ_RELOCO_COMPILER_SUPPORTS_WDANGLING_GSL)
        check_cxx_compiler_flag("-Wdangling-assignment-gsl"
            JPLCZ_RELOCO_COMPILER_SUPPORTS_WDANGLING_ASSIGNMENT_GSL)
        check_cxx_compiler_flag("-Wdangling-field"
            JPLCZ_RELOCO_COMPILER_SUPPORTS_WDANGLING_FIELD)
        check_cxx_compiler_flag("-Wreturn-stack-address"
            JPLCZ_RELOCO_COMPILER_SUPPORTS_WRETURN_STACK_ADDRESS)
        check_cxx_compiler_flag("-Wlifetime-safety"
            JPLCZ_RELOCO_COMPILER_SUPPORTS_WLIFETIME_SAFETY)
    endif()
endif()

# Header-only interface target
add_library(jplcz_reloco INTERFACE)
target_compile_features(jplcz_reloco INTERFACE cxx_std_17)
target_compile_options(jplcz_reloco INTERFACE
    $<$<CXX_COMPILER_ID:MSVC>:/Zc:preprocessor>
)
if(JPLCZ_RELOCO_TRAP_UB)
    set(_reloco_trap_ub "signed-integer-overflow,shift,integer-divide-by-zero,float-cast-overflow")
    target_compile_options(jplcz_reloco INTERFACE
        $<$<CXX_COMPILER_ID:Clang,AppleClang>:-fsanitize=${_reloco_trap_ub}>
        $<$<CXX_COMPILER_ID:Clang,AppleClang>:-fsanitize-trap=${_reloco_trap_ub}>
        $<$<CXX_COMPILER_ID:GNU>:-fsanitize=${_reloco_trap_ub}>
        $<$<CXX_COMPILER_ID:GNU>:-fsanitize-undefined-trap-on-error>
    )
    unset(_reloco_trap_ub)
endif()
set_target_properties(jplcz_reloco PROPERTIES EXPORT_NAME reloco)

target_include_directories(jplcz_reloco INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${JPLCZ_RELOCO_INSTALL_INCLUDEDIR}>
)

# io/iocp_platform.hpp
target_link_libraries(jplcz_reloco INTERFACE $<$<PLATFORM_ID:Windows>:ws2_32>)

add_library(jplcz_reloco::reloco ALIAS jplcz_reloco)

# reloco_discover_tests(), for programs of reloco/test_main.hpp
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/RelocoTest.cmake")

# JPLCZ_RELOCO_PORTING_HEADERS: copy reloco_user_config.hpp and whichever of
# mutex.hpp/thread.hpp/spin_lock.hpp/tls_provider.hpp/futex.hpp/time_backend.hpp/
# per_cpu_provider.hpp exist in the given directory
# into a staging tree (never into reloco's own source include/ tree, so
# reloco's own headers are never touched/replaced), and bake the matching
# RELOCO_*_BACKEND_CUSTOM/RELOCO_TLS_MODEL macro into a generated header
# (see cmake/generated_porting_config.hpp.in) placed in that same staging
# tree -- rather than an INTERFACE target_compile_definitions, so the
# override takes effect for every consumer of the plain include/ tree,
# including one that never links jplcz_reloco as an actual CMake target
# (e.g. a hand-copied include directory, or a downstream
# find_package(jplcz_reloco) consumer using a different build system than
# the one that produced the install tree). See
# include/reloco/detail/porting/README.md for the full mechanism.
#
# The build-tree staging layout is "porting_include/detail/porting/*.hpp"
# (no "reloco/" prefix) added as its own extra -I directory: each reloco
# header's own #include "detail/porting/<name>.hpp" is a quoted include,
# so the compiler first tries it relative to that header's own directory
# (include/reloco/), finds nothing there (only the *.template.hpp
# scaffolds live in the real source tree), then falls back to treating it
# like #include <detail/porting/<name>.hpp> against every -I directory --
# which resolves against this staging directory's root, without a
# "reloco/" prefix to account for. The installed layout is different (see
# the JPLCZ_RELOCO_INSTALL block below): there, the same quoted include
# resolves directly against <prefix>/include/reloco/detail/porting/
# (install-tree-relative to reloco/mutex.hpp itself), so the installed
# copy is placed at that "reloco/"-prefixed path instead, matching the
# *.template.hpp scaffolds already installed there.
if(JPLCZ_RELOCO_PORTING_HEADERS)
    set(JPLCZ_RELOCO_PORTING_STAGING_DIR "${CMAKE_CURRENT_BINARY_DIR}/porting_include")
    set(JPLCZ_RELOCO_PORTING_DEST_DIR "${JPLCZ_RELOCO_PORTING_STAGING_DIR}/detail/porting")
    file(MAKE_DIRECTORY "${JPLCZ_RELOCO_PORTING_DEST_DIR}")

    set(JPLCZ_RELOCO_USER_CONFIG_SRC
        "${JPLCZ_RELOCO_PORTING_HEADERS}/reloco_user_config.hpp")
    if(EXISTS "${JPLCZ_RELOCO_USER_CONFIG_SRC}")
        configure_file(
            "${JPLCZ_RELOCO_USER_CONFIG_SRC}"
            "${JPLCZ_RELOCO_PORTING_DEST_DIR}/reloco_user_config.hpp"
            COPYONLY
        )
        message(STATUS
            "jplcz_reloco: using user configuration from ${JPLCZ_RELOCO_USER_CONFIG_SRC}")
    endif()

    set(JPLCZ_RELOCO_PORTING_HEADER_NAMES mutex.hpp thread.hpp spin_lock.hpp tls_provider.hpp futex.hpp time_backend.hpp per_cpu_provider.hpp)
    # CMake variable consulted by cmake/generated_porting_config.hpp.in's
    # matching #cmakedefine, one per header name above, same order.
    set(JPLCZ_RELOCO_PORTING_HEADER_VARS
        RELOCO_MUTEX_BACKEND_CUSTOM
        RELOCO_THREAD_BACKEND_CUSTOM
        RELOCO_SPIN_LOCK_BACKEND_CUSTOM
        RELOCO_TLS_MODEL_CUSTOM_OS
        RELOCO_FUTEX_BACKEND_CUSTOM
        RELOCO_TIME_BACKEND_CUSTOM
        RELOCO_PER_CPU_MODEL_CUSTOM_OS
    )

    list(LENGTH JPLCZ_RELOCO_PORTING_HEADER_NAMES JPLCZ_RELOCO_PORTING_HEADER_COUNT)
    math(EXPR JPLCZ_RELOCO_PORTING_HEADER_LAST "${JPLCZ_RELOCO_PORTING_HEADER_COUNT} - 1")

    foreach(JPLCZ_RELOCO_PORTING_I RANGE ${JPLCZ_RELOCO_PORTING_HEADER_LAST})
        list(GET JPLCZ_RELOCO_PORTING_HEADER_NAMES ${JPLCZ_RELOCO_PORTING_I} JPLCZ_RELOCO_PORTING_HEADER_NAME)
        list(GET JPLCZ_RELOCO_PORTING_HEADER_VARS ${JPLCZ_RELOCO_PORTING_I} JPLCZ_RELOCO_PORTING_HEADER_VAR)
        set(JPLCZ_RELOCO_PORTING_SRC "${JPLCZ_RELOCO_PORTING_HEADERS}/${JPLCZ_RELOCO_PORTING_HEADER_NAME}")
        if(EXISTS "${JPLCZ_RELOCO_PORTING_SRC}")
            configure_file(
                "${JPLCZ_RELOCO_PORTING_SRC}"
                "${JPLCZ_RELOCO_PORTING_DEST_DIR}/${JPLCZ_RELOCO_PORTING_HEADER_NAME}"
                COPYONLY
            )
            set(${JPLCZ_RELOCO_PORTING_HEADER_VAR} ON)
            message(STATUS
                "jplcz_reloco: using custom porting header '${JPLCZ_RELOCO_PORTING_HEADER_NAME}' "
                "from ${JPLCZ_RELOCO_PORTING_SRC} (defining ${JPLCZ_RELOCO_PORTING_HEADER_VAR})")
        endif()
    endforeach()

    configure_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/generated_porting_config.hpp.in"
        "${JPLCZ_RELOCO_PORTING_DEST_DIR}/reloco_generated_config.hpp"
        @ONLY
    )

    # reloco's own source tree never ships a same-named, non-`.template.hpp`
    # file under detail/porting/ (only *.template.hpp scaffolds do), so
    # there is no real file to collide with here regardless of search
    # order -- this include directory only ever adds files, never shadows
    # one already found via the plain source include/ tree above.
    target_include_directories(jplcz_reloco INTERFACE
        $<BUILD_INTERFACE:${JPLCZ_RELOCO_PORTING_STAGING_DIR}>
    )
endif()

# reloco is header-only and primarily targets embedded/single-binary
# consumers, so these are plain INTERFACE forwarders for the
# RELOCO_SHARED/RELOCO_SHARED_BUILD compile definitions (see
# detail/compat.hpp and docs/shared-library.md) -- they do not build or
# export an actual shared object themselves. A caller that wants a real
# `.so`/`.dll` remains responsible for its own build target (typically a
# single translation unit including reloco_compile.hpp) linked against
# jplcz_reloco::reloco-shared-export, and every ordinary consumer of that
# library links against jplcz_reloco::reloco-shared instead.
add_library(jplcz_reloco_shared INTERFACE)
target_link_libraries(jplcz_reloco_shared INTERFACE jplcz_reloco)
target_compile_definitions(jplcz_reloco_shared INTERFACE RELOCO_SHARED)
set_target_properties(jplcz_reloco_shared PROPERTIES EXPORT_NAME reloco-shared)

add_library(jplcz_reloco::reloco-shared ALIAS jplcz_reloco_shared)

add_library(jplcz_reloco_shared_export INTERFACE)
target_link_libraries(jplcz_reloco_shared_export INTERFACE jplcz_reloco_shared)
target_compile_definitions(jplcz_reloco_shared_export INTERFACE RELOCO_SHARED_BUILD)
set_target_properties(jplcz_reloco_shared_export PROPERTIES EXPORT_NAME reloco-shared-export)

add_library(jplcz_reloco::reloco-shared-export ALIAS jplcz_reloco_shared_export)

add_library(jplcz_reloco_warnings INTERFACE)

if(JPLCZ_RELOCO_ENABLE_STRICT_WARNINGS)
    target_compile_options(jplcz_reloco_warnings INTERFACE
        $<$<CXX_COMPILER_ID:GNU>:
            -Wall
            -Wextra
            -Wpedantic
            -Wconversion
            -Wsign-conversion
            -Wshadow
            -Wcast-align
            -Wcast-qual
            -Wundef
            -Wnull-dereference
            -Wdouble-promotion
            -Wimplicit-fallthrough
            -Woverloaded-virtual
            -Wnon-virtual-dtor
            -Wduplicated-cond
            -Wlogical-op
            -Wno-psabi
            $<$<BOOL:${JPLCZ_RELOCO_ENABLE_WERROR}>:-Werror>
        >
        $<$<CXX_COMPILER_ID:Clang,AppleClang>:
            -Wall
            -Wextra
            -Wpedantic
            -Wconversion
            -Wsign-conversion
            -Wshadow
            # GCC's -Wshadow also covers a lambda parameter or local shadowing an uncaptured outer local.
            -Wshadow-uncaptured-local
            -Wcast-align
            -Wcast-qual
            -Wundef
            -Wnull-dereference
            -Wdouble-promotion
            -Wimplicit-fallthrough
            -Wconditional-uninitialized
            -Wunsequenced
            -Wpessimizing-move
            -Wredundant-move
            -Wsuggest-override
            -Wsign-compare
            -Wfloat-equal
            -Woverloaded-virtual
            -Wnon-virtual-dtor
            -Wextra-semi
            -Wimplicit-int-conversion
            -Wshorten-64-to-32
            $<$<BOOL:${JPLCZ_RELOCO_COMPILER_SUPPORTS_WDANGLING}>:-Wdangling>
            $<$<BOOL:${JPLCZ_RELOCO_COMPILER_SUPPORTS_WDANGLING_GSL}>:-Wdangling-gsl>
            $<$<BOOL:${JPLCZ_RELOCO_COMPILER_SUPPORTS_WDANGLING_ASSIGNMENT_GSL}>:-Wdangling-assignment-gsl>
            $<$<BOOL:${JPLCZ_RELOCO_COMPILER_SUPPORTS_WDANGLING_FIELD}>:-Wdangling-field>
            $<$<BOOL:${JPLCZ_RELOCO_COMPILER_SUPPORTS_WRETURN_STACK_ADDRESS}>:-Wreturn-stack-address>
            $<$<BOOL:${JPLCZ_RELOCO_COMPILER_SUPPORTS_WLIFETIME_SAFETY}>:-Wlifetime-safety>
            $<$<BOOL:${JPLCZ_RELOCO_ENABLE_WERROR}>:-Werror>
        >
    )
endif()


function(jplcz_reloco_enable_warnings TARGET)
    target_link_libraries(${TARGET} PRIVATE jplcz_reloco_warnings)
endfunction()

if(JPLCZ_RELOCO_BUILD_HEADER_CHECKS)
    function(add_jplcz_reloco_header_check STANDARD)
        add_library(jplcz_reloco_headers_cxx${STANDARD} OBJECT
            tests/compile_all_headers.cpp)
        target_link_libraries(jplcz_reloco_headers_cxx${STANDARD} PRIVATE jplcz_reloco)
        jplcz_reloco_enable_warnings(jplcz_reloco_headers_cxx${STANDARD})
        set_target_properties(jplcz_reloco_headers_cxx${STANDARD} PROPERTIES
            CXX_STANDARD ${STANDARD}
            CXX_STANDARD_REQUIRED ON
            CXX_EXTENSIONS OFF
        )
    endfunction()

    add_jplcz_reloco_header_check(17)
    add_jplcz_reloco_header_check(20)

    set(JPLCZ_RELOCO_HEADER_CHECK_TARGETS
        jplcz_reloco_headers_cxx17
        jplcz_reloco_headers_cxx20
    )
    if(JPLCZ_RELOCO_COMPILER_SUPPORTS_CXX23)
        add_jplcz_reloco_header_check(23)
        list(APPEND JPLCZ_RELOCO_HEADER_CHECK_TARGETS jplcz_reloco_headers_cxx23)
    endif()

    add_custom_target(jplcz_reloco_check_public_headers
        DEPENDS ${JPLCZ_RELOCO_HEADER_CHECK_TARGETS}
    )
endif()

if(JPLCZ_RELOCO_CHECK_NO_STD_TYPES)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)

    file(GLOB_RECURSE JPLCZ_RELOCO_PUBLIC_HEADERS CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/include/*.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/include/*.ipp"
    )

    # Hard build-time gate (part of the default `all` target, not an opt-in
    # target like jplcz_reloco_check_public_headers above): fails the build
    # the moment a header introduces disallowed std:: usage, so regressions
    # are caught on every ordinary `cmake --build` rather than only in CI.
    add_custom_command(
        OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/jplcz_reloco_check_no_std_types.stamp"
        COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/scripts/check-no-std-types.py"
            --include-dir "${CMAKE_CURRENT_SOURCE_DIR}/include"
        COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/scripts/check-no-floats.py"
            --include-dir "${CMAKE_CURRENT_SOURCE_DIR}/include"
        COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/scripts/check-compile-header.py"
            "${CMAKE_CURRENT_SOURCE_DIR}/include/reloco/reloco_compile.hpp" --except error_std.ipp --except model.hpp
            --all-headers "${CMAKE_CURRENT_SOURCE_DIR}/tests/compile_all_headers.cpp"
        COMMAND "${CMAKE_COMMAND}" -E touch
            "${CMAKE_CURRENT_BINARY_DIR}/jplcz_reloco_check_no_std_types.stamp"
        DEPENDS ${JPLCZ_RELOCO_PUBLIC_HEADERS}
            "${CMAKE_CURRENT_SOURCE_DIR}/scripts/check-no-std-types.py"
            "${CMAKE_CURRENT_SOURCE_DIR}/scripts/check-no-floats.py"
            "${CMAKE_CURRENT_SOURCE_DIR}/scripts/check-compile-header.py"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/compile_all_headers.cpp"
        COMMENT "Checking include/ for disallowed std:: usage (scripts/check-no-std-types.py)"
        VERBATIM
    )
    add_custom_target(jplcz_reloco_check_no_std_types ALL
        DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/jplcz_reloco_check_no_std_types.stamp"
    )
endif()

if(JPLCZ_RELOCO_BUILD_TESTS)
    include(CheckIncludeFileCXX)
    check_include_file_cxx("pthread.h" JPLCZ_RELOCO_HAVE_PTHREAD_H)
    if(JPLCZ_RELOCO_HAVE_PTHREAD_H)
        find_package(Threads QUIET)
    endif()

    include(FetchContent)
    FetchContent_Declare(
        googletest
        URL https://github.com/google/googletest/archive/refs/tags/v1.18.0.zip
    )

    # For Windows: Prevent overriding the parent project's compiler/linker settings
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(googletest)

    enable_testing()
    include(GoogleTest)

    add_executable(jplcz_reloco_tests
        tests/test_atomic_ops.cpp
        tests/test_audio.cpp
        tests/test_array.cpp
        tests/test_span.cpp
        tests/test_span_slice_ops.cpp
        tests/test_static_ref.cpp
        tests/test_optional_ref.cpp
        tests/test_ptr.cpp
        tests/test_explicit_instantiation.cpp
        tests/test_string_view.cpp
        tests/test_string_view_ops.cpp
        tests/test_string_ops.cpp
        tests/test_expected.cpp
        tests/test_error_std.cpp
        tests/test_error_errno.cpp
        tests/test_allocator.cpp
        tests/test_concepts.cpp
        tests/test_construction_helpers.cpp
        tests/test_unique_ptr.cpp
        tests/test_unique_polymorphic_ptr.cpp
        tests/test_string.cpp
        tests/test_relocatable.cpp
        tests/test_relocatable_std.cpp
        tests/test_send_sync.cpp
        tests/test_thread.cpp
        tests/test_channel.cpp
        tests/test_once_lock.cpp
        tests/test_once_cell.cpp
        tests/test_markers.cpp
        tests/test_oneshot.cpp
        tests/test_bit_ops.cpp
        tests/test_poll.cpp
        tests/test_deferred_allocator.cpp
        tests/test_once.cpp
        tests/test_lazy_lock.cpp
        tests/test_lru_cache.cpp
        tests/test_hint.cpp
        tests/test_park.cpp
        tests/test_scope.cpp
        tests/test_scope_guard.cpp
        tests/test_fallible_singleton.cpp
        tests/test_duration.cpp
        tests/test_instant.cpp
        tests/test_instant_first.cpp
        tests/test_futex.cpp
        tests/test_tls_provider.cpp
        tests/test_tls_slot.cpp
        tests/test_call_location.cpp
        tests/test_mutex.cpp
        tests/test_unique_lock.cpp
        tests/test_shared_lock.cpp
        tests/test_guarded_mutex.cpp
        tests/test_constant_globals.cpp
        tests/test_condvar.cpp
        tests/test_rw_lock.cpp
        tests/test_barrier.cpp
        tests/test_semaphore_latch.cpp
        tests/test_sparse_set.cpp
        tests/test_arena_allocator.cpp
        tests/test_crc.cpp
        tests/test_random.cpp
        tests/test_string_interner.cpp
        tests/test_slot_map.cpp
        tests/test_bloom_filter.cpp
        tests/test_event_cancellation.cpp
        tests/test_backoff_token_bucket.cpp
        tests/test_hashers.cpp
        tests/test_utf.cpp
        tests/test_bit_stream.cpp
        tests/test_tlsf_allocator.cpp
        tests/test_wait_group.cpp
        tests/test_spin_lock.cpp
        tests/test_shared_ptr.cpp
        tests/test_rc.cpp
        tests/test_intrusive_ptr.cpp
        tests/test_byte_cursor.cpp
        tests/test_c_fd.cpp
        tests/test_c_file.cpp
        tests/test_memory_map.cpp
        tests/test_posix_files.cpp
        tests/test_posix_atomic_file.cpp
        tests/test_path.cpp
        tests/test_histogram.cpp
        tests/test_posix_confined.cpp
        tests/test_buf_io.cpp
        tests/test_untrusted.cpp
        tests/test_secret.cpp
        tests/test_reclaim.cpp
        tests/test_watch_broadcast.cpp
        tests/test_posix_process.cpp
        tests/test_posix_socket.cpp
        tests/test_net_address.cpp
        tests/test_http.cpp
        tests/test_websocket.cpp
        tests/test_id_allocator.cpp
        tests/test_cobs.cpp
        tests/test_radix_map.cpp
        tests/test_uuid.cpp
        tests/test_flash_store.cpp
        tests/test_net_socket.cpp
        tests/test_command_line.cpp
        tests/test_bulk_append.cpp
        tests/test_bytes.cpp
        tests/test_binary_heap.cpp
        tests/test_boxed_slice.cpp
        tests/test_cow.cpp
        tests/test_convert.cpp
        tests/test_conversions.cpp
        tests/test_ordering.cpp
        tests/test_from.cpp
        tests/test_as_ref.cpp
        tests/test_hash.cpp
        tests/test_flag_set.cpp
        tests/test_flac.cpp
        tests/test_from_str.cpp
        tests/test_error_context.cpp
        tests/test_range.cpp
        tests/test_range_compare.cpp
        tests/test_function.cpp
        tests/test_any.cpp
        tests/test_type_id.cpp
        tests/test_collection_view.cpp
        tests/test_fmt.cpp
        tests/test_container_ref.cpp
        tests/test_vector.cpp
        tests/test_secure_vector.cpp
        tests/test_inline_vector.cpp
        tests/test_sso_vector.cpp
        tests/test_outline_vector.cpp
        tests/test_type_metadata.cpp
        tests/test_type_operations.cpp
        tests/test_node_base.cpp
        tests/test_tree_base.cpp
        tests/test_tree_set.cpp
        tests/test_tree_map.cpp
        tests/test_set.cpp
        tests/test_map.cpp
        tests/test_flat_hash_base.cpp
        tests/test_flat_hash_set.cpp
        tests/test_flat_hash_map.cpp
        tests/test_intrusive_hash_table.cpp
        tests/test_intrusive_rbtree.cpp
        tests/test_intrusive_splay_tree.cpp
        tests/test_bucket_growth.cpp
        tests/test_keyed_intrusive_registry.cpp
        tests/test_tls_slot_vector.cpp
        tests/test_iterator.cpp
        tests/test_alignment.cpp
        tests/test_flat_set.cpp
        tests/test_flat_map.cpp
        tests/test_allocator_propagation.cpp
        tests/test_no_reallocate.cpp
        tests/test_inline_flat_set.cpp
        tests/test_inline_flat_map.cpp
        tests/test_sso_flat_set.cpp
        tests/test_sso_flat_map.cpp
        tests/test_stack_allocator.cpp
        tests/test_pool_allocator.cpp
        tests/test_bucket_allocator.cpp
        tests/test_malloc_allocator.cpp
        tests/test_inline_string.cpp
        tests/test_sso_string.cpp
        tests/test_optional.cpp
        tests/test_variant.cpp
        tests/test_tuple.cpp
        tests/test_inplace_function.cpp
        tests/test_function_ref.cpp
        tests/test_def_function_ref.cpp
        tests/test_function_ptr_adapter.cpp
        tests/test_cell.cpp
        tests/test_unsafe_cell.cpp
        tests/test_volatile_cell.cpp
        tests/test_non_zero.cpp
        tests/test_wrapping.cpp
        tests/test_saturating.cpp
        tests/test_checked.cpp
        tests/test_fixed_point.cpp
        tests/test_fixed_int.cpp
        tests/test_int_ops.cpp
        tests/test_vec_deque.cpp
        tests/test_inline_vec_deque.cpp
        tests/test_sso_vec_deque.cpp
        tests/test_outline_vec_deque.cpp
        tests/test_ring_buffer.cpp
        tests/test_atomic_ring_buffer.cpp
        tests/test_mpmc_queue.cpp
        tests/test_btree.cpp
        tests/test_no_sanitize.cpp
        tests/test_io_reactor.cpp
        tests/test_io_platforms.cpp
        tests/test_io_threads.cpp
        tests/test_io_fd_ops.cpp
        tests/test_io_signals.cpp
        tests/test_io_channel.cpp
        tests/test_io_buffered.cpp
        tests/test_io_sockets.cpp
        tests/test_io_copy.cpp
        tests/test_io_http_files.cpp
        tests/test_io_dbus.cpp
        tests/test_io_sftp.cpp
        tests/test_io_http2.cpp
        tests/test_io_http3.cpp
        tests/test_io_quic.cpp
        tests/test_io_interval.cpp
        tests/test_io_server.cpp
        tests/test_io_tracer.cpp
        tests/test_io_stream.cpp
        tests/test_io_unix_sockets.cpp
        tests/test_io_file.cpp
        tests/test_io_http.cpp
        tests/test_io_http_client.cpp
        tests/test_io_http_server.cpp
        tests/test_io_blocking.cpp
        tests/test_io_child.cpp
        tests/test_io_file_watch.cpp
        tests/test_io_uring_stream.cpp
        tests/test_codecs.cpp
        tests/test_digest.cpp
        tests/test_http_router.cpp
        tests/test_url.cpp
        tests/test_civil_time.cpp
        tests/test_command_options.cpp
        tests/test_deflate.cpp
        tests/test_cbor_json.cpp
        tests/test_json_serialize.cpp
        tests/test_error_codes.cpp
        tests/test_aead.cpp
        tests/test_ascon.cpp
        tests/test_cmac.cpp
        tests/test_xts.cpp
        tests/test_serial_link.cpp
        tests/test_serial_port.cpp
        tests/test_interval_map.cpp
        tests/test_prefix_table.cpp
        tests/test_image_files.cpp
        tests/test_mqtt.cpp
        tests/test_signature.cpp
        tests/test_firmware_update.cpp
        tests/test_state_machine.cpp
        tests/test_coap.cpp
        tests/test_modbus.cpp
        tests/test_isotp.cpp
        tests/test_x509.cpp
        tests/test_msgpack.cpp
        tests/test_kalman.cpp
        tests/test_uds.cpp
        tests/test_can.cpp
        tests/test_sntp.cpp
        tests/test_address_map.cpp
        tests/test_solvers.cpp
        tests/test_number_theory.cpp
        tests/test_geometry.cpp
        tests/test_text_buffer.cpp
        tests/test_consistent_hash.cpp
        tests/test_smaller_filters.cpp
        tests/test_s3_fifo_cache.cpp
        tests/test_sorting.cpp
        tests/test_range_query.cpp
        tests/test_text_diff.cpp
        tests/test_text_search.cpp
        tests/test_http3.cpp
        tests/test_qpack.cpp
        tests/test_quic.cpp
        tests/test_quic_buffers.cpp
        tests/test_quic_packet.cpp
        tests/test_tpm2.cpp
        tests/test_lwm2m.cpp
        tests/test_work_pool.cpp
        tests/test_concurrent_hash_map.cpp
        tests/test_compressed_set.cpp
        tests/test_executable_memory.cpp
        tests/test_soa_vector.cpp
        tests/test_known_bits.cpp
        tests/test_sized_int.cpp
        tests/test_code_buffer.cpp
        tests/test_split_field.cpp
        tests/test_compact_graph.cpp
        tests/test_bit_matrix.cpp
        tests/test_worklist.cpp
        tests/test_no_memory.cpp
        tests/test_undo_log.cpp
        tests/test_scoped_map.cpp
        tests/test_interner.cpp
        tests/test_list_pool.cpp
        tests/test_typed_index.cpp
        tests/test_http2.cpp
        tests/test_hpack.cpp
        tests/test_raft.cpp
        tests/test_sftp.cpp
        tests/test_dbus.cpp
        tests/test_snmp.cpp
        tests/test_ptp.cpp
        tests/test_http_range.cpp
        tests/test_webauthn.cpp
        tests/test_x509_revocation.cpp
        tests/test_pem.cpp
        tests/test_x509_request.cpp
        tests/test_property.cpp
        tests/test_post_quantum.cpp
        tests/test_lms.cpp
        tests/test_cms.cpp
        tests/test_yaml.cpp
        tests/test_json_pointer.cpp
        tests/test_json_schema.cpp
        tests/test_cddl.cpp
        tests/test_xml.cpp
        tests/test_ble.cpp
        tests/test_ble_security.cpp
        tests/test_grouped_list.cpp
        tests/test_bit_set.cpp
        tests/test_unpack.cpp
        tests/test_archives.cpp
        tests/test_stun.cpp
        tests/test_qr_code.cpp
        tests/test_bpf.cpp
        tests/test_wasm.cpp
        tests/test_wasm_state.cpp
        tests/test_wasm_wasi.cpp
        tests/test_nearest.cpp
        tests/test_flatbuffers.cpp
        tests/test_lorawan.cpp
        tests/test_jpeg.cpp
        tests/test_pictures.cpp
        tests/test_shamir.cpp
        tests/test_protobuf.cpp
        tests/test_filter.cpp
        tests/test_metrics.cpp
        tests/test_retry.cpp
        tests/test_io_field.cpp
        tests/test_text_map.cpp
        tests/test_crdt.cpp
        tests/test_lsm_store.cpp
        tests/test_crdt_text.cpp
        tests/test_unicode_bidi.cpp
        tests/test_unicode_graphemes.cpp
        tests/test_unicode_lines.cpp
        tests/test_unicode_normalize.cpp
        tests/test_zstd.cpp
        tests/test_zstd_compress.cpp
        tests/test_big_uint.cpp
        tests/test_cose.cpp
        tests/test_suit.cpp
        tests/test_cron.cpp
        tests/test_time_zone.cpp
        tests/test_decimal.cpp
        tests/test_network_sim.cpp
        tests/test_mdns.cpp
        tests/test_measured_allocator.cpp
        tests/test_merkle_tree.cpp
        tests/test_database.cpp
        tests/test_flash_log.cpp
        tests/test_default_values.cpp
        tests/test_flash_files.cpp
        tests/test_heatshrink.cpp
        tests/test_fft.cpp
        tests/test_patterns.cpp
        tests/test_noise.cpp
        tests/test_proxy.cpp
        tests/test_http_parts.cpp
        tests/test_jwt.cpp
        tests/test_one_time_password.cpp
        tests/test_spake2plus.cpp
        tests/test_lin_doip.cpp
        tests/test_linearizable.cpp
        tests/test_quaternion.cpp
        tests/test_cordic.cpp
        tests/test_nmea.cpp
        tests/test_trace_context.cpp
        tests/test_sketch.cpp
        tests/test_graph.cpp
        tests/test_ip_network.cpp
        tests/test_text_tables.cpp
        tests/test_semver.cpp
        tests/test_plugin.cpp
        tests/test_hpke.cpp
        tests/test_sse.cpp
        tests/test_smtp.cpp
        tests/test_dfu.cpp
        tests/test_j1939.cpp
        tests/test_canopen.cpp
        tests/test_rsa.cpp
        tests/test_password.cpp
        tests/test_delta.cpp
        tests/test_io_dns.cpp
        tests/test_toml_writer.cpp
        tests/test_toml.cpp
        tests/test_digraph.cpp
        tests/test_uninit.cpp
        tests/test_seqlock.cpp
        tests/test_tamper.cpp
        tests/test_epoch.cpp
        tests/test_fault_injection.cpp
        tests/test_fault_injection_patterns.cpp
        tests/test_masked_byte_region.cpp
        tests/test_masked_pointer.cpp
        tests/test_obfuscated_string.cpp
        tests/test_intrusive_c_slist.cpp
        tests/test_intrusive_c_list.cpp
        tests/test_intrusive_c_stailq.cpp
        tests/test_intrusive_c_tailq.cpp
        tests/test_owning_lists.cpp
        tests/test_intrusive_c_list_head.cpp
        tests/test_pin_list.cpp
        tests/test_typed_arena.cpp
        tests/test_packed_bits.cpp
    )

    target_link_libraries(jplcz_reloco_tests PRIVATE jplcz_reloco GTest::gtest_main ${CMAKE_DL_LIBS})
    jplcz_reloco_enable_warnings(jplcz_reloco_tests)
    # The tests have text such as "\u4F60" in them. MSVC stores it in the code page of the computer,
    # where it may become a question mark; GCC and Clang store UTF-8.
    target_compile_options(jplcz_reloco_tests PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/utf-8>)
    gtest_discover_tests(jplcz_reloco_tests)

    # test.hpp: tests that pass, each of them a CTest, and a program whose tests fail on purpose, whose whole output is
    # compared with samples.txt. That one is not checked by the framework itself, which could be wrong in both.
    add_executable(jplcz_reloco_framework_tests
        tests/framework/test_cases.cpp tests/framework/test_checks.cpp tests/framework/test_faults.cpp
        tests/framework/test_fault_points.cpp tests/framework/test_negative.cpp tests/framework/test_process.cpp
        tests/framework/test_random.cpp tests/framework/test_short.cpp tests/framework/main.cpp)
    target_link_libraries(jplcz_reloco_framework_tests PRIVATE jplcz_reloco ${CMAKE_DL_LIBS})
    jplcz_reloco_enable_warnings(jplcz_reloco_framework_tests)
    if(TARGET Threads::Threads)
        target_link_libraries(jplcz_reloco_framework_tests PRIVATE Threads::Threads)
    endif()
    reloco_discover_tests(jplcz_reloco_framework_tests FAULTS TEST_PREFIX "Framework.")
    # Each fault point of the library fails in one of them, or this fails.
    add_test(NAME Framework.FaultPoints COMMAND jplcz_reloco_framework_tests --only "points.*" --need-faults "fault::*")
    add_executable(jplcz_reloco_framework_samples
        tests/framework/samples.cpp tests/framework/samples_cases.cpp tests/framework/samples_faults.cpp
        tests/framework/samples_negative.cpp tests/framework/samples_process.cpp tests/framework/samples_random.cpp
        tests/framework/main.cpp)
    target_link_libraries(jplcz_reloco_framework_samples PRIVATE jplcz_reloco)
    target_compile_definitions(jplcz_reloco_framework_samples PRIVATE RELOCO_ENABLE_FAULT_INJECTION)
    jplcz_reloco_enable_warnings(jplcz_reloco_framework_samples)
    add_executable(jplcz_reloco_framework_twins
        tests/framework/twin_1.cpp tests/framework/twin_2.cpp tests/framework/main.cpp)
    target_link_libraries(jplcz_reloco_framework_twins PRIVATE jplcz_reloco)
    jplcz_reloco_enable_warnings(jplcz_reloco_framework_twins)
    add_test(NAME Framework.Samples COMMAND "${CMAKE_COMMAND}"
        "-DPROGRAM=$<TARGET_FILE:jplcz_reloco_framework_samples>"
        "-DEXPECTED=${CMAKE_CURRENT_SOURCE_DIR}/tests/framework/samples.txt"
        "-DTWINS=$<TARGET_FILE:jplcz_reloco_framework_twins>"
        "-DACTUAL=${CMAKE_CURRENT_BINARY_DIR}/framework_samples.txt"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/framework/check_samples.cmake")

    # What must not compile; and cases whose own tests have to fail, with what these have to say.
    reloco_test_must_not_compile(FILE tests/framework/no_compile.cpp LIBRARIES jplcz_reloco TEST_PREFIX "Framework.")
    reloco_test_must_not_compile(FILE tests/framework/samples_compile.cpp LIBRARIES jplcz_reloco TEST_PREFIX "Framework.")
    reloco_test_must_not_compile(FILE tests/framework/samples_compile_broken.cpp LIBRARIES jplcz_reloco
        TEST_PREFIX "Framework.")
    # Wrong on purpose, so tools that read every file of the build leave it out.
    set_target_properties(Framework_samples_compile_broken_must_not_compile PROPERTIES EXPORT_COMPILE_COMMANDS OFF)
    set_tests_properties(Framework.samples_compile.is_right PROPERTIES PASS_REGULAR_EXPRESSION "nobody refuses is_right")
    set_tests_properties(Framework.samples_compile.says_something_else PROPERTIES
        PASS_REGULAR_EXPRESSION "is refused, but nothing says 'seven dwarfs")
    set_tests_properties(Framework.samples_compile_broken PROPERTIES
        PASS_REGULAR_EXPRESSION "without any case it has to be right")

    # inflate.hpp/lz4.hpp against the reference libraries, when installed: its own optional
    # target, like the Boost adapter tests, so hosts without zlib/liblz4 still build everything else.
    find_package(ZLIB QUIET)
    find_path(JPLCZ_RELOCO_LZ4_INCLUDE_DIR NAMES lz4frame.h)
    find_library(JPLCZ_RELOCO_LZ4_LIBRARY NAMES lz4)
    if(ZLIB_FOUND OR (JPLCZ_RELOCO_LZ4_INCLUDE_DIR AND JPLCZ_RELOCO_LZ4_LIBRARY))
        add_executable(jplcz_reloco_codec_interop_tests tests/test_codec_interop.cpp)
        target_link_libraries(jplcz_reloco_codec_interop_tests PRIVATE jplcz_reloco GTest::gtest_main)
        if(ZLIB_FOUND)
            target_link_libraries(jplcz_reloco_codec_interop_tests PRIVATE ZLIB::ZLIB)
            target_compile_definitions(jplcz_reloco_codec_interop_tests PRIVATE RELOCO_TEST_HAVE_ZLIB=1)
        endif()
        if(JPLCZ_RELOCO_LZ4_INCLUDE_DIR AND JPLCZ_RELOCO_LZ4_LIBRARY)
            target_include_directories(jplcz_reloco_codec_interop_tests SYSTEM PRIVATE ${JPLCZ_RELOCO_LZ4_INCLUDE_DIR})
            target_link_libraries(jplcz_reloco_codec_interop_tests PRIVATE ${JPLCZ_RELOCO_LZ4_LIBRARY})
            target_compile_definitions(jplcz_reloco_codec_interop_tests PRIVATE RELOCO_TEST_HAVE_LZ4=1)
        endif()
        jplcz_reloco_enable_warnings(jplcz_reloco_codec_interop_tests)
        gtest_discover_tests(jplcz_reloco_codec_interop_tests)
    endif()

    # digest.hpp with each crypto library that is installed. Only these tests look for one: jplcz_reloco itself never
    # finds or links a library, which is up to the program that wants it.
    function(jplcz_reloco_add_digest_tests macro name includes libraries)
        string(TOLOWER "jplcz_reloco_digest_${macro}_tests" target)
        add_executable(${target} tests/test_digest.cpp tests/test_aead.cpp tests/test_xts.cpp tests/test_quic_packet.cpp tests/test_signature.cpp
            tests/test_quic.cpp tests/test_http3.cpp tests/test_io_quic.cpp tests/test_io_http3.cpp
            tests/test_websocket.cpp tests/test_cose.cpp tests/test_hpke.cpp
            tests/test_suit.cpp tests/test_merkle_tree.cpp tests/test_rsa.cpp tests/test_password.cpp tests/test_x509.cpp
            tests/test_cms.cpp tests/test_x509_request.cpp tests/test_x509_revocation.cpp tests/test_webauthn.cpp tests/test_snmp.cpp
            tests/test_post_quantum.cpp tests/test_lms.cpp
            tests/test_noise.cpp tests/test_ssh.cpp tests/test_ssh_client.cpp tests/test_io_ssh.cpp
            tests/test_http_parts.cpp
            tests/test_jwt.cpp tests/test_cmac.cpp tests/test_ble_security.cpp
            tests/test_one_time_password.cpp tests/test_spake2plus.cpp tests/test_lorawan.cpp)
        target_link_libraries(${target} PRIVATE jplcz_reloco GTest::gtest_main ${libraries})
        target_include_directories(${target} SYSTEM PRIVATE ${includes})
        target_compile_definitions(${target} PRIVATE RELOCO_CRYPTO_${macro}=1 "RELOCO_TEST_CRYPTO_LIBRARY=\"${name}\"")
        jplcz_reloco_enable_warnings(${target})
        gtest_discover_tests(${target} TEST_PREFIX "${macro}.")
        add_executable(${target}_coroutines tests/test_io_ssh.cpp tests/test_io_quic.cpp
            tests/test_io_http3.cpp) # what needs C++20
        target_link_libraries(${target}_coroutines PRIVATE jplcz_reloco GTest::gtest_main ${libraries})
        target_include_directories(${target}_coroutines SYSTEM PRIVATE ${includes})
        target_compile_definitions(${target}_coroutines PRIVATE RELOCO_CRYPTO_${macro}=1)
        set_target_properties(${target}_coroutines PROPERTIES
            CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
        jplcz_reloco_enable_warnings(${target}_coroutines)
        gtest_discover_tests(${target}_coroutines TEST_PREFIX "${macro}.Coroutines.")
        message(STATUS "Digest tests with ${name}")
    endfunction()
    if(WIN32)
        jplcz_reloco_add_digest_tests(CNG "Windows CNG" "" bcrypt)
    elseif(APPLE)
        jplcz_reloco_add_digest_tests(COMMONCRYPTO "CommonCrypto" "" "")
    endif()
    if(NOT CMAKE_CROSSCOMPILING)
        find_package(OpenSSL 1.1.1 QUIET COMPONENTS Crypto)
        if(TARGET OpenSSL::Crypto)
            jplcz_reloco_add_digest_tests(OPENSSL "OpenSSL" "" OpenSSL::Crypto)
        endif()
        function(jplcz_reloco_find_crypto macro name header suffixes)
            find_path(JPLCZ_RELOCO_${macro}_INCLUDE_DIR NAMES ${header} PATH_SUFFIXES ${suffixes})
            find_library(JPLCZ_RELOCO_${macro}_LIBRARY NAMES ${ARGN})
            mark_as_advanced(JPLCZ_RELOCO_${macro}_INCLUDE_DIR JPLCZ_RELOCO_${macro}_LIBRARY)
            if(JPLCZ_RELOCO_${macro}_INCLUDE_DIR AND JPLCZ_RELOCO_${macro}_LIBRARY)
                jplcz_reloco_add_digest_tests(${macro} "${name}"
                    "${JPLCZ_RELOCO_${macro}_INCLUDE_DIR}" "${JPLCZ_RELOCO_${macro}_LIBRARY}")
            endif()
        endfunction()
        jplcz_reloco_find_crypto(MBEDTLS "Mbed TLS" psa/crypto.h "" tfpsacrypto mbedcrypto)
        jplcz_reloco_find_crypto(MBEDTLS_DIRECT "Mbed TLS" mbedtls/gcm.h "" mbedcrypto) # not in Mbed TLS 4
        jplcz_reloco_find_crypto(BOTAN "Botan" botan/ffi.h "botan-3;botan-2" botan-3 botan-2)
        jplcz_reloco_find_crypto(WOLFSSL "wolfSSL" wolfssl/options.h "" wolfssl)
        jplcz_reloco_find_crypto(GCRYPT "libgcrypt" gcrypt.h "" gcrypt)

        # io/tls.hpp with the TLS libraries that are installed, talking to each other. Again only for these tests.
        find_package(OpenSSL 1.1.1 QUIET COMPONENTS SSL)
        find_path(JPLCZ_RELOCO_MBEDTLS_SSL_INCLUDE_DIR NAMES mbedtls/ssl.h)
        find_library(JPLCZ_RELOCO_MBEDTLS_SSL_LIBRARY NAMES mbedtls)
        find_library(JPLCZ_RELOCO_MBEDTLS_X509_LIBRARY NAMES mbedx509)
        mark_as_advanced(JPLCZ_RELOCO_MBEDTLS_SSL_INCLUDE_DIR JPLCZ_RELOCO_MBEDTLS_SSL_LIBRARY
            JPLCZ_RELOCO_MBEDTLS_X509_LIBRARY)
        set(JPLCZ_RELOCO_HAS_MBEDTLS_SSL OFF)
        if(JPLCZ_RELOCO_MBEDTLS_SSL_INCLUDE_DIR AND JPLCZ_RELOCO_MBEDTLS_SSL_LIBRARY
           AND JPLCZ_RELOCO_MBEDTLS_X509_LIBRARY AND JPLCZ_RELOCO_MBEDTLS_LIBRARY)
            file(STRINGS "${JPLCZ_RELOCO_MBEDTLS_SSL_INCLUDE_DIR}/mbedtls/build_info.h" version_line
                REGEX "define MBEDTLS_VERSION_NUMBER +0x")
            if(version_line MATCHES "0x([0-9A-Fa-f]+)")
                math(EXPR version "0x${CMAKE_MATCH_1}") # not in one if: that is expanded before it matches
                if(version GREATER_EQUAL 50724864) # 0x03060000
                    set(JPLCZ_RELOCO_HAS_MBEDTLS_SSL ON)
                endif()
            endif()
        endif()
        set(JPLCZ_RELOCO_HAS_BOTAN_TLS OFF) # Botan 3; the headers of 2 are elsewhere
        if(JPLCZ_RELOCO_BOTAN_LIBRARY AND EXISTS "${JPLCZ_RELOCO_BOTAN_INCLUDE_DIR}/botan/tls_session_manager_noop.h")
            set(JPLCZ_RELOCO_HAS_BOTAN_TLS ON)
        endif()
    endif()
    # On Windows also with SChannel, which is always there.
    if(WIN32 OR TARGET OpenSSL::SSL OR JPLCZ_RELOCO_HAS_MBEDTLS_SSL OR JPLCZ_RELOCO_HAS_BOTAN_TLS)
        # Mbed TLS also by its own functions, without PSA.
        set(variants 17 20)
        if(JPLCZ_RELOCO_HAS_MBEDTLS_SSL AND JPLCZ_RELOCO_MBEDTLS_DIRECT_INCLUDE_DIR)
            list(APPEND variants 17_direct)
        endif()
        foreach(variant ${variants})
            string(REPLACE "_direct" "" standard ${variant})
            set(target jplcz_reloco_io_tls_cxx${variant}_tests)
            add_executable(${target} tests/test_io_tls.cpp tests/test_io_dtls.cpp)
            target_link_libraries(${target} PRIVATE jplcz_reloco GTest::gtest_main)
            set_target_properties(${target} PROPERTIES
                CXX_STANDARD ${standard} CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
            if(MSVC)
                target_compile_options(${target} PRIVATE /bigobj) # a session of each library with each reactor
            endif()
            if(TARGET OpenSSL::SSL)
                target_link_libraries(${target} PRIVATE OpenSSL::SSL)
                target_compile_definitions(${target} PRIVATE RELOCO_TEST_TLS_OPENSSL=1)
            endif()
            if(JPLCZ_RELOCO_HAS_MBEDTLS_SSL)
                target_include_directories(${target} SYSTEM PRIVATE ${JPLCZ_RELOCO_MBEDTLS_SSL_INCLUDE_DIR})
                target_link_libraries(${target} PRIVATE ${JPLCZ_RELOCO_MBEDTLS_SSL_LIBRARY}
                    ${JPLCZ_RELOCO_MBEDTLS_X509_LIBRARY} ${JPLCZ_RELOCO_MBEDTLS_LIBRARY})
                target_compile_definitions(${target} PRIVATE RELOCO_TEST_TLS_MBEDTLS=1)
                if(NOT variant STREQUAL standard)
                    target_compile_definitions(${target} PRIVATE RELOCO_CRYPTO_MBEDTLS_DIRECT=1)
                endif()
            endif()
            if(standard EQUAL 20 AND JPLCZ_RELOCO_HAS_BOTAN_TLS)
                target_include_directories(${target} SYSTEM PRIVATE ${JPLCZ_RELOCO_BOTAN_INCLUDE_DIR})
                target_link_libraries(${target} PRIVATE ${JPLCZ_RELOCO_BOTAN_LIBRARY})
                target_compile_definitions(${target} PRIVATE RELOCO_TEST_TLS_BOTAN=1)
            endif()
            if(WIN32)
                target_link_libraries(${target} PRIVATE secur32 crypt32 bcrypt)
                target_compile_definitions(${target} PRIVATE RELOCO_TEST_TLS_SCHANNEL=1)
            endif()
            if(APPLE)
                target_link_libraries(${target} PRIVATE "-framework Security" "-framework CoreFoundation")
            endif()
            jplcz_reloco_enable_warnings(${target})
            gtest_discover_tests(${target} TEST_PREFIX "Cxx${variant}.")
        endforeach()
    endif()

    # quic.hpp against the QUIC of OpenSSL.
    if(UNIX AND TARGET OpenSSL::SSL AND OPENSSL_VERSION VERSION_GREATER_EQUAL 3.5)
        add_executable(jplcz_reloco_quic_openssl_tests tests/test_quic_openssl.cpp)
        target_link_libraries(jplcz_reloco_quic_openssl_tests PRIVATE jplcz_reloco GTest::gtest_main OpenSSL::SSL)
        target_compile_definitions(jplcz_reloco_quic_openssl_tests PRIVATE RELOCO_CRYPTO_OPENSSL=1)
        jplcz_reloco_enable_warnings(jplcz_reloco_quic_openssl_tests)
        gtest_discover_tests(jplcz_reloco_quic_openssl_tests)
    endif()

    # What is there only with RELOCO_ENABLE_FLOAT: the macro must be the same in every translation unit, so it gets its
    # own executable.
    add_executable(jplcz_reloco_float_tests
        tests/test_json_float.cpp
        tests/test_fft.cpp
        tests/test_filter.cpp
        tests/test_kalman.cpp
        tests/test_quaternion.cpp
        tests/test_random.cpp
        tests/test_type_id.cpp
        tests/test_wasm.cpp
        tests/test_wasm_state.cpp
    )
    target_link_libraries(jplcz_reloco_float_tests PRIVATE jplcz_reloco GTest::gtest_main)
    target_compile_definitions(jplcz_reloco_float_tests PRIVATE RELOCO_ENABLE_FLOAT)
    jplcz_reloco_enable_warnings(jplcz_reloco_float_tests)
    gtest_discover_tests(jplcz_reloco_float_tests TEST_PREFIX "Float.")

    add_executable(jplcz_reloco_value_ref_tests tests/test_value_ref.cpp)
    target_link_libraries(jplcz_reloco_value_ref_tests PRIVATE
        jplcz_reloco GTest::gtest_main)
    jplcz_reloco_enable_warnings(jplcz_reloco_value_ref_tests)
    gtest_discover_tests(jplcz_reloco_value_ref_tests
        TEST_PREFIX "ValueRef.")

    add_executable(jplcz_reloco_checked_value_tests tests/test_checked_value.cpp)
    target_link_libraries(jplcz_reloco_checked_value_tests PRIVATE
        jplcz_reloco GTest::gtest_main)
    jplcz_reloco_enable_warnings(jplcz_reloco_checked_value_tests)
    gtest_discover_tests(jplcz_reloco_checked_value_tests
        TEST_PREFIX "CheckedValue.")

    # Coroutines need C++20; own target so the main suite stays C++17.
    add_executable(jplcz_reloco_coroutine_tests tests/test_coroutine.cpp)
    target_link_libraries(jplcz_reloco_coroutine_tests PRIVATE
        jplcz_reloco GTest::gtest_main)
    jplcz_reloco_enable_warnings(jplcz_reloco_coroutine_tests)
    set_target_properties(jplcz_reloco_coroutine_tests PROPERTIES
        CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
    gtest_discover_tests(jplcz_reloco_coroutine_tests TEST_PREFIX "Coroutine.")

    add_executable(jplcz_reloco_io_coroutine_tests
        tests/test_io_coroutine.cpp
        tests/test_io_async_fd.cpp
        tests/test_io_structured.cpp
        tests/test_io_uring.cpp
        tests/test_io_iocp.cpp
        tests/test_io_channel.cpp
        tests/test_io_buffered.cpp
        tests/test_io_dns.cpp
        tests/test_mqtt.cpp
        tests/test_network_sim.cpp
        tests/test_io_field.cpp
        tests/test_retry.cpp
        tests/test_io_sockets.cpp
        tests/test_io_copy.cpp
        tests/test_io_interval.cpp
        tests/test_io_server.cpp
        tests/test_io_tracer.cpp
        tests/test_io_stream.cpp
        tests/test_io_unix_sockets.cpp
        tests/test_io_file.cpp
        tests/test_io_http.cpp
        tests/test_io_http_client.cpp
        tests/test_io_http_server.cpp
        tests/test_io_http_files.cpp
        tests/test_io_dbus.cpp
        tests/test_io_sftp.cpp
        tests/test_io_http2.cpp
        tests/test_io_http3.cpp
        tests/test_io_quic.cpp
        tests/test_sse.cpp
        tests/test_smtp.cpp
        tests/test_io_blocking.cpp
        tests/test_io_child.cpp
        tests/test_io_file_watch.cpp
        tests/test_io_uring_stream.cpp)
    target_link_libraries(jplcz_reloco_io_coroutine_tests PRIVATE
        jplcz_reloco GTest::gtest_main)
    jplcz_reloco_enable_warnings(jplcz_reloco_io_coroutine_tests)
    set_target_properties(jplcz_reloco_io_coroutine_tests PROPERTIES
        CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
    gtest_discover_tests(jplcz_reloco_io_coroutine_tests TEST_PREFIX "IoCoroutine.")

    # model.hpp: reloco's lock-free types in every order of their threads. RELOCO_MODEL_CHECK replaces the atomics and
    # locks of the whole program, so these tests are one of their own.
    add_executable(jplcz_reloco_model_tests tests/test_model.cpp)
    target_link_libraries(jplcz_reloco_model_tests PRIVATE jplcz_reloco GTest::gtest_main)
    target_compile_definitions(jplcz_reloco_model_tests PRIVATE RELOCO_MODEL_CHECK)
    jplcz_reloco_enable_warnings(jplcz_reloco_model_tests)
    set_target_properties(jplcz_reloco_model_tests PROPERTIES
        CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
    gtest_discover_tests(jplcz_reloco_model_tests)

    # Bounds-proven kernel framework (C++20+). The same sources are built at each RELOCO_KERNEL_CHECKS level, so the
    # unchecked (level 0) path is proven to behave identically to the checked one.
    foreach(KERNEL_CHECKS_LEVEL 0 1)
        set(KERNEL_TESTS_TARGET jplcz_reloco_kernel_tests_checks${KERNEL_CHECKS_LEVEL})
        add_executable(${KERNEL_TESTS_TARGET}
            tests/kernel/test_index.cpp
            tests/kernel/test_view.cpp
            tests/kernel/test_view_fault.cpp
            tests/kernel/test_bind.cpp
            tests/kernel/test_bind_fault.cpp
            tests/kernel/test_project.cpp
            tests/kernel/test_project_more.cpp
            tests/kernel/test_algo.cpp
            tests/kernel/test_example_kernels.cpp)
        target_link_libraries(${KERNEL_TESTS_TARGET} PRIVATE
            jplcz_reloco GTest::gtest_main)
        jplcz_reloco_enable_warnings(${KERNEL_TESTS_TARGET})
        target_compile_definitions(${KERNEL_TESTS_TARGET} PRIVATE
            RELOCO_KERNEL_CHECKS=${KERNEL_CHECKS_LEVEL})
        set_target_properties(${KERNEL_TESTS_TARGET} PROPERTIES
            CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
        gtest_discover_tests(${KERNEL_TESTS_TARGET}
            TEST_PREFIX "KernelChecks${KERNEL_CHECKS_LEVEL}.")
    endforeach()

    # Codegen contract of the kernel framework (docs/kernel/benchmarks.md): the bound loop must compile like the
    # hand-written unchecked one.
    # The checker is a POSIX shell script, so it is not registered on Windows.
    if(NOT WIN32)
        add_test(NAME KernelCodegen
            COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/scripts/check-kernel-codegen.sh)
        set_tests_properties(KernelCodegen PROPERTIES SKIP_RETURN_CODE 77)
    endif()

    # RELOCO_IMPLICIT_TYPEID is defined only for this translation unit (see
    # that file), so it never affects type_id::name() anywhere else in the
    # suite.
    # tests/test_type_id.cpp again with RELOCO_TYPE_ID_BY_NAME=1 (the Windows
    # default, opt-in elsewhere): registered names as type identity.
    add_executable(jplcz_reloco_type_id_by_name_tests tests/test_type_id.cpp)
    target_link_libraries(jplcz_reloco_type_id_by_name_tests PRIVATE jplcz_reloco GTest::gtest_main)
    target_compile_definitions(jplcz_reloco_type_id_by_name_tests PRIVATE RELOCO_TYPE_ID_BY_NAME=1)
    jplcz_reloco_enable_warnings(jplcz_reloco_type_id_by_name_tests)
    gtest_discover_tests(jplcz_reloco_type_id_by_name_tests TEST_PREFIX "ByName.")

    add_executable(jplcz_reloco_implicit_typeid_tests tests/test_type_id_implicit_typeid.cpp)
    target_link_libraries(jplcz_reloco_implicit_typeid_tests PRIVATE
        jplcz_reloco GTest::gtest_main)
    jplcz_reloco_enable_warnings(jplcz_reloco_implicit_typeid_tests)
    gtest_discover_tests(jplcz_reloco_implicit_typeid_tests
        TEST_PREFIX "ImplicitTypeId.")

    # tests/test_tls_provider_models.cpp is compiled once per
    # RELOCO_TLS_MODEL, each forced via its own -DRELOCO_TLS_MODEL=...
    # define, so every tls_provider<T, Tag> backend is actually exercised
    # rather than just whichever one the host/default happens to select.
    # The test file itself names its gtest suite after RELOCO_TLS_MODEL
    # (TlsProviderModelTest_ThreadLocal/_Single/_Pthread), so no
    # TEST_PREFIX is needed here to keep the three binaries' cases apart.
    add_executable(jplcz_reloco_tls_thread_local_tests tests/test_tls_provider_models.cpp)
    target_link_libraries(jplcz_reloco_tls_thread_local_tests PRIVATE
        jplcz_reloco GTest::gtest_main)
    target_compile_definitions(jplcz_reloco_tls_thread_local_tests PRIVATE
        RELOCO_TLS_MODEL=RELOCO_TLS_MODEL_THREAD_LOCAL)
    jplcz_reloco_enable_warnings(jplcz_reloco_tls_thread_local_tests)
    gtest_discover_tests(jplcz_reloco_tls_thread_local_tests)

    add_executable(jplcz_reloco_tls_single_tests tests/test_tls_provider_models.cpp)
    target_link_libraries(jplcz_reloco_tls_single_tests PRIVATE
        jplcz_reloco GTest::gtest_main)
    target_compile_definitions(jplcz_reloco_tls_single_tests PRIVATE
        RELOCO_TLS_MODEL=RELOCO_TLS_MODEL_SINGLE)
    jplcz_reloco_enable_warnings(jplcz_reloco_tls_single_tests)
    gtest_discover_tests(jplcz_reloco_tls_single_tests)

    # tests/test_per_cpu_slot.cpp, once per hosted RELOCO_PER_CPU_MODEL (the _OS model has no hosted implementation).
    add_executable(jplcz_reloco_per_cpu_single_tests tests/test_per_cpu_slot.cpp)
    target_link_libraries(jplcz_reloco_per_cpu_single_tests PRIVATE jplcz_reloco GTest::gtest_main)
    target_compile_definitions(jplcz_reloco_per_cpu_single_tests PRIVATE
        RELOCO_PER_CPU_MODEL=RELOCO_PER_CPU_MODEL_SINGLE)
    jplcz_reloco_enable_warnings(jplcz_reloco_per_cpu_single_tests)
    gtest_discover_tests(jplcz_reloco_per_cpu_single_tests TEST_PREFIX "PerCpuSingle.")

    add_executable(jplcz_reloco_per_cpu_thread_local_tests tests/test_per_cpu_slot.cpp)
    target_link_libraries(jplcz_reloco_per_cpu_thread_local_tests PRIVATE jplcz_reloco GTest::gtest_main)
    target_compile_definitions(jplcz_reloco_per_cpu_thread_local_tests PRIVATE
        RELOCO_PER_CPU_MODEL=RELOCO_PER_CPU_MODEL_THREAD_LOCAL)
    jplcz_reloco_enable_warnings(jplcz_reloco_per_cpu_thread_local_tests)
    gtest_discover_tests(jplcz_reloco_per_cpu_thread_local_tests TEST_PREFIX "PerCpuThreadLocal.")

    # RELOCO_TLS_MODEL_PTHREAD needs <pthread.h>; only build/register this
    # target on hosts that actually have it (matching
    # RELOCO_THREAD_BACKEND_PTHREAD's own RELOCO_HAS_INCLUDE(<pthread.h>)
    # auto-detection, just performed at CMake-configure time instead of
    # preprocessor time since a dedicated target needs to exist -- or
    # not -- before compilation).
    if(JPLCZ_RELOCO_HAVE_PTHREAD_H)
        add_executable(jplcz_reloco_tls_pthread_tests tests/test_tls_provider_models.cpp)
        target_link_libraries(jplcz_reloco_tls_pthread_tests PRIVATE
            jplcz_reloco GTest::gtest_main)
        if(Threads_FOUND)
            target_link_libraries(jplcz_reloco_tls_pthread_tests PRIVATE Threads::Threads)
        endif()
        target_compile_definitions(jplcz_reloco_tls_pthread_tests PRIVATE
            RELOCO_TLS_MODEL=RELOCO_TLS_MODEL_PTHREAD)
        jplcz_reloco_enable_warnings(jplcz_reloco_tls_pthread_tests)
        gtest_discover_tests(jplcz_reloco_tls_pthread_tests)
    endif()

    # tests/test_fault_injection_backends.cpp is likewise compiled once per
    # RELOCO_TLS_MODEL: fault_injection.hpp itself auto-selects between its
    # two internal designs (single shared TLS slot vs. one slot per Tag)
    # based on RELOCO_TLS_MODEL (see fault_injection.hpp's own file-level
    # docs), so each backend needs its own binary to actually exercise the
    # design it selects, matching the jplcz_reloco_tls_*_tests targets
    # above. The test file names its gtest suite after RELOCO_TLS_MODEL
    # (FaultInjectionModelTest_ThreadLocal/_Single/_Pthread), so no
    # TEST_PREFIX is needed here either.
    add_executable(jplcz_reloco_fault_injection_thread_local_tests tests/test_fault_injection_backends.cpp)
    target_link_libraries(jplcz_reloco_fault_injection_thread_local_tests PRIVATE
        jplcz_reloco GTest::gtest_main)
    target_compile_definitions(jplcz_reloco_fault_injection_thread_local_tests PRIVATE
        RELOCO_TLS_MODEL=RELOCO_TLS_MODEL_THREAD_LOCAL)
    jplcz_reloco_enable_warnings(jplcz_reloco_fault_injection_thread_local_tests)
    gtest_discover_tests(jplcz_reloco_fault_injection_thread_local_tests)

    add_executable(jplcz_reloco_fault_injection_single_tests tests/test_fault_injection_backends.cpp)
    target_link_libraries(jplcz_reloco_fault_injection_single_tests PRIVATE
        jplcz_reloco GTest::gtest_main)
    target_compile_definitions(jplcz_reloco_fault_injection_single_tests PRIVATE
        RELOCO_TLS_MODEL=RELOCO_TLS_MODEL_SINGLE)
    jplcz_reloco_enable_warnings(jplcz_reloco_fault_injection_single_tests)
    gtest_discover_tests(jplcz_reloco_fault_injection_single_tests)

    if(JPLCZ_RELOCO_HAVE_PTHREAD_H)
        add_executable(jplcz_reloco_fault_injection_pthread_tests tests/test_fault_injection_backends.cpp)
        target_link_libraries(jplcz_reloco_fault_injection_pthread_tests PRIVATE
            jplcz_reloco GTest::gtest_main)
        if(Threads_FOUND)
            target_link_libraries(jplcz_reloco_fault_injection_pthread_tests PRIVATE Threads::Threads)
        endif()
        target_compile_definitions(jplcz_reloco_fault_injection_pthread_tests PRIVATE
            RELOCO_TLS_MODEL=RELOCO_TLS_MODEL_PTHREAD)
        jplcz_reloco_enable_warnings(jplcz_reloco_fault_injection_pthread_tests)
        gtest_discover_tests(jplcz_reloco_fault_injection_pthread_tests)
    endif()

    # tests/slot_ownership/: RELOCO_TLS_DECLARE/RELOCO_TLS_DEFINE and
    # RELOCO_PER_CPU_DECLARE/RELOCO_PER_CPU_DEFINE, with owner.cpp owning the
    # slots and test_slot_ownership.cpp only seeing their declarations --
    # once per RELOCO_TLS_MODEL (each expands to different instantiations),
    # plus once under RELOCO_SHARED with owner.cpp as the RELOCO_SHARED_BUILD
    # unit (providing reloco_compile.hpp's RELOCO_API bodies, park.ipp's parker among them). The test
    # file names its gtest suite after the model and configuration.
    function(add_jplcz_reloco_slot_ownership_test NAME TLS_MODEL PER_CPU_MODEL)
        add_executable(${NAME}
            tests/slot_ownership/owner.cpp
            tests/slot_ownership/test_slot_ownership.cpp)
        target_link_libraries(${NAME} PRIVATE jplcz_reloco GTest::gtest_main)
        if(Threads_FOUND)
            target_link_libraries(${NAME} PRIVATE Threads::Threads)
        endif()
        target_compile_definitions(${NAME} PRIVATE
            RELOCO_TLS_MODEL=${TLS_MODEL} RELOCO_PER_CPU_MODEL=${PER_CPU_MODEL} ${ARGN})
        jplcz_reloco_enable_warnings(${NAME})
        gtest_discover_tests(${NAME})
    endfunction()

    add_jplcz_reloco_slot_ownership_test(jplcz_reloco_slot_ownership_thread_local_tests
        RELOCO_TLS_MODEL_THREAD_LOCAL RELOCO_PER_CPU_MODEL_THREAD_LOCAL)
    add_jplcz_reloco_slot_ownership_test(jplcz_reloco_slot_ownership_single_tests
        RELOCO_TLS_MODEL_SINGLE RELOCO_PER_CPU_MODEL_SINGLE)
    # Not on Windows: a dllimport reference needs a real DLL, which tests/shared_objects/ has.
    if(NOT WIN32)
        add_jplcz_reloco_slot_ownership_test(jplcz_reloco_slot_ownership_shared_tests
            RELOCO_TLS_MODEL_THREAD_LOCAL RELOCO_PER_CPU_MODEL_THREAD_LOCAL RELOCO_SHARED)
    endif()
    if(JPLCZ_RELOCO_HAVE_PTHREAD_H)
        add_jplcz_reloco_slot_ownership_test(jplcz_reloco_slot_ownership_pthread_tests
            RELOCO_TLS_MODEL_PTHREAD RELOCO_PER_CPU_MODEL_SINGLE)
    endif()

    # tests/shared_objects/: real shared libraries (DLLs on Windows). A core
    # library (the RELOCO_SHARED_BUILD unit, owner of reloco's own state and
    # of every *_DECLARE_API slot in so_slots.hpp) plus two plugin libraries
    # and the test program, all RELOCO_SHARED consumers built with hidden
    # visibility, so any state that splits per module fails a test. Once per
    # TLS model that has threads.
    if(NOT CMAKE_SYSTEM_NAME STREQUAL "Generic") # bare-metal toolchains have no shared libraries
        function(add_jplcz_reloco_shared_objects_test SUFFIX TLS_MODEL PER_CPU_MODEL)
            set(defs RELOCO_SHARED RELOCO_ENABLE_FAULT_INJECTION RELOCO_ENABLE_ABI_CHECK=1
                RELOCO_TLS_MODEL=${TLS_MODEL} RELOCO_PER_CPU_MODEL=${PER_CPU_MODEL} ${ARGN})
            set(core jplcz_reloco_so_core_${SUFFIX})
            add_library(${core} SHARED tests/shared_objects/core.cpp)
            target_link_libraries(${core} PUBLIC jplcz_reloco)
            if(Threads_FOUND)
                target_link_libraries(${core} PUBLIC Threads::Threads)
            endif()
            target_compile_definitions(${core} PUBLIC ${defs} PRIVATE RELOCO_SHARED_BUILD)
            set_target_properties(${core} PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
            jplcz_reloco_enable_warnings(${core})
            foreach(plugin a b)
                set(target jplcz_reloco_so_plugin_${plugin}_${SUFFIX})
                add_library(${target} SHARED tests/shared_objects/plugin.cpp)
                target_link_libraries(${target} PRIVATE ${core})
                target_compile_definitions(${target} PRIVATE SO_TEST_PLUGIN=${plugin})
                set_target_properties(${target} PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
                jplcz_reloco_enable_warnings(${target})
            endforeach()
            set(test jplcz_reloco_shared_objects_${SUFFIX}_tests)
            add_executable(${test} tests/shared_objects/test_shared_objects.cpp)
            target_link_libraries(${test} PRIVATE ${core} jplcz_reloco_so_plugin_a_${SUFFIX}
                jplcz_reloco_so_plugin_b_${SUFFIX} GTest::gtest_main)
            set_target_properties(${test} PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
            jplcz_reloco_enable_warnings(${test})
            gtest_discover_tests(${test})
        endfunction()

        add_jplcz_reloco_shared_objects_test(thread_local
            RELOCO_TLS_MODEL_THREAD_LOCAL RELOCO_PER_CPU_MODEL_THREAD_LOCAL)
        # RELOCO_TYPE_ID_BY_NAME (the Windows default): module-local copies of
        # a registered type share one type_id.
        add_jplcz_reloco_shared_objects_test(by_name
            RELOCO_TLS_MODEL_THREAD_LOCAL RELOCO_PER_CPU_MODEL_THREAD_LOCAL RELOCO_TYPE_ID_BY_NAME=1)

        # detail/abi_check.hpp: a consumer built with another
        # RELOCO_SSO_STRING_CAPACITY than the core library must fail to link,
        # naming the setting. Built only by the test, never by `all`.
        add_executable(jplcz_reloco_abi_mismatch_probe EXCLUDE_FROM_ALL tests/shared_objects/abi_mismatch.cpp)
        target_link_libraries(jplcz_reloco_abi_mismatch_probe PRIVATE jplcz_reloco_so_core_thread_local)
        target_compile_definitions(jplcz_reloco_abi_mismatch_probe PRIVATE RELOCO_SSO_STRING_CAPACITY=23)
        add_test(NAME jplcz_reloco_abi_mismatch_fails_to_link
            COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target jplcz_reloco_abi_mismatch_probe
                --config $<CONFIG>)
        set_tests_properties(jplcz_reloco_abi_mismatch_fails_to_link PROPERTIES
            PASS_REGULAR_EXPRESSION "reloco_abi_sso_string_capacity_23")
        if(JPLCZ_RELOCO_HAVE_PTHREAD_H)
            add_jplcz_reloco_shared_objects_test(pthread
                RELOCO_TLS_MODEL_PTHREAD RELOCO_PER_CPU_MODEL_SINGLE)
        endif()
    endif()

    # tests/plugins: modules that plugin_directory.hpp loads; two versions of one of them, in two directories.
    if((UNIX OR WIN32) AND NOT CMAKE_SYSTEM_NAME STREQUAL "Generic")
        enable_language(C)
        set(JPLCZ_RELOCO_PLUGIN_TEST_DIR ${CMAKE_CURRENT_BINARY_DIR}/plugin_tests)
        function(add_jplcz_reloco_test_plugin TARGET NAME DIRECTORY SOURCE)
            add_library(${TARGET} MODULE ${SOURCE})
            target_include_directories(${TARGET} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
            # The $<1:> keeps generators with several configurations from adding a directory of their own.
            set_target_properties(${TARGET} PROPERTIES PREFIX "" OUTPUT_NAME ${NAME} DEBUG_POSTFIX ""
                LIBRARY_OUTPUT_DIRECTORY $<1:${JPLCZ_RELOCO_PLUGIN_TEST_DIR}/${DIRECTORY}>
                C_VISIBILITY_PRESET hidden CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
            if(APPLE)
                set_target_properties(${TARGET} PROPERTIES SUFFIX ".dylib")
            endif()
        endfunction()
        add_jplcz_reloco_test_plugin(jplcz_reloco_plugin_tone tone new tests/plugins/tone.c)
        add_jplcz_reloco_test_plugin(jplcz_reloco_plugin_none not_a_plugin new tests/plugins/not_a_plugin.c)
        foreach(version old:1.0.0 new:2.1.0)
            string(REPLACE ":" ";" version ${version})
            list(GET version 0 directory)
            list(GET version 1 number)
            set(plugin jplcz_reloco_plugin_greeter_${directory})
            add_jplcz_reloco_test_plugin(${plugin} greeter ${directory} tests/plugins/greeter.cpp)
            target_link_libraries(${plugin} PRIVATE jplcz_reloco)
            target_compile_definitions(${plugin} PRIVATE PLUGIN_TEST_VERSION="${number}")
            jplcz_reloco_enable_warnings(${plugin})
        endforeach()
        add_executable(jplcz_reloco_plugin_directory_tests tests/test_plugin_directory.cpp)
        target_link_libraries(jplcz_reloco_plugin_directory_tests PRIVATE jplcz_reloco GTest::gtest_main
            ${CMAKE_DL_LIBS})
        target_compile_definitions(jplcz_reloco_plugin_directory_tests PRIVATE
            PLUGIN_TEST_DIRECTORY="${JPLCZ_RELOCO_PLUGIN_TEST_DIR}")
        jplcz_reloco_enable_warnings(jplcz_reloco_plugin_directory_tests)
        add_dependencies(jplcz_reloco_plugin_directory_tests jplcz_reloco_plugin_tone jplcz_reloco_plugin_none
            jplcz_reloco_plugin_greeter_old jplcz_reloco_plugin_greeter_new)
        gtest_discover_tests(jplcz_reloco_plugin_directory_tests)
    endif()

    # boost_intrusive_adapter.hpp itself has no hard Boost dependency (see
    # its own file docs), but exercising it against a real
    # `boost::intrusive::list`/`set` needs Boost actually present -- kept
    # as its own optional target, exactly like demos/CMakeLists.txt's own
    # `intrusive_iteration_demo`, rather than pulling every other test
    # down with it on hosts without Boost installed.
    find_package(Boost 1.77 CONFIG QUIET)
    if(Boost_FOUND)
        add_executable(jplcz_reloco_boost_intrusive_adapter_tests tests/test_boost_intrusive_adapter.cpp)
        target_link_libraries(jplcz_reloco_boost_intrusive_adapter_tests PRIVATE
            jplcz_reloco Boost::boost GTest::gtest_main)
        jplcz_reloco_enable_warnings(jplcz_reloco_boost_intrusive_adapter_tests)
        gtest_discover_tests(jplcz_reloco_boost_intrusive_adapter_tests)

        # boost_intrusive_safe_*_hook.hpp: same optional-Boost gating,
        # its own binary since several cases are EXPECT_DEATH tests
        # (gtest re-execs the binary per death-test case).
        add_executable(jplcz_reloco_boost_intrusive_safety_tests tests/test_boost_intrusive_safety.cpp)
        target_link_libraries(jplcz_reloco_boost_intrusive_safety_tests PRIVATE
            jplcz_reloco Boost::boost GTest::gtest_main)
        jplcz_reloco_enable_warnings(jplcz_reloco_boost_intrusive_safety_tests)
        gtest_discover_tests(jplcz_reloco_boost_intrusive_safety_tests)

        # boost_intrusive_safe_list.hpp etc.: container-level overlay
        # classes (as opposed to the node-level safe_*_hook family
        # above), one binary per container family to mirror the hook
        # headers' own per-family test split.
        add_executable(jplcz_reloco_boost_intrusive_safe_list_tests tests/test_boost_intrusive_safe_list.cpp)
        target_link_libraries(jplcz_reloco_boost_intrusive_safe_list_tests PRIVATE
            jplcz_reloco Boost::boost GTest::gtest_main)
        jplcz_reloco_enable_warnings(jplcz_reloco_boost_intrusive_safe_list_tests)
        gtest_discover_tests(jplcz_reloco_boost_intrusive_safe_list_tests)

        # boost_intrusive_safe_interval_list.hpp: address-sorted interval
        # list overlay (find_containing/find_overlap/find_gap/
        # insert_sorted/merge_adjacent), built on safe_list above.
        add_executable(jplcz_reloco_boost_intrusive_safe_interval_list_tests
            tests/test_boost_intrusive_safe_interval_list.cpp)
        target_link_libraries(jplcz_reloco_boost_intrusive_safe_interval_list_tests PRIVATE
            jplcz_reloco Boost::boost GTest::gtest_main)
        jplcz_reloco_enable_warnings(jplcz_reloco_boost_intrusive_safe_interval_list_tests)
        gtest_discover_tests(jplcz_reloco_boost_intrusive_safe_interval_list_tests)

        # boost_intrusive_safe_interval_bs_set.hpp /
        # boost_intrusive_safe_interval_avl_set.hpp: same address-sorted
        # interval API as safe_interval_list above, but built on
        # boost::intrusive::bs_set/avl_set for O(log n)
        # find_containing()/insert_sorted()/try_resize() repositioning.
        add_executable(jplcz_reloco_boost_intrusive_safe_interval_bs_set_tests
            tests/test_boost_intrusive_safe_interval_bs_set.cpp)
        target_link_libraries(jplcz_reloco_boost_intrusive_safe_interval_bs_set_tests PRIVATE
            jplcz_reloco Boost::boost GTest::gtest_main)
        jplcz_reloco_enable_warnings(jplcz_reloco_boost_intrusive_safe_interval_bs_set_tests)
        gtest_discover_tests(jplcz_reloco_boost_intrusive_safe_interval_bs_set_tests)

        add_executable(jplcz_reloco_boost_intrusive_safe_interval_avl_set_tests
            tests/test_boost_intrusive_safe_interval_avl_set.cpp)
        target_link_libraries(jplcz_reloco_boost_intrusive_safe_interval_avl_set_tests PRIVATE
            jplcz_reloco Boost::boost GTest::gtest_main)
        jplcz_reloco_enable_warnings(jplcz_reloco_boost_intrusive_safe_interval_avl_set_tests)
        gtest_discover_tests(jplcz_reloco_boost_intrusive_safe_interval_avl_set_tests)
    endif()

    # GCC 14+ reports -Wnull-dereference false positives inside third-party
    # GoogleTest/Boost.Intrusive headers once they are inlined into a test
    # body. The library headers themselves keep the warning (header checks).
    # The override interface target is linked after jplcz_reloco_warnings so
    # its -Wno-null-dereference comes later on the command line and wins.
    if(JPLCZ_RELOCO_ENABLE_STRICT_WARNINGS AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        add_library(jplcz_reloco_test_warning_overrides INTERFACE)
        target_compile_options(jplcz_reloco_test_warning_overrides INTERFACE -Wno-null-dereference)
        get_directory_property(_reloco_all_targets BUILDSYSTEM_TARGETS)
        foreach(_reloco_target IN LISTS _reloco_all_targets)
            if(_reloco_target MATCHES "_tests$")
                target_link_libraries(${_reloco_target} PRIVATE jplcz_reloco_test_warning_overrides)
            endif()
        endforeach()
    endif()
endif()

if(JPLCZ_RELOCO_BUILD_DEMOS)
    include(CheckIncludeFileCXX)
    check_include_file_cxx("pthread.h" JPLCZ_RELOCO_HAVE_PTHREAD_H)
    if(JPLCZ_RELOCO_HAVE_PTHREAD_H)
        find_package(Threads QUIET)
    endif()

    add_subdirectory(demos)
endif()

if(JPLCZ_RELOCO_BUILD_FUZZERS)
    enable_testing()
    add_subdirectory(fuzz)
endif()

if(JPLCZ_RELOCO_INSTALL)
    # GNUInstallDirs was already include()d unconditionally near the
    # JPLCZ_RELOCO_INSTALL_*DIR option() block above; this second
    # include() is harmless (idempotent) and kept so this block remains
    # self-contained if ever reordered.
    include(GNUInstallDirs)
    include(CMakePackageConfigHelpers)

    if(NOT JPLCZ_RELOCO_INSTALL_HEADERS_ONLY)
        install(
            TARGETS jplcz_reloco jplcz_reloco_shared jplcz_reloco_shared_export
            EXPORT jplcz_relocoTargets
            INCLUDES DESTINATION "${JPLCZ_RELOCO_INSTALL_INCLUDEDIR}"
        )
    endif()

    install(
        DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/include/"
        DESTINATION "${JPLCZ_RELOCO_INSTALL_INCLUDEDIR}"
        COMPONENT Development
    )

    # Installed after (never before) the plain include/ tree above so its
    # contents -- always just the *.template.hpp scaffolds under
    # detail/porting/ -- exist first; this only ever adds the real,
    # non-template files a JPLCZ_RELOCO_PORTING_HEADERS build staged
    # alongside them, never replaces anything.
    if(JPLCZ_RELOCO_PORTING_HEADERS)
        install(
            DIRECTORY "${JPLCZ_RELOCO_PORTING_DEST_DIR}/"
            DESTINATION "${JPLCZ_RELOCO_INSTALL_INCLUDEDIR}/reloco/detail/porting"
            COMPONENT Development
        )
    endif()

    if(NOT JPLCZ_RELOCO_INSTALL_HEADERS_ONLY)
        install(
            FILES
                "${CMAKE_CURRENT_SOURCE_DIR}/README.md"
                "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE"
            DESTINATION "${JPLCZ_RELOCO_INSTALL_DOCDIR}"
            COMPONENT Documentation
        )

        install(
            DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/docs/"
            DESTINATION "${JPLCZ_RELOCO_INSTALL_DOCDIR}/docs"
            COMPONENT Documentation
        )
    endif()

    if(NOT JPLCZ_RELOCO_INSTALL_HEADERS_ONLY)
        configure_package_config_file(
            "${CMAKE_CURRENT_SOURCE_DIR}/cmake/jplcz_relocoConfig.cmake.in"
            "${CMAKE_CURRENT_BINARY_DIR}/jplcz_relocoConfig.cmake"
            INSTALL_DESTINATION "${JPLCZ_RELOCO_INSTALL_CMAKEDIR}"
            NO_SET_AND_CHECK_MACRO
            NO_CHECK_REQUIRED_COMPONENTS_MACRO
        )

        # Header-only INTERFACE library: the package config is architecture
        # independent (no compiled binaries to match ABI/bitness against), so
        # skip the platform check and install under share/, not lib/.
        write_basic_package_version_file(
            "${CMAKE_CURRENT_BINARY_DIR}/jplcz_relocoConfigVersion.cmake"
            VERSION "${PROJECT_VERSION}"
            COMPATIBILITY SameMajorVersion
            ARCH_INDEPENDENT
        )

        install(
            EXPORT jplcz_relocoTargets
            FILE jplcz_relocoTargets.cmake
            NAMESPACE jplcz_reloco::
            DESTINATION "${JPLCZ_RELOCO_INSTALL_CMAKEDIR}"
            COMPONENT Development
        )

        install(
            FILES
                "${CMAKE_CURRENT_BINARY_DIR}/jplcz_relocoConfig.cmake"
                "${CMAKE_CURRENT_BINARY_DIR}/jplcz_relocoConfigVersion.cmake"
                "${CMAKE_CURRENT_SOURCE_DIR}/cmake/RelocoTest.cmake"
                "${CMAKE_CURRENT_SOURCE_DIR}/cmake/RelocoTestCompile.cmake"
                "${CMAKE_CURRENT_SOURCE_DIR}/cmake/RelocoTestDiscover.cmake"
            DESTINATION "${JPLCZ_RELOCO_INSTALL_CMAKEDIR}"
            COMPONENT Development
        )
    endif()
endif()

if(JPLCZ_RELOCO_IS_TOP_LEVEL AND JPLCZ_RELOCO_INSTALL)
    set(CPACK_PACKAGE_NAME "jplcz-reloco")
    set(CPACK_PACKAGE_VENDOR "Jaroslaw Pelczar")
    set(CPACK_PACKAGE_CONTACT "Jaroslaw Pelczar <jarek@jpelczar.com>")
    set(CPACK_PACKAGE_DESCRIPTION_SUMMARY
        "Header-only, allocation-free hardened containers and lifetime-safety primitives")
    set(CPACK_PACKAGE_HOMEPAGE_URL "https://github.com/jplcz/reloco")
    set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
    set(CPACK_PACKAGE_VERSION_MAJOR "${PROJECT_VERSION_MAJOR}")
    set(CPACK_PACKAGE_VERSION_MINOR "${PROJECT_VERSION_MINOR}")
    set(CPACK_PACKAGE_VERSION_PATCH "${PROJECT_VERSION_PATCH}")
    set(CPACK_PACKAGE_INSTALL_DIRECTORY "jplcz_reloco")
    set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE")
    set(CPACK_RESOURCE_FILE_README "${CMAKE_CURRENT_SOURCE_DIR}/README.md")
    set(CPACK_VERBATIM_VARIABLES ON)
    set(CPACK_THREADS 0)

    set(CPACK_SOURCE_GENERATOR "TGZ;ZIP")
    set(CPACK_SOURCE_IGNORE_FILES
        "/\\.git/"
        "/\\.idea/"
        "/\\.vscode/"
        "/build[^/]*/"
        "/cmake-build-[^/]*/"
        "/_deps/"
    )

    # Header-only package: archives always work everywhere; DEB/RPM are added
    # only when their packaging tools are available on the host.
    set(CPACK_GENERATOR "TGZ;ZIP")

    find_program(JPLCZ_RELOCO_DPKG_DEB_EXECUTABLE dpkg-deb)
    if(JPLCZ_RELOCO_DPKG_DEB_EXECUTABLE)
        list(APPEND CPACK_GENERATOR "DEB")
    endif()

    find_program(JPLCZ_RELOCO_RPMBUILD_EXECUTABLE rpmbuild)
    if(JPLCZ_RELOCO_RPMBUILD_EXECUTABLE)
        list(APPEND CPACK_GENERATOR "RPM")
    endif()

    set(CPACK_DEBIAN_PACKAGE_MAINTAINER "${CPACK_PACKAGE_CONTACT}")
    set(CPACK_DEBIAN_PACKAGE_SECTION "libdevel")
    set(CPACK_DEBIAN_PACKAGE_HOMEPAGE "${CPACK_PACKAGE_HOMEPAGE_URL}")
    set(CPACK_DEBIAN_PACKAGE_ARCHITECTURE "all")
    set(CPACK_DEBIAN_FILE_NAME "DEB-DEFAULT")

    set(CPACK_RPM_PACKAGE_LICENSE "BSD-2-Clause")
    set(CPACK_RPM_PACKAGE_URL "${CPACK_PACKAGE_HOMEPAGE_URL}")
    set(CPACK_RPM_PACKAGE_ARCHITECTURE "noarch")
    set(CPACK_RPM_FILE_NAME "RPM-DEFAULT")
    set(CPACK_RPM_PACKAGE_DESCRIPTION "${CPACK_PACKAGE_DESCRIPTION_SUMMARY}")

    include(CPack)
endif()

if(JPLCZ_RELOCO_BUILD_TIDY)
    add_subdirectory(reloco-tidy)
    include(reloco-tidy/RelocoTidy.cmake)
    # Checks every public header through tests/compile_all_headers.cpp; run with `ninja jplcz_reloco_tidy`.
    reloco_tidy_add_target(jplcz_reloco_tidy
        FILES "${CMAKE_CURRENT_SOURCE_DIR}/tests/compile_all_headers.cpp"
        EXTRA_ARGS -std=c++20 "-I${CMAKE_CURRENT_SOURCE_DIR}/include")
    if(JPLCZ_RELOCO_BUILD_TESTS)
        reloco_test_must_not_compile(FILE tests/framework/no_tidy.cpp TIDY LIBRARIES jplcz_reloco
            TEST_PREFIX "Framework.")
    endif()
endif()

if(JPLCZ_RELOCO_BUILD_BENCHMARKS)
    add_executable(jplcz_reloco_kernel_bench
        benchmarks/kernel/bench_kernels.cpp
        benchmarks/kernel/codegen_kernels.cpp)
    target_link_libraries(jplcz_reloco_kernel_bench PRIVATE jplcz_reloco)
    target_compile_definitions(jplcz_reloco_kernel_bench PRIVATE RELOCO_KERNEL_CHECKS=0)
    target_compile_options(jplcz_reloco_kernel_bench PRIVATE -O2)
    set_target_properties(jplcz_reloco_kernel_bench PROPERTIES
        CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

    add_executable(jplcz_reloco_container_bench benchmarks/containers/bench_ordered_sets.cpp)
    target_link_libraries(jplcz_reloco_container_bench PRIVATE jplcz_reloco)
    target_compile_options(jplcz_reloco_container_bench PRIVATE -O2)
    set_target_properties(jplcz_reloco_container_bench PROPERTIES
        CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

    find_package(Threads REQUIRED)
    add_executable(jplcz_reloco_io_bench benchmarks/io/bench_reactor.cpp)
    target_link_libraries(jplcz_reloco_io_bench PRIVATE jplcz_reloco Threads::Threads)
    target_compile_options(jplcz_reloco_io_bench PRIVATE -O2)
    set_target_properties(jplcz_reloco_io_bench PROPERTIES
        CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
endif()
