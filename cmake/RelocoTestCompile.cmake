# SPDX-FileCopyrightText: 2027 Jarosław Pelczar
#
# SPDX-License-Identifier: BSD-2-Clause

# Run by CTest for reloco_test_must_not_compile, see RelocoTest.cmake: compiles `file` with one case, or with none.
#
#     cmake -DSETTINGS=file.cmake [-DCASE=name -DTEXT=text] -P RelocoTestCompile.cmake

cmake_minimum_required(VERSION 3.20)
include("${SETTINGS}") # command, includes, definitions, file, tidy
list(REMOVE_ITEM includes "") # of a generator expression that does not hold
list(REMOVE_ITEM definitions "")
set(call ${command})
foreach(directory IN LISTS includes)
    list(APPEND call "-I${directory}")
endforeach()
foreach(definition IN LISTS definitions)
    list(APPEND call "-D${definition}")
endforeach()
if(CASE)
    list(APPEND call "-DRELOCO_CASE_IS_${CASE}=0,1")
endif()
set(ENV{LC_ALL} C) # the words of GCC are others in another language
set(ENV{VSLANG} 1033)
execute_process(COMMAND ${call} OUTPUT_VARIABLE said ERROR_VARIABLE said RESULT_VARIABLE status)

# Ends the test. What the compiler said goes before it, as it is; an error of CMake would break its lines.
macro(refuse why)
    message(NOTICE "${said}")
    message(FATAL_ERROR "${why}")
endmacro()

# Only the messages, without the lines of the source that are shown with them.
string(REPLACE ";" "," lines "${said}")
string(REPLACE "[" "(" lines "${lines}")
string(REPLACE "]" ")" lines "${lines}")
string(REPLACE "\n" ";" lines "${lines}")
set(messages "")
foreach(line IN LISTS lines)
    if(line MATCHES "(error|warning|note)( [A-Z]+[0-9]+)? ?: ")
        string(APPEND messages "${line}\n")
    endif()
endforeach()

if(tidy)
    string(REGEX MATCH "\\(reloco-[^\n]*\\)" refused "${messages}")
    if(messages MATCHES "clang-diagnostic-error" OR (NOT status EQUAL 0 AND NOT refused))
        refuse("${file} does not compile")
    endif()
elseif(NOT status MATCHES "^[0-9]+$")
    message(FATAL_ERROR "the compiler does not run: ${status}")
elseif(NOT status EQUAL 0)
    set(refused TRUE)
endif()

if(NOT CASE)
    if(refused)
        refuse("without any case it has to be right, but")
    endif()
    return()
endif()
if(NOT refused)
    message(FATAL_ERROR "nobody refuses ${CASE}")
endif()
string(REPLACE " | " ";" texts "${TEXT}")
foreach(text IN LISTS texts)
    string(REPLACE "[" "(" text "${text}")
    string(REPLACE "]" ")" text "${text}")
    string(FIND "${messages}" "${text}" at)
    if(NOT at EQUAL -1)
        return()
    endif()
endforeach()
refuse("${CASE} is refused, but nothing says '${TEXT}'")
