# SPDX-FileCopyrightText: 2026 Jarosław Pelczar
#
# SPDX-License-Identifier: BSD-2-Clause

# reloco-tidy: a clang-tidy plugin that proves C++ code memory-safe by Rust's rules. It derives what code borrows
# from the code itself; annotations are hints it requires for other tools, never facts it trusts.
#
# Build:  cmake -S reloco-tidy -B build-reloco-tidy -G Ninja -DCMAKE_CXX_COMPILER=clang++-N && ninja -C build-reloco-tidy
# Use:    clang-tidy-N --load=build-reloco-tidy/libreloco-tidy.so --checks='-*,reloco-*' file.cpp
# Spec:   ctest --test-dir build-reloco-tidy   (the golden rule sets in spec/core, spec/library and spec/rustc)

cmake_minimum_required(VERSION 3.20)
project(reloco_tidy LANGUAGES C CXX)

# The plugin is loaded into clang-tidy, which is built with Clang/LLVM: it must share its C++ ABI and RTTI settings.
if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  message(FATAL_ERROR "reloco-tidy must be compiled with Clang, not ${CMAKE_CXX_COMPILER_ID}. "
                      "Configure with -DCMAKE_CXX_COMPILER=clang++-N (N = the clang-tidy major version).")
endif()

set(RELOCO_TIDY_LLVM_VERSION "" CACHE STRING
    "LLVM major version to build against (empty = newest installed with clang-tidy development headers)")
set(RELOCO_TIDY_LLVM_ROOT "" CACHE PATH "Explicit LLVM install prefix (overrides version search)")

# Newest first; the plugin must match the clang-tidy binary that loads it, so
# the matching clang-tidy-N is reported to the user.
set(_reloco_tidy_candidates ${RELOCO_TIDY_LLVM_VERSION} 30 29 28 27 26 25 24 23 22 21 20 19)
set(_reloco_tidy_root "${RELOCO_TIDY_LLVM_ROOT}")
if(NOT _reloco_tidy_root)
  foreach(_v IN LISTS _reloco_tidy_candidates)
    set(_p "/usr/lib/llvm-${_v}")
    if(EXISTS "${_p}/lib/cmake/clang/ClangConfig.cmake" AND EXISTS "${_p}/include/clang-tidy/ClangTidy.h")
      set(_reloco_tidy_root "${_p}")
      set(RELOCO_TIDY_LLVM_VERSION "${_v}")
      break()
    endif()
  endforeach()
endif()
if(NOT _reloco_tidy_root)
  message(FATAL_ERROR "reloco-tidy: no LLVM with clang-tidy development headers found "
                      "(install libclang-N-dev / llvm-N-dev, or set RELOCO_TIDY_LLVM_ROOT)")
endif()

find_package(LLVM REQUIRED CONFIG PATHS "${_reloco_tidy_root}/lib/cmake/llvm" NO_DEFAULT_PATH)
# A Clang built with ClangIR references MLIR targets in its exported targets, but the distribution packages MLIR
# separately (libmlir-N-dev). The plugin never links ClangIR, so stub the missing MLIR targets instead of requiring the
# package; without this the configure step fails on such a toolchain and the plugin cannot be rebuilt against it.
file(GLOB _reloco_clang_targets "${_reloco_tidy_root}/lib/cmake/clang/ClangTargets*.cmake")
set(_mlir_own "")
set(_mlir_used "")
foreach(_f ${_reloco_clang_targets})
  file(READ "${_f}" _text)
  string(REGEX MATCHALL "add_library\\(MLIR[A-Za-z]+" _own "${_text}")
  string(REPLACE "add_library(" "" _own "${_own}")
  list(APPEND _mlir_own ${_own})
  string(REGEX MATCHALL "MLIR[A-Za-z]+" _used "${_text}")
  list(APPEND _mlir_used ${_used})
endforeach()
list(REMOVE_DUPLICATES _mlir_used)
foreach(_n ${_mlir_used})
  if(NOT _n IN_LIST _mlir_own AND NOT TARGET ${_n})
    add_library(${_n} INTERFACE IMPORTED)
  endif()
endforeach()
find_package(Clang REQUIRED CONFIG PATHS "${_reloco_tidy_root}/lib/cmake/clang" NO_DEFAULT_PATH)
message(STATUS "reloco-tidy: LLVM ${LLVM_PACKAGE_VERSION} at ${_reloco_tidy_root}")

# std.rfacts is built into the plugin; diagnostics about it name the source file.
set(_reloco_tidy_std_facts "${CMAKE_CURRENT_SOURCE_DIR}/facts/std.rfacts")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_reloco_tidy_std_facts}")
file(READ "${_reloco_tidy_std_facts}" _reloco_tidy_std_text)
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/StdFacts.inc.tmp"
     "constexpr const char stdFactsPath[] = \"${_reloco_tidy_std_facts}\";\n"
     "constexpr const char stdFactsText[] = R\"rfacts(${_reloco_tidy_std_text})rfacts\";\n")
configure_file("${CMAKE_CURRENT_BINARY_DIR}/StdFacts.inc.tmp" "${CMAKE_CURRENT_BINARY_DIR}/generated/StdFacts.inc"
               COPYONLY)

# The analysis: facts files, the std model and what functions do with their parameters. It depends on Clang alone,
# so reloco-facts builds it too, to derive draft entries from the bodies it sees.
set(RELOCO_TIDY_ANALYSIS_SOURCES
    src/BodyFacts.cpp
    src/BoundedCalls.cpp
    src/Facts.cpp
    src/FactsDsl.cpp
    src/FactDb.cpp
    src/StdModel.cpp
    src/ReceiverUse.cpp
    src/StaticValue.cpp
    src/SendSync.cpp
    src/Unsafe.cpp)
add_library(reloco-tidy MODULE
    ${RELOCO_TIDY_ANALYSIS_SOURCES}
    src/Module.cpp
    src/AnnotationCheck.cpp
    src/AtomicContextCheck.cpp
    src/FactsCheck.cpp
    src/IndexCheck.cpp
    src/SurpriseAllocator.cpp
    src/SurpriseCalls.cpp
    src/SurpriseCheck.cpp
    src/SurpriseHabits.cpp
    src/SurpriseLengths.cpp
    src/SurpriseLogic.cpp
    src/SurpriseMarkers.cpp
    src/SurpriseOutcomes.cpp
    src/SurpriseNumbers.cpp
    src/Ranges.cpp
    src/StaticString.cpp
    src/Mir.cpp
    src/BorrowCheck.cpp
    src/UninitCheck.cpp
    src/UnsafeCheck.cpp
    src/SendSyncCheck.cpp
    src/SendSyncCoroutine.cpp)
set_target_properties(reloco-tidy PROPERTIES
    CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF
    CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON
    PREFIX "lib" OUTPUT_NAME "reloco-tidy")
target_include_directories(reloco-tidy SYSTEM PRIVATE "${LLVM_INCLUDE_DIRS}" "${CLANG_INCLUDE_DIRS}"
                           "${_reloco_tidy_root}/include")
target_include_directories(reloco-tidy PRIVATE src "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_compile_options(reloco-tidy PRIVATE -fno-rtti -Wall -Wextra -Wno-missing-field-initializers)
# clang-tidy provides the Clang and LLVM symbols; the module binds to them when loaded.
target_compile_definitions(reloco-tidy PRIVATE RELOCO_TIDY_LLVM_MAJOR=${LLVM_VERSION_MAJOR})

# reloco-facts: the facts-file tool (docs/reloco-tidy-facts.md). It shares the facts-file sources with the plugin and
# links LLVM itself, as it runs on its own rather than inside clang-tidy.
# `dump` and `check` read compile_commands.json and parse the sources with clang's tooling library.
add_executable(reloco-facts tools/reloco-facts.cpp tools/FactsDump.cpp tools/FactsUpdate.cpp
               ${RELOCO_TIDY_ANALYSIS_SOURCES})
set_target_properties(reloco-facts PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(reloco-facts SYSTEM PRIVATE "${LLVM_INCLUDE_DIRS}" "${CLANG_INCLUDE_DIRS}")
target_include_directories(reloco-facts PRIVATE src tools "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_compile_options(reloco-facts PRIVATE -fno-rtti -Wall -Wextra -Wno-missing-field-initializers)
target_link_libraries(reloco-facts PRIVATE clang-cpp LLVM)

enable_testing()
find_program(_reloco_tidy_bin NAMES clang-tidy-${RELOCO_TIDY_LLVM_VERSION} clang-tidy
             PATHS "${_reloco_tidy_root}/bin" NO_DEFAULT_PATH)
# The clang-tidy RelocoTidy.cmake runs by default: the one from the LLVM the plugin was built against.
set(RELOCO_TIDY_DEFAULT_EXECUTABLE "${_reloco_tidy_bin}" CACHE INTERNAL "clang-tidy matching the plugin")
find_program(_reloco_tidy_clang NAMES clang++-${RELOCO_TIDY_LLVM_VERSION} clang++ PATHS "${_reloco_tidy_root}/bin")
find_package(Python3 COMPONENTS Interpreter)
if(_reloco_tidy_bin AND _reloco_tidy_clang AND Python3_FOUND)
  # The golden rule set: every bad case reported and confirmed by a sanitizer, every good case quiet and clean.
  add_test(NAME reloco_tidy_spec
           COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/spec/run_spec.py"
                   --clang-tidy "${_reloco_tidy_bin}" --plugin "$<TARGET_FILE:reloco-tidy>"
                   --clang "${_reloco_tidy_clang}" --report "${CMAKE_CURRENT_BINARY_DIR}/spec-report.md")
  set_tests_properties(reloco_tidy_spec PROPERTIES TIMEOUT 1800)
  # Facts files (spec/facts): the parser's canonical forms and syntax errors, and the resolver's matches and
  # reports against a stand-in library.
  add_test(NAME reloco_tidy_facts
           COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/spec/facts/run_facts.py"
                   --tool "$<TARGET_FILE:reloco-facts>" --clang-tidy "${_reloco_tidy_bin}"
                   --plugin "$<TARGET_FILE:reloco-tidy>")
  # The library rules (reloco's own headers) and the ported rustc UI tests.
  foreach(_set IN ITEMS library rustc)
    file(GLOB _reloco_tidy_rules CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/spec/${_set}/*.cpp")
    add_test(NAME reloco_tidy_spec_${_set}
             COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/spec/run_spec.py"
                     --clang-tidy "${_reloco_tidy_bin}" --plugin "$<TARGET_FILE:reloco-tidy>"
                     --clang "${_reloco_tidy_clang}" --include "${CMAKE_CURRENT_SOURCE_DIR}/../include"
                     --report "${CMAKE_CURRENT_BINARY_DIR}/spec-${_set}-report.md" ${_reloco_tidy_rules})
    set_tests_properties(reloco_tidy_spec_${_set} PROPERTIES TIMEOUT 1800)
  endforeach()
endif()
