// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include "reloco/hash.hpp"
#include "reloco/ordering.hpp"

#include <gtest/gtest.h>

#include <cstdint>

using namespace reloco;

namespace {
struct point {
  std::int32_t x;
  std::int32_t y;
};
} // namespace

namespace reloco {
template <> struct hash_traits<point> {
  template <typename H> static constexpr void hash(H &h, const point &p) noexcept {
    hash_value(h, p.x);
    hash_value(h, p.y);
  }
};
} // namespace reloco

TEST(Hash, Fnv1aKnownVectors) {
  // Published FNV-1a 64-bit test vectors.
  fnv1a_hasher empty;
  EXPECT_EQ(empty.finish(), 0xcbf29ce484222325ULL);
  fnv1a_hasher a;
  a.write_u8('a');
  EXPECT_EQ(a.finish(), 0xaf63dc4c8601ec8cULL);
  static_assert(hash_one<fnv1a_hasher>(std::uint8_t{'a'}) == 0xaf63dc4c8601ec8cULL);
}

TEST(Hash, DeterministicAndDistinct) {
  EXPECT_EQ(hash_one(42), hash_one(42));
  EXPECT_NE(hash_one(42), hash_one(43));
  EXPECT_NE(hash_one<fnv1a_hasher>(42), hash_one<mix_hasher>(42));
  EXPECT_NE(hash_one(true), hash_one(false));
  EXPECT_NE(hash_one(ordering::less), hash_one(ordering::greater));
}

TEST(Hash, TextIncludesLength) {
  string_view s = "abc";
  EXPECT_EQ(hash_one(s), hash_one(string_view("abc")));
  EXPECT_NE(hash_one(s), hash_one(string_view("abd")));
  mix_hasher h1;
  hash_value(h1, string_view("ab"));
  hash_value(h1, string_view("c"));
  mix_hasher h2;
  hash_value(h2, string_view("a"));
  hash_value(h2, string_view("bc"));
  EXPECT_NE(h1.finish(), h2.finish());
}

TEST(Hash, Containers) {
  reloco::array<int, 2> a{1, 2};
  reloco::array<int, 2> b{2, 1};
  EXPECT_NE(hash_one(a), hash_one(b));
  EXPECT_EQ(hash_one(span<const int>(a)), hash_one(span<const int>(a)));
  EXPECT_NE(hash_one(optional<int>()), hash_one(optional<int>(0)));
  EXPECT_EQ(hash_one(optional<int>(5)), hash_one(optional<int>(5)));
}

TEST(Hash, CustomTraitsAndFunctor) {
  EXPECT_EQ(hash_one(point{1, 2}), hash_one(point{1, 2}));
  EXPECT_NE(hash_one(point{1, 2}), hash_one(point{2, 1}));
  static_assert(!is_hashable_v<void *>);
  EXPECT_EQ(reloco::hash<std::uint32_t>{}(7u), reloco::hash<std::uint32_t>{}(7u));
}
