// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include "reloco/flag_set.hpp"

#include <gtest/gtest.h>

#include <cstdint>

namespace flag_test {
enum class perm : std::uint8_t { read = 1, write = 2, exec = 4, read_write = 3 };
} // namespace flag_test

namespace reloco {
template <> struct flag_set_traits<flag_test::perm> {
  static constexpr std::uint8_t all = 7;
};
} // namespace reloco

namespace flag_test {
RELOCO_FLAG_SET_OPERATORS(perm)
} // namespace flag_test

using flag_test::perm;
using reloco::flag_set;

TEST(FlagSet, CombineAndQuery) {
  auto p = perm::read | perm::write;
  static_assert(std::is_same_v<decltype(p), flag_set<perm>>);
  EXPECT_TRUE(p.contains(perm::read));
  EXPECT_TRUE(p.contains(perm::read_write));
  EXPECT_FALSE(p.contains(perm::exec));
  EXPECT_TRUE(p.intersects(perm::write | perm::exec));
  EXPECT_EQ(p.bits(), 3);
  EXPECT_TRUE(flag_set<perm>().is_empty());
}

TEST(FlagSet, MutateAndSetOps) {
  flag_set<perm> p(perm::read);
  p.insert(perm::exec);
  EXPECT_EQ(p.bits(), 5);
  p.remove(perm::read);
  EXPECT_EQ(p.bits(), 4);
  p.toggle(perm::write);
  EXPECT_EQ(p.bits(), 6);
  p.set(perm::write, false);
  EXPECT_EQ(p.bits(), 4);
  EXPECT_EQ(((perm::read | perm::write) - flag_set<perm>(perm::read)).bits(), 2);
  EXPECT_EQ((perm::read ^ perm::read_write).bits(), 2);
}

TEST(FlagSet, ComplementStaysInMask) {
  EXPECT_EQ((~flag_set<perm>(perm::read)).bits(), 6);
  EXPECT_EQ((~perm::exec).bits(), 3);
  EXPECT_EQ((~flag_set<perm>::all()).bits(), 0);
  EXPECT_TRUE(flag_set<perm>::all().is_all());
}

TEST(FlagSet, FromBits) {
  auto ok = flag_set<perm>::from_bits(5);
  ASSERT_TRUE(ok.has_value());
  EXPECT_EQ(ok->bits(), 5);
  EXPECT_FALSE(flag_set<perm>::from_bits(8).has_value());
  EXPECT_EQ(flag_set<perm>::from_bits_truncate(0xFF).bits(), 7);
}

TEST(FlagSet, Hashable) {
  EXPECT_EQ(reloco::hash_one(perm::read | perm::write), reloco::hash_one(perm::write | perm::read));
  EXPECT_NE(reloco::hash_one(flag_set<perm>(perm::read)), reloco::hash_one(flag_set<perm>(perm::write)));
}
