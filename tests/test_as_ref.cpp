// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include "reloco/array.hpp"
#include "reloco/as_ref.hpp"
#include "reloco/string.hpp"
#include "reloco/vector.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <type_traits>

using namespace reloco;

namespace {
template <typename T, typename = void> struct can_as_span : std::false_type {};
template <typename T> struct can_as_span<T, std::void_t<decltype(as_span(std::declval<T>()))>> : std::true_type {};
template <typename T, typename = void> struct can_as_mut_span : std::false_type {};
template <typename T>
struct can_as_mut_span<T, std::void_t<decltype(as_mut_span(std::declval<T>()))>> : std::true_type {};
} // namespace

TEST(AsRef, SpanOverArrayAndConst) {
  reloco::array<int, 3> a{1, 2, 3};
  auto ro = as_span(a);
  static_assert(std::is_same_v<decltype(ro), span<const int>>);
  EXPECT_EQ(ro.size(), 3u);
  const reloco::array<int, 3> &c = a;
  EXPECT_EQ(as_span(c).size(), 3u);
}

TEST(AsRef, MutSpanWrites) {
  reloco::array<int, 3> a{1, 2, 3};
  auto rw = as_mut_span(a);
  static_assert(std::is_same_v<decltype(rw), span<int>>);
  rw[0] = 9;
  EXPECT_EQ(a[0], 9);
}

TEST(AsRef, BytesAndStr) {
  reloco::array<std::uint16_t, 2> a{1, 2};
  EXPECT_EQ(as_bytes(a).size(), 4u);
  reloco::array<char, 3> chars{'a', 'b', 'c'};
  EXPECT_EQ(as_str(chars).size(), 3u);
  EXPECT_EQ(as_str(chars)[1], 'b');
}

TEST(AsRef, RejectsTemporariesAndConstMut) {
  static_assert(can_as_span<reloco::array<int, 2> &>::value);
  static_assert(!can_as_span<reloco::array<int, 2>>::value);
  static_assert(can_as_mut_span<reloco::array<int, 2> &>::value);
  static_assert(!can_as_mut_span<const reloco::array<int, 2> &>::value);
  static_assert(!can_as_mut_span<reloco::array<int, 2>>::value);
}
