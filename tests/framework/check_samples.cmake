# SPDX-FileCopyrightText: 2027 Jarosław Pelczar
#
# SPDX-License-Identifier: BSD-2-Clause

# Runs PROGRAM, whose tests fail on purpose, with several command lines, and compares what it prints and returns with
# the file EXPECTED. TWINS is a program with two tests of one name. The output of this run is left in ACTUAL; with -DUPDATE=ON it becomes the expected one, which a
# person has to read then:
#
#     cmake -DUPDATE=ON -DPROGRAM=... -DTWINS=... -DEXPECTED=... -DACTUAL=... -P check_samples.cmake

cmake_policy(SET CMP0007 NEW) # empty elements of a list count

set(all "")
# what it returns, and the command line
foreach(run IN ITEMS
        "1;--except;crash.*"
        "1;--only;numbers.*,ranges.*;--except;*.all*"
        "0;--only;good.*,skips.*;--verbose"
        "0;--only;good.*;--repeat;3"
        "0;--only;good_faults.*;--verbose"
        "0;--only;good_faults.*;--verbose;--rounds;2;--seed;3"
        "0;--only;good_faults.*;--verbose;--fault;2"
        "0;--only;good_faults.*;--verbose;--fault;2-"
        "1;--only;good_faults.*;--fault;5"
        "2;--fault;0"
        "2;--fault;-"
        "2;--fault;some"
        "2;--rounds;0"
        "1;--only;rows.named/2"
        "1;--only;rows.named;--except;rows.named/2"
        "1;--only;rows.named,rows.plain,types.*;--part;2/3"
        "0;--list;--verbose;--only;rows.*,types.*,good.passes"
        "1;--only;every_row.*;--fault;1"
        "0;--list;--only;*.by_*,*.this_one"
        "0;--list;--part;2/5"
        "0;--list;--part;5/5"
        "2;--only;god.*"
        "2;--part;3/2"
        "2;--part;x"
        "2;--repeat;often"
        "2;--colour"
        "2;good.passes"
        "0;--help"
        "assertion;--only;crash.an_*"
        "assertion;--only;crash.in_*"
        "assertion;--only;crash.of_a_row/2")
    list(POP_FRONT run wanted)
    execute_process(COMMAND "${PROGRAM}" ${run} OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE status)
    # Only the names of files: where they are depends on the computer, and the lines of the library change.
    string(REGEX REPLACE " [^ \n]*[/\\](samples[a-z_]*)\\.cpp:" " \\1.cpp:" out "${out}")
    string(REGEX REPLACE "  [^ \n]*[/\\]([a-z_]+\\.hpp):[0-9]+:" "  \\1:" out "${out}")
    string(REPLACE "\r\n" "\n" out "${out}")
    string(REGEX REPLACE "Usage: [^ ]+" "Usage: PROGRAM" out "${out}")
    # An assertion ends the program in a way that depends on the system, but never with one of our numbers.
    if(wanted STREQUAL "assertion")
        if(status MATCHES "^[012]$")
            message(SEND_ERROR "the assertion did not end the program: ${status}")
        endif()
        if(NOT err MATCHES "RELOCO ASSERT")
            message(SEND_ERROR "the handler that was there before was not called: ${err}")
        endif()
    elseif(NOT status STREQUAL "${wanted}")
        message(SEND_ERROR "returned ${status} and not ${wanted}: ${run}")
    endif()
    string(REPLACE ";" " " line "${run}")
    string(APPEND all "==== ${line}\n${out}")
endforeach()

# One seed gives one order, and another seed another one.
foreach(run IN ITEMS 1a 1b 2a)
    string(SUBSTRING ${run} 0 1 seed)
    execute_process(COMMAND "${PROGRAM}" --except "crash.*,*faults.*,every_*" --shuffle --verbose --seed ${seed}
        OUTPUT_VARIABLE out ERROR_QUIET)
    string(REGEX MATCHALL "runs [a-z_./0-9]+" order_${run} "${out}")
    list(LENGTH order_${run} count)
    if(NOT count EQUAL 28)
        message(SEND_ERROR "shuffled, ${count} tests ran and not 28")
    endif()
endforeach()
if(NOT order_1a STREQUAL order_1b OR order_1a STREQUAL order_2a)
    message(SEND_ERROR "the order does not follow the seed")
endif()

foreach(how IN ITEMS "" "--list")
    execute_process(COMMAND "${TWINS}" ${how} OUTPUT_VARIABLE out RESULT_VARIABLE status)
    if(NOT status STREQUAL "2" OR NOT out MATCHES "two tests are called twins\\.same: [^\n]*twin_1\\.cpp and [^\n]*twin_2\\.cpp")
        message(SEND_ERROR "two tests of one name: ${status} ${out}")
    endif()
endforeach()

file(WRITE "${ACTUAL}" "${all}")
if(UPDATE)
    file(WRITE "${EXPECTED}" "${all}")
    return()
endif()
file(READ "${EXPECTED}" expected)
string(REPLACE "\r\n" "\n" expected "${expected}")
if(NOT all STREQUAL expected)
    message(SEND_ERROR "the output is another one: compare ${EXPECTED} with ${ACTUAL}")
endif()
