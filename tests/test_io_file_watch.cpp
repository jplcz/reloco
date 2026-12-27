// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// file_watch.hpp, on the platform's default reactor. Built as C++17 and as C++20.

#include "test_cell.hpp"

#include <gtest/gtest.h>

#include <reloco/io/file_watch.hpp>
#include <reloco/io/platform.hpp>

#if RELOCO_IO_HAS_FILE_WATCH && RELOCO_IO_HAS_DEFAULT_PLATFORM

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

using reloco::duration;
using reloco::error;
using reloco::result;
namespace io = reloco::io;
namespace fs = std::filesystem;
using reactor = io::reactor;
using events = io::file_events;

template <typename T> error error_of(const result<T> &v) noexcept { return v ? error{} : v.error(); }

reloco::string text_of(const fs::path &p) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    const auto s = p.u8string(); // char8_t from C++20 on
    auto t = reloco::string::try_create(reloco::string_view(reinterpret_cast<const char *>(s.data()), s.size()));
    EXPECT_TRUE(t);
    return std::move(*t);
  }
}

struct seen {
  int watch{-1};
  events kinds{};
  std::string name;
};

class IoFileWatchTest : public ::testing::Test {
protected:
  void SetUp() override {
    static std::atomic<int> number{0};
    dir = fs::temp_directory_path() /
          ("reloco-watch-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" +
           std::to_string(number.fetch_add(1)));
    ASSERT_TRUE(fs::create_directory(dir));
    ASSERT_TRUE(r.open());
    ASSERT_TRUE(w.open());
  }
  void TearDown() override {
    std::error_code ignored;
    fs::remove_all(dir, ignored);
  }
  static void write(const fs::path &p, std::string_view text) {
    std::ofstream f(p, std::ios::app);
    f << text;
  }

  /** Every change until none has come for a while. */
  std::vector<seen> collect() {
    const test_cell<std::vector<seen>> all{};
    const test_cell<bool> more{true};
    while (*more) {
      const reactor::cancel_signal quiet(r);
      reactor::timer t;
      t.on_expiry([&quiet](const reactor::timer &) noexcept { (void)quiet.emit(); });
      t.start_after(r, duration::from_millis(150));
      *more = false;
      RELOCO_UNSAFE("the loop below runs until the wait has ended, so its handler never outlives them") {
        w.async_next(
            [&found = test_pin(all), &more_came = test_pin(more)](result<io::file_change> c) noexcept {
              if (c) {
                RELOCO_UNSAFE("the bytes of the name itself") {
                  found->push_back({static_cast<int>(c->watch), c->kinds, std::string(c->name.data(), c->name.size())});
                }
                *more_came = true;
              } else {
                EXPECT_EQ(c.error(), error::operation_canceled);
              }
            },
            test_pin(quiet));
      }
      while (w.busy()) {
        EXPECT_TRUE(r.run_one());
      }
    }
    return *all;
  }
  static bool has(const std::vector<seen> &all, events kind, std::string_view name) {
    for (const seen &s : all) {
      if (s.kinds.any_of(kind) && s.name == name) {
        return true;
      }
    }
    return false;
  }

  fs::path dir;
  reactor r;
  io::file_watcher<reactor> w{r};
};

} // namespace

TEST(IoFileEventsTest, AreASet) {
  constexpr events e = events::created() | events::modified();
  static_assert(e.any_of(events::created()));
  static_assert(!e.any_of(events::removed()));
  static_assert(!e.empty() && events{}.empty());
  static_assert((e & events::modified()) == events::modified());
}

TEST_F(IoFileWatchTest, EntriesOfADirectory) {
  auto id = w.add(text_of(dir));
  ASSERT_TRUE(id);
  write(dir / "a.txt", "one");
  fs::rename(dir / "a.txt", dir / "b.txt");
  fs::remove(dir / "b.txt");
  const std::vector<seen> all = collect();
  ASSERT_FALSE(all.empty());
  for (const seen &s : all) {
    EXPECT_EQ(s.watch, static_cast<int>(*id));
  }
#if defined(__linux__) || defined(_WIN32)
  EXPECT_TRUE(has(all, events::created(), "a.txt"));
  EXPECT_TRUE(has(all, events::modified(), "a.txt"));
  EXPECT_TRUE(has(all, events::renamed_from(), "a.txt"));
  EXPECT_TRUE(has(all, events::renamed_to(), "b.txt"));
  EXPECT_TRUE(has(all, events::removed(), "b.txt"));
#else
  EXPECT_TRUE(has(all, events::modified(), ""));
#endif
}

TEST_F(IoFileWatchTest, OnlyTheKindsAskedFor) {
  ASSERT_TRUE(w.add(text_of(dir), events::removed()));
  write(dir / "a", "one");
  write(dir / "b", "two");
  EXPECT_FALSE(has(collect(), events::created() | events::renamed_to(), "a"));
  fs::remove(dir / "a");
  const std::vector<seen> all = collect();
#if defined(__linux__) || defined(_WIN32)
  ASSERT_EQ(all.size(), 1U);
  EXPECT_TRUE(has(all, events::removed(), "a"));
#else
  EXPECT_FALSE(all.empty());
#endif
}

TEST_F(IoFileWatchTest, SeveralWatchesAndRemove) {
  fs::create_directory(dir / "x");
  fs::create_directory(dir / "y");
  auto x = w.add(text_of(dir / "x"));
  auto y = w.add(text_of(dir / "y"));
  ASSERT_TRUE(x);
  ASSERT_TRUE(y);
  EXPECT_NE(*x, *y);
  write(dir / "x" / "f", "1");
  write(dir / "y" / "f", "1");
  bool of_x = false;
  bool of_y = false;
  for (const seen &s : collect()) {
    of_x = of_x || s.watch == static_cast<int>(*x);
    of_y = of_y || s.watch == static_cast<int>(*y);
  }
  EXPECT_TRUE(of_x);
  EXPECT_TRUE(of_y);
  ASSERT_TRUE(w.remove(*x));
  EXPECT_EQ(error_of(w.remove(*x)), error::not_found);
  (void)collect();
  write(dir / "x" / "g", "1");
  write(dir / "y" / "g", "1");
  const std::vector<seen> all = collect();
  EXPECT_FALSE(all.empty());
  for (const seen &s : all) {
    EXPECT_EQ(s.watch, static_cast<int>(*y));
  }
}

TEST_F(IoFileWatchTest, ManyChangesArriveInOrder) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    ASSERT_TRUE(w.add(text_of(dir), events::created()));
    constexpr int count = 60; // more than one read takes
    for (int i = 0; i < count; ++i) {
      write(dir / ("a-file-with-a-rather-long-name-" + std::to_string(100 + i)), "");
    }
    const std::vector<seen> all = collect();
#if defined(__linux__)
  ASSERT_EQ(all.size(), static_cast<std::size_t>(count));
  for (int i = 0; i < count; ++i) {
    EXPECT_EQ(all[static_cast<std::size_t>(i)].name, "a-file-with-a-rather-long-name-" + std::to_string(100 + i));
  }
#else
  EXPECT_FALSE(all.empty()); // Windows may say overflow, a kqueue says it once
#endif
  }
}

#if !defined(_WIN32)
TEST_F(IoFileWatchTest, AFile) {
  write(dir / "f", "1");
  auto id = w.add(text_of(dir / "f"));
  ASSERT_TRUE(id);
  write(dir / "f", "2");
  EXPECT_TRUE(has(collect(), events::modified(), ""));
  fs::permissions(dir / "f", fs::perms::owner_read);
  EXPECT_TRUE(has(collect(), events::metadata(), ""));
  fs::rename(dir / "f", dir / "g");
  EXPECT_TRUE(has(collect(), events::renamed_from(), ""));
  fs::remove(dir / "g");
  EXPECT_TRUE(has(collect(), events::removed(), ""));
}
#else
TEST_F(IoFileWatchTest, AFileIsNoDirectory) {
  write(dir / "f", "1");
  EXPECT_EQ(error_of(w.add(text_of(dir / "f"))), error::not_a_directory);
}
#endif

TEST_F(IoFileWatchTest, Errors) {
  EXPECT_EQ(error_of(w.open()), error::busy);
  EXPECT_EQ(error_of(w.add(text_of(dir / "none"))), error::not_found);
  EXPECT_EQ(error_of(w.add(reloco::string())), error::invalid_argument);
  io::file_watcher<reactor> closed(r);
  EXPECT_EQ(error_of(closed.add(text_of(dir))), error::not_initialized);
}

TEST_F(IoFileWatchTest, DestroyedWithAWaitPending) {
  bool handled = false;
  {
    io::file_watcher<reactor> other(r);
    ASSERT_TRUE(other.open());
    ASSERT_TRUE(other.add(text_of(dir)));
    other.async_next([&handled](result<io::file_change>) noexcept { handled = true; });
    write(dir / "f", "1");
  }
  ASSERT_TRUE(r.run());
  EXPECT_FALSE(handled);
}

#if RELOCO_HAS_COROUTINES

namespace {
reloco::task<void> first_change(io::file_watcher<reactor> &w, const reactor::cancel_signal &stop, int &changes,
                                error &end) {
  for (;;) {
    auto c = co_await io::next(w, stop);
    if (!c) {
      end = c.error();
      co_return;
    }
    if (++changes == 1) {
      (void)stop.emit();
    }
  }
}
} // namespace

TEST_F(IoFileWatchTest, Coroutine) {
  auto id = w.add(text_of(dir), events::created());
  ASSERT_TRUE(id);
  reactor::cancel_signal stop(r);
  int changes = 0;
  error end{};
  ASSERT_TRUE(io::spawn(r, first_change(w, stop, changes, end)));
  write(dir / "f", "");
  while (end == error{}) {
    ASSERT_TRUE(r.run_one());
  }
  EXPECT_GE(changes, 1);
  EXPECT_EQ(end, error::operation_canceled);
}

#endif // RELOCO_HAS_COROUTINES

#endif // RELOCO_IO_HAS_FILE_WATCH && RELOCO_IO_HAS_DEFAULT_PLATFORM
