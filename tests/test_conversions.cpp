// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/conversions.hpp>
#include <reloco/inline_string.hpp>
#include <reloco/inline_vector.hpp>
#include <reloco/rc.hpp>
#include <reloco/shared_ptr.hpp>
#include <reloco/sso_string.hpp>
#include <reloco/string.hpp>
#include <reloco/vector.hpp>

#include <cstdint>

namespace {

enum class color : int { red = 1 };

// Borrowing targets and lossy implicit sources are refused at compile time.
static_assert(reloco::is_borrowing_v<reloco::string_view>);
static_assert(reloco::is_borrowing_v<reloco::span<const int>>);
static_assert(!reloco::is_borrowing_v<reloco::string>);
static_assert(!reloco::try_convertible<reloco::string_view, reloco::string>);
static_assert(!reloco::try_convertible<reloco::span<const int>, reloco::vector<int>>);
static_assert(!reloco::try_convertible<const int *, int *>);
static_assert(!reloco::try_convertible<std::uint8_t, color>);

TEST(ConversionsTest, SpanToArray) {
  RELOCO_UNSAFE("test code: fixed test buffers are indexed within their bounds") {
    const int src[3] = {1, 2, 3};
    auto ok = reloco::try_from<reloco::array<int, 3>>(reloco::span<const int>(src));
    ASSERT_TRUE(ok);
    EXPECT_EQ(ok->data_[2], 3);
    auto bad = reloco::try_from<reloco::array<int, 2>>(reloco::span<const int>(src));
    ASSERT_FALSE(bad);
    EXPECT_EQ(bad.error(), reloco::error::invalid_argument);
  }
}

TEST(ConversionsTest, VectorToArrayMovesElements) {
  reloco::vector<int> v;
  ASSERT_TRUE(v.try_push_back(4));
  ASSERT_TRUE(v.try_push_back(5));
  auto ok = reloco::try_from<reloco::array<int, 2>>(std::move(v));
  ASSERT_TRUE(ok);
  EXPECT_EQ(ok->data_[1], 5);
  reloco::vector<int> w;
  ASSERT_TRUE(w.try_push_back(1));
  auto bad = reloco::try_from<reloco::array<int, 2>>(std::move(w));
  ASSERT_FALSE(bad);
  EXPECT_EQ(bad.error(), reloco::error::invalid_argument);
}

TEST(ConversionsTest, ArrayAndSpanToVectors) {
  RELOCO_UNSAFE("test code: fixed test buffers are indexed within their bounds") {
    reloco::array<int, 3> a{{7, 8, 9}};
    auto v = reloco::try_from<reloco::vector<int>>(a);
    ASSERT_TRUE(v);
    ASSERT_EQ(v->size(), 3u);
    EXPECT_EQ((*v)[2], 9);

    const int src[2] = {1, 2};
    auto iv = reloco::try_from<reloco::inline_vector<int, 4>>(reloco::span<const int>(src));
    ASSERT_TRUE(iv);
    EXPECT_EQ(iv->size(), 2u);

    auto full = reloco::try_from<reloco::inline_vector<int, 2>>(a);
    ASSERT_FALSE(full);
    EXPECT_EQ(full.error(), reloco::error::capacity_exceeded);
  }
}

TEST(ConversionsTest, StringViewToOwningStrings) {
  auto s = reloco::try_from<reloco::string>(reloco::string_view("hello"));
  ASSERT_TRUE(s);
  EXPECT_EQ(s->view(), reloco::string_view("hello"));
  auto sso = reloco::try_from<reloco::sso_string>(reloco::string_view("hi"));
  ASSERT_TRUE(sso);
  auto small = reloco::try_from<reloco::basic_inline_string<3>>(reloco::string_view("toolong"));
  ASSERT_FALSE(small); // the string reports its own capacity error (`out_of_bounds`)
  EXPECT_EQ(small.error(), reloco::error::out_of_bounds);
}

TEST(ConversionsTest, IntegerAndNonZero) {
  auto nz = reloco::try_from<reloco::non_zero<std::uint8_t>>(200);
  ASSERT_TRUE(nz);
  EXPECT_EQ(nz->get(), 200);
  EXPECT_EQ(reloco::try_from<reloco::non_zero<std::uint8_t>>(0).error(), reloco::error::invalid_argument);
  EXPECT_EQ(reloco::try_from<reloco::non_zero<std::uint8_t>>(300).error(), reloco::error::integer_overflow);

  auto wide = reloco::try_from<std::int64_t>(*nz);
  ASSERT_TRUE(wide);
  EXPECT_EQ(*wide, 200);
  EXPECT_EQ(reloco::try_from<std::int8_t>(*nz).error(), reloco::error::integer_overflow);
}

TEST(ConversionsTest, NumericWrappers) {
  auto w = reloco::try_from<reloco::wrapping<std::uint8_t>>(255);
  ASSERT_TRUE(w);
  EXPECT_EQ(w->get(), 255);
  EXPECT_EQ(reloco::try_from<reloco::saturating<std::uint8_t>>(256).error(), reloco::error::integer_overflow);
  EXPECT_TRUE(reloco::try_from<reloco::checked<std::int8_t>>(-128));
}

TEST(ConversionsTest, OptionalUnwrap) {
  auto some = reloco::try_from<int>(reloco::optional<int>(5));
  ASSERT_TRUE(some);
  EXPECT_EQ(*some, 5);
  EXPECT_EQ(reloco::try_from<int>(reloco::optional<int>()).error(), reloco::error::container_empty);
}

TEST(ConversionsTest, WeakUpgrade) {
  auto strong = reloco::try_create_shared<int>(3);
  ASSERT_TRUE(strong);
  reloco::weak_ptr<int> weak(*strong);
  auto up = reloco::try_from<reloco::shared_ptr<int>>(weak);
  ASSERT_TRUE(up);
  EXPECT_EQ(**up, 3);
  up->reset();
  strong->reset();
  auto gone = reloco::try_from<reloco::shared_ptr<int>>(weak);
  ASSERT_FALSE(gone);
  EXPECT_EQ(gone.error(), reloco::error::pointer_expired);
}

} // namespace
