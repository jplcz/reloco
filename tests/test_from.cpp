// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include "reloco/from.hpp"

#include <gtest/gtest.h>

#include <cstdint>

using namespace reloco;

namespace {
struct level {
  int value;
};
} // namespace

namespace reloco {
template <> struct default_traits<level> {
  static constexpr level make() noexcept { return level{7}; }
};
} // namespace reloco

TEST(From, IntegerWidening) {
  EXPECT_EQ(from<std::uint32_t>(std::uint8_t{200}), 200u);
  EXPECT_EQ(from<std::int64_t>(std::int32_t{-5}), -5);
  EXPECT_EQ(from<std::int16_t>(std::uint8_t{255}), 255);
  EXPECT_EQ(into<std::uint64_t>(std::uint16_t{9}), 9u);
}

TEST(From, RefusesLossyConversions) {
  static_assert(!from_convertible<std::uint8_t, int>);
  static_assert(!from_convertible<std::int32_t, std::uint32_t>);
  static_assert(!from_convertible<std::uint32_t, std::int32_t>);
  static_assert(!from_convertible<bool, int>);
  static_assert(from_convertible<std::int32_t, std::int32_t>);
  static_assert(from_convertible<bool, bool>);
}

TEST(From, NumericWrappers) {
  auto w = from<wrapping<std::uint16_t>>(std::uint8_t{7});
  EXPECT_EQ(w.get(), 7);
  auto s = into<saturating<std::int32_t>>(std::uint16_t{9});
  EXPECT_EQ(s.get(), 9);
  EXPECT_EQ(from<std::uint32_t>(checked<std::uint8_t>(3)), 3u);
  static_assert(!from_convertible<wrapping<std::uint8_t>, int>);
}

TEST(From, NeverBorrowing) { static_assert(!from_convertible<value_ptr<int>, int *>); }

TEST(From, DefaultValue) {
  EXPECT_EQ(default_value<int>(), 0);
  EXPECT_EQ(default_value<level>().value, 7);
}
