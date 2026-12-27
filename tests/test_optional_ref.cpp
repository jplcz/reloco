// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "test_cell.hpp"

#include <gtest/gtest.h>

#include <reloco/cell.hpp>
#include <reloco/optional.hpp>
#include <reloco/optional_ref.hpp>
#include <reloco/value_ptr.hpp>

#include <string>
#include <type_traits>

using reloco::nullopt;
using reloco::optional_ref;

namespace {

struct base {
  int id = 1;
};
struct derived : base {
  int extra = 2;
};

constexpr int k_answer = 42;

static_assert(reloco::is_send_v<optional_ref<int>> && reloco::is_sync_v<optional_ref<const int>>);
static_assert(!reloco::is_send_v<optional_ref<reloco::cell<int>>>);
static_assert(!reloco::is_sync_v<optional_ref<const reloco::cell<int>>>);

} // namespace

// Option<&T> is Copy: trivially copyable, and usable in constant expressions.
static_assert(std::is_trivially_copyable_v<optional_ref<int>>);
static_assert(std::is_trivially_copyable_v<optional_ref<const std::string>>);
static_assert(sizeof(optional_ref<int>) == sizeof(int *));
static_assert(!optional_ref<const int>().has_value());
static_assert(optional_ref<const int>(k_answer).has_value());
static_assert(*optional_ref<const int>(k_answer) == 42);

// Only a reference goes in: no pointer, and no temporary (it would dangle).
static_assert(!std::is_constructible_v<optional_ref<int>, int *>);
static_assert(!std::is_constructible_v<optional_ref<const int>, int>);
static_assert(!std::is_constructible_v<optional_ref<const std::string>, std::string &&>);
static_assert(!std::is_constructible_v<optional_ref<int>, const int &>);

// &mut T widens to &T and derived to base, never the other way.
static_assert(std::is_convertible_v<optional_ref<int>, optional_ref<const int>>);
static_assert(!std::is_convertible_v<optional_ref<const int>, optional_ref<int>>);
static_assert(std::is_convertible_v<optional_ref<derived>, optional_ref<base>>);
static_assert(!std::is_convertible_v<optional_ref<base>, optional_ref<derived>>);

TEST(OptionalRefTest, EmptyByDefaultAndFromNullopt) {
  const optional_ref<int> a;
  const optional_ref<int> b = nullopt;
  EXPECT_FALSE(a.has_value());
  EXPECT_FALSE(b);
  EXPECT_TRUE(a == nullopt);
  EXPECT_EQ(a.as_ptr(), nullptr);
}

TEST(OptionalRefTest, ReadsAndWritesThroughTheReference) {
  const test_cell<std::string> text{"abc"};
  const optional_ref<std::string> r = *text;
  ASSERT_TRUE(r.has_value());
  EXPECT_EQ(r->size(), 3U);
  r->append("d");
  r->replace(0, 1, "X");
  EXPECT_EQ(*text, "Xbcd");
  EXPECT_EQ(r.value(), "Xbcd");
  EXPECT_TRUE(r != nullopt);
}

TEST(OptionalRefTest, CopiesShareTheReferent) {
  int value = 1;
  const optional_ref<int> a = value;
  const optional_ref<int> b = a;
  *b = 5;
  EXPECT_EQ(*a, 5);
  EXPECT_EQ(value, 5);
}

TEST(OptionalRefTest, WidensToConstAndToBase) {
  derived d;
  const optional_ref<derived> rd = d;
  const optional_ref<const base> rb = rd;
  EXPECT_EQ(rb->id, 1);
  EXPECT_EQ(rd->extra, 2);
}

TEST(OptionalRefTest, ValueOrFallsBack) {
  int fallback = 9;
  int value = 3;
  EXPECT_EQ(optional_ref<int>(value).value_or(fallback), 3);
  EXPECT_EQ(optional_ref<int>().value_or(fallback), 9);
}

TEST(OptionalRefTest, TakeLeavesItEmpty) {
  int value = 4;
  optional_ref<int> r = value;
  const optional_ref<int> taken = r.take();
  EXPECT_FALSE(r.has_value());
  ASSERT_TRUE(taken.has_value());
  EXPECT_EQ(*taken, 4);
  r = taken;
  r.reset();
  EXPECT_FALSE(r);
}

TEST(OptionalRefTest, ClonedCopiesTheValue) {
  std::string text = "copy";
  const reloco::optional<std::string> copy = optional_ref<const std::string>(text).cloned();
  text = "changed";
  ASSERT_TRUE(copy.has_value());
  EXPECT_EQ(*copy, "copy");
  EXPECT_FALSE(optional_ref<const std::string>().cloned().has_value());
}

TEST(OptionalRefTest, ComparesTheReferencedValue) {
  int v = 4;
  const optional_ref<int> r(v);
  EXPECT_TRUE(r == 4);
  EXPECT_TRUE(4 == r);
  EXPECT_TRUE(r != 5);
  EXPECT_FALSE(optional_ref<int>() == 4);
}

TEST(OptionalRefDeathTest, DereferencingAnEmptyOneTraps) {
  const optional_ref<int> empty;
  EXPECT_DEATH((void)empty.value(), "");
}

// optional<T &> is the reference form; optional_ref<T> names the same type.
static_assert(std::is_same_v<reloco::optional<int &>, optional_ref<int>>);
static_assert(std::is_same_v<reloco::optional<const int &>, optional_ref<const int>>);

TEST(OptionalRef, FromValuePtrAsRefAndAsMut) {
  int x = 4;
  const reloco::value_ptr<int> p = &x;
  const reloco::value_ptr<int> none;
  RELOCO_UNSAFE("p points at x, which outlives every use below") {
    const reloco::optional<const int &> r = p.as_ref();
    ASSERT_TRUE(r.has_value());
    EXPECT_EQ(*r, 4);
    const reloco::optional<int &> m = p.as_mut();
    ASSERT_TRUE(m.has_value());
    *m = 5;
    EXPECT_FALSE(none.as_ref().has_value());
    EXPECT_FALSE(none.as_mut().has_value());
  }
  EXPECT_EQ(x, 5);
}
