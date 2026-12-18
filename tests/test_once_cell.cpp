// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/lazy_cell.hpp>
#include <reloco/once_cell.hpp>
#include <reloco/send_sync.hpp>

#include <string>

namespace {

int live_tracked = 0;

struct tracked {
  tracked() noexcept {
    RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
      ++live_tracked;
    }
  }
  tracked(tracked &&) noexcept {
    RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
      ++live_tracked;
    }
  }
  ~tracked() {
    RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
      --live_tracked;
    }
  }
};

} // namespace

TEST(OnceCellTest, StartsEmptyAndSetsOnce) {
  RELOCO_UNSAFE("test code: pointers point at live objects the test made") {
    reloco::once_cell<int> cell;
    EXPECT_FALSE(cell.try_get());
    ASSERT_TRUE(cell.try_set(5));
    ASSERT_TRUE(cell.try_get());
    EXPECT_EQ(cell.try_get().value().get(), 5);
    EXPECT_EQ(cell.try_set(6).error(), reloco::error::already_exists);
    EXPECT_EQ(cell.try_get().value().get(), 5);
  }
}

TEST(OnceCellTest, GetOrInitRunsOnce) {
  reloco::once_cell<std::string> cell;
  int calls = 0;
  auto make = [&] {
    ++calls;
    return std::string("hi");
  };
  EXPECT_EQ(cell.get_or_init(make), "hi");
  EXPECT_EQ(cell.get_or_init(make), "hi");
  EXPECT_EQ(calls, 1);
}

TEST(OnceCellTest, FailedInitializerLeavesCellEmpty) {
  RELOCO_UNSAFE("test code: pointers point at live objects the test made") {
    reloco::once_cell<int> cell;
    auto failed =
        cell.get_or_try_init([]() -> reloco::result<int> { return reloco::unexpected(reloco::error::io_error); });
    EXPECT_FALSE(failed);
    EXPECT_FALSE(cell.try_get());
    auto ok = cell.get_or_try_init([]() -> reloco::result<int> { return 3; });
    ASSERT_TRUE(ok);
    EXPECT_EQ(ok.value().get(), 3);
  }
}

TEST(OnceCellTest, GetMutAndTake) {
  RELOCO_UNSAFE("test code: pointers point at live objects the test made") {
    reloco::once_cell<int> cell;
    EXPECT_EQ(cell.take().error(), reloco::error::not_initialized);
    ASSERT_TRUE(cell.try_set(1));
    cell.try_get_mut().value().get() = 2;
    auto v = cell.take();
    ASSERT_TRUE(v);
    EXPECT_EQ(*v, 2);
    EXPECT_FALSE(cell.try_get());
    EXPECT_TRUE(cell.try_set(9));
  }
}

TEST(OnceCellTest, DestroysValue) {
  RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
    live_tracked = 0;
    {
      reloco::once_cell<tracked> cell;
      ASSERT_TRUE(cell.try_set(tracked()));
      EXPECT_EQ(live_tracked, 1);
    }
    EXPECT_EQ(live_tracked, 0);
  }
}

TEST(OnceCellTest, NeverSync) {
  EXPECT_FALSE(reloco::is_sync_v<reloco::once_cell<int>>);
  EXPECT_TRUE(reloco::is_send_v<reloco::once_cell<int>>);
}

TEST(LazyCellTest, RunsClosureOnceOnFirstAccess) {
  int calls = 0;
  reloco::lazy_cell value([&] {
    ++calls;
    return std::string("hello");
  });
  EXPECT_EQ(calls, 0);
  EXPECT_EQ(*value, "hello");
  EXPECT_EQ(value->size(), 5u);
  EXPECT_EQ(calls, 1);
  EXPECT_FALSE(reloco::is_sync_v<decltype(value)>);
}

#ifndef RELOCO_DISABLE_ASSERT
TEST(OnceCellDeathTest, ReentrantInitializationTraps) {
  EXPECT_DEATH(
      {
        reloco::once_cell<int> cell;
        (void)cell.get_or_init([&] { return cell.get_or_init([] { return 1; }); });
      },
      "");
}
#endif
