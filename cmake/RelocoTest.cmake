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

# reloco_test_must_not_compile(FILE file.cpp [TIDY] [LIBRARIES target...] [OPTIONS option...] [TEST_PREFIX text])
#
# Makes a CTest of each case in a file with code that the compiler has to refuse (reloco/test_compile.hpp):
#
#     #if RELOCO_CASE(copies_a_guard) // error: deleted
#     auto b = a;
#     #endif
#
# The test passes if the compiler refuses the file with this case, and one of its messages has the text in it. One more
# test, named like the file, compiles it without any case: that has to work, or a mistake elsewhere would let all pass.
#
# LIBRARIES gives the include directories and definitions of these targets, OPTIONS more for the compiler. With TIDY,
# reloco-tidy reads the file in place of the compiler and has to report the case; include reloco-tidy/RelocoTidy.cmake
# first, which says where it is.
function(reloco_test_must_not_compile)
    cmake_parse_arguments(PARSE_ARGV 0 arg "TIDY" "FILE;TEST_PREFIX" "LIBRARIES;OPTIONS")
    if(arg_UNPARSED_ARGUMENTS OR NOT arg_FILE)
        message(FATAL_ERROR "reloco_test_must_not_compile: FILE is missing, or what is ${arg_UNPARSED_ARGUMENTS}?")
    endif()
    get_filename_component(file "${arg_FILE}" ABSOLUTE)
    get_filename_component(name "${arg_FILE}" NAME_WE)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${file}")

    # Nobody builds this target. It only knows what the libraries need.
    string(MAKE_C_IDENTIFIER "${arg_TEST_PREFIX}${name}" id)
    set(target "${id}_must_not_compile")
    add_library(${target} OBJECT EXCLUDE_FROM_ALL "${file}")
    target_link_libraries(${target} PRIVATE ${arg_LIBRARIES})
    get_target_property(standard ${target} CXX_STANDARD)
    if(NOT standard)
        set(standard 17)
    endif()

    if(arg_TIDY)
        if(NOT COMMAND _reloco_tidy_command)
            message(FATAL_ERROR "reloco_test_must_not_compile: TIDY needs include(<reloco>/reloco-tidy/RelocoTidy.cmake)")
        endif()
        _reloco_tidy_command(command)
        list(APPEND command --quiet "${file}" -- -xc++ "-std=c++${standard}" ${arg_OPTIONS})
    else()
        separate_arguments(flags NATIVE_COMMAND "${CMAKE_CXX_FLAGS}")
        set(command "${CMAKE_CXX_COMPILER}" ${CMAKE_CXX_COMPILER_ARG1} ${flags} ${CMAKE_CXX${standard}_STANDARD_COMPILE_OPTION})
        if(CMAKE_CXX_COMPILER_TARGET AND CMAKE_CXX_COMPILE_OPTIONS_TARGET)
            list(APPEND command "${CMAKE_CXX_COMPILE_OPTIONS_TARGET}${CMAKE_CXX_COMPILER_TARGET}")
        endif()
        if(CMAKE_OSX_SYSROOT)
            list(APPEND command -isysroot "${CMAKE_OSX_SYSROOT}")
        endif()
        if(MSVC)
            list(APPEND command /nologo /Zs)
        else()
            list(APPEND command -fsyntax-only)
        endif()
        list(APPEND command ${arg_OPTIONS} "$<TARGET_PROPERTY:${target},COMPILE_OPTIONS>" "${file}")
    endif()
    set(settings "${CMAKE_CURRENT_BINARY_DIR}/${target}-$<CONFIG>.cmake")
    file(GENERATE OUTPUT "${settings}" CONTENT
"set(file [==[${file}]==])
set(tidy ${arg_TIDY})
set(command [==[${command}]==])
set(includes [==[$<TARGET_PROPERTY:${target},INCLUDE_DIRECTORIES>]==])
set(definitions [==[$<TARGET_PROPERTY:${target},COMPILE_DEFINITIONS>]==])
")
    set(script "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/RelocoTestCompile.cmake")
    add_test(NAME "${arg_TEST_PREFIX}${name}" COMMAND "${CMAKE_COMMAND}" "-DSETTINGS=${settings}" -P "${script}")

    file(STRINGS "${file}" lines REGEX "^[ \t]*#[ \t]*(el)?if.*RELOCO_CASE\\(")
    set(cases "")
    foreach(line IN LISTS lines)
        if(NOT line MATCHES "RELOCO_CASE\\(([A-Za-z0-9_]+)\\)[ \t]*//[ \t]*error:[ \t]*(.*[^ \t])")
            message(FATAL_ERROR "${file}: '${line}' needs a name and behind it '// error: text'")
        endif()
        set(case "${CMAKE_MATCH_1}")
        set(text "${CMAKE_MATCH_2}")
        if(case IN_LIST cases)
            message(FATAL_ERROR "${file}: two cases are called ${case}")
        endif()
        list(APPEND cases "${case}")
        add_test(NAME "${arg_TEST_PREFIX}${name}.${case}" COMMAND "${CMAKE_COMMAND}" "-DSETTINGS=${settings}"
            "-DCASE=${case}" "-DTEXT=${text}" -P "${script}")
    endforeach()
    if(NOT cases)
        message(FATAL_ERROR "${file} has no RELOCO_CASE")
    endif()
endfunction()
