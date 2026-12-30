// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// unix_sockets.hpp, and the Unix datagrams of posix/socket.hpp. Built as C++17 and as C++20.

#include "test_cell.hpp"

#include <gtest/gtest.h>

#include <reloco/io/coroutine.hpp>
#include <reloco/io/platform.hpp>
#include <reloco/io/unix_sockets.hpp>
#include <reloco/lifetime.hpp>

#if RELOCO_IO_HAS_SOCKETS && RELOCO_IO_HAS_POSIX && RELOCO_IO_HAS_DEFAULT_PLATFORM

#include <reloco/posix/pipe.hpp>

#include <cstdlib>
#include <string>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {

using reloco::c_fd;
using reloco::error;
using reloco::result;
using reloco::span;
using reloco::string_view;
namespace io = reloco::io;
namespace posix = reloco::posix;
using reactor = io::reactor;

template <typename T> error error_of(const result<T> &v) noexcept { return v ? error{} : v.error(); }
std::string text(string_view v) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    return std::string(v.begin(), v.end());
  }
}

class IoUnixSocketsTest : public ::testing::Test {
protected:
  void SetUp() override {
    RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test "
                  "made, within their bounds") {
      std::string name = "/tmp/reloco-unix-XXXXXX";
      ASSERT_NE(::mkdtemp(name.data()), nullptr);
      dir = name;
      ASSERT_TRUE(r.open());
    }
  }
  void TearDown() override {
    RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test "
                  "made, within their bounds") {
      for (const std::string &p : *used) {
        (void)::unlink(p.c_str());
      }
      EXPECT_EQ(::rmdir(dir.c_str()), 0);
    }
  }
  std::string path(const char *name) const {
    RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test "
                  "made, within their bounds") {
      used->push_back(dir + "/" + name);
      return used->back();
    }
  }
  static string_view view(const std::string &s RELOCO_LIFETIMEBOUND) { return string_view(s.data(), s.size()); }

  std::string dir;
  const test_cell<std::vector<std::string>> used{};
  reactor r;
};

TEST_F(IoUnixSocketsTest, BlockingDatagrams) {
  const std::string at = path("a");
  const std::string from = path("b");
  auto a = posix::unix_datagram::bind(view(at));
  auto b = posix::unix_datagram::bind(view(from));
  auto nobody = posix::unix_datagram::unbound();
  ASSERT_TRUE(a && b && nobody);
  EXPECT_EQ(error_of(posix::unix_datagram::bind(view(at))), error::address_in_use);

  reloco::array<std::byte, 16> buf{};
  ASSERT_TRUE(b->send_to(string_view("hello").as_bytes(), view(at)));
  auto got = a->receive_from(buf.as_span());
  ASSERT_TRUE(got);
  EXPECT_EQ(got->size, 5U);
  EXPECT_EQ(text(got->sender.path()), from);
  EXPECT_FALSE(got->sender.is_unnamed());
  ASSERT_TRUE(a->send_to(string_view("back").as_bytes(), got->sender.path())); // an answer
  auto n = b->receive(buf.as_span());
  ASSERT_TRUE(n);
  EXPECT_EQ(text(string_view::from_bytes(buf.as_span().first(*n))), "back");

  ASSERT_TRUE(nobody->connect(view(at)));
  ASSERT_TRUE(nobody->send(span<const std::byte>())); // an empty datagram is one, too
  got = a->receive_from(buf.as_span());
  ASSERT_TRUE(got);
  EXPECT_EQ(got->size, 0U);
  EXPECT_TRUE(got->sender.is_unnamed());

  const std::string long_path(200, 'x');
  EXPECT_EQ(error_of(posix::unix_address::from_path(string_view(long_path))), error::name_too_long);
  EXPECT_EQ(error_of(a->send_to(string_view("x").as_bytes(), view(dir + "/none"))), error::not_found);
}

TEST_F(IoUnixSocketsTest, AbstractNames) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    const std::string at = "@reloco-test-" + std::to_string(::getpid());
#if defined(__linux__)
  const std::string from = at + "-b";
  {
    auto a = io::unix_datagram_bind(view(at));
    auto b = io::unix_datagram_bind(view(from));
    ASSERT_TRUE(a && b);
    EXPECT_NE(::access(at.c_str(), F_OK), 0); // no file
    EXPECT_EQ(error_of(posix::unix_datagram::bind(view(at))), error::address_in_use);
    reloco::array<std::byte, 8> buf{};
    ASSERT_TRUE(b->send_to(string_view("x").as_bytes(), view(at)));
    auto got = a->receive_from(buf.as_span());
    ASSERT_TRUE(got);
    EXPECT_EQ(text(got->sender.path()), from);
    ASSERT_TRUE(a->send_to(string_view("yz").as_bytes(), got->sender.path()));
    auto n = b->receive(buf.as_span());
    EXPECT_TRUE(n && *n == 2);
  }
  auto listener = io::unix_listen(view(at)); // free again
  ASSERT_TRUE(listener);
  const test_cell<bool> connected{false};
  io::unix_connect_operation<reactor> connect(r);
  io::async_unix_connect(connect, view(at), [&](result<posix::unix_stream> s) noexcept { *connected = s.has_value(); });
  ASSERT_TRUE(r.run());
  EXPECT_TRUE(*connected);

  // The longest name there is, and names that are none. Zero bytes are part of a name.
  const std::string longest = "@" + std::string(107, 'n');
  EXPECT_TRUE(posix::unix_datagram::bind(view(longest)));
  EXPECT_EQ(error_of(posix::unix_address::from_path(view(longest + "n"))), error::name_too_long);
  EXPECT_EQ(error_of(posix::unix_address::from_path(string_view("@"))), error::invalid_argument);
  const std::string with_zero("@a\0b", 4);
  auto address = posix::unix_address::from_path(view(with_zero));
  ASSERT_TRUE(address);
  EXPECT_EQ(text(address->path()), with_zero);
#else
  EXPECT_EQ(error_of(posix::unix_address::from_path(view(at))), error::unsupported_operation);
#endif
  EXPECT_EQ(error_of(posix::unix_address::from_path(view(std::string("a\0b", 3)))), error::invalid_argument);
  auto file = posix::unix_address::from_path(string_view("./@name"));
  EXPECT_TRUE(file && text(file->path()) == "./@name");
  }
}

TEST_F(IoUnixSocketsTest, Connects) {
  const std::string at = path("s");
  auto listener = io::unix_listen(view(at));
  ASSERT_TRUE(listener);
  const test_cell<reloco::optional<posix::unix_stream>> far_end{};
  reactor::cancel_signal stop(r);
  const test_cell<error> e{};
  io::unix_accept_operation<reactor> accept(r);
  const test_cell<reloco::optional<posix::unix_stream>> near_end{};
  io::unix_connect_operation<reactor> connect(r);
  io::async_accept(accept, *listener, [&](result<posix::unix_stream> s) noexcept {
    ASSERT_TRUE(s);
    far_end->emplace(std::move(*s));
  });
  io::async_unix_connect(connect, view(at), [&](result<posix::unix_stream> s) noexcept {
    ASSERT_TRUE(s);
    near_end->emplace(std::move(*s));
  });
  ASSERT_TRUE(r.run());
  ASSERT_TRUE(near_end->has_value() && far_end->has_value());
  ASSERT_TRUE((*near_end)->write_all(string_view("abc").as_bytes()));
  reloco::array<std::byte, 3> buf{};
  ASSERT_TRUE((*far_end)->read_exact(buf.as_span()));
  EXPECT_EQ(text(string_view::from_bytes(buf.as_span())), "abc");

  auto on_end = [&e](result<posix::unix_stream> s) noexcept { *e = error_of(s); };
  io::async_unix_connect(connect, view(dir + "/none"), on_end);
  ASSERT_TRUE(r.run());
  EXPECT_EQ(*e, error::not_found);
  const std::string long_path(200, 'x');
  io::async_unix_connect(connect, string_view(long_path), on_end);
  ASSERT_TRUE(r.run());
  EXPECT_EQ(*e, error::name_too_long);
  stop.emit();
  io::async_unix_connect(connect, view(at), on_end, stop);
  ASSERT_TRUE(r.run());
  EXPECT_EQ(*e, error::operation_canceled);
}

TEST_F(IoUnixSocketsTest, DescriptorsWithBytes) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    const auto ends = posix::unix_stream::make_pair();
    ASSERT_TRUE(ends);
    ASSERT_TRUE(ends->first.set_nonblocking(true));
    ASSERT_TRUE(ends->second.set_nonblocking(true));
    auto pipe = posix::make_pipe();
    ASSERT_TRUE(pipe);

    // More than the socket holds: the descriptor goes with the first part, once.
    const std::vector<std::byte> sent(2'000'000, std::byte{7});
    std::vector<std::byte> buf(100'000);
    const reloco::array<c_fd, 1> fds{pipe->writer.borrow()};
    const test_cell<error> e{};
    const test_cell<std::size_t> written{0};
    io::write_with_fds_operation<reactor> write(r);
    const test_cell<io::read_with_fds_operation<reactor>> read(r);
    const test_cell<std::size_t> received{0};
    const test_cell<std::vector<reloco::owned_c_fd>> got{};
    io::async_write_with_fds(write, ends->first, span<const std::byte>(sent.data(), sent.size()),
                             span<const c_fd>(fds.data(), fds.size()), [&](result<std::size_t> n) noexcept {
                               EXPECT_TRUE(n);
                               *written = n ? *n : 0;
                               EXPECT_TRUE(ends->first.shutdown(reloco::net::shutdown_mode::write));
                             });
    struct reader {
      const test_cell<io::read_with_fds_operation<reactor>> &op;
      const posix::unix_stream &from;
      std::vector<std::byte> &buf;
      const test_cell<std::size_t> &received;
      const test_cell<std::vector<reloco::owned_c_fd>> &got;
      void next() const noexcept {
        io::async_read_with_fds(*op, from, span<std::byte>(buf.data(), buf.size()),
                                [this](result<posix::unix_stream::message> m) noexcept {
                                  ASSERT_TRUE(m);
                                  EXPECT_FALSE(m->fds_lost);
                                  *received += m->size;
                                  while (!m->fds.empty()) {
                                    auto fd = m->fds.pop();
                                    got->push_back(std::move(*fd));
                                  }
                                  if (m->size != 0) {
                                    next();
                                  }
                                });
      }
    } in{read, ends->second, buf, received, got};
    in.next();
    ASSERT_TRUE(r.run());
    EXPECT_EQ(*written, sent.size());
    EXPECT_EQ(*received, sent.size());
    ASSERT_EQ(got->size(), 1U);
    ASSERT_TRUE((*got)[0].borrow().write_all(string_view("x"))); // the other end of the same pipe
    reloco::array<std::byte, 1> x{};
    auto n = pipe->reader.borrow().read(x.as_span());
    EXPECT_TRUE(n && *n == 1);

    io::async_write_with_fds(write, ends->second, span<const std::byte>(), span<const c_fd>(fds.data(), fds.size()),
                             [&e](result<std::size_t> v) noexcept { *e = error_of(v); });
    ASSERT_TRUE(r.run());
    EXPECT_EQ(*e, error::invalid_argument);
  }
}

TEST_F(IoUnixSocketsTest, Datagrams) {
  const std::string at = path("d");
  auto in = io::unix_datagram_bind(view(at));
  auto out = posix::unix_datagram::unbound();
  ASSERT_TRUE(in && out);
  ASSERT_TRUE(out->set_nonblocking(true));

  const test_cell<std::size_t> size{0};
  const test_cell<error> e{};
  io::unix_receive_operation<reactor> receive(r);
  io::unix_send_to_operation<reactor> send_to(r);
  const test_cell<reloco::array<std::byte, 8>> buf{};
  io::async_receive_from(receive, *in, buf->as_span(), [&](result<posix::unix_datagram::datagram> d) noexcept {
    ASSERT_TRUE(d);
    *size = d->size;
    EXPECT_TRUE(d->sender.is_unnamed());
  });
  io::async_send_to(send_to, *out, string_view("one").as_bytes(), view(at),
                    [](result<std::size_t> n) noexcept { EXPECT_TRUE(n && *n == 3); });
  ASSERT_TRUE(r.run());
  EXPECT_EQ(*size, 3U);

  // Until the receiver is full: no busy waiting.
  for (int i = 0; i < 100'000 && *e == error{}; ++i) {
    io::async_send_to(send_to, *out, string_view("one").as_bytes(), view(at),
                      [&e](result<std::size_t> n) noexcept { *e = error_of(n); });
    ASSERT_TRUE(r.run());
  }
#if defined(__linux__)
  EXPECT_EQ(*e, error::try_again);
  // Connected, it waits for room.
  ASSERT_TRUE(out->connect(view(at)));
  const test_cell<bool> sent{false};
  io::unix_send_operation<reactor> send(r);
  io::async_send(send, *out, string_view("two").as_bytes(), [&](result<std::size_t> n) noexcept {
    EXPECT_TRUE(n);
    *sent = true;
  });
  ASSERT_TRUE(r.run_until(r.now() + reloco::duration::from_millis(20)));
  EXPECT_FALSE(*sent);
  for (int i = 0; i < 1000 && in->receive(buf->as_span()); ++i) { // Linux wakes the sender only once half is free
  }
  ASSERT_TRUE(r.run());
  EXPECT_TRUE(*sent);
#else
  EXPECT_NE(*e, error{});
#endif
}

#if RELOCO_HAS_COROUTINES
reloco::task<void> talk(const reactor &r, string_view at, const posix::unix_listener &listener, c_fd give, bool &done) {
  auto near_end = co_await io::async_unix_connect(r, at);
  auto far_end = co_await io::async_accept(r, listener);
  EXPECT_TRUE(near_end && far_end);
  const reloco::array<c_fd, 1> fds{give};
  auto n = co_await io::async_write_with_fds(r, *near_end, string_view("abc").as_bytes(),
                                             span<const c_fd>(fds.data(), fds.size()));
  EXPECT_TRUE(n && *n == 3);
  reloco::array<std::byte, 8> buf{};
  auto m = co_await io::async_read_with_fds(r, *far_end, buf.as_span());
  EXPECT_TRUE(m && m->size == 3 && m->fds.size() == 1);

  auto pair = posix::unix_datagram::make_pair();
  EXPECT_TRUE(pair && pair->first.set_nonblocking(true) && pair->second.set_nonblocking(true));
  auto sent = co_await io::async_send(r, pair->first, string_view("d").as_bytes());
  auto got = co_await io::async_receive_from(r, pair->second, buf.as_span());
  EXPECT_TRUE(sent && got && got->size == 1);

  reactor::cancel_signal stop(r);
  stop.emit();
  auto cancelled = co_await io::async_receive_from(r, pair->second, buf.as_span(), stop);
  EXPECT_EQ(error_of(cancelled), error::operation_canceled);
  done = true;
}

TEST_F(IoUnixSocketsTest, Awaitables) {
  const std::string at = path("c");
  auto listener = io::unix_listen(view(at));
  auto pipe = posix::make_pipe();
  ASSERT_TRUE(listener && pipe);
  bool done = false;
  ASSERT_TRUE(io::spawn(r, talk(r, view(at), *listener, pipe->reader.borrow(), done)));
  ASSERT_TRUE(r.run());
  EXPECT_TRUE(done);
}
#endif

} // namespace

#endif
