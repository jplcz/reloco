// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// io/ssh.hpp, with the client of ssh_test_client.hpp at the other end of a memory stream.

#include <reloco/io/platform.hpp>
#include <reloco/io/reactor.hpp>

#if RELOCO_IO_HAS_DEFAULT_PLATFORM && !defined(RELOCO_CRYPTO_CNG) && !defined(RELOCO_CRYPTO_COMMONCRYPTO)

#include "run_ready.hpp"
#include "ssh_test_client.hpp"
#include "test_cell.hpp"

#include <reloco/duration.hpp>
#include <reloco/error.hpp>
#include <reloco/io/memory_stream.hpp>
#include <reloco/io/ssh.hpp>
#include <reloco/optional.hpp>
#include <reloco/span.hpp>
#include <reloco/ssh.hpp>
#include <reloco/ssh_client.hpp>
#include <reloco/string_view.hpp>

#include <cstddef>
#include <gtest/gtest.h>
#include <string>

namespace {

namespace io = reloco::io;
using namespace ssh_test;
using reloco::duration;
using reloco::error;
using reloco::ssh_event_kind;
using reactor = io::reactor;
using server_type = reloco::ssh_server<host_key>;
using stream_type = io::memory_stream<reactor>;

constexpr reloco::array<std::byte, 32> make_secret() {
  reloco::array<std::byte, 32> s{};
  s.fill(std::byte{0x42});
  return s;
}

/** @brief A client at the other end of a stream. The server runs while it waits. */
class remote : public ssh_client {
public:
  remote(const reactor &r RELOCO_LIFETIMEBOUND, const stream_type &s RELOCO_LIFETIMEBOUND)
      : r_(r), stream_(s), room_(1000) {}

  void send_raw(span<const std::byte> bytes) override {
    while (!bytes.empty()) {
      reloco::optional<reloco::result<std::size_t>> done;
      {
        stream_type::write_operation op(r_);
        stream_.start_write(op, bytes, [&done](reloco::result<std::size_t> n) noexcept { done = n; }, reloco::nullopt);
        wait();
      }
      ASSERT_TRUE(done.has_value());
      ASSERT_TRUE(*done);
      bytes = bytes.subspan(**done);
    }
    wait();
  }
  void read_output() override {
    for (;;) {
      reloco::optional<reloco::result<std::size_t>> done;
      {
        stream_type::read_operation op(r_);
        stream_.start_read(op, room_, [&done](reloco::result<std::size_t> n) noexcept { done = n; }, reloco::nullopt);
        wait();
      }
      if (!done.has_value() || !*done || **done == 0) {
        return;
      }
      append(from_server_, span<const std::byte>(room_).first(**done));
    }
  }
  void take_events() override { wait(); }

private:
  void wait() const { ASSERT_TRUE(run_ready(r_, duration::from_millis(0))); }

  const reactor &r_;
  const stream_type &stream_;
  blob room_;
};

/** @brief A shell that repeats what is typed, and ends with `q`. */
class shell {
public:
  shell(const reactor &r RELOCO_LIFETIMEBOUND, const stream_type &s RELOCO_LIFETIMEBOUND, const io::ssh_options &o = {},
        reloco::optional<const reactor::cancel_signal &> stop RELOCO_LIFETIMEBOUND = reloco::nullopt)
      : in_(4096), out_(4096), key_(secret_.as_span()), server_(key_, reloco::ssh_random(count_up), in_, out_),
        ssh(r, s, server_, o, stop) {}
  shell(const shell &) = delete;
  shell &operator=(const shell &) = delete;
  ~shell() = default;

  void run() const noexcept {
    ssh->start_next([this](const reloco::result<reloco::ssh_event> &e) noexcept { on(e); });
  }
  void type(string_view text) const {
    for (const char c : text) {
      unsent->push_back(c);
    }
    go_on();
  }

private:
  void on(const reloco::result<reloco::ssh_event> &e) const noexcept {
    if (!e) {
      *ended = e.error();
      return;
    }
    switch (e->kind) {
    case ssh_event_kind::none:
      ADD_FAILURE();
      break;
    case ssh_event_kind::login:
    case ssh_event_kind::shell:
      EXPECT_TRUE(ssh->allow());
      break;
    case ssh_event_kind::data:
      for (const std::byte b : e->data) {
        const char c = std::to_integer<char>(b);
        unsent->push_back(c);
        *leave = *leave || c == 'q';
      }
      go_on();
      break;
    case ssh_event_kind::writable:
      ++*writable;
      go_on();
      break;
    case ssh_event_kind::closed:
      ssh->disconnect();
      break;
    case ssh_event_kind::disconnected:
      *gone = true;
      return;
    default:
      break;
    }
    run();
  }
  void go_on() const noexcept {
    while (!unsent->empty()) {
      const auto n = ssh->write(string_view(unsent->data(), unsent->size()).as_bytes());
      EXPECT_TRUE(n);
      if (!n || *n == 0) {
        return;
      }
      unsent->erase(0, *n);
    }
    if (*leave && ssh->finish(4)) {
      *leave = false;
    }
  }

  reloco::array<std::byte, 32> secret_ = make_secret();
  blob in_;
  blob out_;
  host_key key_;
  server_type server_;

public:
  const test_cell<io::ssh_connection<stream_type, server_type>> ssh;
  const test_cell<std::string> unsent{};
  const test_cell<reloco::optional<error>> ended{};
  const test_cell<int> writable{0};
  const test_cell<bool> leave{false};
  const test_cell<bool> gone{false};
};

void open_shell(remote &c, std::uint32_t window) {
  c.service();
  c.send(ssh_client::password("secret"));
  c.expect(wire::msg_login_success);
  c.send(message(wire::msg_channel_open).text("session").number(7).number(window).number(1000));
  c.expect(wire::msg_channel_confirm);
  c.send(ssh_client::request("shell"));
  c.expect(wire::msg_channel_success);
}

class IoSsh : public ::testing::TestWithParam<std::size_t> {};
INSTANTIATE_TEST_SUITE_P(BytesOnTheWay, IoSsh, ::testing::Values(33, 65536));

TEST_P(IoSsh, ShellFromStartToEnd) {
  reactor r;
  ASSERT_TRUE(r.open());
  io::memory_stream_pair<reactor> pair(r);
  ASSERT_TRUE(pair.open(GetParam()));
  const stream_type here = pair.first();
  const stream_type there = pair.second();
  shell s(r, here);
  s.run();
  remote c(r, there);
  open_shell(c, 1000000);
  EXPECT_TRUE(s.ssh->logged_in());

  c.send(message(wire::msg_data).number(0).text("ls"));
  c.expect(wire::msg_data);
  EXPECT_EQ(c.last, message(wire::msg_data).number(7).text("ls").bytes);

  s.type("by itself"); // while it waits for the client
  c.expect(wire::msg_data);
  EXPECT_EQ(c.last, message(wire::msg_data).number(7).text("by itself").bytes);

  const std::string much(20000, 'x'); // more than fits at once
  s.type(string_view(much.data(), much.size()));
  std::size_t got = 0;
  while (got < much.size()) {
    c.expect(wire::msg_data);
    ASSERT_GT(c.last.size(), 9U);
    got += c.last.size() - 9;
  }
  EXPECT_EQ(got, much.size());
  EXPECT_GT(*s.writable, 0);

  c.send(message(wire::msg_data).number(0).text("q"));
  c.expect(wire::msg_data);
  c.expect(wire::msg_channel_request);
  c.expect(wire::msg_eof);
  c.expect(wire::msg_close);
  c.send(message(wire::msg_close).number(0));
  c.expect(wire::msg_disconnect);
  EXPECT_TRUE(*s.gone);
  EXPECT_FALSE(s.ended->has_value());
}
TEST_P(IoSsh, ErrorsAreToldFirst) {
  reactor r;
  ASSERT_TRUE(r.open());
  io::memory_stream_pair<reactor> pair(r);
  ASSERT_TRUE(pair.open(GetParam()));
  const stream_type here = pair.first();
  const stream_type there = pair.second();
  shell s(r, here);
  s.run();
  remote c(r, there);
  open_shell(c, 100);
  c.send(message(200));
  c.expect(wire::msg_disconnect);
  EXPECT_EQ(*s.ended, error::bad_message);
  s.run(); // it stays so
  ASSERT_TRUE(run_ready(r, duration::from_millis(0)));
  EXPECT_EQ(*s.ended, error::bad_message);
}
TEST(IoSshEnds, WithoutALogin) {
  reactor r;
  ASSERT_TRUE(r.open());
  io::memory_stream_pair<reactor> pair(r);
  ASSERT_TRUE(pair.open(4096));
  const stream_type here = pair.first();
  io::ssh_options options;
  options.login = duration::from_millis(5);
  shell s(r, here, options);
  s.run();
  for (int i = 0; i < 2000 && !s.ended->has_value(); ++i) {
    ASSERT_TRUE(run_ready(r, duration::from_millis(5)));
  }
  EXPECT_EQ(*s.ended, error::timed_out);
}
TEST(IoSshEnds, WhenItIsStopped) {
  reactor r;
  ASSERT_TRUE(r.open());
  io::memory_stream_pair<reactor> pair(r);
  ASSERT_TRUE(pair.open(4096));
  const stream_type here = pair.first();
  const reactor::cancel_signal stop(r);
  shell s(r, here, {}, stop);
  s.run();
  ASSERT_TRUE(run_ready(r, duration::from_millis(0)));
  EXPECT_FALSE(s.ended->has_value());
  (void)stop.emit();
  ASSERT_TRUE(run_ready(r, duration::from_millis(0)));
  EXPECT_EQ(*s.ended, error::operation_canceled);
}
TEST(IoSshEnds, WhenTheClientIsGone) {
  reactor r;
  ASSERT_TRUE(r.open());
  io::memory_stream_pair<reactor> pair(r);
  ASSERT_TRUE(pair.open(4096));
  const stream_type here = pair.first();
  const stream_type there = pair.second();
  shell s(r, here);
  s.run();
  stream_type::finish_operation op(r);
  there.start_finish(op, [](reloco::result<void>) noexcept {}, reloco::nullopt);
  ASSERT_TRUE(run_ready(r, duration::from_millis(0)));
  EXPECT_EQ(*s.ended, error::connection_reset);
}
/** @brief Runs a command that says its input again, and types something. */
class visitor {
public:
  visitor(const reactor &r RELOCO_LIFETIMEBOUND, const stream_type &s RELOCO_LIFETIMEBOUND)
      : in_(4096), out_(4096), client_(reloco::ssh_random(count_up), in_, out_), ssh_(r, s, client_) {}
  visitor(const visitor &) = delete;
  visitor &operator=(const visitor &) = delete;
  ~visitor() = default;

  void run() const noexcept {
    ssh_->start_next([this](const reloco::result<reloco::ssh_event> &e) noexcept { on(e); });
  }

  const test_cell<std::string> got{};
  const test_cell<int> status{-1};
  const test_cell<bool> gone{false};

private:
  void on(const reloco::result<reloco::ssh_event> &e) const noexcept {
    if (!e || e->kind == ssh_event_kind::disconnected) {
      *gone = e.has_value();
      return;
    }
    switch (e->kind) {
    case ssh_event_kind::host:
      EXPECT_TRUE(ssh_->allow());
      break;
    case ssh_event_kind::login:
      EXPECT_TRUE(ssh_->log_in("admin", "secret"));
      break;
    case ssh_event_kind::ready:
      EXPECT_TRUE(ssh_->shell());
      break;
    case ssh_event_kind::started:
      EXPECT_EQ(ssh_->write(string_view("hello, q").as_bytes()), std::size_t{8});
      break;
    case ssh_event_kind::data:
      for (const std::byte b : e->data) {
        got->push_back(std::to_integer<char>(b));
      }
      break;
    case ssh_event_kind::exited:
      *status = static_cast<int>(e->status);
      break;
    case ssh_event_kind::closed:
      ssh_->disconnect();
      break;
    default:
      break;
    }
    run();
  }

  blob in_;
  blob out_;
  reloco::ssh_client client_;
  const test_cell<io::ssh_connection<stream_type, reloco::ssh_client>> ssh_;
};
TEST_P(IoSsh, ClientFromStartToEnd) {
  reactor r;
  ASSERT_TRUE(r.open());
  io::memory_stream_pair<reactor> pair(r);
  ASSERT_TRUE(pair.open(GetParam()));
  const stream_type here = pair.first();
  const stream_type there = pair.second();
  shell s(r, here);
  s.run();
  visitor v(r, there);
  v.run();
  for (int i = 0; i < 100 && !*v.gone; ++i) {
    ASSERT_TRUE(run_ready(r, duration::from_millis(0)));
  }
  EXPECT_EQ(*v.got, "hello, q");
  EXPECT_EQ(*v.status, 4);
  EXPECT_TRUE(*v.gone);
  EXPECT_FALSE(s.ended->has_value());
}

#if RELOCO_HAS_COROUTINES
reloco::task<void> count_events(const reactor &r, const stream_type &s, server_type &server, int &events) {
  io::ssh_connection ssh(r, s, server);
  while (const auto e = co_await ssh.next()) {
    ++events;
    if (e->kind == ssh_event_kind::login || e->kind == ssh_event_kind::shell) {
      EXPECT_TRUE(ssh.allow());
    } else if (e->kind == ssh_event_kind::data) {
      ssh.disconnect();
    } else if (e->kind == ssh_event_kind::disconnected) {
      co_return;
    }
  }
  ADD_FAILURE();
}
TEST(IoSshCoroutine, UntilItDisconnects) {
  reactor r;
  ASSERT_TRUE(r.open());
  io::memory_stream_pair<reactor> pair(r);
  ASSERT_TRUE(pair.open(4096));
  const stream_type here = pair.first();
  const stream_type there = pair.second();
  const reloco::array<std::byte, 32> secret = make_secret();
  blob in(4096);
  blob out(4096);
  host_key key(secret.as_span());
  server_type server(key, reloco::ssh_random(count_up), in, out);
  int events = 0;
  ASSERT_TRUE(io::spawn(r, count_events(r, here, server, events)));
  remote c(r, there);
  open_shell(c, 1000);
  c.send(message(wire::msg_data).number(0).text("x"));
  c.expect(wire::msg_disconnect);
  EXPECT_EQ(events, 4);
}
#endif

} // namespace

#endif
