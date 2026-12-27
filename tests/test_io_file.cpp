// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// file.hpp, on the platform's default reactor and on io_uring where there is one. Built as C++17 and as C++20.

#include "test_cell.hpp"

#include "scoped_threads.hpp"

#include <gtest/gtest.h>

#include <reloco/io/coroutine.hpp>
#include <reloco/io/file.hpp>
#include <reloco/io/platform.hpp>
#include <reloco/io/uring_platform.hpp>

#if RELOCO_IO_HAS_FILES && RELOCO_IO_HAS_DEFAULT_PLATFORM

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace {

using reloco::error;
using reloco::fd_open_options;
using reloco::result;
using reloco::span;
using reloco::string_view;
namespace io = reloco::io;

template <typename T> error error_of(const result<T> &v) noexcept { return v ? error{} : v.error(); }
std::string text(span<const std::byte> v) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    const auto s = string_view::from_bytes(v);
    return std::string(s.begin(), s.end());
  }
}
reloco::string path_of(const std::string &s) {
  auto p = reloco::string::try_create(string_view(s.data(), s.size()));
  EXPECT_TRUE(p);
  return std::move(*p);
}
std::vector<std::byte> pattern(std::size_t size) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    std::vector<std::byte> v(size);
    for (std::size_t i = 0; i < size; ++i) {
      v[i] = static_cast<std::byte>((i * 31 + (i >> 9U)) & 0xFFU);
    }
    return v;
  }
}
fd_open_options read_write() {
  auto o = fd_open_options::create_truncate();
  o.read = true;
  return o;
}

template <typename Reactor> class IoFileTest : public ::testing::Test {
protected:
  void SetUp() override {
    ASSERT_TRUE(pool.start(2));
    if (!r.open()) {
      GTEST_SKIP() << "this system does not let us use the reactor";
    }
  }
  void TearDown() override {
    RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test "
                  "made, within their bounds") {
      (void)std::remove(name.c_str());
    }
  }
  io::file make() const {
    auto f = io::file::open(path_of(name), read_write());
    EXPECT_TRUE(f);
    return std::move(*f);
  }

  std::string name =
      "reloco-file-test-" +
      std::to_string(static_cast<unsigned long long>(std::chrono::steady_clock::now().time_since_epoch().count())) +
      ".tmp";
  io::blocking_pool pool;
  Reactor r;
};

#if RELOCO_IO_HAS_URING
using reactors = ::testing::Types<io::reactor, io::basic_reactor<io::uring_platform>>;
#else
using reactors = ::testing::Types<io::reactor>;
#endif
TYPED_TEST_SUITE(IoFileTest, reactors, );

TYPED_TEST(IoFileTest, Blocking) {
  const io::file f = this->make();
  ASSERT_TRUE(f.write_at(0, string_view("hello world").as_bytes()));
  reloco::array<std::byte, 16> buf{};
  auto n = f.read_at(6, buf.as_span());
  ASSERT_TRUE(n);
  EXPECT_EQ(text(buf.as_span().first(*n)), "world");
  n = f.read_at(100, buf.as_span());
  EXPECT_TRUE(n && *n == 0);
  EXPECT_TRUE(f.set_size(5));
  auto size = f.size();
  EXPECT_TRUE(size && *size == 5);
  EXPECT_TRUE(f.sync_all());
  EXPECT_TRUE(f.sync_data());

  auto exclusive = read_write();
  exclusive.truncate = false;
  exclusive.create_new = true;
  EXPECT_EQ(error_of(io::file::open(path_of(this->name), exclusive)), error::already_exists);
  auto append = fd_open_options{};
  append.append = true;
  EXPECT_EQ(error_of(io::file::open(path_of(this->name), append)), error::invalid_argument);
  EXPECT_EQ(error_of(io::file::open(path_of(this->name + ".none"), fd_open_options::read_only())), error::not_found);
}

TYPED_TEST(IoFileTest, Handlers) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    using reactor = TypeParam;
    auto &r = this->r;
    const test_cell<reloco::optional<io::file>> f{};
    io::open_operation<reactor> open(r, this->pool);
    io::async_open(open, path_of(this->name), read_write(), [&f](result<io::file> got) noexcept {
      ASSERT_TRUE(got);
      f->emplace(std::move(*got));
    });
    ASSERT_TRUE(r.run());
    ASSERT_TRUE(f->has_value());

    const auto sent = pattern(3'000'000);
    const test_cell<bool> synced{false};
    const test_cell<io::sync_operation<reactor>> sync(r, this->pool);
    io::write_at_operation<reactor> write(r, this->pool);
    io::async_write_at(
        write, **f, 5, span<const std::byte>(sent.data(), sent.size()), [&](result<std::size_t> n) noexcept {
          ASSERT_TRUE(n);
          EXPECT_EQ(*n, sent.size());
          io::async_sync_data(*sync, **f, [&](result<void> ok) noexcept {
            EXPECT_TRUE(ok);
            io::async_sync_all(*sync, **f, [&](result<void> all) noexcept { *synced = all.has_value(); });
          });
        });
    ASSERT_TRUE(r.run());
    EXPECT_TRUE(*synced);

    // Two at once, each from its own offset, and one that finds the end.
    std::vector<std::byte> first(1'000'000);
    std::vector<std::byte> rest(3'000'000);
    const test_cell<std::size_t> n0{1};
    const test_cell<error> e{};
    const test_cell<std::size_t> got_a{0};
    const test_cell<std::size_t> got_b{0};
    const test_cell<reloco::optional<io::file>> blind{};
    typename reactor::cancel_signal stop(r);
    io::read_at_operation<reactor> a(r, this->pool);
    io::read_at_operation<reactor> b(r, this->pool);
    io::async_read_at(a, **f, 5, span<std::byte>(first.data(), first.size()),
                      [&](result<std::size_t> n) noexcept { *got_a = n ? *n : 0; });
    io::async_read_at(b, **f, 1'000'005, span<std::byte>(rest.data(), rest.size()),
                      [&](result<std::size_t> n) noexcept { *got_b = n ? *n : 0; });
    ASSERT_TRUE(r.run());
    EXPECT_EQ(*got_a, first.size());
    EXPECT_EQ(*got_b, 2'000'000U);
    EXPECT_TRUE(std::equal(first.begin(), first.end(), sent.begin()));
    EXPECT_TRUE(std::equal(rest.begin(), rest.begin() + 2'000'000, sent.begin() + 1'000'000));

    io::file_size_operation<reactor> size(r, this->pool);
    const test_cell<std::uint64_t> bytes{0};
    io::set_file_size_operation<reactor> set_size(r, this->pool);
    io::async_set_file_size(set_size, **f, 77, [&](result<void> ok) noexcept {
      EXPECT_TRUE(ok);
      io::async_file_size(size, **f, [&](result<std::uint64_t> n) noexcept { *bytes = n ? *n : 0; });
    });
    ASSERT_TRUE(r.run());
    EXPECT_EQ(*bytes, 77U);

    // Nothing to read, a file not open for reading, and a signal emitted before.
    auto on_end = [&](result<std::size_t> n) noexcept {
      *e = error_of(n);
      *n0 = n ? *n : 1;
    };
    io::async_read_at(a, **f, 0, span<std::byte>(), on_end);
    ASSERT_TRUE(r.run());
    EXPECT_EQ(*e, error{});
    EXPECT_EQ(*n0, 0U);
    auto write_only = fd_open_options{};
    write_only.write = true;
    auto opened = io::file::open(path_of(this->name), write_only);
    ASSERT_TRUE(opened);
    blind->emplace(std::move(*opened));
    io::async_read_at(a, **blind, 0, span<std::byte>(first.data(), 8), on_end);
    ASSERT_TRUE(r.run());
    EXPECT_NE(*e, error{});
    stop.emit();
    io::async_read_at(a, **f, 0, span<std::byte>(first.data(), 8), on_end, stop);
    ASSERT_TRUE(r.run());
    EXPECT_EQ(*e, error::operation_canceled);

    { // destroyed while it runs
      io::read_at_operation<reactor> dropped(r, this->pool);
      io::async_read_at(dropped, **f, 0, span<std::byte>(rest.data(), rest.size()),
                        [](result<std::size_t>) noexcept { ADD_FAILURE(); });
    }
    ASSERT_TRUE(r.run());
  }
}

TYPED_TEST(IoFileTest, WholeFiles) {
  using reactor = TypeParam;
  auto &r = this->r;
  const test_cell<std::vector<std::byte>> got{};
  const test_cell<error> e{};
  io::read_file_operation<reactor> read(r, this->pool);
  auto on_end = [&](result<reloco::vector<std::byte>> v) noexcept {
    *e = error_of(v);
    got->clear();
    if (v) {
      got->assign(v->begin(), v->end());
    }
  };
  for (const std::size_t size : {0U, 1U, 4095U, 4096U, 4097U, 1'000'000U}) {
    const auto sent = pattern(size);
    {
      const io::file f = this->make();
      if (size != 0) {
        ASSERT_TRUE(f.write_at(0, span<const std::byte>(sent.data(), sent.size())));
      }
    }
    io::async_read_file(read, path_of(this->name), size, reloco::default_allocator(), on_end);
    ASSERT_TRUE(r.run());
    EXPECT_EQ(*e, error{});
    EXPECT_TRUE(*got == sent) << size;
    if (size != 0) {
      io::async_read_file(read, path_of(this->name), size - 1, reloco::default_allocator(), on_end);
      ASSERT_TRUE(r.run());
      EXPECT_EQ(*e, error::file_too_large);
    }
  }
  io::async_read_file(read, path_of(this->name + ".none"), 10, reloco::default_allocator(), on_end);
  ASSERT_TRUE(r.run());
  EXPECT_EQ(*e, error::not_found);
#if defined(__linux__)
  io::async_read_file(read, path_of("/proc/self/maps"), 10'000'000, reloco::default_allocator(), on_end); // says size 0
  ASSERT_TRUE(r.run());
  EXPECT_EQ(*e, error{});
  EXPECT_FALSE(got->empty());
#endif
}

#if RELOCO_HAS_COROUTINES
template <typename Reactor>
reloco::task<void> work(const Reactor &r, const io::blocking_pool &pool, std::string name, bool &done) {
  auto f = co_await io::async_open(r, pool, path_of(name), read_write());
  EXPECT_TRUE(f);
  auto n = co_await io::async_write_at(r, pool, *f, 0, string_view("content").as_bytes());
  EXPECT_TRUE(n && *n == 7);
  auto synced = co_await io::async_sync_all(r, pool, *f);
  EXPECT_TRUE(synced);
  auto size = co_await io::async_file_size(r, pool, *f);
  EXPECT_TRUE(size && *size == 7);
  reloco::array<std::byte, 4> buf{};
  n = co_await io::async_read_at(r, pool, *f, 3, buf.as_span());
  EXPECT_TRUE(n && *n == 4);
  EXPECT_EQ(text(buf.as_span()), "tent");
  auto all = co_await io::async_read_file(r, pool, path_of(name));
  EXPECT_TRUE(all);
  EXPECT_EQ(text(span<const std::byte>(*all)), "content");
  typename Reactor::cancel_signal stop(r);
  stop.emit();
  n = co_await io::async_read_at(r, pool, *f, 0, buf.as_span(), stop);
  EXPECT_EQ(error_of(n), error::operation_canceled);
  done = true;
}

TYPED_TEST(IoFileTest, Awaitables) {
  bool done = false;
  ASSERT_TRUE(io::spawn(this->r, work(this->r, this->pool, this->name, done)));
  ASSERT_TRUE(this->r.run());
  EXPECT_TRUE(done);
}

template <typename Reactor>
reloco::task<void> read_many(const Reactor &r, const io::blocking_pool &pool, const io::file &f, std::uint64_t at,
                             std::atomic<int> &good) {
  std::vector<std::byte> buf(1000);
  for (int i = 0; i < 50; ++i) {
    auto n = co_await io::async_read_at(r, pool, f, at, span<std::byte>(buf.data(), buf.size()));
    const auto expected = pattern(100'000);
    RELOCO_UNSAFE("expected is longer than at plus what buf holds") {
      if (n && *n == 1000 && std::equal(buf.begin(), buf.end(), expected.begin() + static_cast<std::ptrdiff_t>(at))) {
        ++good;
      }
    }
  }
}
TYPED_TEST(IoFileTest, ManyThreads) {
  using shared = io::basic_reactor<typename TypeParam::platform_type, io::multi_threaded>;
  shared r;
  ASSERT_TRUE(r.open());
  const io::file f = this->make();
  const auto sent = pattern(100'000);
  ASSERT_TRUE(f.write_at(0, span<const std::byte>(sent.data(), sent.size())));
  std::atomic<int> good{0};
  for (std::uint64_t i = 0; i < 20; ++i) {
    ASSERT_TRUE(io::spawn(r, read_many(r, this->pool, f, i * 4000, good)));
  }
  with_threads([&](scoped_threads &threads) {
    for (int i = 0; i < 4; ++i) {
      threads.spawn([&r]() noexcept { EXPECT_TRUE(r.run()); });
    }
  });
  EXPECT_EQ(good.load(), 1000);
}
#endif

} // namespace

#endif
