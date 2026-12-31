// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// compressed_set.hpp: against std::set, in all three forms of its blocks, and its format.

#include "given_allocator.hpp"

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/compressed_set.hpp>
#include <reloco/error.hpp>
#include <reloco/random.hpp>
#include <reloco/vector.hpp>

#include <cstddef>
#include <cstdint>
#include <set>
#include <utility>

namespace {

using reloco::compressed_set;
using reloco::error;
using model = std::set<std::uint32_t>;

void expect_same(const compressed_set &s, const model &m) {
  ASSERT_EQ(s.size(), m.size());
  ASSERT_EQ(s.empty(), m.empty());
  auto at = s.begin();
  for (const std::uint32_t v : m) { // both go up
    ASSERT_TRUE(at != s.end());
    ASSERT_EQ(*at, v);
    ++at;
  }
  ASSERT_TRUE(at == s.end());
  ASSERT_EQ(s.first().has_value(), !m.empty());
  ASSERT_EQ(s.last().has_value(), !m.empty());
  if (!m.empty()) { // that they are the first and the last of m, which are the same numbers
    ASSERT_EQ(s.count_below(*s.first()), 0U);
    ASSERT_EQ(s.count_below(*s.last()), m.size() - 1);
    ASSERT_TRUE(m.count(*s.first()) != 0 && m.count(*s.last()) != 0);
  }
}
// Some numbers alone, some close together and some in rows, over three blocks and the last one there is.
std::uint32_t high(reloco::xoshiro256ss &random) {
  const auto h = static_cast<std::uint32_t>(reloco::uniform_below(random, 4));
  return h == 3 ? 0xFFFF0000U : h << 16U;
}
std::uint32_t any(reloco::xoshiro256ss &random, std::uint32_t block) {
  return block | static_cast<std::uint32_t>(reloco::uniform_below(random, 0x10000));
}
std::pair<compressed_set, model> some(std::uint64_t seed, unsigned kind) {
  reloco::xoshiro256ss random(seed);
  std::pair<compressed_set, model> made;
  if ((kind & 1U) != 0) {
    for (int i = 0; i < 300; ++i) {
      const std::uint32_t h = high(random);
      const std::uint32_t v = any(random, h);
      EXPECT_EQ(made.first.try_insert(v).value(), made.second.insert(v).second);
    }
  }
  if ((kind & 2U) != 0) {
    const std::uint32_t h = high(random);
    for (int i = 0; i < 9000; ++i) {
      const std::uint32_t v = any(random, h);
      EXPECT_EQ(made.first.try_insert(v).value(), made.second.insert(v).second);
    }
  }
  if ((kind & 4U) != 0) {
    for (int i = 0; i < 8; ++i) {
      const std::uint32_t h = high(random);
      const std::uint32_t first = any(random, h);
      const auto more = static_cast<std::uint32_t>(reloco::uniform_below(random, 9000));
      const std::uint32_t last = more > UINT32_MAX - first ? UINT32_MAX : first + more;
      EXPECT_TRUE(made.first.try_insert_range(first, last));
      for (std::uint64_t v = first; v <= last; ++v) {
        made.second.insert(static_cast<std::uint32_t>(v));
      }
    }
  }
  return made;
}

TEST(CompressedSet, Basics) {
  compressed_set s;
  EXPECT_TRUE(s.empty());
  EXPECT_FALSE(s.first().has_value());
  EXPECT_FALSE(s.last().has_value());
  EXPECT_FALSE(s.nth(0).has_value());
  EXPECT_EQ(s.try_remove(1), false);
  EXPECT_EQ(s.try_insert(70000), true);
  EXPECT_EQ(s.try_insert(3), true);
  EXPECT_EQ(s.try_insert(UINT32_MAX), true);
  EXPECT_EQ(s.try_insert(3), false);
  expect_same(s, {3, 70000, UINT32_MAX});
  EXPECT_TRUE(s.contains(70000));
  EXPECT_FALSE(s.contains(4));
  EXPECT_FALSE(s.contains(140000));
  EXPECT_EQ(s.next(4), 70000U);
  EXPECT_EQ(s.next(70001), UINT32_MAX);
  EXPECT_EQ(s.count_below(70000), 1U);
  EXPECT_EQ(s.count_below(UINT32_MAX), 2U);
  EXPECT_EQ(s.nth(1), 70000U);
  EXPECT_EQ(s.try_remove(70000), true);
  EXPECT_EQ(s.try_remove(70000), false);
  expect_same(s, {3, UINT32_MAX});
  EXPECT_EQ(s.try_insert_range(5, 4).error(), error::invalid_argument);
  s.clear();
  expect_same(s, {});
}
TEST(CompressedSet, AllThereAre) {
  compressed_set s;
  EXPECT_EQ(s.try_insert_range(0, UINT32_MAX), true);
  EXPECT_EQ(s.size(), std::uint64_t{1} << 32U);
  EXPECT_EQ(s.last(), UINT32_MAX);
  EXPECT_EQ(s.nth(123456789), 123456789U);
  EXPECT_EQ(s.try_insert(5), false);
  EXPECT_EQ(s.try_remove_range(10, UINT32_MAX - 10), true);
  EXPECT_EQ(s.size(), 20U);
  EXPECT_EQ(s.next(10), UINT32_MAX - 9);
}
TEST(CompressedSet, GrowsAndShrinks) { // from a list to bits and back
  compressed_set s;
  model m;
  for (std::uint32_t i = 0; i < 6000; ++i) {
    ASSERT_EQ(s.try_insert(i * 7 % 65521), true);
    m.insert(i * 7 % 65521);
  }
  expect_same(s, m);
  for (std::uint32_t i = 0; i < 5990; ++i) {
    ASSERT_EQ(s.try_remove(i * 7 % 65521), true);
    m.erase(i * 7 % 65521);
    ASSERT_EQ(s.size(), m.size());
  }
  expect_same(s, m);
}
TEST(CompressedSet, RowsInPlace) {
  compressed_set s;
  model m;
  ASSERT_TRUE(s.try_insert_range(100, 199));
  for (std::uint32_t v = 100; v < 200; ++v) {
    m.insert(v);
  }
  for (const std::uint32_t v : {200U, 201U, 203U, 202U, 99U, 50U, 65535U}) { // longer, apart, joined, before
    EXPECT_EQ(s.try_insert(v), true);
    m.insert(v);
    expect_same(s, m);
  }
  for (const std::uint32_t v : {150U, 99U, 203U, 50U}) {
    EXPECT_EQ(s.try_remove(v), true);
    EXPECT_FALSE(s.contains(v));
    m.erase(v);
    expect_same(s, m);
  }
}
std::size_t place_of(const reloco::vector<std::uint32_t> &all, std::uint32_t v) {
  std::size_t from = 0;
  std::size_t to = all.size();
  while (from < to) {
    const std::size_t middle = (from + to) / 2;
    if (all[middle] < v) {
      from = middle + 1;
    } else {
      to = middle;
    }
  }
  return from;
}
TEST(CompressedSet, LooksUp) {
  for (unsigned kind = 1; kind < 8; ++kind) {
    const auto [s, m] = some(kind, kind);
    expect_same(s, m);
    reloco::vector<std::uint32_t> all;
    for (const std::uint32_t v : m) {
      ASSERT_TRUE(all.try_push_back(v));
    }
    reloco::xoshiro256ss random(kind);
    for (int i = 0; i < 2000; ++i) {
      const std::size_t index = reloco::uniform_below(random, all.size());
      ASSERT_EQ(s.nth(index), all[index]);
      const auto off = static_cast<std::uint32_t>(reloco::uniform_below(random, 3));
      const std::uint32_t v = all[index] + off - 1U; // may go around, which is as good
      const std::size_t below = place_of(all, v);
      ASSERT_EQ(s.contains(v), m.count(v) != 0);
      ASSERT_EQ(s.count_below(v), below);
      ASSERT_EQ(s.next(v).has_value(), below != all.size());
      if (below != all.size()) {
        ASSERT_EQ(s.next(v), all[below]);
      }
    }
    EXPECT_FALSE(s.nth(all.size()).has_value());
  }
}
compressed_set copy_of(const compressed_set &s) {
  auto copy = s.try_clone();
  EXPECT_TRUE(copy);
  return std::move(copy).value();
}
TEST(CompressedSet, JoinsAllForms) {
  for (unsigned kinds = 0; kinds < 64; ++kinds) {
    const auto [a, ma] = some(kinds, kinds % 8);
    const auto [b, mb] = some(100 + kinds, kinds / 8);
    model both;
    model either = mb;
    model less;
    model one;
    for (const std::uint32_t v : ma) {
      (mb.count(v) != 0 ? both : less).insert(v);
      either.insert(v);
    }
    for (const std::uint32_t v : either) {
      if (both.count(v) == 0) {
        one.insert(v);
      }
    }
    compressed_set r = copy_of(a);
    EXPECT_TRUE(r == a);
    EXPECT_EQ(r.try_unite(b), either.size() != ma.size());
    expect_same(r, either);
    EXPECT_TRUE(a.is_subset_of(r) && b.is_subset_of(r));
    r = copy_of(a);
    EXPECT_EQ(r.try_intersect(b), both.size() != ma.size());
    expect_same(r, both);
    EXPECT_EQ(a.count_common(b), both.size());
    EXPECT_EQ(a.intersects(b), !both.empty());
    r = copy_of(a);
    EXPECT_EQ(r.try_subtract(b), !both.empty());
    expect_same(r, less);
    EXPECT_FALSE(r.intersects(b));
    r = copy_of(a);
    ASSERT_TRUE(r.try_toggle(b));
    expect_same(r, one);
    ASSERT_TRUE(r.try_optimize());
    expect_same(r, one);
    EXPECT_EQ(r != a, !mb.empty());
  }
}
TEST(CompressedSet, IsSmall) {
  compressed_set s;
  for (std::uint32_t v = 0; v < 1000000; ++v) {
    ASSERT_TRUE(s.try_insert(v));
  }
  EXPECT_LT(s.memory_size(), 200000U); // a bit for each
  ASSERT_TRUE(s.try_optimize());
  EXPECT_LT(s.memory_size(), 5000U);
  EXPECT_LT(s.written_size(), 300U);
  EXPECT_EQ(s.size(), 1000000U);
  EXPECT_EQ(s.try_insert(1000000), true);
  EXPECT_LT(s.memory_size(), 5000U);
}
TEST(CompressedSet, WritesAndReads) {
  for (unsigned kind = 0; kind < 16; ++kind) {
    auto [s, m] = some(kind, kind % 8);
    if (kind >= 8) {
      ASSERT_TRUE(s.try_optimize());
      while (s.size() > 3000) { // bits that are few by now
        const std::uint32_t lowest = *s.first();
        ASSERT_TRUE(s.try_remove(lowest));
        m.erase(lowest);
      }
    }
    reloco::vector<std::byte> bytes;
    ASSERT_TRUE(bytes.try_resize(s.written_size()));
    EXPECT_EQ(s.write(bytes), bytes.size());
    const auto back = compressed_set::try_read(bytes);
    ASSERT_TRUE(back);
    expect_same(*back, m);
    ASSERT_TRUE(bytes.try_resize(bytes.size() - 1));
    EXPECT_EQ(s.write(bytes).error(), error::out_of_bounds);
    EXPECT_EQ(compressed_set::try_read(bytes).error(), error::bad_message);
  }
}
template <typename... B> reloco::array<std::byte, sizeof...(B)> bytes_of(B... b) {
  return {{static_cast<std::byte>(b)...}};
}
template <std::size_t N> bool is_read(const reloco::array<std::byte, N> &bytes) {
  return compressed_set::try_read(bytes.as_span()).has_value();
}
template <std::size_t N> void expect_written(const compressed_set &s, const reloco::array<std::byte, N> &want) {
  reloco::array<std::byte, N> got{};
  EXPECT_EQ(s.written_size(), N);
  EXPECT_EQ(s.write(got.as_span()), N);
  EXPECT_EQ(got, want);
}
TEST(CompressedSet, TheFormat) { // written by hand after RoaringFormatSpec
  compressed_set s;
  ASSERT_TRUE(s.try_insert(1));
  ASSERT_TRUE(s.try_insert(0x20003));
  expect_written(s, bytes_of(0x3A, 0x30, 0, 0, 2, 0, 0, 0, // the kind, and 2 blocks
                             0, 0, 0, 0, 2, 0, 0, 0,       // their high halves, and how many more than one
                             24, 0, 0, 0, 26, 0, 0, 0,     // where they are
                             1, 0, 3, 0));
  compressed_set rows;
  ASSERT_TRUE(rows.try_insert_range(5, 14));
  const auto good = bytes_of(0x3B, 0x30, 0, 0, 1, 0, 0, 9, 0, 1, 0, 5, 0, 9, 0);
  expect_written(rows, good);
  for (std::size_t i = 0; i < good.size(); ++i) { // each byte matters, but the flags of no block, which
                                                  // block it is, and where the row begins
    auto wrong = good;
    wrong[i] ^= std::byte{2};
    EXPECT_EQ(is_read(wrong), i == 4 || i == 5 || i == 6 || i == 11 || i == 12) << i;
  }
  EXPECT_FALSE(is_read(bytes_of(0x3B, 0x30, 0, 0, 1, 0, 0, 9, 0, 1, 0, 0xFE, 0xFF, 9, 0)));
  EXPECT_FALSE(is_read(bytes_of(0x3A, 0x30, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0, 16, 0, 0, 0, 4, 0, 4, 0)));
  EXPECT_FALSE(is_read(bytes_of(0x3A, 0x30, 0, 0, 0xFF, 0xFF, 0xFF, 0xFF)));
  EXPECT_FALSE(compressed_set::try_read({}));
}
TEST(CompressedSet, NoMemory) {
  constexpr int mine = 78;
  auto [b, mb] = some(9, 7);
  const auto [first, ma] = some(8, 7);
  for (int step = 0; step < 6; ++step) {
    auto s = first.try_clone(given_allocator<mine>());
    ASSERT_TRUE(s);
    int failures = 0;
    for (int blocks = 0; blocks < 100; ++blocks) {
      blocks_left<mine> = blocks;
      const bool done = step == 0   ? s->try_unite(b).has_value()
                        : step == 1 ? s->try_toggle(b).has_value()
                        : step == 2 ? s->try_subtract(b).has_value()
                        : step == 3 ? s->try_insert_range(1, 200000).has_value()
                        : step == 4 ? s->try_insert(0x50000).has_value()
                                    : s->try_optimize().has_value();
      blocks_left<mine> = -1;
      if (done) {
        break;
      }
      ++failures;
      ASSERT_TRUE(*s == first);
    }
    EXPECT_GT(failures, 0);
    EXPECT_LT(failures, 100);
  }
}

} // namespace
