// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file test_cases.hpp
 * @brief One body for several tests: with the same preparation, for each row of a table, or for each type of a list.
 *
 * @code
 * struct number_case { reloco::string_view text; int value; };
 * constexpr reloco::array<number_case, 2> numbers{{{"1", 1}, {"-7", -7}}};
 * RELOCO_TEST_EACH(parse, numbers_as_text, numbers) {          // parse.numbers_as_text/1 and /2
 *   RELOCO_CHECK_EQ(row.text.try_parse<int>().value_or(0), row.value);
 * }
 *
 * RELOCO_TEST_TYPES(parse, zero, int, unsigned long) {         // T is one of them
 *   RELOCO_CHECK_EQ(reloco::string_view("0").try_parse<T>().value_or(T{1}), T{0});
 * }
 *
 * struct three_numbers {                                       // f is one of these, a new one for each test
 *   explicit three_numbers(const reloco::test::context &t RELOCO_LIFETIMEBOUND) noexcept : v(t.allocator()) { ... }
 *   reloco::vector<int> v;
 * };
 * RELOCO_TEST_WITH(three_numbers, vector, clears) {
 *   f.v.clear();
 *   RELOCO_CHECK_EQ(f.v.size(), 0);
 * }
 * @endcode
 *
 * See docs/testing.md.
 */

#pragma once

#include "allocator.hpp"
#include "detail/assert.hpp"
#include "detail/compat.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "string_view.hpp"
#include "test.hpp"
#include "unique_ptr.hpp"

#include <cstddef>
#include <iterator>
#include <type_traits>
#include <utility>

namespace reloco::test::detail {

// ---- rows ----

/** @brief The type of the rows of a table: an array, or something else with a `begin`. */
template <typename Table>
using row_of = std::remove_cv_t<std::remove_reference_t<decltype(*std::begin(std::declval<const Table &>()))>>;

/** @brief The extras of a test with rows. */
[[nodiscard]] inline test_extras rows_only(std::size_t count,
                                           void (*describe)(const output &out, std::size_t row) noexcept) noexcept {
  test_extras extras;
  extras.rows = test_rows{count, describe};
  return extras;
}

template <typename Table> [[nodiscard]] std::size_t count_rows(const Table &table) noexcept {
  std::size_t n = 0;
  for ([[maybe_unused]] const auto &row : table) {
    ++n;
  }
  return n;
}

/** @brief Row @p n. Empty if there are not so many. */
template <typename Table>
[[nodiscard]] optional<const row_of<Table> &> row_at(const Table &table RELOCO_LIFETIMEBOUND, std::size_t n) noexcept {
  std::size_t at = 0;
  for (const auto &row : table) {
    if (at == n) {
      return optional<const row_of<Table> &>(row);
    }
    ++at;
  }
  return {};
}

template <typename T, typename = void> inline constexpr bool has_name = false;
template <typename T>
inline constexpr bool has_name<T, std::void_t<decltype(std::declval<const T &>().name)>> =
    is_text<std::remove_reference_t<decltype((std::declval<const T &>().name))>>;

/** @brief Whether `plain_printer` has more to say about a value than its size. */
template <typename T>
inline constexpr bool has_text_form =
    has_show<T> || std::is_scalar_v<T> || is_text<T> || is_result<T> || is_optional<T> || is_range<T>;
template <typename A, typename B> inline constexpr bool has_text_form<std::pair<A, B>> = true;

/** @brief `row 3 is "no end"`: the `name` of the row if it has one, otherwise the row. */
template <typename Printer, typename Table>
void describe_row(const output &out, const Table &table, std::size_t n) noexcept {
  out.text("row ");
  out.number(static_cast<std::uint64_t>(n) + 1);
  const auto row = row_at(table, n);
  if (!row.has_value()) {
    return;
  }
  if constexpr (has_name<row_of<Table>>) {
    out.text(" is ");
    out.quoted(as_text(row->name));
  } else if constexpr (has_text_form<row_of<Table>> || !std::is_same_v<Printer, plain_printer>) {
    out.text(" is ");
    Printer::print(out, *row);
  }
}

/** @brief Calls @p body with the row of this test. */
template <typename Table>
void with_row(const context &t, const Table &table, void (*body)(const context &, const row_of<Table> &)) noexcept {
  const auto row = row_at(table, t.round().row.value_or(0));
  RELOCO_ASSERT(row.has_value(), "the table of a test lost a row");
  body(t, *row);
}

// ---- types ----

/** @brief Stands for a type in a call. */
template <typename T> struct type_row {
  using type = T;
};

/** @brief How many types these are. */
template <typename... Ts> inline constexpr std::size_t count_types = sizeof...(Ts);

/** @brief Writes name @p n of @p names, which have commas between them, as they are in the source. */
RELOCO_EXPORT RELOCO_API void write_part(const output &out, string_view names, std::size_t n) noexcept;

/** @brief `T is long`. */
inline void describe_type(const output &out, string_view names, std::size_t n) noexcept {
  out.text("T is ");
  write_part(out, names, n);
}

/** @brief Calls @p body with the `type_row` of this test. */
template <typename... Ts, typename Body> void with_type(const context &t, const Body &body) noexcept {
  const std::size_t wanted = t.round().row.value_or(0);
  std::size_t n = 0;
  auto offer = [&](auto type) noexcept {
    if (n == wanted) {
      body(type);
    }
    ++n;
  };
  (offer(type_row<Ts>{}), ...);
}

// ---- fixtures ----

template <typename F, typename = void> inline constexpr bool has_make = false;
template <typename F>
inline constexpr bool has_make<F, std::void_t<decltype(F::make(std::declval<const context &>()))>> = true;

/**
 * @brief A new fixture, in memory of its own, so that a large one does not lie on the stack.
 *
 * It comes from `F::make(t)`, which gives a `result<F>` or a `result<unique_ptr<F>>`, or from the constructor with `t`,
 * or from the one without arguments.
 */
template <typename F> [[nodiscard]] result<unique_ptr<F>> make_fixture(const context &t RELOCO_LIFETIMEBOUND) noexcept {
  const auto calm = t.faults().pause();
  if constexpr (has_make<F>) {
    auto made = F::make(t);
    if constexpr (std::is_same_v<decltype(made), result<unique_ptr<F>>>) {
      return made;
    } else {
      if (!made) {
        return unexpected(made.error());
      }
      return unique_ptr<F>::try_allocate(t.calm_allocator(), ::reloco::detail::try_unwrap(std::move(made)));
    }
  } else if constexpr (std::is_constructible_v<F, const context &>) {
    return unique_ptr<F>::try_allocate(t.calm_allocator(), t);
  } else {
    return unique_ptr<F>::try_allocate(t.calm_allocator());
  }
}

/** @brief Calls @p body with a new fixture, if it could be made and did not fail or skip the test itself. */
template <typename Printer, typename F>
void with_fixture(const context &t, place where, void (*body)(const context &, F &)) noexcept {
  auto made = make_fixture<F>(t);
  if (t.failed() || t.skipped() || !t.ok<Printer>(where, made)) {
    return;
  }
  body(t, **made);
}

} // namespace reloco::test::detail

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "test_cases.ipp"
#endif

#define RELOCO_DETAIL_TEST_WITH(Fixture, suite, name, rounds)                                                          \
  static void reloco_body_##suite##_##name(const ::reloco::test::context &t, Fixture &f);                              \
  RELOCO_DETAIL_TEST(suite, name, rounds) {                                                                            \
    ::reloco::test::detail::with_fixture<RELOCO_TEST_PRINTER, Fixture>(t, {__FILE__, __LINE__, #Fixture},              \
                                                                       &reloco_body_##suite##_##name);                 \
  }                                                                                                                    \
  static void reloco_body_##suite##_##name([[maybe_unused]] const ::reloco::test::context &t,                          \
                                           [[maybe_unused]] Fixture &f)

#define RELOCO_DETAIL_TEST_EACH(suite, name, table, rounds)                                                            \
  static void reloco_body_##suite##_##name(const ::reloco::test::context &t,                                           \
                                           const ::reloco::test::detail::row_of<decltype(table)> &row);                \
  RELOCO_DETAIL_TEST(suite, name, rounds,                                                                              \
                     ::reloco::test::detail::rows_only(::reloco::test::detail::count_rows(table),                      \
                                                       [](const ::reloco::test::output &out, std::size_t n) noexcept { \
                                                         ::reloco::test::detail::describe_row<RELOCO_TEST_PRINTER>(    \
                                                             out, table, n);                                           \
                                                       })) {                                                           \
    ::reloco::test::detail::with_row(t, table, &reloco_body_##suite##_##name);                                         \
  }                                                                                                                    \
  static void reloco_body_##suite##_##name(                                                                            \
      [[maybe_unused]] const ::reloco::test::context &t,                                                               \
      [[maybe_unused]] const ::reloco::test::detail::row_of<decltype(table)> &row)

#define RELOCO_DETAIL_TEST_TYPES(suite, name, rounds, ...)                                                             \
  template <typename T> static void reloco_body_##suite##_##name(const ::reloco::test::context &t);                    \
  RELOCO_DETAIL_TEST(suite, name, rounds,                                                                              \
                     ::reloco::test::detail::rows_only(::reloco::test::detail::count_types<__VA_ARGS__>,               \
                                                       [](const ::reloco::test::output &out, std::size_t n) noexcept { \
                                                         ::reloco::test::detail::describe_type(out, #__VA_ARGS__, n);  \
                                                       })) {                                                           \
    ::reloco::test::detail::with_type<__VA_ARGS__>(                                                                    \
        t, [&t](auto type) noexcept { reloco_body_##suite##_##name<typename decltype(type)::type>(t); });              \
  }                                                                                                                    \
  template <typename T> static void reloco_body_##suite##_##name([[maybe_unused]] const ::reloco::test::context &t)

/**
 * @def RELOCO_TEST_WITH(Fixture, suite, name)
 * @brief A test that gets `f`, a new `Fixture`, which is destroyed at its end. It is made by `Fixture::make(t)`, which
 * gives a `result`, or by a constructor with or without `t`. If that fails, the test does, and its body does not run.
 */
#define RELOCO_TEST_WITH(Fixture, suite, name) RELOCO_DETAIL_TEST_WITH(Fixture, suite, name, one)

/**
 * @def RELOCO_TEST_EVERY_FAULT_WITH(Fixture, suite, name)
 * @brief The same as a `RELOCO_TEST_EVERY_FAULT`. Nothing fails while the fixture is made, which is new in each round.
 */
#define RELOCO_TEST_EVERY_FAULT_WITH(Fixture, suite, name) RELOCO_DETAIL_TEST_WITH(Fixture, suite, name, every_fault)

/**
 * @def RELOCO_TEST_EACH(suite, name, table)
 * @brief A test for each row of a table, which is `row`. The table is an array of this file, in front of the test. If
 * the rows have a `name`, a failure prints it, otherwise the row.
 */
#define RELOCO_TEST_EACH(suite, name, table) RELOCO_DETAIL_TEST_EACH(suite, name, table, one)

/** @def RELOCO_TEST_EVERY_FAULT_EACH(suite, name, table)
 * @brief The same as a `RELOCO_TEST_EVERY_FAULT`. */
#define RELOCO_TEST_EVERY_FAULT_EACH(suite, name, table) RELOCO_DETAIL_TEST_EACH(suite, name, table, every_fault)

/**
 * @def RELOCO_TEST_TYPES(suite, name, ...)
 * @brief A test for each of these types, which is `T`.
 */
#define RELOCO_TEST_TYPES(suite, name, ...) RELOCO_DETAIL_TEST_TYPES(suite, name, one, __VA_ARGS__)

/** @def RELOCO_TEST_EVERY_FAULT_TYPES(suite, name, ...)
 * @brief The same as a `RELOCO_TEST_EVERY_FAULT`. */
#define RELOCO_TEST_EVERY_FAULT_TYPES(suite, name, ...) RELOCO_DETAIL_TEST_TYPES(suite, name, every_fault, __VA_ARGS__)
