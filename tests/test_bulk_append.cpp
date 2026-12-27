// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Bulk appends copy in one pass and, when a copy fails part way, leave the container as it was.

#include "test_global.hpp"

#include <gtest/gtest.h>
#include <reloco/array.hpp>
#include <reloco/span.hpp>
#include <reloco/vec_deque.hpp>
#include <reloco/vector.hpp>

namespace {

// A value whose copy fails for a negative number; `live` counts the values that exist.
struct flaky {
  static int &live() noexcept {
    RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test "
                  "made, within their bounds") {
      static const test_global<int> n{0};
      return n.get();
    }
  }
  int v = 0;
  flaky() noexcept { ++live(); }
  explicit flaky(int x) noexcept : v(x) { ++live(); }
  flaky(const flaky &o) noexcept : v(o.v) { ++live(); }
  flaky(flaky &&o) noexcept : v(o.v) { ++live(); }
  flaky &operator=(const flaky &) noexcept = default;
  flaky &operator=(flaky &&) noexcept = default;
  ~flaky() { --live(); }
  reloco::result<void> try_construct(const flaky &o) noexcept {
    if (o.v < 0) {
      return reloco::unexpected(reloco::error::invalid_argument);
    }
    v = o.v;
    return {};
  }
};

TEST(BulkAppend, VectorCopiesTrivialElementsInOnePass) {
  reloco::vector<int> v;
  ASSERT_TRUE(v.try_push_back(1));
  const reloco::array<int, 3> more{{2, 3, 4}};
  ASSERT_TRUE(v.try_append(more.as_span()));
  ASSERT_EQ(v.size(), 4U);
  EXPECT_EQ(v[3], 4);
  ASSERT_TRUE(v.try_extend_from_within(reloco::range{1, 3}));
  ASSERT_EQ(v.size(), 6U);
  EXPECT_EQ(v[4], 2);
  EXPECT_EQ(v[5], 3);
}

TEST(BulkAppend, VectorRollsBackAFailedCopy) {
  const int before = flaky::live();
  {
    reloco::vector<flaky> v;
    ASSERT_TRUE(v.try_emplace_back(1));
    ASSERT_TRUE(v.try_emplace_back(2));
    const reloco::array<flaky, 3> more{{flaky(3), flaky(-1), flaky(5)}};
    const reloco::result<void> r = v.try_append(more.as_span());
    ASSERT_FALSE(r);
    EXPECT_EQ(r.error(), reloco::error::invalid_argument);
    ASSERT_EQ(v.size(), 2U);
    EXPECT_EQ(v[1].v, 2);
    EXPECT_EQ(flaky::live(), before + 5); // the two kept and the three given: the copy of 3 is gone
  }
  EXPECT_EQ(flaky::live(), before);
}

TEST(BulkAppend, DequeAppendsAcrossTheWrap) {
  reloco::vec_deque<int> d;
  ASSERT_TRUE(d.try_reserve(8));
  for (int i = 0; i < 6; ++i) {
    ASSERT_TRUE(d.try_push_back(i));
  }
  for (int i = 0; i < 5; ++i) {
    ASSERT_TRUE(d.try_pop_front()); // the head moves on, so the free slots wrap
  }
  const reloco::array<int, 6> more{{10, 11, 12, 13, 14, 15}};
  ASSERT_TRUE(d.try_append(more.as_span()));
  ASSERT_EQ(d.size(), 7U);
  EXPECT_EQ(d[0], 5);
  for (std::size_t i = 0; i < 6; ++i) {
    EXPECT_EQ(d[i + 1], static_cast<int>(10 + i));
  }
  d.truncate(2);
  ASSERT_EQ(d.size(), 2U);
  EXPECT_EQ(d[1], 10);
}

TEST(BulkAppend, DequeRollsBackAFailedCopy) {
  const int before = flaky::live();
  {
    reloco::vec_deque<flaky> d;
    ASSERT_TRUE(d.try_emplace_back(1));
    const reloco::array<flaky, 3> more{{flaky(3), flaky(4), flaky(-1)}};
    ASSERT_FALSE(d.try_append(more.as_span()));
    ASSERT_EQ(d.size(), 1U);
    EXPECT_EQ(d[0].v, 1);
    EXPECT_EQ(flaky::live(), before + 4);
  }
  EXPECT_EQ(flaky::live(), before);
}

} // namespace
