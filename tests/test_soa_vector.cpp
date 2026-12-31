// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// soa_vector.hpp: records whose fields are apart.

#include <gtest/gtest.h>

#include <reloco/soa_vector.hpp>
#include <reloco/unique_ptr.hpp>

#include <cstddef>
#include <cstdint>
#include <utility>

namespace {

TEST(SoaVector, Columns) {
  reloco::soa_vector<char, std::uint64_t, reloco::unique_ptr<int>> v;
  for (int i = 0; i < 100; ++i) {
    auto p = reloco::unique_ptr<int>::try_create(i);
    ASSERT_TRUE(p);
    ASSERT_TRUE(v.try_push_back(static_cast<char>('a' + i % 26), static_cast<std::uint64_t>(i), std::move(*p)));
  }
  EXPECT_EQ(v.size(), 100U);
  EXPECT_EQ(v.get<0>(27), 'b');
  std::uint64_t sum = 0;
  for (const std::uint64_t n : v.column<1>()) {
    sum += n;
  }
  EXPECT_EQ(sum, 4950U);
  v.get<1>(5) = 77;
  EXPECT_EQ(std::as_const(v).column<1>()[5], 77U);
  v.swap_remove(0);
  EXPECT_EQ(v.size(), 99U);
  EXPECT_EQ(v.get<1>(0), 99U);
  v.swap_remove(98);
  EXPECT_EQ(v.size(), 98U);
  v.truncate(10);
  EXPECT_EQ(v.column<2>().size(), 10U);
  auto other = std::move(v);
  EXPECT_EQ(other.size(), 10U);
  v = reloco::soa_vector<char, std::uint64_t, reloco::unique_ptr<int>>();
  ASSERT_TRUE(v.try_push_back('x', 1, nullptr));
  EXPECT_EQ(v.size(), 1U);
}

} // namespace
