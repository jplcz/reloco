// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include "reloco/lifetime.hpp"
#include <gtest/gtest.h>
#include <reloco/flat_hash_map.hpp>
#include <reloco/flat_hash_set.hpp>
#include <reloco/keyed_hash.hpp>
#include <reloco/lru_cache.hpp>
#include <reloco/siphash.hpp>
#include <reloco/string_interner.hpp>
#include <reloco/string_view.hpp>
#include <reloco/xxhash.hpp>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace {

std::vector<std::byte> counting(std::size_t n, unsigned mul = 1, unsigned add = 0) {
  RELOCO_UNSAFE("test code: indexes stay within the sizes the test set up") {
    std::vector<std::byte> out(n);
    for (std::size_t i = 0; i < n; ++i)
      out[i] = static_cast<std::byte>((i * mul + add) & 0xFFU);
    return out;
  }
}

reloco::span<const std::byte> bytes_of(const std::vector<std::byte> &v RELOCO_LIFETIMEBOUND) {
  return reloco::span<const std::byte>(v.data(), v.size());
}

reloco::span<const std::byte> bytes_of(reloco::string_view text RELOCO_LIFETIMEBOUND) { return text.as_bytes(); }

constexpr reloco::siphash_key reference_key{0x0706050403020100ULL, 0x0f0e0d0c0b0a0908ULL}; // bytes 00..0f

template <typename H> std::uint64_t sip(std::size_t n) {
  H h(reference_key);
  const auto data = counting(n);
  h.write(bytes_of(data));
  return h.finish();
}

} // namespace

// Reference vectors: key 00..0f, message 00..n-1 (SipHash paper / reference implementation).
TEST(SipHashTest, MatchesSipHash24ReferenceVectors) {
  EXPECT_EQ(0x726fdb47dd0e0e31ULL, sip<reloco::siphash24_hasher>(0));
  EXPECT_EQ(0x74f839c593dc67fdULL, sip<reloco::siphash24_hasher>(1));
  EXPECT_EQ(0xab0200f58b01d137ULL, sip<reloco::siphash24_hasher>(7));
  EXPECT_EQ(0x93f5f5799a932462ULL, sip<reloco::siphash24_hasher>(8));
  EXPECT_EQ(0xa129ca6149be45e5ULL, sip<reloco::siphash24_hasher>(15));
  EXPECT_EQ(0x3f2acc7f57c29bdbULL, sip<reloco::siphash24_hasher>(16));
  EXPECT_EQ(0x958a324ceb064572ULL, sip<reloco::siphash24_hasher>(63));
}

TEST(SipHashTest, MatchesSipHash13Vectors) {
  EXPECT_EQ(0xabac0158050fc4dcULL, sip<reloco::siphash13_hasher>(0));
  EXPECT_EQ(0xc9f49bf37d57ca93ULL, sip<reloco::siphash13_hasher>(1));
  EXPECT_EQ(0x369095118d299a8eULL, sip<reloco::siphash13_hasher>(8));
  EXPECT_EQ(0xd320d86d2a519956ULL, sip<reloco::siphash13_hasher>(15));
  EXPECT_EQ(0x9d199062b7bbb3a8ULL, sip<reloco::siphash13_hasher>(63));
}

TEST(SipHashTest, SplitWritesMatchOneWriteAndKeyMatters) {
  const auto data = counting(63);
  for (std::size_t cut = 0; cut <= data.size(); ++cut) {
    reloco::siphash13_hasher h(reference_key);
    h.write(bytes_of(data).first(cut));
    h.write(bytes_of(data).subspan(cut));
    EXPECT_EQ(0x9d199062b7bbb3a8ULL, h.finish()) << "cut " << cut;
  }
  const std::uint64_t keyed = reloco::hash_with(reloco::siphash13_hasher(reference_key), std::uint32_t{7});
  const std::uint64_t other = reloco::hash_with(reloco::siphash13_hasher(reloco::siphash_key{1, 2}), std::uint32_t{7});
  EXPECT_NE(keyed, other);
  EXPECT_EQ(keyed, reloco::hash_with(reloco::siphash13_hasher(reference_key), std::uint32_t{7}));
}

// Reference values from the xxHash library (XXH64).
TEST(XxHashTest, MatchesReferenceXxh64) {
  EXPECT_EQ(0xef46db3751d8e999ULL, reloco::xxh64(bytes_of("")));
  EXPECT_EQ(0xd24ec4f1a98c6e5bULL, reloco::xxh64(bytes_of("a")));
  EXPECT_EQ(0x44bc2cf5ad770999ULL, reloco::xxh64(bytes_of("abc")));
  EXPECT_EQ(0x066ed728fceeb3beULL, reloco::xxh64(bytes_of("message digest")));
  EXPECT_EQ(0x155e7ee4e742d975ULL, reloco::xxh64(bytes_of("abcdefghijklmnopqrstuvwxyz0123456789ABCDEF")));
  EXPECT_EQ(0x98b1582b0977e704ULL, reloco::xxh64(bytes_of(""), 42));
  EXPECT_EQ(0x13c1d910702770e6ULL, reloco::xxh64(bytes_of("abc"), 42));
  EXPECT_EQ(0x14ccf23c45d765a8ULL, reloco::xxh64(bytes_of("abcdefghijklmnopqrstuvwxyz0123456789ABCDEF"), 42));
}

TEST(XxHashTest, StripeBoundariesAndSplitWrites) {
  const auto data = counting(200, 7, 1);
  EXPECT_EQ(0x6ab1c40e29f50073ULL, reloco::xxh64(bytes_of(data).first(31)));
  EXPECT_EQ(0x5a0756fbe9ecd3d1ULL, reloco::xxh64(bytes_of(data).first(32)));
  EXPECT_EQ(0xdc50cdc37bb9c183ULL, reloco::xxh64(bytes_of(data).first(33)));
  EXPECT_EQ(0xd248bfc5208b0b16ULL, reloco::xxh64(bytes_of(data).first(100)));
  EXPECT_EQ(0xb2d27dd52e816618ULL, reloco::xxh64(bytes_of(data)));
  for (std::size_t cut : {1U, 5U, 31U, 32U, 33U, 64U, 99U, 150U}) {
    reloco::xxh64_hasher h;
    h.write(bytes_of(data).first(cut));
    h.write(bytes_of(data).subspan(cut));
    EXPECT_EQ(0xb2d27dd52e816618ULL, h.finish()) << "cut " << cut;
  }
  // Byte-at-a-time feeding takes the buffered path throughout.
  reloco::xxh64_hasher h;
  for (const std::byte b : data)
    h.write_u8(static_cast<std::uint8_t>(b));
  EXPECT_EQ(0xb2d27dd52e816618ULL, h.finish());
}

namespace {
struct sip_key_hash {
  std::size_t operator()(reloco::string_view s) const noexcept {
    return static_cast<std::size_t>(reloco::hash_with(reloco::siphash13_hasher(reference_key), s));
  }
};
} // namespace

TEST(SipHashTest, WorksAsHashContainerFunctor) {
  auto made = reloco::flat_hash_map<reloco::string_view, int, sip_key_hash>::try_create();
  ASSERT_TRUE(made.has_value());
  auto &map = *made;
  ASSERT_TRUE(map.try_insert("one", 1).has_value());
  ASSERT_TRUE(map.try_insert("two", 2).has_value());
  auto two = map.try_at("two");
  ASSERT_TRUE(two.has_value());
  EXPECT_EQ(2, two.value());
}

TEST(KeyedHashTest, TheKeyDecidesWhereANameGoes) {
  using name_hash = reloco::keyed_hash<reloco::string_view>;
  const name_hash a(reloco::siphash_key{1, 2});
  const name_hash b(reloco::siphash_key{1, 3});
  EXPECT_EQ(a("name"), a("name"));
  EXPECT_NE(a("name"), b("name"));
  EXPECT_EQ(a("name"), static_cast<std::size_t>(reloco::hash_with(reloco::siphash13_hasher(reloco::siphash_key{1, 2}),
                                                                  reloco::string_view("name"))));
}

TEST(KeyedHashTest, TheProgramsKeyIsRandomUntilItIsSet) {
  const reloco::siphash_key first = reloco::table_hash_key();
  const reloco::siphash_key again = reloco::table_hash_key();
  EXPECT_EQ(first.k0, again.k0);
  EXPECT_EQ(first.k1, again.k1);
#if RELOCO_HAS_POSIX_OS
  EXPECT_FALSE(first.k0 == 0 && first.k1 == 0);
#endif

  // A table keeps the key that it was made with, whatever the program's key is later.
  using table = reloco::flat_hash_map<reloco::string_view, int, reloco::keyed_hash<reloco::string_view>>;
  table names;
  ASSERT_TRUE(names.try_insert("one", 1));
  ASSERT_TRUE(names.try_insert("two", 2));
  reloco::set_table_hash_key({0x0123456789ABCDEFULL, 0xFEDCBA9876543210ULL});
  const reloco::siphash_key now = reloco::table_hash_key();
  EXPECT_EQ(0x0123456789ABCDEFULL, now.k0);
  EXPECT_EQ(0xFEDCBA9876543210ULL, now.k1);
  EXPECT_TRUE(names.contains("one"));

  auto copy = names.try_clone();
  ASSERT_TRUE(copy);
  EXPECT_TRUE(copy->contains("two"));
  EXPECT_EQ(names.hash_function()("two"), copy->hash_function()("two"));
  const std::size_t where = names.hash_function()("two");
  table moved = std::move(names);
  EXPECT_TRUE(moved.contains("two"));
  EXPECT_EQ(where, moved.hash_function()("two"));
  table assigned;
  EXPECT_NE(where, assigned.hash_function()("two"));
  assigned = std::move(moved);
  EXPECT_TRUE(assigned.contains("one"));
  EXPECT_EQ(where, assigned.hash_function()("two"));
  reloco::set_table_hash_key(first);
}

TEST(KeyedHashTest, TablesTakeAKeyOfTheirOwn) {
  using name_hash = reloco::keyed_hash<reloco::string_view>;
  const name_hash mine(reloco::siphash_key{7, 8});
  reloco::flat_hash_set<reloco::string_view, name_hash> set(mine);
  ASSERT_TRUE(set.try_insert("a"));
  EXPECT_TRUE(set.contains("a"));
  EXPECT_EQ(mine("a"), set.hash_function()("a"));

  auto cache = reloco::lru_cache<reloco::string_view, int, name_hash>::try_create(2, reloco::default_allocator(), mine);
  ASSERT_TRUE(cache);
  ASSERT_TRUE(cache->try_put("a", 1));
  ASSERT_TRUE(cache->try_put("b", 2));
  auto copy = cache->try_clone();
  ASSERT_TRUE(copy);
  EXPECT_TRUE(copy->contains("a"));

  reloco::string_interner names(reloco::siphash_key{9, 10});
  const auto a = names.try_intern("a");
  ASSERT_TRUE(a);
  EXPECT_TRUE(names.find("a").has_value());
  EXPECT_FALSE(names.find("b").has_value());
}
