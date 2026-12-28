// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include "test_cell.hpp"

#include <gtest/gtest.h>
#include <reloco/array.hpp>
#include <reloco/cell.hpp>
#include <reloco/error.hpp>
#include <reloco/expected.hpp>
#include <reloco/optional.hpp>
#include <reloco/span.hpp>

#include <memory>
#include <string>
#include <type_traits>

TEST(ExpectedTest, HoldsAndReportsAValue) {
  reloco::expected<int, std::string> result(42);

  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(static_cast<bool>(result));
  EXPECT_EQ(result.value(), 42);
  EXPECT_EQ(*result, 42);
}

TEST(ExpectedTest, HoldsAndReportsAnError) {
  reloco::expected<int, std::string> result(reloco::unexpected<std::string>("failed"));

  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error(), "failed");
}

TEST(ExpectedTest, TransformsAndChainsSuccessfulValues) {
  reloco::expected<int, std::string> result(21);

  const auto doubled = result.transform([](int value) { return value * 2; });
  ASSERT_TRUE(doubled.has_value());
  EXPECT_EQ(doubled.value(), 42);

  const auto chained = result.and_then([](int value) { return reloco::expected<int, std::string>(value + 1); });
  ASSERT_TRUE(chained.has_value());
  EXPECT_EQ(chained.value(), 22);
}

TEST(ExpectedTest, TransformAndAndThenPropagateErrors) {
  reloco::expected<int, std::string> result(reloco::unexpected<std::string>("bad"));

  const auto transformed = result.transform([](int value) { return value * 2; });
  ASSERT_FALSE(transformed.has_value());
  EXPECT_EQ(transformed.error(), "bad");
}

TEST(ExpectedTest, ValueOrFallsBackOnError) {
  reloco::expected<int, std::string> ok(5);
  reloco::expected<int, std::string> err(reloco::unexpected<std::string>("bad"));

  EXPECT_EQ(ok.value_or(99), 5);
  EXPECT_EQ(err.value_or(99), 99);
}

TEST(ExpectedTest, SupportsVoidValueType) {
  reloco::expected<void, std::string> ok;
  reloco::expected<void, std::string> err(reloco::unexpected<std::string>("bad"));

  EXPECT_TRUE(ok.has_value());
  EXPECT_FALSE(err.has_value());
  EXPECT_EQ(err.error(), "bad");
}

TEST(ExpectedTest, EqualityComparesValuesAndErrors) {
  reloco::expected<int, std::string> a(1);
  reloco::expected<int, std::string> b(1);
  reloco::expected<int, std::string> c(2);

  EXPECT_EQ(a, b);
  EXPECT_NE(a, c);
}

TEST(ExpectedTest, MapIsAnAliasForTransform) {
  reloco::expected<int, std::string> ok(21);
  reloco::expected<int, std::string> err(reloco::unexpected<std::string>("bad"));

  const auto mapped_ok = ok.map([](int value) { return value * 2; });
  ASSERT_TRUE(mapped_ok.has_value());
  EXPECT_EQ(mapped_ok.value(), 42);

  const auto mapped_err = err.map([](int value) { return value * 2; });
  ASSERT_FALSE(mapped_err.has_value());
  EXPECT_EQ(mapped_err.error(), "bad");
}

TEST(ExpectedTest, MapErrTransformsOnlyTheError) {
  reloco::expected<int, std::string> ok(5);
  reloco::expected<int, std::string> err(reloco::unexpected<std::string>("bad"));

  const auto mapped_ok = ok.map_err([](const std::string &e) { return e.size(); });
  ASSERT_TRUE(mapped_ok.has_value());
  EXPECT_EQ(mapped_ok.value(), 5);

  const auto mapped_err = err.map_err([](const std::string &e) { return e.size(); });
  ASSERT_FALSE(mapped_err.has_value());
  EXPECT_EQ(mapped_err.error(), 3u);
}

TEST(ExpectedTest, OrElseRecoversFromAnError) {
  reloco::expected<int, std::string> ok(5);
  reloco::expected<int, std::string> err(reloco::unexpected<std::string>("bad"));

  const auto recovered_ok = ok.or_else([](const std::string &) { return reloco::expected<int, std::string>(0); });
  EXPECT_EQ(recovered_ok.value(), 5);

  const auto recovered_err = err.or_else([](const std::string &) { return reloco::expected<int, std::string>(0); });
  EXPECT_EQ(recovered_err.value(), 0);
}

TEST(ExpectedTest, UnwrapOrElseInvokesFallbackOnlyOnError) {
  reloco::expected<int, std::string> ok(5);
  reloco::expected<int, std::string> err(reloco::unexpected<std::string>("bad"));

  EXPECT_EQ(ok.unwrap_or_else([](const std::string &) { return 99; }), 5);
  EXPECT_EQ(err.unwrap_or_else([](const std::string &e) { return static_cast<int>(e.size()); }), 3);
}

TEST(ExpectedTest, VoidSpecializationSupportsAndThenMapErrAndOrElse) {
  reloco::expected<void, std::string> ok;
  reloco::expected<void, std::string> err(reloco::unexpected<std::string>("bad"));

  const auto chained_ok = ok.and_then([]() { return reloco::expected<void, std::string>(); });
  EXPECT_TRUE(chained_ok.has_value());

  const auto chained_err = err.and_then([]() { return reloco::expected<void, std::string>(); });
  ASSERT_FALSE(chained_err.has_value());
  EXPECT_EQ(chained_err.error(), "bad");

  const auto mapped_err = err.map_err([](const std::string &e) { return e.size(); });
  ASSERT_FALSE(mapped_err.has_value());
  EXPECT_EQ(mapped_err.error(), 3u);

  const auto recovered = err.or_else([](const std::string &) { return reloco::expected<void, std::string>(); });
  EXPECT_TRUE(recovered.has_value());
}

TEST(ExpectedTest, IsOkAndIsErrReportHeldAlternative) {
  reloco::expected<int, std::string> ok(5);
  reloco::expected<int, std::string> err(reloco::unexpected<std::string>("bad"));

  EXPECT_TRUE(ok.is_ok());
  EXPECT_FALSE(ok.is_err());
  EXPECT_FALSE(err.is_ok());
  EXPECT_TRUE(err.is_err());
}

TEST(ExpectedTest, UnwrapAndUnwrapErrAliasValueAndError) {
  reloco::expected<int, std::string> ok(5);
  reloco::expected<int, std::string> err(reloco::unexpected<std::string>("bad"));

  EXPECT_EQ(ok.unwrap(), 5);
  EXPECT_EQ(err.unwrap_err(), "bad");
}

TEST(ExpectedTest, ExpectAndExpectErrReturnUnderlyingValues) {
  reloco::expected<int, std::string> ok(5);
  reloco::expected<int, std::string> err(reloco::unexpected<std::string>("bad"));

  EXPECT_EQ(ok.expect("should hold a value"), 5);
  EXPECT_EQ(err.expect_err("should hold an error"), "bad");
}

TEST(ExpectedTest, UnwrapOrFallsBackOnError) {
  reloco::expected<int, std::string> ok(5);
  reloco::expected<int, std::string> err(reloco::unexpected<std::string>("bad"));

  EXPECT_EQ(ok.unwrap_or(99), 5);
  EXPECT_EQ(err.unwrap_or(99), 99);
}

TEST(ExpectedTest, UnwrapOrDefaultFallsBackToDefaultConstructedValue) {
  reloco::expected<int, std::string> ok(5);
  reloco::expected<int, std::string> err(reloco::unexpected<std::string>("bad"));

  EXPECT_EQ(ok.unwrap_or_default(), 5);
  EXPECT_EQ(err.unwrap_or_default(), 0);
}

TEST(ExpectedTest, MapOrAppliesFunctionOrReturnsDefault) {
  reloco::expected<int, std::string> ok(5);
  reloco::expected<int, std::string> err(reloco::unexpected<std::string>("bad"));

  EXPECT_EQ(ok.map_or(0, [](int v) { return v * 2; }), 10);
  EXPECT_EQ(err.map_or(0, [](int v) { return v * 2; }), 0);
}

TEST(ExpectedTest, MapOrElseAppliesFunctionOrDefaultFunction) {
  reloco::expected<int, std::string> ok(5);
  reloco::expected<int, std::string> err(reloco::unexpected<std::string>("bad"));

  EXPECT_EQ(
      ok.map_or_else([](const std::string &e) { return static_cast<int>(e.size()); }, [](int v) { return v * 2; }), 10);
  EXPECT_EQ(
      err.map_or_else([](const std::string &e) { return static_cast<int>(e.size()); }, [](int v) { return v * 2; }), 3);
}

TEST(ExpectedTest, IsOkAndIsErrAndOnlyInvokePredicateOnMatchingAlternative) {
  reloco::expected<int, std::string> ok(5);
  reloco::expected<int, std::string> err(reloco::unexpected<std::string>("bad"));

  EXPECT_TRUE(ok.is_ok_and([](int v) { return v == 5; }));
  EXPECT_FALSE(ok.is_ok_and([](int v) { return v == 6; }));
  EXPECT_FALSE(ok.is_err_and([](const std::string &) { return true; }));

  EXPECT_TRUE(err.is_err_and([](const std::string &e) { return e == "bad"; }));
  EXPECT_FALSE(err.is_err_and([](const std::string &e) { return e == "other"; }));
  EXPECT_FALSE(err.is_ok_and([](int) { return true; }));
}

TEST(ExpectedTest, InspectAndInspectErrInvokeSideEffectWithoutConsuming) {
  reloco::expected<int, std::string> ok(5);
  reloco::expected<int, std::string> err(reloco::unexpected<std::string>("bad"));

  int seen_value = 0;
  ok.inspect([&](int v) { seen_value = v; });
  EXPECT_EQ(seen_value, 5);
  ok.inspect_err([&](const std::string &) { FAIL() << "should not be invoked on success"; });

  std::string seen_error;
  err.inspect_err([&](const std::string &e) { seen_error = e; });
  EXPECT_EQ(seen_error, "bad");
  err.inspect([&](int) { FAIL() << "should not be invoked on failure"; });

  // *this is untouched by either call.
  EXPECT_TRUE(ok.has_value());
  EXPECT_FALSE(err.has_value());
}

TEST(ExpectedTest, VoidSpecializationSupportsRustResultExtensions) {
  reloco::expected<void, std::string> ok;
  reloco::expected<void, std::string> err(reloco::unexpected<std::string>("bad"));

  EXPECT_TRUE(ok.is_ok());
  EXPECT_FALSE(err.is_ok());
  EXPECT_TRUE(err.is_err());

  ok.unwrap();
  EXPECT_EQ(err.unwrap_err(), "bad");
  ok.expect("should hold a value");
  EXPECT_EQ(err.expect_err("should hold an error"), "bad");

  EXPECT_EQ(ok.map_or(-1, [] { return 1; }), 1);
  EXPECT_EQ(err.map_or(-1, [] { return 1; }), -1);

  EXPECT_EQ(ok.map_or_else([](const std::string &e) { return static_cast<int>(e.size()); }, [] { return 1; }), 1);
  EXPECT_EQ(err.map_or_else([](const std::string &e) { return static_cast<int>(e.size()); }, [] { return 1; }), 3);

  EXPECT_TRUE(ok.is_ok_and([] { return true; }));
  EXPECT_FALSE(err.is_ok_and([] { return true; }));
  EXPECT_TRUE(err.is_err_and([](const std::string &e) { return e == "bad"; }));
  EXPECT_FALSE(ok.is_err_and([](const std::string &) { return true; }));

  bool invoked = false;
  ok.inspect([&] { invoked = true; });
  EXPECT_TRUE(invoked);
  ok.inspect_err([](const std::string &) { FAIL() << "should not be invoked on success"; });

  std::string seen_error;
  err.inspect_err([&](const std::string &e) { seen_error = e; });
  EXPECT_EQ(seen_error, "bad");
  err.inspect([] { FAIL() << "should not be invoked on failure"; });
}

#if defined(__GNUC__) || defined(__clang__)

namespace {

reloco::result<void> fails_now() { return reloco::unexpected(reloco::error::already_exists); }

reloco::result<void> try_fail() {
  RELOCO_TRY(fails_now());
  RELOCO_ASSERT(false, "Not reachable");
}

} // namespace

TEST(ErrorTest, CheckRelocoTry) {
  const auto res = try_fail();
  ASSERT_FALSE(res.has_value());
  ASSERT_EQ(res.error(), reloco::error::already_exists);
}

TEST(ExpectedTest, UncheckedAccessAfterOutsideCheck) {
  RELOCO_UNSAFE("test code: unsafe APIs are called under their documented contracts, on objects the test owns") {
    reloco::result<int> ok = 7;
    reloco::result<int> bad = reloco::unexpected(reloco::error::out_of_range);
    ASSERT_TRUE(ok.has_value());
    EXPECT_EQ(ok.unchecked_value(), 7);
    ASSERT_FALSE(bad.has_value());
    EXPECT_EQ(bad.unchecked_error(), reloco::error::out_of_range);
    const auto &cok = ok;
    EXPECT_EQ(cok.unchecked_value(), 7);
  }
}

#endif

TEST(ExpectedTest, AsDerefBorrowsThePointee) {
  RELOCO_UNSAFE("test code: values are checked present before they are dereferenced") {
    reloco::expected<std::unique_ptr<int>, reloco::error> ok(std::make_unique<int>(4));
    auto ro = ok.as_deref();
    ASSERT_TRUE(ro.has_value());
    EXPECT_EQ(ro.value(), 4);
    auto rw = ok.as_deref_mut();
    rw.value() = 8;
    EXPECT_EQ(*ok.value(), 8);

    reloco::expected<std::unique_ptr<int>, reloco::error> bad = reloco::unexpected(reloco::error::out_of_range);
    auto err = bad.as_deref();
    ASSERT_FALSE(err.has_value());
    EXPECT_EQ(err.error(), reloco::error::out_of_range);
  }
}

namespace {

using bool_result = reloco::result<bool>;

bool_result answer(int mode) noexcept {
  if (mode == 2) {
    return reloco::unexpected(reloco::error::io_error);
  }
  return mode == 1;
}

// Returned from a loop and from an if initializer: gcc 11 and 12 copied these through the converting constructor.
bool_result from_loop(int mode) noexcept {
  for (;;) {
    const bool_result r = answer(mode);
    if (!r || !*r || mode >= 0) {
      return r;
    }
  }
}

bool_result from_if(int mode) noexcept {
  if (const bool_result r = answer(mode); !r || *r || mode >= 0) {
    return r;
  }
  return true;
}

} // namespace

TEST(ExpectedTest, ABoolResultCopiesAsItself) {
  static_assert(!reloco::detail::converts_to_value_v<bool, const bool_result &, bool_result>);
  static_assert(!reloco::detail::converts_to_value_v<bool, reloco::result<int>, bool_result>);
  static_assert(reloco::detail::converts_to_value_v<bool, bool, bool_result>);
  using nested = reloco::result<reloco::result<int>>;
  static_assert(reloco::detail::converts_to_value_v<reloco::result<int>, reloco::result<int>, nested>);

  for (bool_result (*f)(int) : {&from_loop, &from_if}) {
    const bool_result no = f(0);
    ASSERT_TRUE(no.has_value());
    EXPECT_FALSE(no.value());
    const bool_result yes = f(1);
    ASSERT_TRUE(yes.has_value());
    EXPECT_TRUE(yes.value());
    const bool_result failed = f(2);
    ASSERT_FALSE(failed.has_value());
    EXPECT_EQ(failed.error(), reloco::error::io_error);
  }
  const nested wrapped = reloco::result<int>(7); // an inner result is still a value of an outer one
  ASSERT_TRUE(wrapped.has_value());
  EXPECT_EQ(wrapped.value().value(), 7);
}

// ============================================================================
// expected<T &, E>: a reference or an error (Rust's Result<&T, E>)
// ============================================================================

namespace expected_ref_test {

struct base {
  int id = 1;
};
struct derived : base {};

reloco::result<int &> find(reloco::span<int> values RELOCO_LIFETIMEBOUND, std::size_t index) {
  if (index >= values.size()) {
    return reloco::unexpected(reloco::error::out_of_bounds);
  }
  return values[index];
}

#if defined(__GNUC__) || defined(__clang__) // RELOCO_TRY needs GNU statement expressions.
reloco::result<int &> second_of(reloco::span<int> values RELOCO_LIFETIMEBOUND) {
  int &found = RELOCO_TRY(find(values, 1));
  return found;
}
#endif

reloco::result<int &> third_of(reloco::span<int> values RELOCO_LIFETIMEBOUND) {
  RELOCO_ASSIGN_OR_RETURN(int &found, find(values, 2));
  return found;
}

} // namespace expected_ref_test

static_assert(std::is_same_v<decltype(std::declval<reloco::result<int &>>().value()), int &>);
static_assert(std::is_same_v<reloco::result<int &>::value_type, int &>);
// No reference to a temporary, and no conversion that would move out of the referent.
static_assert(!std::is_constructible_v<reloco::result<const int &>, int &&>);
static_assert(!std::is_constructible_v<reloco::result<int>, reloco::result<int &> &&>);

TEST(ExpectedRefTest, AssignOrReturnBindsTheReference) {
  const test_cell<reloco::array<int, 3>> values([] { return reloco::array<int, 3>{{1, 2, 3}}; });
  reloco::result<int &> r = expected_ref_test::third_of(values->as_span());
  ASSERT_TRUE(r.has_value());
  EXPECT_EQ(&r.value(), &(*values)[2]);
  reloco::array<int, 2> short_values{{1, 2}};
  EXPECT_FALSE(expected_ref_test::third_of(short_values.as_span()).has_value());
}

TEST(ExpectedRefTest, RefersToTheValue) {
  const test_cell<reloco::array<int, 3>> values([] { return reloco::array<int, 3>{{1, 2, 3}}; });
  reloco::result<int &> r = expected_ref_test::find(values->as_span(), 2);
  ASSERT_TRUE(r.has_value());
  EXPECT_EQ(&r.value(), &(*values)[2]);
  *r = 30;
  EXPECT_EQ((*values)[2], 30);
  // The reference outlives the result: reading through a temporary is fine.
  EXPECT_EQ(expected_ref_test::find(values->as_span(), 0).value(), 1);
  EXPECT_EQ(*expected_ref_test::find(values->as_span(), 1), 2);
}

TEST(ExpectedRefTest, CarriesTheError) {
  reloco::array<int, 1> values{{1}};
  const reloco::result<int &> r = expected_ref_test::find(values.as_span(), 5);
  ASSERT_FALSE(r.has_value());
  EXPECT_EQ(r.error(), reloco::error::out_of_bounds);
  int fallback = 9;
  EXPECT_EQ(&r.value_or(fallback), &fallback);
  EXPECT_FALSE(r.ok().has_value());
}

TEST(ExpectedRefTest, AssignmentRebinds) {
  int a = 1;
  int b = 2;
  reloco::result<int &> r = a;
  r = b;
  EXPECT_EQ(a, 1);
  EXPECT_EQ(&r.value(), &b);
}

TEST(ExpectedRefTest, WidensToConstAndBase) {
  expected_ref_test::derived d;
  const reloco::result<expected_ref_test::derived &> rd = d;
  const reloco::result<const expected_ref_test::base &> rb = rd;
  EXPECT_EQ(&rb.value(), &d);
  EXPECT_EQ(rb->id, 1);
}

TEST(ExpectedRefTest, CopiesAndMaps) {
  const test_cell<reloco::array<int, 2>> values([] { return reloco::array<int, 2>{{4, 5}}; });
  const reloco::result<int &> r = (*values)[0];
  const reloco::result<int> copy = r.cloned();
  (*values)[0] = 40;
  EXPECT_EQ(copy.value(), 4);
  EXPECT_EQ(r.map([](int &v) { return v + 1; }).value(), 41);
  EXPECT_EQ(&r.ok().value(), &(*values)[0]);
#if defined(__GNUC__) || defined(__clang__)
  EXPECT_EQ(expected_ref_test::second_of(values->as_span()).value(), 5);
  EXPECT_FALSE(expected_ref_test::second_of(values->as_span().first(1)).has_value());
#endif
}

TEST(ExpectedRefTest, ComparesTheReferencedValues) {
  int a = 3;
  int b = 3;
  EXPECT_TRUE(reloco::result<int &>(a) == reloco::result<int &>(b));
  EXPECT_FALSE(reloco::result<int &>(a) == reloco::result<int &>(reloco::unexpected(reloco::error::not_found)));
}

TEST(ExpectedRefDeathTest, ValueOnAnErrorAsserts) {
  const reloco::result<int &> r = reloco::unexpected(reloco::error::not_found);
  EXPECT_DEATH((void)r.value(), "");
}

TEST(ExpectedRustTest, OkAndErr) {
  reloco::result<int> good(5);
  reloco::result<int> bad{reloco::unexpected(reloco::error::invalid_argument)};
  EXPECT_EQ(*good.ok(), 5);
  EXPECT_FALSE(good.err().has_value());
  EXPECT_EQ(*bad.err(), reloco::error::invalid_argument);
  EXPECT_FALSE(std::move(bad).ok().has_value());
  EXPECT_EQ(*std::move(good).ok(), 5);
  reloco::result<void> failed{reloco::unexpected(reloco::error::not_found)};
  EXPECT_EQ(*failed.err(), reloco::error::not_found);
  int x = 3;
  reloco::result<int &> ref(x);
  const reloco::result<int> copy = ref.copied();
  EXPECT_EQ(copy.value(), 3);
  EXPECT_FALSE(ref.err().has_value());
}

TEST(ExpectedTest, BecomesAnErrorInPlace) {
  struct RELOCO_POINTER counted { // cannot be assigned, as it has a reference
    explicit counted(const reloco::cell<int> &n RELOCO_LIFETIMEBOUND) noexcept : alive(n) {
      alive.set(alive.get() + 1);
    }
    counted(counted &&o) noexcept : alive(o.alive) { alive.set(alive.get() + 1); }
    counted &operator=(counted &&) = delete;
    counted(const counted &) = delete;
    counted &operator=(const counted &) = delete;
    ~counted() { alive.set(alive.get() - 1); }
    const reloco::cell<int> &alive;
  };
  const reloco::cell<int> alive(0);
  {
    reloco::result<counted> r{counted(alive)};
    EXPECT_EQ(alive.get(), 1);
    r = reloco::unexpected(reloco::error::not_found);
    EXPECT_EQ(alive.get(), 0);
    EXPECT_EQ(r.error(), reloco::error::not_found);
    r = reloco::unexpected(reloco::error::bad_message);
    EXPECT_EQ(r.error(), reloco::error::bad_message);
  }
  EXPECT_EQ(alive.get(), 0);
  reloco::expected<std::string, std::string> text(std::string("a text too long to be kept in the string itself"));
  text = reloco::unexpected(std::move(text).value()); // the error comes from the value it replaces
  EXPECT_EQ(text.error(), "a text too long to be kept in the string itself");
}
