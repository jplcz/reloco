# SPDX-FileCopyrightText: 2026 Jarosław Pelczar
#
# SPDX-License-Identifier: BSD-2-Clause

# A project of its own, not part of reloco's build: it needs SDL 3, which reloco never looks for. play.py configures and
# builds it. If SDL is not installed, it is downloaded from its own releases and built here.
cmake_minimum_required(VERSION 3.20)
project(reloco_wasm_doom LANGUAGES C CXX)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "An interpreter needs the optimizer" FORCE)
endif()

find_package(SDL3 CONFIG QUIET COMPONENTS SDL3)
if(NOT TARGET SDL3::SDL3)
    message(STATUS "SDL 3 is not installed: downloading it from github.com/libsdl-org/SDL")
    include(FetchContent)
    set(SDL_TESTS OFF CACHE BOOL "" FORCE)
    set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(SDL3
        URL https://github.com/libsdl-org/SDL/releases/download/release-3.4.22/SDL3-3.4.22.tar.gz
        URL_HASH SHA256=60311d7eb782ba4db8dcf29c01c25e04071973a464a31dd96016dcdbe3ec9427
    )
    FetchContent_MakeAvailable(SDL3)
endif()

add_executable(wasm_doom wasm_doom.cpp)
set_target_properties(wasm_doom PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
)
target_include_directories(wasm_doom PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../include")
target_link_libraries(wasm_doom PRIVATE SDL3::SDL3)
if(MSVC)
    target_compile_options(wasm_doom PRIVATE /W4 /utf-8)
else()
    target_compile_options(wasm_doom PRIVATE -Wall -Wextra)
endif()
