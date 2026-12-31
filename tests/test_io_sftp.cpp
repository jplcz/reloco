// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// io/sftp.hpp, on something that behaves as an SSH connection does and needs no crypto library.

#include <reloco/io/platform.hpp>
#include <reloco/io/reactor.hpp>

#if RELOCO_IO_HAS_DEFAULT_PLATFORM

#include "run_ready.hpp"
#include "sftp_test_server.hpp"
#include "test_cell.hpp"

#include <reloco/array.hpp>
#include <reloco/duration.hpp>
#include <reloco/error.hpp>
#include <reloco/inplace_function.hpp>
#include <reloco/io/sftp.hpp>
#include <reloco/optional.hpp>

#include <algorithm>
#include <cstdint>
#include <gtest/gtest.h>
#include <list>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace sftp_test;
namespace io = reloco::io;
using reloco::duration;
using reloco::error;
using reloco::ssh_event;
using reloco::ssh_event_kind;
using reactor = io::reactor;

struct wire_state {
  const test_cell<bool> abandoned{false};
  const test_cell<bool> silent{false};
  const test_cell<bool> over{false};
};

/** @brief Takes and gives a few bytes at a time, as an `ssh_connection` whose program is an SFTP server. */
class pipe {
public:
  using reactor_type = io::reactor;
  using event_handler = reloco::inplace_function<void(reloco::result<ssh_event>), RELOCO_IO_HANDLER_CAPACITY>;

  pipe(const io::reactor &r RELOCO_LIFETIMEBOUND, std::size_t piece, const wire_state &state RELOCO_LIFETIMEBOUND)
      : reactor_(r), piece_(piece), state_(state), ready_(r) {
    RELOCO_UNSAFE("this does not move, and ready_, which holds the handler, dies with it") {
      const io::detail::pinned_self<pipe> self(this);
      ready_.on_run([self]() noexcept { self->go_on(); });
    }
  }
  pipe(const pipe &) = delete;
  pipe &operator=(const pipe &) = delete;
  ~pipe() = default;

  [[nodiscard]] const io::reactor &reactor() const noexcept RELOCO_LIFETIMEBOUND { return reactor_; }
  template <typename Handler> void start_next(Handler &&handler) noexcept {
    handler_ = std::forward<Handler>(handler);
    (void)ready_.post();
  }
  [[nodiscard]] reloco::result<std::size_t> write(span<const std::byte> data) noexcept {
    if (up_.size() >= piece_) {
      blocked_ = true;
      return std::size_t{0};
    }
    const std::size_t n = std::min(data.size(), piece_);
    append(up_, data.first(n));
    (void)ready_.post();
    return n;
  }
  void abandon() noexcept {
    handler_ = event_handler{};
    *state_.abandoned = true;
  }

  const test_cell<server> other{};

private:
  void go_on() noexcept {
    if (!*state_.silent) {
      const bytes heard = std::exchange(up_, bytes());
      other->hear(heard);
    }
    if (!handler_) {
      return;
    }
    ssh_event e;
    if (blocked_ && up_.empty()) {
      blocked_ = false;
      e.kind = ssh_event_kind::writable;
    } else if (at_ < other->said.size()) {
      down_ = bytes();
      append(down_, span<const std::byte>(other->said).subspan(at_).first(std::min(piece_, other->said.size() - at_)));
      at_ += down_.size();
      e.kind = ssh_event_kind::data;
      e.data = down_;
    } else if (*state_.over) {
      e.kind = ssh_event_kind::closed;
    } else {
      return;
    }
    event_handler handler = std::exchange(handler_, event_handler{});
    handler(e);
  }

  const io::reactor &reactor_;
  std::size_t piece_;
  const wire_state &state_;
  bytes up_{};
  bytes down_{};
  std::size_t at_{0};
  bool blocked_{false};
  event_handler handler_{};
  io::reactor::completion ready_;
};

class IoSftp : public ::testing::TestWithParam<std::size_t> {};
INSTANTIATE_TEST_SUITE_P(BytesAtOnce, IoSftp, ::testing::Values(5, 5000));

using connection = io::sftp_connection<pipe>;
template <typename Request> using operation = io::sftp_operation<pipe, Request>;

constexpr std::size_t part_size = 1000;

/** @brief Reads one part of a file. */
class part {
public:
  explicit part(const reactor &r RELOCO_LIFETIMEBOUND) : reading_(r) {}
  part(const part &) = delete;
  part &operator=(const part &) = delete;
  ~part() = default;
  void start(connection &files, const sftp::handle &h RELOCO_LIFETIME_CAPTURE_BY_THIS, std::uint64_t at) noexcept {
    const test_cell<std::size_t> &count = count_;
    files.start_ask(reading_, sftp::read(h, at, room_),
                    [&count](const reloco::result<std::size_t> &n) noexcept { *count = n ? *n : 0; });
  }
  [[nodiscard]] std::size_t count() const { return *count_; }
  [[nodiscard]] bytes got() const {
    bytes b;
    append(b, span<const std::byte>(room_).first(*count_));
    return b;
  }

private:
  bytes room_ = bytes(part_size);
  const test_cell<std::size_t> count_{0};
  operation<sftp::read> reading_;
};

TEST_P(IoSftp, ManyRequestsAtOnce) {
  reactor r;
  ASSERT_TRUE(r.open());
  const wire_state state;
  pipe p(r, GetParam(), state);
  bytes much;
  for (unsigned i = 0; i < 30000; ++i) {
    much.push_back(static_cast<std::byte>(i * 7U & 0xFFU));
  }
  p.other->files["f"] = much;
  const test_cell<reloco::optional<sftp::handle>> opened{};
  const test_cell<reloco::optional<error>> ended{};
  bytes in(2000);
  bytes out(2000);
  sftp::client client(in, out);
  sftp::handle h;
  std::list<part> parts;
  operation<sftp::open> opening(r);
  connection files(p, client);
  files.on_end([&ended](error e) noexcept { *ended = e; });
  files.start_ask(opening, sftp::open("f"), [&opened](const reloco::result<sftp::handle> &a) noexcept {
    ASSERT_TRUE(a);
    *opened = *a;
  }); // even before the start
  ASSERT_TRUE(files.start());
  ASSERT_TRUE(run_ready(r, duration::from_millis(0)));
  ASSERT_TRUE(opened->has_value());
  h = **opened;
  std::uint64_t at = 0;
  for (std::size_t i = 0; i < much.size() / part_size; ++i) { // more than there is room for at once
    parts.emplace_back(r);
  }
  for (part &one : parts) {
    one.start(files, h, at);
    at += part_size;
  }
  const auto all_came = [&parts] {
    return std::all_of(parts.begin(), parts.end(), [](const part &one) { return one.count() != 0; });
  };
  for (int i = 0; i < 1000 && !all_came(); ++i) {
    ASSERT_TRUE(run_ready(r, duration::from_millis(1)));
  }
  bytes got;
  for (const part &one : parts) {
    EXPECT_EQ(one.count(), part_size);
    const bytes some = one.got();
    append(got, some);
  }
  EXPECT_EQ(got, much);
  EXPECT_FALSE(ended->has_value());
}

TEST(IoSftpEnd, OfTheConnection) {
  reactor r;
  ASSERT_TRUE(r.open());
  const wire_state state;
  pipe p(r, 100, state);
  bytes in(2000);
  bytes out(2000);
  const test_cell<reloco::optional<error>> why{};
  const test_cell<reloco::optional<error>> later{};
  const test_cell<reloco::optional<error>> ended{};
  sftp::client client(in, out);
  operation<sftp::stat> asking(r);
  operation<sftp::remove> again(r);
  connection files(p, client);
  files.on_end([&ended](error e) noexcept { *ended = e; });
  files.start_ask(asking, sftp::stat("x"),
                  [&why](const reloco::result<sftp::attributes> &a) noexcept { *why = a.error(); });
  ASSERT_TRUE(files.start());
  *state.silent = true;
  *state.over = true;
  ASSERT_TRUE(run_ready(r, duration::from_millis(0)));
  EXPECT_EQ(*why, error::connection_reset);
  EXPECT_EQ(*ended, error::connection_reset);
  files.start_ask(again, sftp::remove("x"), [&later](const reloco::result<void> &a) noexcept { *later = a.error(); });
  EXPECT_FALSE(later->has_value()); // not at once
  ASSERT_TRUE(run_ready(r, duration::from_millis(0)));
  EXPECT_EQ(*later, error::connection_reset);
}
TEST(IoSftpEnd, NoAnswerInTime) {
  reactor r;
  ASSERT_TRUE(r.open());
  const wire_state state;
  pipe p(r, 100, state);
  bytes in(2000);
  bytes out(2000);
  const test_cell<reloco::optional<error>> why{};
  sftp::client client(in, out);
  io::sftp_options options;
  options.answer = duration::from_millis(5);
  operation<sftp::stat> asking(r);
  connection files(p, client, options);
  ASSERT_TRUE(files.start());
  *state.silent = true;
  files.start_ask(asking, sftp::stat("x"),
                  [&why](const reloco::result<sftp::attributes> &a) noexcept { *why = a.error(); });
  ASSERT_TRUE(run_ready(r, duration::from_millis(50)));
  EXPECT_EQ(*why, error::timed_out);
  EXPECT_FALSE(asking.waits());
}
TEST(IoSftpEnd, DestroyedWhileItWaits) {
  reactor r;
  ASSERT_TRUE(r.open());
  const wire_state state;
  pipe p(r, 100, state);
  bytes in(2000);
  bytes out(2000);
  const test_cell<int> heard{0};
  sftp::client client(in, out);
  {
    operation<sftp::stat> asking(r);
    connection files(p, client);
    ASSERT_TRUE(files.start());
    ASSERT_TRUE(run_ready(r, duration::from_millis(0)));
    files.start_ask(asking, sftp::stat("x"), [&heard](const reloco::result<sftp::attributes> &) noexcept { ++*heard; });
  }
  EXPECT_TRUE(*state.abandoned);
  ASSERT_TRUE(run_ready(r, duration::from_millis(0)));
  EXPECT_EQ(*heard, 0);
}

#if RELOCO_HAS_COROUTINES
reloco::task<void> copy(connection &files, std::string &names, std::string &text) {
  const auto to = co_await files.ask(sftp::open("copy", sftp::open_flags::replace));
  if (!to) {
    co_return;
  }
  const auto written = co_await files.ask(sftp::write(*to, 0, string_view("some text").as_bytes()));
  const auto closed = co_await files.ask(sftp::close(*to));
  const auto missing = co_await files.ask(sftp::stat("none"));
  if (!written || !closed || missing || missing.error() != error::not_found) {
    co_return;
  }
  const auto from = co_await files.ask(sftp::open("copy"));
  if (!from) {
    co_return;
  }
  bytes room(100);
  std::uint64_t at = 0;
  for (;;) {
    const auto n = co_await files.ask(sftp::read(*from, at, room));
    if (!n || *n == 0) {
      break;
    }
    text += text_of(string_view::from_bytes(span<const std::byte>(room).first(*n)));
    at += *n;
  }
  const auto directory = co_await files.ask(sftp::open_directory("."));
  if (!directory) {
    co_return;
  }
  auto some = co_await files.ask(sftp::read_directory(*directory));
  while (some) {
    const auto e = some->next();
    if (!e || !e->has_value()) {
      break;
    }
    names += text_of((*e)->name);
  }
}
TEST_P(IoSftp, WithCoroutines) {
  reactor r;
  ASSERT_TRUE(r.open());
  const wire_state state;
  pipe p(r, GetParam(), state);
  p.other->files["a"] = bytes();
  bytes in(2000);
  bytes out(2000);
  std::string names;
  std::string text;
  sftp::client client(in, out);
  {
    connection files(p, client);
    ASSERT_TRUE(files.start());
    ASSERT_TRUE(io::spawn(r, copy(files, names, text)));
    for (int i = 0; i < 1000 && names.empty(); ++i) {
      ASSERT_TRUE(run_ready(r, duration::from_millis(1)));
    }
  }
  EXPECT_EQ(names, "acopy");
  EXPECT_EQ(text, "some text");
}
#endif

} // namespace

#endif
