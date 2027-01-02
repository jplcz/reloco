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
        "1;--except;crash.*,update.*,stops.*,alone.*"
        "1;--only;numbers.*,ranges.*;--except;*.all*"
        "0;--only;good.*,skips.*;--verbose"
        "0;--only;good.*;--repeat;3"
        "0;--only;good_faults.*;--verbose"
        "0;--only;good_faults.*;--verbose;--rounds;2;--seed;3"
        "0;--only;good_faults.*;--verbose;--fault;2"
        "0;--only;good_faults.*;--verbose;--fault;2-"
        "1;--only;good_faults.*;--fault;5"
        "0;--only;good_faults.*;--faults;*_point"
        "1;--only;good_faults.*;--need-faults;*_point"
        "0;--only;good_faults.*;--need-faults;send_point"
        "2;--only;good_faults.*;--need-faults;sent_point"
        "2;--only;good_faults.*;--faults;*_point;--each-alone"
        "2;--fault;0"
        "2;--fault;-"
        "2;--fault;some"
        "2;--rounds;0"
        "1;--only;rows.named/2"
        "1;--only;rows.named;--except;rows.named/2"
        "1;--only;rows.named,rows.plain,types.*;--part;2/3"
        "0;--list;--verbose;--only;rows.*,types.*,good.passes"
        "1;--only;every_row.*;--fault;1"
        "1;--only;damaged.*;--round;2"
        "1;--only;damaged.one_is_accepted;--round;5"
        "0;--only;damaged.one_is_accepted;--round;1;--verbose"
        "1;--only;notices.one_not;--round;2;--verbose"
        "0;--only;damaged.a_check_fails;--rounds;3;--seed;1"
        "2;--round;0"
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
        "1;--only;stops.*;--except;stops.never"
        "1;--only;stops.never;--limit;1"
        "1;--only;alone.*;--each-alone;--limit;1"
        "0;--only;good.*,skips.*;--each-alone;--verbose"
        "1;--only;every_row.*,damaged.one_is_accepted;--each-alone"
        "1;--only;every_row.*;--each-alone;--fault;1"
        "1;--only;stops.never;--each-alone;--limit;2"
        "1;--only;good_faults.*;--each-alone;--fault;5"
        "1;--only;damaged.one_is_accepted;--each-alone;--round;5"
        "0;--only;damaged.a_check_fails;--each-alone;--rounds;3;--seed;1"
        "2;--junit;no_such_folder/report.xml;--only;good.passes"
        "2;--limit;0"
        "2;--stops-at;x"
        "2;--child;x"
        "1;--only;stops.with_another_text;--child;2"
        "assertion;--only;crash.an_*"
        "assertion;--only;crash.in_*"
        "assertion;--only;crash.of_a_row/2"
        "assertion;--only;crash.of_a_damaged_one"
        "assertion;--only;crash.behind_a_fuzz"
        "assertion;--only;crash.of_a_random_one;--seed;5"
        "assertion;--only;crash.of_a_random_one;--seed;5;--verbose;--rounds;2"
        "1;--only;random.*,steps.*;--seed;7"
        "0;--only;random.good;--rounds;2;--verbose"
        "0;--only;random.good;--rounds;2;--verbose;--repeat;2"
        "0;--only;random.good;--choices;3;--verbose"
        "1;--only;random.a_large_number_behind_another;--choices;1,0,1,399"
        "1;--only;random.a_large_number_behind_another;--choices;1,0,1,399;--each-alone"
        "0;--only;random.a_large_number_behind_another;--choices;0"
        "1;--only;steps.with_faults_too;--choices;1,0,0,0,1,1"
        "2;--choices;1,,2"
        "2;--choices;x")
    list(POP_FRONT run wanted)
    execute_process(COMMAND "${PROGRAM}" ${run} OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE status)
    # Only the names of files: where they are depends on the computer, and the lines of the library change.
    string(REGEX REPLACE " [^ \n]*[/\\](samples[a-z_]*)\\.cpp:" " \\1.cpp:" out "${out}")
    string(REGEX REPLACE "  [^ \n]*[/\\]([a-z_]+\\.hpp):[0-9]+:" "  \\1:" out "${out}")
    string(REPLACE "\r\n" "\n" out "${out}")
    string(REGEX REPLACE "the signal [0-9]+ ended it|it returned (3|0x[0-9a-f]+)\n" "it crashed\n" out "${out}")
    string(REGEX REPLACE "it crashed\n*" "it crashed\n" out "${out}")
    string(REGEX REPLACE "At: [^\n]*" "At: PLACE" out "${out}")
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
    execute_process(COMMAND "${PROGRAM}" --except "crash.*,*faults.*,every_*,files.*,update.*,damaged.*,notices.*,rejects.*,must_fail.*,stops.*,alone.*,random.*,steps.*" --shuffle --verbose --seed ${seed}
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

# --update writes the expected answers of a folder again, but not those of a test that has to fail.
set(folder "${ACTUAL}.folder")
file(REMOVE_RECURSE "${folder}")
file(WRITE "${folder}/a.txt" "one\r\n") # the answer repeats it, and its \r does not count
file(WRITE "${folder}/expected.txt" "==== a.txt\nold\n")
foreach(run IN ITEMS
        "1;old;--only;update.writes_the_answers"
        "0;old;--only;update.leaves_what_has_to_fail;--update"
        "0;one;--only;update.writes_the_answers;--update"
        "0;one;--only;update.*"
        "0;one;--only;update.writes_the_answers;--update;--each-alone;again")
    list(POP_FRONT run wanted answer)
    if(run MATCHES ";again$")
        list(POP_BACK run)
        file(WRITE "${folder}/expected.txt" "==== a.txt\nold\n")
    endif()
    execute_process(COMMAND "${CMAKE_COMMAND}" -E env "RELOCO_SAMPLES_FOLDER=${folder}" "${PROGRAM}" ${run}
                    OUTPUT_VARIABLE out RESULT_VARIABLE status)
    file(READ "${folder}/expected.txt" now)
    if(NOT status STREQUAL "${wanted}" OR NOT now STREQUAL "==== a.txt\n${answer}\n")
        message(SEND_ERROR "${run}: returned ${status}, and expected.txt is now ${now}: ${out}")
    endif()
endforeach()
file(REMOVE_RECURSE "${folder}")

# The report for a CI system. Times are in it, so only some of it is compared.
execute_process(COMMAND "${PROGRAM}" --only "good.passes,skips.this_one,numbers.*" --junit "${ACTUAL}.xml"
                OUTPUT_VARIABLE out RESULT_VARIABLE status)
file(READ "${ACTUAL}.xml" report)
file(REMOVE "${ACTUAL}.xml")
if(NOT status STREQUAL "1" OR NOT out MATCHES "FAILED numbers.*skipped skips.this_one" OR NOT report MATCHES "^<\\?xml.*<failure message=\".*</testsuites>\r?\n$"
   OR NOT report MATCHES "<testcase classname=\"good\" name=\"passes\" time=\"[0-9]+\\.[0-9][0-9][0-9]\"/>")
    message(SEND_ERROR "the report: ${status} ${out} ${report}")
endif()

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
