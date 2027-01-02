// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file test_fault_points.cpp
 * @brief Lets each fault point of reloco/fault_points.hpp fail, and looks that the caller gets the error and nothing
 * has happened. CTest runs these with `--need-faults "fault::*"`, so a new point without a test here is a failure.
 *
 * A point is in front of its call of the system. So most of these need no file, network or right to do it.
 */

#include <reloco/array.hpp>
#include <reloco/c_file.hpp>
#include <reloco/cell.hpp>
#include <reloco/duration.hpp>
#include <reloco/executable_memory.hpp>
#include <reloco/fault_points.hpp>
#include <reloco/io/fd_ops.hpp>
#include <reloco/io/file_watch.hpp>
#include <reloco/io/platform.hpp>
#include <reloco/io/reactor.hpp>
#include <reloco/memory_map.hpp>
#include <reloco/net/address.hpp>
#include <reloco/optional.hpp>
#include <reloco/posix/atomic_file.hpp>
#include <reloco/posix/can_socket.hpp>
#include <reloco/posix/dynamic_library.hpp>
#include <reloco/posix/entropy.hpp>
#include <reloco/posix/file_lock.hpp>
#include <reloco/posix/filesystem.hpp>
#include <reloco/posix/locked_memory.hpp>
#include <reloco/posix/pipe.hpp>
#include <reloco/posix/process.hpp>
#include <reloco/posix/serial_port.hpp>
#include <reloco/posix/shared_memory.hpp>
#include <reloco/posix/socket.hpp>
#include <reloco/scope.hpp>
#include <reloco/span.hpp>
#include <reloco/string.hpp>
#include <reloco/string_view.hpp>
#include <reloco/test_faults.hpp>
#include <reloco/thread.hpp>
#include <reloco/windows/dynamic_library.hpp>
#include <reloco/windows/serial_port.hpp>
#include <reloco/windows/socket.hpp>

#include <cstddef>
#include <utility>

namespace {

namespace fault = reloco::fault;
using reloco::array;
using reloco::error;
using reloco::result;
using reloco::string;
using reloco::string_view;

/** One call, whose point @p Tag fails: it has to give the error @p why. */
template <typename Tag, typename Call> void fails(const reloco::test::context &t, error why, Call &&call) noexcept {
  RELOCO_INJECT(Tag, once());
  RELOCO_CHECK_ERROR(call(), why);
}

RELOCO_TEST(points, of_c_files) {
  using file = reloco::owned_c_file;
  RELOCO_REQUIRE_VALUE(const string name, string::try_allocate(t.allocator(), "no such folder/file"));
  fails<fault::file_open>(t, error::permission_denied, [&] { return file::open(name, reloco::c_file_mode::read); });
  fails<fault::file_open>(t, error::permission_denied, [] { return file::temporary(); });

  RELOCO_REQUIRE_VALUE(file some, file::temporary());
  array<std::byte, 4> room{};
  fails<fault::file_write>(t, error::no_space, [&] { return some.borrow().write(room.as_span()); });
  fails<fault::file_flush>(t, error::no_space, [&] { return some.borrow().flush(); });
  some.borrow().rewind();
  fails<fault::file_read>(t, error::io_error, [&] { return some.borrow().read(room.as_span()); });
  RELOCO_CHECK_EQ(some.borrow().read(room.as_span()), 0U, "nothing was written");
  fails<fault::file_close>(t, error::no_space, [&] { return some.close(); });
  RELOCO_CHECK(!some, "a close that fails has closed");
}

RELOCO_TEST(points, of_threads) {
  fails<fault::thread_start>(t, error::resource_exhausted, [&]() -> result<void> {
    RELOCO_ASSIGN_OR_RETURN(auto one, reloco::spawn([]() noexcept {}, t.allocator()));
    std::move(one).join();
    return {};
  });
  fails<fault::thread_start>(t, error::resource_exhausted, [&]() -> result<void> {
    RELOCO_ASSIGN_OR_RETURN(auto one, reloco::thread_builder().name("one").spawn([]() noexcept {}, t.allocator()));
    std::move(one).join();
    return {};
  });
}

RELOCO_TEST(points, of_code) {
  fails<fault::code_map>(t, error::allocation_failed, [] { return reloco::writable_code::try_create(1); });
  fails<fault::code_map>(t, error::allocation_failed, [] { return reloco::live_code::try_create(1); });
}

#if RELOCO_IO_HAS_DEFAULT_PLATFORM
namespace io = reloco::io;

/** Runs @p start, which begins an operation with the handler that it is given; what this was told. */
template <typename Start> result<void> outcome_of(const io::reactor &r, Start &&start) noexcept {
  reloco::optional<result<void>> told;
  start([&told](const auto &given) noexcept {
    told.emplace(given ? result<void>() : result<void>(reloco::unexpected(given.error())));
  });
  RELOCO_RETURN_IF_ERROR(r.run());
  return told.has_value() ? *told : result<void>(reloco::unexpected(error::not_found));
}

RELOCO_TEST(points, of_a_reactor) {
  io::reactor r;
  fails<fault::reactor_open>(t, error::too_many_open_files, [&] { return r.open(); });
  RELOCO_REQUIRE_OK(r.open());
  const reloco::cell<bool> rang(false);
  io::io_timer<io::reactor> soon;
  soon.on_expiry([&rang]() noexcept { rang.set(true); });
  soon.start_after(r, reloco::duration::from_millis(1));
  fails<fault::reactor_wait>(t, error::io_error, [&] { return r.run_one(); });
  RELOCO_CHECK_OK(r.run());
  RELOCO_CHECK(rang.get(), "the timer is still there after the failure");
}
#endif

#if RELOCO_HAS_POSIX_OS
namespace os = reloco::posix;
#elif defined(_WIN32)
namespace os = reloco::windows;
#endif

#if RELOCO_HAS_POSIX_OS || defined(_WIN32)

RELOCO_TEST(points, of_sockets) {
  RELOCO_REQUIRE_VALUE(const auto any, reloco::net::socket_address::parse("127.0.0.1:0"));
  fails<fault::socket_create>(t, error::too_many_open_files, [&] { return os::tcp_listener::bind(any); });
  fails<fault::socket_bind>(t, error::address_in_use, [&] { return os::tcp_listener::bind(any); });
  RELOCO_REQUIRE_VALUE(const auto listener, os::tcp_listener::bind(any));
  RELOCO_REQUIRE_VALUE(const auto address, listener.local_address());
  fails<fault::socket_connect>(t, error::connection_refused, [&] { return os::tcp_stream::connect(address); });
  fails<fault::socket_connect>(t, error::connection_refused, [&] { return os::tcp_stream::start_connect(address); });
  RELOCO_REQUIRE_VALUE(const auto client, os::tcp_stream::connect(address));
  fails<fault::socket_accept>(t, error::too_many_open_files, [&] { return listener.accept(); });
  RELOCO_REQUIRE_VALUE(const auto server, listener.accept());

  array<std::byte, 4> room{};
  fails<fault::socket_write>(t, error::connection_reset, [&] { return client.write(room.as_span()); });
  RELOCO_CHECK_OK(client.write_all(room.as_span()));
  fails<fault::socket_read>(t, error::connection_reset, [&] { return server.stream.read(room.as_span()); });
  RELOCO_CHECK_OK(server.stream.read_exact(room.as_span()), "the bytes are still there");

  RELOCO_REQUIRE_VALUE(const string host, string::try_allocate(t.allocator(), "localhost"));
  fails<fault::name_resolve>(t, error::try_again, [&] { return os::resolve(host, 1); });
}

RELOCO_TEST(points, of_datagrams) {
  RELOCO_REQUIRE_VALUE(const auto any, reloco::net::socket_address::parse("127.0.0.1:0"));
  RELOCO_REQUIRE_VALUE(const auto socket, os::udp_socket::bind(any));
  RELOCO_REQUIRE_VALUE(const auto address, socket.local_address());
  array<std::byte, 4> room{};
  fails<fault::socket_write>(t, error::connection_reset, [&] { return socket.send_to(room.as_span(), address); });
  fails<fault::socket_read>(t, error::connection_reset, [&] { return socket.receive_from(room.as_span()); });
  const array<reloco::net::outgoing_datagram, 1> out{{{room.as_span(), address}}};
  fails<fault::socket_write>(t, error::connection_reset, [&] { return socket.send_many(out.as_span()); });
  array<reloco::net::incoming_datagram, 1> in{};
  in[0].buffer = room.as_span();
  fails<fault::socket_read>(t, error::connection_reset, [&] { return socket.receive_many(in.as_span()); });
}

RELOCO_TEST(points, of_serial_ports) {
  fails<fault::serial_open>(t, error::permission_denied, [] { return os::serial_port::open("no such port"); });
}

RELOCO_TEST(points, of_libraries) {
  RELOCO_REQUIRE_VALUE(const string name, string::try_allocate(t.allocator(), "no such library"));
  fails<fault::library_open>(t, error::not_found, [&]() -> result<void> {
    RELOCO_UNSAFE("nothing is loaded") {
      const auto library = os::dynamic_library::open(name);
      return library ? result<void>() : result<void>(reloco::unexpected(library.error()));
    }
  });
}

#endif

#if RELOCO_IO_HAS_IOCP
/** Here each request has a watch, and the one of this read cannot begin. */
RELOCO_TEST(points, of_requests) {
  io::reactor r;
  RELOCO_REQUIRE_OK(r.open());
  RELOCO_REQUIRE_VALUE(const auto any, reloco::net::socket_address::parse("127.0.0.1:0"));
  RELOCO_REQUIRE_VALUE(const auto listener, os::tcp_listener::bind(any));
  RELOCO_REQUIRE_VALUE(const auto address, listener.local_address());
  RELOCO_REQUIRE_VALUE(const auto client, os::tcp_stream::connect(address));
  array<std::byte, 4> room{};
  io::read_some_operation<io::reactor> read(r);
  fails<fault::reactor_watch>(t, error::resource_exhausted, [&] {
    return outcome_of(r, [&](auto done) noexcept { io::async_read_some(read, client, room.as_span(), done); });
  });
}
#endif

#if RELOCO_IO_HAS_FILE_WATCH && RELOCO_IO_HAS_DEFAULT_PLATFORM
RELOCO_TEST(points, of_watched_files) {
  io::reactor r;
  RELOCO_REQUIRE_OK(r.open());
  io::file_watcher<io::reactor> watcher(r);
  RELOCO_REQUIRE_VALUE(const string here, string::try_allocate(t.allocator(), "."));
#if defined(_WIN32)
  RELOCO_REQUIRE_OK(watcher.open(t.allocator()));
  fails<fault::file_watch_open>(t, error::too_many_open_files, [&] { return watcher.add(here); });
#else
  fails<fault::file_watch_open>(t, error::too_many_open_files, [&] { return watcher.open(t.allocator()); });
  RELOCO_REQUIRE_OK(watcher.open(t.allocator()));
#if defined(__linux__)
  fails<fault::file_watch_add>(t, error::no_space, [&] { return watcher.add(here); });
#endif
  RELOCO_CHECK_OK(watcher.add(here));
#endif
}
#endif

#if RELOCO_HAS_POSIX_OS

/** A file without a name. */
result<reloco::owned_c_fd> some_file(const reloco::test::context &t) noexcept {
  RELOCO_ASSIGN_OR_RETURN(const string folder, string::try_allocate(t.calm_allocator(), "."));
  RELOCO_ASSIGN_OR_RETURN(auto file, os::temporary_file::create_in(folder, 0600, t.calm_allocator()));
  return std::move(file).unlink();
}

RELOCO_TEST(points, of_descriptors) {
  using reloco::fd_open_options;
  RELOCO_REQUIRE_VALUE(const string name, string::try_allocate(t.allocator(), "no such folder/file"));
  fails<fault::fd_open>(t, error::permission_denied,
                        [&] { return reloco::owned_c_fd::open(name, fd_open_options::read_only()); });

  RELOCO_REQUIRE_VALUE(auto file, some_file(t));
  array<std::byte, 4> room{};
  fails<fault::fd_write>(t, error::no_space, [&] { return file.borrow().write(room.as_span()); });
  fails<fault::fd_write>(t, error::no_space, [&] { return file.borrow().write_at(0, room.as_span()); });
  fails<fault::fd_resize>(t, error::no_space, [&] { return file.borrow().set_size(9); });
  RELOCO_REQUIRE_VALUE(const auto about, file.borrow().metadata());
  RELOCO_CHECK_EQ(about.size, 0U, "nothing was written");
  fails<fault::fd_metadata>(t, error::io_error, [&] { return file.borrow().metadata(); });
  fails<fault::fd_read>(t, error::io_error, [&] { return file.borrow().read(room.as_span()); });
  fails<fault::fd_read>(t, error::io_error, [&] { return file.borrow().read_at(0, room.as_span()); });
  fails<fault::fd_seek>(t, error::io_error, [&] { return file.borrow().seek(reloco::seek_from::start(0)); });
  fails<fault::fd_sync>(t, error::io_error, [&] { return file.borrow().sync_all(); });
  fails<fault::fd_sync>(t, error::io_error, [&] { return file.borrow().sync_data(); });
  fails<fault::fd_duplicate>(t, error::too_many_open_files, [&] { return file.borrow().try_clone(); });
  fails<fault::file_lock>(t, error::resource_exhausted, [&]() -> result<void> {
    const auto lock = os::file_lock::exclusive(file);
    return lock ? result<void>() : result<void>(reloco::unexpected(lock.error()));
  });
  fails<fault::memory_map>(t, error::allocation_failed, [&] { return reloco::memory_map_mut::anonymous(1); });
  RELOCO_REQUIRE_OK(file.borrow().set_size(9));
  fails<fault::memory_map>(t, error::allocation_failed,
                           [&] { return reloco::shared_memory_map::map_file(file.borrow()); });
  fails<fault::fd_close>(t, error::io_error, [&] { return file.close(); });
  RELOCO_CHECK(!file, "a close that fails has closed");
}

RELOCO_TEST(points, of_paths) {
  RELOCO_REQUIRE_VALUE(const string here, string::try_allocate(t.allocator(), "."));
  RELOCO_REQUIRE_VALUE(const string name, string::try_allocate(t.allocator(), "no such folder/file"));
  fails<fault::path_open>(t, error::permission_denied, [&] { return os::open_directory(here); });
  fails<fault::fd_duplicate>(t, error::too_many_open_files, [&] { return os::directory::open(here); });
  fails<fault::path_metadata>(t, error::permission_denied, [&] { return os::metadata(here); });
  fails<fault::path_create>(t, error::no_space, [&] { return os::create_directory(name); });
  fails<fault::path_remove>(t, error::permission_denied, [&] { return os::remove_file(name); });
  fails<fault::path_rename>(t, error::no_space, [&] { return os::rename(name, name); });
}

RELOCO_TEST(points, of_processes_and_memory) {
  fails<fault::pipe_create>(t, error::too_many_open_files, [] { return os::make_pipe(); });
  RELOCO_REQUIRE_VALUE(auto program, os::command::create("true", t.allocator()));
  fails<fault::process_start>(t, error::resource_exhausted, [&] { return program.spawn(); });
  array<std::byte, 4> room{};
  fails<fault::random_fill>(t, error::io_error, [&] { return os::fill_random(room.as_span()); });
  fails<fault::memory_lock>(t, error::allocation_failed, [] { return os::locked_memory::create(1); });
  RELOCO_REQUIRE_VALUE(const string name, string::try_allocate(t.allocator(), "/reloco-no-such-memory"));
  fails<fault::shared_memory_open>(t, error::too_many_open_files, [&] { return os::create_shared_memory(name, 1); });
  fails<fault::shared_memory_open>(t, error::too_many_open_files, [&] { return os::open_shared_memory(name, false); });
#if RELOCO_HAS_SEALED_MEMORY
  fails<fault::shared_memory_open>(t, error::too_many_open_files, [&] { return os::create_memory_file(name, 1); });
#endif
}

RELOCO_TEST(points, of_unix_sockets) {
  fails<fault::socket_create>(t, error::too_many_open_files, [] { return os::unix_stream::make_pair(); });
  RELOCO_REQUIRE_VALUE(const auto both, os::unix_stream::make_pair());
  array<std::byte, 4> room{};
  const array<reloco::c_fd, 1> sent{{both.first.borrow()}};
  fails<fault::socket_write>(t, error::connection_reset,
                             [&] { return both.first.write_with_fds(room.as_span(), sent.as_span()); });
  fails<fault::socket_read>(t, error::connection_reset, [&] { return both.second.read_with_fds(room.as_span()); });

  RELOCO_REQUIRE_VALUE(const auto two, os::unix_datagram::make_pair());
  fails<fault::socket_write>(t, error::connection_reset, [&] { return two.first.send(room.as_span()); });
  fails<fault::socket_write>(t, error::connection_reset, [&] { return two.first.send_to(room.as_span(), "x"); });
  fails<fault::socket_read>(t, error::connection_reset, [&] { return two.second.receive(room.as_span()); });
  fails<fault::socket_read>(t, error::connection_reset, [&] { return two.second.receive_from(room.as_span()); });
}

#if RELOCO_HAS_CAN_SOCKET
RELOCO_TEST(points, of_can) {
  // "lo" is there on every Linux, and is no CAN interface; nothing is asked of it.
  fails<fault::socket_create>(t, error::too_many_open_files, [] { return os::can_socket::open("lo"); });
  RELOCO_REQUIRE_VALUE(auto both, os::unix_stream::make_pair());
  const auto can = os::can_socket::from_fd(std::move(both.first).into_fd());
  fails<fault::socket_write>(t, error::resource_exhausted, [&] { return can.send({}); });
  fails<fault::socket_read>(t, error::connection_reset, [&] { return can.receive(); });
}
#endif

#if RELOCO_IO_HAS_FD_OPS && RELOCO_IO_HAS_DEFAULT_PLATFORM

RELOCO_TEST(points, of_operations) {
  io::reactor r;
  RELOCO_REQUIRE_OK(r.open());
  RELOCO_REQUIRE_VALUE(const auto both, os::unix_stream::make_pair());
  RELOCO_REQUIRE_OK(both.first.set_nonblocking(true));
  const int fd = both.first.borrow().as_raw();
  array<std::byte, 4> room{};

  io::read_some_operation<io::reactor> read(r);
  fails<fault::async_read>(t, error::connection_reset, [&] {
    return outcome_of(r, [&](auto done) noexcept { io::async_read_some(read, fd, room.as_span(), done); });
  });
  io::write_operation<io::reactor> write(r);
  fails<fault::async_write>(t, error::connection_reset, [&] {
    return outcome_of(r, [&](auto done) noexcept { io::async_write(write, fd, room.as_span(), done); });
  });
  io::accept_operation<io::reactor> accept(r);
  fails<fault::async_accept>(t, error::too_many_open_files, [&] {
    return outcome_of(r, [&](auto done) noexcept { io::async_accept(accept, fd, done); });
  });
  io::connect_operation<io::reactor> connect(r);
  const sockaddr_in nowhere{};
  fails<fault::async_connect>(t, error::connection_refused, [&] {
    return outcome_of(r, [&](auto done) noexcept { io::async_connect(connect, fd, nowhere, done); });
  });
  // Nothing is there to read, so this one waits for it, and that fails.
  fails<fault::reactor_watch>(t, error::resource_exhausted, [&] {
    return outcome_of(r, [&](auto done) noexcept { io::async_read_some(read, fd, room.as_span(), done); });
  });

  io::io_watch<io::reactor> watch;
  watch.on_ready([](io::io_events) noexcept {});
  RELOCO_REQUIRE_OK(watch.arm(r, fd, io::interest::readable()));
  fails<fault::reactor_watch>(t, error::resource_exhausted, [&] { return watch.rearm(io::interest::writable()); });
}
#endif

#endif

} // namespace
