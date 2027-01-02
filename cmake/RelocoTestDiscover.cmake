# SPDX-FileCopyrightText: 2027 Jarosław Pelczar
#
# SPDX-License-Identifier: BSD-2-Clause

# Read by CTest, not by CMake: asks `program` for its tests and adds each. See RelocoTest.cmake, which writes the file
# that sets the variables and includes this one.

if(NOT EXISTS "${program}")
    # As a test that fails: otherwise a program that was not built would look like one without mistakes.
    add_test("${target}_NOT_BUILT" "${target}_NOT_BUILT")
    return()
endif()

execute_process(
    COMMAND ${emulator} "${program}" ${extra_args} --list
    OUTPUT_VARIABLE names
    RESULT_VARIABLE status
    OUTPUT_STRIP_TRAILING_WHITESPACE
)
if(NOT status EQUAL 0)
    message("${program} --list failed (${status}): ${names}")
    add_test("${target}_CANNOT_LIST" "${target}_CANNOT_LIST")
    return()
endif()

string(REPLACE "\n" ";" names "${names}")
foreach(name IN LISTS names)
    string(STRIP "${name}" name) # the end of a line on Windows
    add_test("${prefix}${name}" ${emulator} "${program}" ${extra_args} --only "${name}")
    set_tests_properties("${prefix}${name}" PROPERTIES
        SKIP_REGULAR_EXPRESSION "(^|\n)skipped "
        ${properties}
    )
endforeach()
