// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// typed_index.hpp: numbers with a kind, and tables for them.

#include <gtest/gtest.h>

#include <reloco/error.hpp>
#include <reloco/typed_index.hpp>

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace {

using reloco::error;
using block_id = reloco::typed_index<struct block_tag>;
using value_id = reloco::typed_index<struct value_tag>;
using tiny_id = reloco::typed_index<struct tiny_tag, std::uint8_t>;

static_assert(!std::is_convertible_v<std::uint32_t, block_id>);
static_assert(!std::is_constructible_v<block_id, value_id>);
static_assert(sizeof(block_id) == 4);
static_assert(block_id().is_none() && block_id(3).value() == 3 && block_id(3) < block_id(4));

TEST(TypedIndex, Vector) {
  reloco::index_vector<block_id, int> v;
  EXPECT_EQ(v.next_id(), block_id(0));
  const auto a = v.try_push_back(10);
  const auto b = v.try_push_back(20);
  ASSERT_TRUE(a && b);
  v[*b] += 1;
  EXPECT_EQ(v[*a], 10);
  EXPECT_EQ(v[*b], 21);
  EXPECT_FALSE(v.contains(block_id()));
  EXPECT_FALSE(v.contains(block_id(2)));
  std::size_t n = 0;
  for (const block_id id : v.ids()) {
    EXPECT_EQ(id.value(), n);
    ++n;
  }
  EXPECT_EQ(n, 2U);
  v.truncate(1);
  EXPECT_EQ(v.size(), 1U);
}
TEST(TypedIndex, NoMoreNumbers) {
  reloco::index_vector<tiny_id, char> v;
  for (int i = 0; i < 255; ++i) {
    ASSERT_TRUE(v.try_push_back('a'));
  }
  EXPECT_TRUE(v.next_id().is_none());
  EXPECT_EQ(v.try_push_back('b').error(), error::capacity_exceeded);
}
TEST(TypedIndex, Map) {
  reloco::index_map<value_id, int> m(-1);
  EXPECT_EQ(m[value_id(1000)], -1);
  ASSERT_TRUE(m.try_set(value_id(3), 7));
  EXPECT_EQ(m[value_id(3)], 7);
  EXPECT_EQ(m[value_id(2)], -1);
  EXPECT_EQ(m[value_id(4)], -1);
  *m.try_edit(value_id(4)) += 5;
  EXPECT_EQ(m[value_id(4)], 4);
  m.clear();
  EXPECT_EQ(m[value_id(3)], -1);
}

} // namespace
