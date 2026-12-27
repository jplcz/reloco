// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>

#include <reloco/lifetime.hpp>
#include <reloco/typed_arena.hpp>

#include <vector>

namespace {

struct RELOCO_POINTER base {
  explicit base(std::vector<int> &log RELOCO_LIFETIMEBOUND, int id) noexcept : log_(log), id_(id) {}
  virtual ~base() { log_.push_back(id_); }
  base(const base &) = delete;
  base &operator=(const base &) = delete;
  base(base &&) = delete;
  base &operator=(base &&) = delete;
  [[nodiscard]] virtual int kind() const noexcept { return 0; }
  [[nodiscard]] int id() const noexcept { return id_; }

private:
  std::vector<int> &log_;
  int id_;
};

struct RELOCO_POINTER derived final : base {
  using base::base;
  [[nodiscard]] int kind() const noexcept override { return 1; }
};

TEST(TypedArena, ObjectsStayWhileMoreAreMade) {
  std::vector<int> log;
  const reloco::typed_arena<base> arena;
  base &first = arena.try_alloc(log, 0).value();
  for (int i = 1; i < 100; ++i) {
    ASSERT_TRUE(arena.try_alloc(log, i));
  }
  EXPECT_EQ(first.id(), 0);
  EXPECT_EQ(arena.size(), 100U);
}

TEST(TypedArena, MakesDerivedObjects) {
  std::vector<int> log;
  const reloco::typed_arena<base> arena;
  derived &d = arena.try_alloc<derived>(log, 7).value();
  EXPECT_EQ(d.kind(), 1);
  EXPECT_EQ(arena.index_of(d), reloco::optional<std::size_t>(0));
  const derived other(log, 8);
  EXPECT_FALSE(arena.index_of(other));
}

TEST(TypedArena, DestroysNewestFirst) {
  std::vector<int> log;
  {
    reloco::typed_arena<base> arena;
    for (int i = 0; i < 4; ++i) {
      ASSERT_TRUE(arena.try_alloc(log, i));
    }
    arena.truncate(2);
    EXPECT_EQ(log, (std::vector<int>{3, 2}));
    EXPECT_EQ(arena.at(1).id(), 1);
  }
  EXPECT_EQ(log, (std::vector<int>{3, 2, 1, 0}));
}

TEST(TypedArena, ForEachInOrderMade) {
  std::vector<int> log;
  reloco::typed_arena<base> arena;
  for (int i = 0; i < 3; ++i) {
    ASSERT_TRUE(arena.try_alloc(log, i));
  }
  std::vector<int> seen;
  arena.for_each([&seen](base &b) noexcept { seen.push_back(b.id()); });
  EXPECT_EQ(seen, (std::vector<int>{0, 1, 2}));
  arena.clear();
  EXPECT_TRUE(arena.empty());
}

TEST(TypedArena, TwoAtOnce) {
  std::vector<int> log;
  reloco::typed_arena<base> arena;
  for (int i = 0; i < 3; ++i) {
    ASSERT_TRUE(arena.try_alloc(log, i));
  }
  const auto [a, b] = arena.at_pair(2, 0);
  EXPECT_EQ(a.id(), 2);
  EXPECT_EQ(b.id(), 0);
  EXPECT_DEATH((void)arena.at_pair(1, 1), "");
}

TEST(TypedArena, SendButNotSync) {
  static_assert(!reloco::is_sync_v<reloco::typed_arena<int>>);
  static_assert(reloco::is_send_v<reloco::typed_arena<int>>);
}

} // namespace
