// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file fault_points.hpp
 * @brief The calls of the system in this library that a test can let fail.
 *
 * @code
 * RELOCO_TEST(log, survives_a_full_disk) {
 *   RELOCO_INJECT(reloco::fault::fd_write, nth(3));       // the third write gives error::no_space
 *   ...
 * @endcode
 *
 * Each is a `RELOCO_FAULT_FAIL` in front of the call, so nothing has happened when it fails; only a close has closed.
 * Requests that io_uring or Windows carries out on its own have none yet. Without `RELOCO_ENABLE_FAULT_INJECTION` they
 * are not there. See docs/testing.md. Memory has none: a test gives its own allocator, which fails.
 */

#include "fault_injection.hpp"
#include "type_id.hpp"

/** @brief Names for `RELOCO_INJECT` and the like. */
namespace reloco::fault {

// c_fd.hpp: descriptors, and what is built on them
RELOCO_FAULT_TAG(fd_open);
RELOCO_FAULT_TAG(fd_read);
RELOCO_FAULT_TAG(fd_write);
RELOCO_FAULT_TAG(fd_seek);
RELOCO_FAULT_TAG(fd_metadata);
RELOCO_FAULT_TAG(fd_resize);
RELOCO_FAULT_TAG(fd_sync);
RELOCO_FAULT_TAG(fd_duplicate);
RELOCO_FAULT_TAG(fd_close);

// c_file.hpp: streams of C
RELOCO_FAULT_TAG(file_open);
RELOCO_FAULT_TAG(file_read);
RELOCO_FAULT_TAG(file_write);
RELOCO_FAULT_TAG(file_flush);
RELOCO_FAULT_TAG(file_close);

// posix/filesystem.hpp: what has a path
RELOCO_FAULT_TAG(path_open);
RELOCO_FAULT_TAG(path_metadata);
RELOCO_FAULT_TAG(path_create);
RELOCO_FAULT_TAG(path_remove);
RELOCO_FAULT_TAG(path_rename);

// posix/socket.hpp, windows/socket.hpp
RELOCO_FAULT_TAG(socket_create);
RELOCO_FAULT_TAG(socket_bind);
RELOCO_FAULT_TAG(socket_connect);
RELOCO_FAULT_TAG(socket_accept);
RELOCO_FAULT_TAG(socket_read);
RELOCO_FAULT_TAG(socket_write);
RELOCO_FAULT_TAG(name_resolve);

// memory_map.hpp, executable_memory.hpp, posix/shared_memory.hpp, posix/locked_memory.hpp
RELOCO_FAULT_TAG(memory_map);
RELOCO_FAULT_TAG(code_map);
RELOCO_FAULT_TAG(shared_memory_open);
RELOCO_FAULT_TAG(memory_lock);

// io/: a reactor, operations that wait until a descriptor is ready, and changes of files
RELOCO_FAULT_TAG(reactor_open);
RELOCO_FAULT_TAG(reactor_watch); ///< For a new watch, and for one that changes.
RELOCO_FAULT_TAG(reactor_wait);
RELOCO_FAULT_TAG(async_read);
RELOCO_FAULT_TAG(async_write);
RELOCO_FAULT_TAG(async_accept);
RELOCO_FAULT_TAG(async_connect);
RELOCO_FAULT_TAG(file_watch_open);
RELOCO_FAULT_TAG(file_watch_add);

// the rest
RELOCO_FAULT_TAG(pipe_create);
RELOCO_FAULT_TAG(process_start);
RELOCO_FAULT_TAG(file_lock);
RELOCO_FAULT_TAG(random_fill);
RELOCO_FAULT_TAG(thread_start);
RELOCO_FAULT_TAG(library_open);
RELOCO_FAULT_TAG(serial_open);

} // namespace reloco::fault

// One program may be made of several libraries, each with points of its own: these names make the tags the same in all.
RELOCO_TYPE_ID_NAME(reloco::fault::fd_open, "reloco::fault::fd_open");
RELOCO_TYPE_ID_NAME(reloco::fault::fd_read, "reloco::fault::fd_read");
RELOCO_TYPE_ID_NAME(reloco::fault::fd_write, "reloco::fault::fd_write");
RELOCO_TYPE_ID_NAME(reloco::fault::fd_seek, "reloco::fault::fd_seek");
RELOCO_TYPE_ID_NAME(reloco::fault::fd_metadata, "reloco::fault::fd_metadata");
RELOCO_TYPE_ID_NAME(reloco::fault::fd_resize, "reloco::fault::fd_resize");
RELOCO_TYPE_ID_NAME(reloco::fault::fd_sync, "reloco::fault::fd_sync");
RELOCO_TYPE_ID_NAME(reloco::fault::fd_duplicate, "reloco::fault::fd_duplicate");
RELOCO_TYPE_ID_NAME(reloco::fault::fd_close, "reloco::fault::fd_close");
RELOCO_TYPE_ID_NAME(reloco::fault::file_open, "reloco::fault::file_open");
RELOCO_TYPE_ID_NAME(reloco::fault::file_read, "reloco::fault::file_read");
RELOCO_TYPE_ID_NAME(reloco::fault::file_write, "reloco::fault::file_write");
RELOCO_TYPE_ID_NAME(reloco::fault::file_flush, "reloco::fault::file_flush");
RELOCO_TYPE_ID_NAME(reloco::fault::file_close, "reloco::fault::file_close");
RELOCO_TYPE_ID_NAME(reloco::fault::path_open, "reloco::fault::path_open");
RELOCO_TYPE_ID_NAME(reloco::fault::path_metadata, "reloco::fault::path_metadata");
RELOCO_TYPE_ID_NAME(reloco::fault::path_create, "reloco::fault::path_create");
RELOCO_TYPE_ID_NAME(reloco::fault::path_remove, "reloco::fault::path_remove");
RELOCO_TYPE_ID_NAME(reloco::fault::path_rename, "reloco::fault::path_rename");
RELOCO_TYPE_ID_NAME(reloco::fault::socket_create, "reloco::fault::socket_create");
RELOCO_TYPE_ID_NAME(reloco::fault::socket_bind, "reloco::fault::socket_bind");
RELOCO_TYPE_ID_NAME(reloco::fault::socket_connect, "reloco::fault::socket_connect");
RELOCO_TYPE_ID_NAME(reloco::fault::socket_accept, "reloco::fault::socket_accept");
RELOCO_TYPE_ID_NAME(reloco::fault::socket_read, "reloco::fault::socket_read");
RELOCO_TYPE_ID_NAME(reloco::fault::socket_write, "reloco::fault::socket_write");
RELOCO_TYPE_ID_NAME(reloco::fault::name_resolve, "reloco::fault::name_resolve");
RELOCO_TYPE_ID_NAME(reloco::fault::memory_map, "reloco::fault::memory_map");
RELOCO_TYPE_ID_NAME(reloco::fault::code_map, "reloco::fault::code_map");
RELOCO_TYPE_ID_NAME(reloco::fault::shared_memory_open, "reloco::fault::shared_memory_open");
RELOCO_TYPE_ID_NAME(reloco::fault::memory_lock, "reloco::fault::memory_lock");
RELOCO_TYPE_ID_NAME(reloco::fault::reactor_open, "reloco::fault::reactor_open");
RELOCO_TYPE_ID_NAME(reloco::fault::reactor_watch, "reloco::fault::reactor_watch");
RELOCO_TYPE_ID_NAME(reloco::fault::reactor_wait, "reloco::fault::reactor_wait");
RELOCO_TYPE_ID_NAME(reloco::fault::async_read, "reloco::fault::async_read");
RELOCO_TYPE_ID_NAME(reloco::fault::async_write, "reloco::fault::async_write");
RELOCO_TYPE_ID_NAME(reloco::fault::async_accept, "reloco::fault::async_accept");
RELOCO_TYPE_ID_NAME(reloco::fault::async_connect, "reloco::fault::async_connect");
RELOCO_TYPE_ID_NAME(reloco::fault::file_watch_open, "reloco::fault::file_watch_open");
RELOCO_TYPE_ID_NAME(reloco::fault::file_watch_add, "reloco::fault::file_watch_add");
RELOCO_TYPE_ID_NAME(reloco::fault::pipe_create, "reloco::fault::pipe_create");
RELOCO_TYPE_ID_NAME(reloco::fault::process_start, "reloco::fault::process_start");
RELOCO_TYPE_ID_NAME(reloco::fault::file_lock, "reloco::fault::file_lock");
RELOCO_TYPE_ID_NAME(reloco::fault::random_fill, "reloco::fault::random_fill");
RELOCO_TYPE_ID_NAME(reloco::fault::thread_start, "reloco::fault::thread_start");
RELOCO_TYPE_ID_NAME(reloco::fault::library_open, "reloco::fault::library_open");
RELOCO_TYPE_ID_NAME(reloco::fault::serial_open, "reloco::fault::serial_open");
