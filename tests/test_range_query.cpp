// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// range_query.hpp, against loops over the values.

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/random.hpp>
#include <reloco/range_query.hpp>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <vector>

namespace {

using reloco::error;
using reloco::span;

constexpr int sum_at_compile_time() {
  reloco::array<int, 5> v{{1, 2, 3, 4, 5}};
  reloco::fenwick_tree<int> t(v.as_span());
  t.add(1, 10);
  return t.sum(1, 4);
}
static_assert(sum_at_compile_time() == 19);

TEST(RangeQuery, Sums) {
  reloco::xoshiro256ss random(1);
  for (std::size_t n = 0; n < 70; ++n) {
    std::vector<std::int64_t> values(n);
    for (std::int64_t &v : values) {
      v = static_cast<std::int64_t>(random.next() % 5);
    }
    std::vector<std::int64_t> room = values;
    reloco::fenwick_tree<std::int64_t> tree{span<std::int64_t>(room)};
    for (int i = 0; i < 300 && n != 0; ++i) {
      const std::size_t at = random.next() % n;
      const auto v = static_cast<std::int64_t>(random.next() % 5);
      if (random.next() % 2 != 0) {
        tree.set(at, v);
        values.at(at) = v;
      } else {
        tree.add(at, v);
        values.at(at) += v;
      }
      const std::size_t to = random.next() % (n + 1);
      const std::size_t from = random.next() % (to + 1);
      std::int64_t expected = 0;
      for (std::size_t k = from; k < to; ++k) {
        expected += values.at(k);
      }
      ASSERT_EQ(tree.sum(from, to), expected);
      ASSERT_EQ(tree.get(at), values.at(at));
      const auto wanted = static_cast<std::int64_t>(random.next() % static_cast<std::uint64_t>(tree.sum(n) + 3));
      std::size_t place = 0;
      for (std::int64_t sum = 0; place < n && (sum += values.at(place)) <= wanted; ++place) {
      }
      ASSERT_EQ(tree.find(wanted), place);
    }
    ASSERT_EQ(tree.find(1'000'000), n);
  }
}

std::uint32_t number(reloco::xoshiro256ss &random) { return static_cast<std::uint32_t>(random.next() >> 32U); }

/** @brief For which the order matters: first a, then b, for x -> k x + d. */
struct step {
  std::uint32_t k{1};
  std::uint32_t d{0};
  bool operator==(const step &o) const { return k == o.k && d == o.d; }
};
struct after {
  static constexpr step identity() noexcept { return {}; }
  constexpr step operator()(const step &a, const step &b) const noexcept { return {a.k * b.k, a.d * b.k + b.d}; }
};

TEST(RangeQuery, WhateverIsPutTogether) {
  reloco::xoshiro256ss random(2);
  for (std::size_t n = 0; n < 70; ++n) {
    std::vector<step> values(n);
    for (step &s : values) {
      s = {number(random) | 1U, number(random)};
    }
    std::vector<step> nodes(reloco::segment_tree<step, after>::memory_for(n));
    reloco::segment_tree<step, after> tree{span<const step>(values), nodes};
    for (int i = 0; i < 200 && n != 0; ++i) {
      const std::size_t at = random.next() % n;
      const step s{number(random) | 1U, number(random)};
      tree.set(at, s);
      values.at(at) = s;
      const std::size_t to = random.next() % (n + 1);
      const std::size_t from = random.next() % (to + 1);
      step expected;
      for (std::size_t k = from; k < to; ++k) {
        expected = after()(expected, values.at(k));
      }
      ASSERT_TRUE(tree.query(from, to) == expected);
      ASSERT_TRUE(tree.get(at) == s);
    }
    ASSERT_TRUE(tree.all() == tree.query(0, n));
  }
}

TEST(RangeQuery, HowFar) {
  reloco::xoshiro256ss random(3);
  for (std::size_t n = 0; n < 70; ++n) {
    std::vector<int> nodes(reloco::segment_tree<int, reloco::range_min<int>>::memory_for(n));
    reloco::segment_tree<int, reloco::range_min<int>> tree(n, nodes);
    std::vector<int> values(n, std::numeric_limits<int>::max());
    ASSERT_EQ(tree.query(0, n), std::numeric_limits<int>::max());
    for (int i = 0; i < 200; ++i) {
      if (n != 0) {
        const std::size_t at = random.next() % n;
        const int v = static_cast<int>(random.next() % 100);
        tree.set(at, v);
        values.at(at) = v;
      }
      const std::size_t from = random.next() % (n + 1);
      const int limit = static_cast<int>(random.next() % 20);
      std::size_t end = from;
      while (end < n && values.at(end) >= limit) {
        ++end;
      }
      ASSERT_EQ(tree.end_of(from, [limit](int least) noexcept { return least >= limit; }), end);
    }
  }
}

TEST(RangeQuery, WhatDoesNotChange) {
  reloco::xoshiro256ss random(4);
  using table = reloco::range_table<int, reloco::range_max<int>>;
  for (std::size_t n = 0; n < 70; ++n) {
    std::vector<int> values(n);
    for (int &v : values) {
      v = static_cast<int>(random.next() % 1000);
    }
    std::vector<int> memory(table::memory_for(n));
    const auto t = table::try_create(values, memory);
    ASSERT_TRUE(t);
    for (std::size_t from = 0; from <= n; ++from) {
      int largest = std::numeric_limits<int>::lowest();
      for (std::size_t to = from; to <= n; ++to) {
        ASSERT_EQ(t->query(from, to), largest);
        largest = to < n ? std::max(largest, values.at(to)) : largest;
      }
    }
    if (n != 0) {
      EXPECT_EQ(table::try_create(values, span<int>(memory).first(memory.size() - 1)).error(),
                error::capacity_exceeded);
    }
  }
}

} // namespace
