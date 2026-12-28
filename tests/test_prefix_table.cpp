// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/net/address.hpp>
#include <reloco/prefix_table.hpp>

#include <cstdint>
#include <map>
#include <utility>

namespace {

using reloco::error;
using reloco::inline_prefix_table;
using reloco::prefix_of;
using reloco::prefix_table;
using reloco::net::ipv4_address;
using reloco::net::ipv6_address;

TEST(PrefixTable, LongestWins) {
  prefix_table<ipv4_address, int> t;
  EXPECT_FALSE(t.find(ipv4_address(1, 2, 3, 4)).has_value());
  ASSERT_TRUE(t.try_insert(ipv4_address(10, 1, 0, 0), 16, 2));
  ASSERT_TRUE(t.try_insert(ipv4_address(10, 0, 0, 0), 8, 1));
  ASSERT_TRUE(t.try_insert(ipv4_address(10, 1, 2, 3), 32, 3));
  EXPECT_FALSE(t.find(ipv4_address(11, 0, 0, 1)).has_value());
  ASSERT_TRUE(t.try_insert(ipv4_address(0, 0, 0, 0), 0, 0));
  EXPECT_EQ(t.size(), 4U);
  EXPECT_EQ(t.find(ipv4_address(10, 1, 2, 3))->value, 3);
  EXPECT_EQ(t.find(ipv4_address(10, 1, 2, 4))->value, 2);
  EXPECT_EQ(t.find(ipv4_address(10, 1, 2, 4))->length, 16U);
  EXPECT_TRUE(t.find(ipv4_address(10, 1, 2, 4))->address == ipv4_address(10, 1, 0, 0));
  EXPECT_EQ(t.find(ipv4_address(10, 2, 2, 4))->value, 1);
  EXPECT_EQ(t.find(ipv4_address(11, 2, 2, 4))->value, 0);

  int seen = 0;
  t.for_each_match(ipv4_address(10, 1, 2, 3), [&seen](const auto &m) noexcept { seen = seen * 10 + m.value + 1; });
  EXPECT_EQ(seen, 1234);
  int all = 0;
  t.for_each([&all](const auto &m) noexcept { all += m.value; });
  EXPECT_EQ(all, 6);

  EXPECT_FALSE(t.erase(ipv4_address(10, 1, 0, 0), 17));
  EXPECT_FALSE(t.erase(ipv4_address(10, 2, 0, 0), 16));
  EXPECT_TRUE(t.erase(ipv4_address(10, 1, 0, 0), 16));
  EXPECT_FALSE(t.erase(ipv4_address(10, 1, 0, 0), 16));
  EXPECT_EQ(t.find(ipv4_address(10, 1, 2, 4))->value, 1);
  EXPECT_EQ(t.find(ipv4_address(10, 1, 2, 3))->value, 3);
  t.clear();
  EXPECT_TRUE(t.empty());
  EXPECT_FALSE(t.find(ipv4_address(10, 1, 2, 3)).has_value());
}

TEST(PrefixTable, JustThatPrefix) {
  inline_prefix_table<std::uint32_t, int, 4> t;
  ASSERT_TRUE(t.try_insert(0xC0000000U, 4, 1));
  EXPECT_EQ(t.try_insert(0xC0000000U, 4, 2).error(), error::already_exists);
  EXPECT_EQ(*t.get(0xC0000000U, 4), 1);
  EXPECT_TRUE(t.try_assign(0xC0000000U, 4, 2));
  EXPECT_EQ(*t.get(0xC0000000U, 4), 2);
  *t.get_mut(0xC0000000U, 4) = 5;
  EXPECT_EQ(*t.get(0xC0000000U, 4), 5);
  EXPECT_FALSE(t.get(0xC0000000U, 5).has_value());
  EXPECT_FALSE(t.get(0xC0000000U, 3).has_value());
  EXPECT_FALSE(t.get(0xC0000000U, 99).has_value());
  EXPECT_EQ(t.size(), 1U);
  EXPECT_EQ(t.try_insert(0xC0000001U, 4, 1).error(), error::invalid_argument); // more than four bits
  EXPECT_EQ(t.try_insert(0, 33, 1).error(), error::invalid_argument);
  EXPECT_FALSE(t.erase(0, 33));
  EXPECT_EQ(prefix_of(0xC0000001U, 4), 0xC0000000U);
  EXPECT_EQ(prefix_of(0xC0000001U, 0), 0U);
  EXPECT_EQ(prefix_of(0xC0000001U, 32), 0xC0000001U);
  EXPECT_TRUE(prefix_of(ipv4_address(10, 1, 255, 3), 17) == ipv4_address(10, 1, 128, 0));
}

TEST(PrefixTable, AsManyAsPromised) {
  inline_prefix_table<std::uint8_t, int, 4> t; // the worst that can be: each one needs a fork
  ASSERT_TRUE(t.try_insert(0x00, 8, 0));
  ASSERT_TRUE(t.try_insert(0x40, 8, 1));
  ASSERT_TRUE(t.try_insert(0x80, 8, 2));
  ASSERT_TRUE(t.try_insert(0xC0, 8, 3));
  EXPECT_EQ(t.try_insert(0x20, 8, 4).error(), error::capacity_exceeded);
  EXPECT_FALSE(t.find(0x20).has_value());
  EXPECT_EQ(t.size(), 4U);
  EXPECT_TRUE(t.erase(0x40, 8));
  EXPECT_TRUE(t.try_insert(0x20, 8, 4)); // both nodes of the other one are free again
  EXPECT_EQ(t.find(0x20)->value, 4);
}

TEST(PrefixTable, LongAddresses) {
  prefix_table<ipv6_address, int> t;
  const auto site = ipv6_address::parse("2001:db8::");
  const auto host = ipv6_address::parse("2001:db8::1");
  ASSERT_TRUE(site && host);
  ASSERT_TRUE(t.try_insert(*site, 32, 1));
  ASSERT_TRUE(t.try_insert(*host, 128, 2));
  EXPECT_EQ(t.find(*host)->value, 2);
  EXPECT_EQ(t.find(ipv6_address::parse("2001:db8::2").value())->value, 1);
  EXPECT_FALSE(t.find(ipv6_address::parse("2001:db9::2").value()).has_value());
}

TEST(PrefixTable, ComparedWithAllPrefixes) {
  inline_prefix_table<std::uint16_t, int, 24> t;
  std::map<std::pair<unsigned, std::uint16_t>, int> model;
  std::uint32_t random = 99;
  auto next = [&random](std::uint32_t below) {
    random = random * 1664525U + 1013904223U;
    return (random >> 8U) % below;
  };
  // Few different bits, so that prefixes meet each other.
  auto address = [&next] { return static_cast<std::uint16_t>((next(16) << 12U) | (next(4) << 7U) | next(8)); };
  for (int round = 0; round < 20000; ++round) {
    const unsigned length = next(17);
    const std::uint16_t a = prefix_of(address(), length);
    if (next(5) < 2) {
      ASSERT_EQ(t.erase(a, length), model.erase({length, a}) != 0);
    } else {
      const auto done = t.try_assign(a, length, round);
      if (done) {
        model[{length, a}] = round;
      } else {
        ASSERT_EQ(done.error(), error::capacity_exceeded);
        ASSERT_GE(model.size(), 24U); // never before
      }
    }
    ASSERT_EQ(t.size(), model.size());
    const std::uint16_t asked = address();
    int expected = -1;
    unsigned best = 0;
    for (const auto &[key, value] : model) { // from the shortest on
      if (prefix_of(asked, key.first) == key.second) {
        expected = value;
        best = key.first;
      }
    }
    const auto m = t.find(asked);
    ASSERT_EQ(m.has_value() ? m->value : -1, expected) << "round " << round;
    ASSERT_EQ(m.has_value() ? m->length : 0, best);
  }
}

} // namespace
