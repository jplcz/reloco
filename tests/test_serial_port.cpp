// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// posix/serial_port.hpp, windows/serial_port.hpp and io/serial_port.hpp, on a pseudo-terminal: it has settings and
// carries bytes, but no wires.

#include "run_ready.hpp"
#include "test_cell.hpp"

#include <gtest/gtest.h>

#include <reloco/io/coroutine.hpp>
#include <reloco/io/modbus.hpp>
#include <reloco/io/platform.hpp>
#include <reloco/io/serial_port.hpp>
#include <reloco/scope_guard.hpp>

#include <cstdint>
#include <cstdlib>
#include <string>
#include <utility>

#if RELOCO_IO_HAS_FD_OPS && RELOCO_IO_HAS_DEFAULT_PLATFORM

namespace serial_port_tests {

namespace io = reloco::io;
namespace modbus = reloco::modbus;
using reloco::duration;
using reloco::error;
using reloco::result;
using reloco::serial_flow;
using reloco::serial_parity;
using reloco::serial_settings;
using reloco::serial_stop_bits;
using reloco::span;
using reactor = io::reactor;
using line = io::serial_transport<reactor>;
static_assert(io::is_async_reader_v<line> && io::is_async_writer_v<line>);

serial_settings at_speed(std::uint32_t baud) {
  serial_settings s;
  s.baud = baud;
  return s;
}

TEST(SerialPort, WhatCannotBe) {
  EXPECT_EQ(io::serial_port::open("").error(), error::invalid_argument);
  const std::string endless(500, 'x');
  EXPECT_EQ(io::serial_port::open(endless).error(), error::invalid_argument);
#if RELOCO_IO_HAS_POSIX
  EXPECT_EQ(io::serial_port::open("/dev/there/is/none").error(), error::not_found);
  EXPECT_EQ(io::serial_port::open("/dev/null").error(), error::not_a_tty);
#else
  EXPECT_EQ(io::serial_port::open("COM251").error(), error::not_found);
#endif
  EXPECT_FALSE(at_speed(0).is_valid());
  serial_settings s;
  EXPECT_TRUE(s.is_valid());
  s.data_bits = 9;
  EXPECT_FALSE(s.is_valid());
}

#if RELOCO_IO_HAS_POSIX

/** Both ends of a line: a pseudo-terminal, and what controls it. */
struct cable {
  reloco::owned_c_fd controller;
  std::string path;
};
reloco::optional<cable> make_cable() {
  RELOCO_UNSAFE("test code: posix_openpt returns a new descriptor, and ptsname's text is copied at once") {
    const int fd = ::posix_openpt(O_RDWR | O_NOCTTY);
    if (fd < 0) {
      return reloco::nullopt;
    }
    cable c{reloco::owned_c_fd::from_raw(fd), {}};
    EXPECT_EQ(::grantpt(fd), 0);
    EXPECT_EQ(::unlockpt(fd), 0);
    EXPECT_EQ(::fcntl(fd, F_SETFL, O_RDWR | O_NONBLOCK), 0);
    c.path = ::ptsname(fd);
    return c;
  }
}
#define MAKE_CABLE(name)                                                                                               \
  const auto name = make_cable();                                                                                      \
  if (!(name).has_value()) {                                                                                           \
    GTEST_SKIP() << "no pseudo-terminals here";                                                                        \
  }

struct termios mode_of(reloco::c_fd fd) {
  struct termios mode = {};
  RELOCO_UNSAFE("test code: tcgetattr fills mode") { EXPECT_EQ(::tcgetattr(fd.as_raw(), &mode), 0); }
  return mode;
}
bool has(tcflag_t flags, tcflag_t what) { return (flags & what) == what; }

TEST(SerialPort, Settings) {
  MAKE_CABLE(c);
  serial_settings s = at_speed(19200);
  const auto port = io::serial_port::open(c->path, s);
  ASSERT_TRUE(port) << static_cast<int>(port.error());
  struct termios mode = mode_of(port->borrow());
  RELOCO_UNSAFE("test code: cfgetospeed reads mode") { EXPECT_EQ(::cfgetospeed(&mode), speed_t{B19200}); }
  EXPECT_EQ(mode.c_lflag & static_cast<tcflag_t>(ICANON | ECHO | ISIG), 0U);
  EXPECT_EQ(mode.c_oflag & static_cast<tcflag_t>(OPOST), 0U);
  EXPECT_TRUE(has(mode.c_cflag, CREAD | CLOCAL | CS8));
  EXPECT_EQ(mode.c_iflag & static_cast<tcflag_t>(IXON | IXOFF | ICRNL), 0U);

  s.flow = serial_flow::xon_xoff;
  s.stop_bits = serial_stop_bits::two;
  ASSERT_TRUE(port->set(s));
  mode = mode_of(port->borrow());
  EXPECT_TRUE(has(mode.c_iflag, IXON | IXOFF));
  EXPECT_TRUE(has(mode.c_cflag, CSTOPB));
  s.flow = serial_flow::rts_cts;
  ASSERT_TRUE(port->set(s));
  mode = mode_of(port->borrow());
  EXPECT_TRUE(has(mode.c_cflag, CRTSCTS));
  EXPECT_EQ(mode.c_iflag & static_cast<tcflag_t>(IXON | IXOFF), 0U);
  s.data_bits = 4;
  EXPECT_EQ(port->set(s).error(), error::invalid_argument);
#if defined(__linux__)
  serial_settings even; // which tcsetattr leaves out without a word, for a pseudo-terminal
  even.parity = serial_parity::even;
  EXPECT_EQ(port->set(even).error(), error::unsupported_operation);
  serial_settings seven;
  seven.data_bits = 7;
  EXPECT_EQ(port->set(seven).error(), error::unsupported_operation);
#endif
  EXPECT_TRUE(port->discard(reloco::serial_queue::both));
  EXPECT_FALSE(port->lines()); // it has no wires
  EXPECT_FALSE(port->set_dtr(true));
}

#if defined(RELOCO_DETAIL_HAS_TERMIOS2)
TEST(SerialPort, AnySpeed) {
  MAKE_CABLE(c);
  const auto port = io::serial_port::open(c->path, at_speed(250000)); // that of DMX, and not a usual one
  ASSERT_TRUE(port) << static_cast<int>(port.error());
  EXPECT_EQ(port->baud().value(), 250000U);
  for (const std::uint32_t baud : {110U, 300U, 9600U, 74880U, 115200U, 921600U, 4000000U, 12000000U}) {
    ASSERT_TRUE(port->set(at_speed(baud))) << baud;
    EXPECT_EQ(port->baud().value(), baud);
    EXPECT_TRUE(has(mode_of(port->borrow()).c_cflag, CREAD | CLOCAL | CS8)) << baud;
  }
}
#endif

TEST(SerialPort, BelongsToOne) {
#if defined(__APPLE__)
  // Its pseudo-terminals refuse only the superuser (ptsd_open in xnu's tty_dev.c); serial ports refuse all others.
  GTEST_SKIP() << "needs a serial port";
#endif
  MAKE_CABLE(c);
  if (::geteuid() == 0) {
    GTEST_SKIP() << "the superuser may open it";
  }
  {
    const auto port = io::serial_port::open(c->path);
    ASSERT_TRUE(port);
    EXPECT_EQ(io::serial_port::open(c->path).error(), error::busy);
  }
}

TEST(SerialPort, Stream) {
  MAKE_CABLE(c);
  reactor r;
  ASSERT_TRUE(r.open());
  auto port = io::serial_port::open(c->path);
  ASSERT_TRUE(port);
  const line stream(std::move(*port));
  // All values, as none of them may be changed on the way, nor end or stop anything.
  test_cell<reloco::array<std::byte, 256>> sent{};
  for (std::size_t i = 0; i < 256; ++i) {
    (*sent)[i] = static_cast<std::byte>(i);
  }
  test_cell<reloco::array<std::byte, 256>> got{};
  test_cell<reloco::array<std::byte, 256>> back{};
  const test_cell<int> ends(0);
  const auto full = [&ends](result<std::size_t> n) noexcept {
    EXPECT_TRUE(n);
    EXPECT_EQ(n ? *n : 0, 256U);
    ++*ends;
  };
  {
    io::stream_read_operation<line> read(r);
    io::stream_write_operation<line> write(r);
    io::read_operation<reactor> their_read(r);
    io::write_operation<reactor> their_write(r);
    io::async_read(read, stream, got->as_span(), full);
    io::async_write(write, stream, span<const std::byte>(sent->as_span()), full);
    io::async_read(their_read, c->controller, back->as_span(), full);
    io::async_write(their_write, c->controller, span<const std::byte>(sent->as_span()), full);
    for (int i = 0; i < 1000 && *ends != 4; ++i) {
      ASSERT_TRUE(run_ready(r, duration::from_millis(5)));
    }
  } // a descriptor has one watch for reading, which is that of the last operation until it is gone
  EXPECT_EQ(*ends, 4);
  EXPECT_TRUE(*got == *sent);
  EXPECT_TRUE(*back == *sent);

  // Nothing to read is not the end, and waiting for it can be given up.
  const reactor::cancel_signal stop(r);
  const test_cell<error> why{};
  io::stream_read_some_operation<line> some(r);
  io::async_read_some(
      some, stream, got->as_span(),
      [&](result<std::size_t> n) noexcept {
        *why = n ? error{} : n.error();
        ++*ends;
      },
      stop);
  ASSERT_TRUE(run_ready(r, duration::from_millis(5)));
  EXPECT_EQ(*ends, 4);
  (void)stop.emit();
  for (int i = 0; i < 1000 && *ends != 5; ++i) {
    ASSERT_TRUE(run_ready(r, duration::from_millis(5)));
  }
  EXPECT_EQ(*why, error::operation_canceled);

  line::finish_operation finish(r);
  io::async_finish(finish, stream, [&ends](result<void> e) noexcept {
    EXPECT_TRUE(e);
    ++*ends;
  });
  ASSERT_TRUE(run_ready(r, duration::from_millis(5)));
  EXPECT_EQ(*ends, 6);
}

// A device at the other end of the line answers.
struct meter {
  [[nodiscard]] modbus::exception check(modbus::table, std::uint16_t first, std::uint16_t count, bool) const noexcept {
    return first + count > 10 ? modbus::exception::illegal_address : modbus::exception::none;
  }
  [[nodiscard]] std::uint16_t read(modbus::table, std::uint16_t address) const noexcept {
    return static_cast<std::uint16_t>(0x1100U + address); // 0x11 is XON
  }
  void write(modbus::table, std::uint16_t, std::uint16_t) const noexcept {}
};

struct controller_stream { // the other end as a stream
  using reactor_type = reactor;
  using read_operation = io::read_some_operation<reactor>;
  using write_operation = io::write_some_operation<reactor>;
  using finish_operation = line::finish_operation;
  using cancel_ref = line::cancel_ref;

  template <typename Handler>
  void start_read(read_operation &op, span<std::byte> buf RELOCO_LIFETIME_CAPTURE_BY(op), Handler &&h,
                  cancel_ref cancel RELOCO_LIFETIME_CAPTURE_BY(op)) const noexcept {
    io::async_read_some(op, fd, buf, std::forward<Handler>(h), cancel);
  }
  template <typename Handler>
  void start_write(write_operation &op, span<const std::byte> data RELOCO_LIFETIME_CAPTURE_BY(op), Handler &&h,
                   cancel_ref cancel RELOCO_LIFETIME_CAPTURE_BY(op)) const noexcept {
    io::async_write_some(op, fd, data, std::forward<Handler>(h), cancel);
  }
  template <typename Handler> void start_finish(finish_operation &op, Handler &&h, cancel_ref) const noexcept {
    op.start({}, std::forward<Handler>(h));
  }
  int fd;
};

TEST(SerialPort, Modbus) {
  MAKE_CABLE(c);
  reactor r;
  ASSERT_TRUE(r.open());
  auto port = io::serial_port::open(c->path, at_speed(19200));
  ASSERT_TRUE(port);
  const line device(std::move(*port));
  const controller_stream ours{c->controller.borrow().as_raw()};
  const meter readings;
  const reactor::cancel_signal stop(r);
  const test_cell<int> served(0);
  io::modbus_server<line, modbus::rtu, meter> server(r);
  server.start(device, readings, [&served](result<void>) noexcept { ++*served; }, stop);

  const io::modbus_client<modbus::rtu> client(duration::from_secs(5));
  const test_cell<int> ends(0);
  const test_cell<std::uint16_t> value(std::uint16_t{0});
  io::modbus_call<controller_stream, modbus::rtu> call(r, client);
  call.start(ours, 1, modbus::read_holding_registers(3, 1), [&](result<modbus::pdu> a) noexcept {
    EXPECT_TRUE(a);
    if (a) {
      const auto v = modbus::registers_in(a->bytes(), 1);
      *value = v ? v->at(0) : std::uint16_t{0};
    }
    ++*ends;
  });
  for (int i = 0; i < 1000 && *ends == 0; ++i) {
    ASSERT_TRUE(run_ready(r, duration::from_millis(5)));
  }
  EXPECT_EQ(*value, 0x1103);
  (void)stop.emit();
  for (int i = 0; i < 1000 && *served == 0; ++i) {
    ASSERT_TRUE(run_ready(r, duration::from_millis(5)));
  }
  EXPECT_EQ(*served, 1);
}

#endif // RELOCO_IO_HAS_POSIX

#if RELOCO_IO_HAS_IOCP
// With RELOCO_TEST_SERIAL_PORT=COM3, for one, whose other end sends back what it gets.
TEST(SerialPort, Echo) {
  const char *name = nullptr;
  RELOCO_UNSAFE("test code: nothing changes the environment") { name = std::getenv("RELOCO_TEST_SERIAL_PORT"); }
  if (name == nullptr) {
    GTEST_SKIP() << "no port to try it with";
  }
  reactor r;
  ASSERT_TRUE(r.open());
  const std::string text(name);
  auto port = io::serial_port::open(text, at_speed(19200));
  ASSERT_TRUE(port) << static_cast<int>(port.error());
  EXPECT_EQ(port->baud().value(), 19200U);
  const line stream(std::move(*port));
  test_cell<reloco::array<std::byte, 256>> sent{};
  for (std::size_t i = 0; i < 256; ++i) {
    (*sent)[i] = static_cast<std::byte>(i);
  }
  test_cell<reloco::array<std::byte, 256>> got{};
  const test_cell<int> ends(0);
  const auto full = [&ends](result<std::size_t> n) noexcept {
    EXPECT_TRUE(n);
    EXPECT_EQ(n ? *n : 0, 256U);
    ++*ends;
  };
  io::stream_read_operation<line> read(r);
  io::stream_write_operation<line> write(r);
  io::async_read(read, stream, got->as_span(), full);
  io::async_write(write, stream, span<const std::byte>(sent->as_span()), full);
  for (int i = 0; i < 1000 && *ends != 2; ++i) {
    ASSERT_TRUE(run_ready(r, duration::from_millis(5)));
  }
  EXPECT_EQ(*ends, 2);
  EXPECT_TRUE(*got == *sent);
}
#endif

} // namespace serial_port_tests

#endif
