# SPDX-FileCopyrightText: 2027 Jarosław Pelczar
#
# SPDX-License-Identifier: BSD-2-Clause

# reloco_discover_tests(TARGET [FAULTS] [TEST_PREFIX text] [EXTRA_ARGS arg...] [PROPERTIES name value...])
#
# Makes a CTest of each test in a program of reloco/test_main.hpp. CTest asks the program for its tests when it starts
# (`--list`), so nothing runs while building, and a test that was added is found without configuring again.
#
# FAULTS compiles the whole program with RELOCO_ENABLE_FAULT_INJECTION, so that RELOCO_FAULT_FAIL and the other fault
# points are there. All files of a program need the same setting, so do not define it in one of them.

include_guard(GLOBAL)

function(reloco_discover_tests target)
    cmake_parse_arguments(PARSE_ARGV 1 arg "FAULTS" "TEST_PREFIX" "EXTRA_ARGS;PROPERTIES")
    if(arg_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR "reloco_discover_tests: what is ${arg_UNPARSED_ARGUMENTS}?")
    endif()
    get_target_property(type ${target} TYPE)
    if(NOT type STREQUAL "EXECUTABLE")
        message(FATAL_ERROR
            "reloco_discover_tests: ${target} is no program. Tests in a static library would be lost, as the linker "
            "leaves out objects that nobody asks for: give them to the program as sources, or as an object library.")
    endif()

    if(arg_FAULTS)
        target_compile_definitions(${target} PRIVATE RELOCO_ENABLE_FAULT_INJECTION)
    endif()

    set(base "${CMAKE_CURRENT_BINARY_DIR}/${target}_reloco_tests")
    # $<TARGET_FILE> is only known for a configuration, so there is a file for each.
    file(GENERATE OUTPUT "${base}-$<CONFIG>.cmake" CONTENT
"set(program [==[$<TARGET_FILE:${target}>]==])
set(emulator [==[$<TARGET_PROPERTY:${target},CROSSCOMPILING_EMULATOR>]==])
set(target [==[${target}]==])
set(prefix [==[${arg_TEST_PREFIX}]==])
set(extra_args [==[${arg_EXTRA_ARGS}]==])
set(properties [==[${arg_PROPERTIES}]==])
include([==[${CMAKE_CURRENT_FUNCTION_LIST_DIR}/RelocoTestDiscover.cmake]==])
")
    get_property(multi GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
    if(multi)
        file(WRITE "${base}.cmake" "include(\"${base}-\${CTEST_CONFIGURATION_TYPE}.cmake\" OPTIONAL)\n")
    else()
        file(WRITE "${base}.cmake" "include(\"${base}-${CMAKE_BUILD_TYPE}.cmake\")\n")
    endif()
    set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES "${base}.cmake")
endfunction()
