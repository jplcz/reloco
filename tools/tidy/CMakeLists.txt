# SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
#
# SPDX-License-Identifier: BSD-2-Clause

# reloco-tidy: a clang-tidy plugin enforcing reloco's safe-coding rules.
# Build standalone:   cmake -S tools/tidy -B build-tidy -G Ninja && ninja -C build-tidy
# Use:                clang-tidy-N --load=build-tidy/libreloco-tidy.so --checks='-*,reloco-*' file.cpp

cmake_minimum_required(VERSION 3.20)
project(reloco_tidy LANGUAGES CXX)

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

add_library(reloco-tidy MODULE
    src/RelocoTidyModule.cpp
    src/RelocoCheckBase.cpp
    src/RefQualifiedMemberCheck.cpp
    src/NoRawPointerCheck.cpp
    src/StaticStringCheck.cpp
    src/NoCArrayCheck.cpp
    src/NoexceptCheck.cpp
    src/EasyChecks.cpp
    src/UseAfterMoveCheck.cpp
    src/EarlyStaticCheck.cpp
    src/NsPointerCheck.cpp
    src/SendSyncCheck.cpp
    src/AtomicContextCheck.cpp
    src/NarrowingFlowCheck.cpp
    src/LockAliasCheck.cpp
    src/LockBalanceCheck.cpp
    src/LockGuardCheck.cpp
    src/LeakCheck.cpp
    src/IteratorInvalidationCheck.cpp
    src/OutParamCheck.cpp
    src/UninitLocalCheck.cpp
    src/ImplicitCopyCheck.cpp
    src/LifetimeAnnotationsCheck.cpp
    src/PointerAnnotationCheck.cpp
    src/BannedStdTypeCheck.cpp
    src/BannedConstructCheck.cpp
    src/MemberOrderCheck.cpp
    src/VirtualCallCheck.cpp
    src/SelfResetCallableCheck.cpp
    src/DoubleOwnerCheck.cpp
    src/ImplicitBoolCheck.cpp
    src/BorrowCheck.cpp)
set_target_properties(reloco-tidy PROPERTIES
    CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF
    CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON
    PREFIX "lib" OUTPUT_NAME "reloco-tidy")
target_include_directories(reloco-tidy SYSTEM PRIVATE "${LLVM_INCLUDE_DIRS}" "${CLANG_INCLUDE_DIRS}"
                           "${_reloco_tidy_root}/include")
target_include_directories(reloco-tidy PRIVATE src)
target_compile_options(reloco-tidy PRIVATE -fno-rtti -Wall -Wextra)
# The clang-tidy executable already provides the clangTidy*, clangAST and LLVM symbols, so the
# module deliberately leaves them undefined and binds to the loading process (the same ABI the
# plugin was built against; hence the version match with the clang-tidy-N binary).
target_compile_definitions(reloco-tidy PRIVATE RELOCO_TIDY_LLVM_MAJOR=${LLVM_VERSION_MAJOR})

# Tell a parent project (JPLCZ_RELOCO_BUILD_TIDY) which clang-tidy matches this plugin.
if(NOT PROJECT_IS_TOP_LEVEL)
  set(RELOCO_TIDY_LLVM_VERSION "${RELOCO_TIDY_LLVM_VERSION}" PARENT_SCOPE)
endif()

# Fixture tests: tools/tidy/test/*.cpp carry `// expect: <check> <line-offset>` markers.
enable_testing()
find_program(_reloco_tidy_bin NAMES clang-tidy-${RELOCO_TIDY_LLVM_VERSION} clang-tidy
             PATHS "${_reloco_tidy_root}/bin" NO_DEFAULT_PATH)
find_package(Python3 COMPONENTS Interpreter)
if(_reloco_tidy_bin AND Python3_FOUND)
  add_test(NAME reloco_tidy_fixtures
           COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test/run_tests.py"
                   --clang-tidy "${_reloco_tidy_bin}" --plugin "$<TARGET_FILE:reloco-tidy>"
                   --include "${CMAKE_CURRENT_SOURCE_DIR}/../../include")
endif()
# Bad-code regression: every generated memory error must be reported and its fixed twin must stay clean. Each case
# is built with ASan/UBSan and run, so this needs clang++ (any version with the sanitizers) and g++; it takes minutes.
find_program(_reloco_badcode_clang NAMES clang++-${RELOCO_TIDY_LLVM_VERSION} clang++
             PATHS "${_reloco_tidy_root}/bin")
find_program(_reloco_badcode_gcc NAMES g++)
if(_reloco_tidy_bin AND Python3_FOUND AND _reloco_badcode_clang AND _reloco_badcode_gcc)
  add_test(NAME reloco_tidy_badcode
           COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/badcode/badcode.py" --check
                   --clang-tidy "${_reloco_tidy_bin}" --plugin "$<TARGET_FILE:reloco-tidy>"
                   --clang "${_reloco_badcode_clang}" --gcc "${_reloco_badcode_gcc}"
                   --include "${CMAKE_CURRENT_SOURCE_DIR}/../../include"
                   --out "${CMAKE_CURRENT_BINARY_DIR}/badcode")
  set_tests_properties(reloco_tidy_badcode PROPERTIES LABELS "slow" TIMEOUT 3600)
endif()
if(_reloco_tidy_bin AND NOT PROJECT_IS_TOP_LEVEL)
  set(RELOCO_TIDY_DEFAULT_EXECUTABLE "${_reloco_tidy_bin}" PARENT_SCOPE)
endif()
