// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// cuckoo_filter.hpp and fuse_filter.hpp: never wrong about what is there, and rarely about the rest.

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/cuckoo_filter.hpp>
#include <reloco/fuse_filter.hpp>
#include <reloco/random.hpp>
#include <reloco/string_view.hpp>

#include <cstdint>
#include <map>
#include <vector>

namespace {

using reloco::error;
using reloco::span;

template <typename Mark> void takes_in_and_removes(std::size_t count, std::size_t wrong_in_100000) {
  auto made = reloco::cuckoo_filter<std::uint64_t, Mark>::try_create(count);
  ASSERT_TRUE(made);
  auto &f = *made;
  for (std::uint64_t i = 0; i < count; ++i) {
    ASSERT_TRUE(f.try_insert(i)) << i << " of " << count;
  }
  EXPECT_EQ(f.size(), count);
  for (std::uint64_t i = 0; i < count; ++i) {
    ASSERT_TRUE(f.might_contain(i));
  }
  std::size_t wrong = 0;
  for (std::uint64_t i = 0; i < 100000; ++i) {
    wrong += f.might_contain(i + 1'000'000'000) ? 1U : 0U;
  }
  EXPECT_LE(wrong, wrong_in_100000);
  for (std::uint64_t i = 0; i < count; i += 2) {
    ASSERT_TRUE(f.remove(i));
  }
  for (std::uint64_t i = 1; i < count; i += 2) {
    ASSERT_TRUE(f.might_contain(i));
  }
  for (std::uint64_t i = 1; i < count; i += 2) {
    ASSERT_TRUE(f.remove(i));
  }
  EXPECT_EQ(f.size(), 0U);
  for (std::uint64_t i = 0; i < count; ++i) {
    ASSERT_FALSE(f.might_contain(i)); // nothing is left
  }
}

TEST(CuckooFilter, TakesInAndRemoves) {
  for (const std::size_t count : {0U, 1U, 5U, 7U, 100U, 1000U, 15000U, 61000U}) {
    takes_in_and_removes<std::uint16_t>(count, 25);
    takes_in_and_removes<std::uint8_t>(count, 3700);
  }
}

TEST(CuckooFilter, UntilItIsFull) {
  for (std::size_t count = 1; count < 3000; count = count * 2 + 1) {
    auto made = reloco::cuckoo_filter<std::uint64_t>::try_create(count);
    ASSERT_TRUE(made);
    std::uint64_t n = 0;
    while (made->try_insert(n)) {
      ++n;
      ASSERT_LE(n, made->capacity() + 1);
    }
    EXPECT_GE(n, count);
    EXPECT_EQ(made->size(), n);
    EXPECT_EQ(made->try_insert(n).error(), error::capacity_exceeded);
    for (std::uint64_t i = 0; i < n; ++i) {
      ASSERT_TRUE(made->might_contain(i));
    }
    for (std::uint64_t i = 0; i < n; ++i) {
      ASSERT_TRUE(made->remove(i)) << i << " of " << n;
      ASSERT_TRUE(i + 1 == n || made->might_contain(n - 1));
    }
    EXPECT_FALSE(made->remove(0));
    EXPECT_TRUE(made->try_insert(0));
    made->clear();
    EXPECT_FALSE(made->might_contain(0));
  }
}

TEST(CuckooFilter, AsOftenAsItWasInserted) {
  reloco::xoshiro256ss random(1);
  auto made = reloco::cuckoo_filter<std::uint32_t>::try_create(300);
  ASSERT_TRUE(made);
  std::map<std::uint32_t, int> times;
  for (int i = 0; i < 50000; ++i) {
    const auto value = static_cast<std::uint32_t>(random.next() % 100);
    int &n = times[value];
    if (random.next() % 2 != 0 && n < 3) {
      ASSERT_TRUE(made->try_insert(value));
      ++n;
    } else if (n != 0) {
      ASSERT_TRUE(made->remove(value));
      --n;
    }
    ASSERT_TRUE(n == 0 || made->might_contain(value));
  }
}

template <typename Mark> void holds_a_set(std::size_t count, std::size_t wrong_in_100000) {
  std::vector<std::uint64_t> values;
  for (std::uint64_t i = 0; i < count; ++i) {
    values.push_back(i * 3);
    if (i % 5 == 0) {
      values.push_back(i * 3);
    }
  }
  const auto f = reloco::fuse_filter<std::uint64_t, Mark>::try_create(values);
  ASSERT_TRUE(f) << count;
  for (const std::uint64_t v : values) {
    ASSERT_TRUE(f->might_contain(v)) << v << " of " << count;
  }
  std::size_t wrong = 0;
  for (std::uint64_t i = 0; i < 100000; ++i) {
    wrong += f->might_contain(i * 3 + 1) ? 1U : 0U;
  }
  EXPECT_LE(wrong, wrong_in_100000) << count;
  const std::size_t places = f->marks().size();
  EXPECT_LE(places, count <= 1000 ? count * 2 + 40 : count + count * 3 / 10);
  // Elsewhere it is the same.
  const auto view = reloco::fuse_filter_view<std::uint64_t, Mark>::open(f->header(), f->marks());
  ASSERT_TRUE(view);
  for (std::uint64_t i = 0; i < 1000; ++i) {
    ASSERT_EQ(view->might_contain(i), f->might_contain(i));
  }
}

TEST(FuseFilter, HoldsASet) {
  for (std::size_t count = 0; count < 300; ++count) {
    holds_a_set<std::uint8_t>(count, 700);
  }
  for (const std::size_t count : {1000U, 9999U, 65536U, 200000U}) {
    holds_a_set<std::uint8_t>(count, 550);
    holds_a_set<std::uint16_t>(count, 12);
  }
}

TEST(FuseFilter, WhatDoesNotFit) {
  using view = reloco::fuse_filter_view<std::uint32_t>;
  std::vector<std::uint8_t> marks(12);
  const span<const std::uint8_t> all(marks);
  EXPECT_TRUE(view::open({0, 4, 1}, all));
  EXPECT_EQ(view::open({0, 4, 2}, all).error(), error::invalid_argument);
  EXPECT_EQ(view::open({0, 3, 2}, all).error(), error::invalid_argument);
  EXPECT_EQ(view::open({0, 0, 2}, all).error(), error::invalid_argument);
  EXPECT_EQ(view::open({0, 6, 0}, all).error(), error::invalid_argument);
  EXPECT_EQ(view::open({0, 1U << 31U, 0xFFFFFFFF}, all).error(), error::invalid_argument);
  EXPECT_EQ(view::open({0, 4, 1}, all.first(11)).error(), error::invalid_argument);
  const reloco::array<reloco::string_view, 3> names{{"a", "b", "c"}};
  const auto f = reloco::fuse_filter<reloco::string_view>::try_create(names.as_span());
  ASSERT_TRUE(f);
  EXPECT_TRUE(f->might_contain("b"));
}

} // namespace
