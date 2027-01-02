// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file test_negative.hpp
 * @brief Tests of what has to be refused, and of tests themselves.
 *
 * @code
 * constexpr reloco::array<reloco::test::rejected, 2> broken{{
 *     {"a = ", reloco::error::bad_message, reloco::test::at(1, 5)},
 *     {"a = 1\na = 2", reloco::error::already_exists, reloco::test::at(2, 1)},
 * }};
 * RELOCO_TEST_REJECTS(toml, refuses, broken) {                 // each row has to fail with this error, at this place
 *   reloco::toml_location where;
 *   const auto doc = reloco::toml_document::parse(row.text, t.allocator(), where);
 *   return {doc, reloco::test::at(where.line, where.column)};
 * }
 *
 * RELOCO_TEST_DAMAGED(toml, survives, good_text, cut | flip_bits) {   // many damaged copies of one good input
 *   const auto doc = reloco::toml_document::parse(input, t.allocator());
 *   return doc;                                                // refused or not, but no crash, and no lost memory
 * }
 * @endcode
 *
 * `RELOCO_TEST_MUST_FAIL` and `RELOCO_TEST_NOTICES` show that a check or a test sees what it is there for. See
 * docs/testing.md.
 */

#pragma once

#include "detail/compat.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "fault_injection.hpp"
#include "function_ref.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string_view.hpp"
#include "test.hpp"
#include "test_cases.hpp"
#include "vector.hpp"

#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>

namespace reloco::test {

// ---- what has to be refused ----

/** @brief A place in a text. */
struct text_place {
  std::uint64_t line;
  std::uint64_t column;
  friend constexpr bool operator==(const text_place &a, const text_place &b) noexcept {
    return a.line == b.line && a.column == b.column;
  }
};
[[nodiscard]] constexpr text_place at(std::uint64_t line, std::uint64_t column) noexcept { return {line, column}; }

template <> struct show<text_place> {
  static void write(const output &out, const text_place &value) noexcept {
    out.text("line ");
    out.number(value.line);
    out.text(", column ");
    out.number(value.column);
  }
};

/** @brief A row of a table for `RELOCO_TEST_REJECTS`. A type of your own works too, with a member `why`, and with a
 * `where` if the place is checked. */
struct RELOCO_POINTER rejected {
  string_view text;
  error why;
  optional<text_place> where{}; ///< Not checked without one.
};

template <> struct show<rejected> {
  static void write(const output &out, const rejected &value) noexcept { out.quoted(value.text); }
};

/** @brief What the body of `RELOCO_TEST_REJECTS` and `RELOCO_TEST_DAMAGED` returns: the error of a `result`, or none.
 * It is made from any `result`, which is not kept. */
struct refusal {
  template <typename R, typename = std::enable_if_t<detail::is_result<R>>>
  refusal(const R &result) noexcept : why(error_of(result)) {} // `return doc;`
  /** @brief Also says where. */
  template <typename R, typename = std::enable_if_t<detail::is_result<R>>>
  refusal(const R &result, text_place place) noexcept : why(error_of(result)), where(place) {}

  optional<error> why;
  optional<text_place> where{};

private:
  template <typename R> static optional<error> error_of(const R &result) noexcept {
    return result.has_value() ? optional<error>() : optional<error>(result.error());
  }
};

namespace detail {
template <typename T, typename = void> inline constexpr bool has_where = false;
template <typename T> inline constexpr bool has_where<T, std::void_t<decltype(std::declval<const T &>().where)>> = true;
} // namespace detail

// ---- damage ----

/** @brief In which ways an input is damaged: see `damages`. */
struct damage_kinds {
  std::uint32_t bits;
  friend constexpr damage_kinds operator|(damage_kinds a, damage_kinds b) noexcept { return {a.bits | b.bits}; }
  [[nodiscard]] constexpr bool has(damage_kinds other) const noexcept { return (bits & other.bits) != 0; }
};

/** @brief What `RELOCO_TEST_DAMAGED` takes. */
namespace damages {
/** @brief The input ends after each of its bytes, also before the first. */
inline constexpr damage_kinds cut{1};
/** @brief One bit is turned, each of them once. */
inline constexpr damage_kinds flip_bits{2};
/** @brief 1, 2, 4 or 8 bytes at each place become a number at the edge: 0, 1, all bits, the largest with a sign, and
 * the smallest, in both byte orders. */
inline constexpr damage_kinds edges{4};
/** @brief Two parts beside each other change places: 1, 2, 4, ... bytes. */
inline constexpr damage_kinds swap_parts{8};
inline constexpr damage_kinds all = cut | flip_bits | edges | swap_parts;
/** @brief Every change has to be refused, as in a format with a checksum. */
inline constexpr damage_kinds must_notice{16};
} // namespace damages

namespace detail {

/** @brief How many damaged inputs are made from one of @p size bytes. */
[[nodiscard]] RELOCO_EXPORT RELOCO_API std::size_t count_damages(std::size_t size, damage_kinds kinds) noexcept;
/** @brief Puts damage @p n into @p input, a copy of the good one, and gives how much of it is left. */
RELOCO_EXPORT RELOCO_API std::size_t do_damage(span<std::byte> input, damage_kinds kinds, std::size_t n) noexcept;
/** @brief Says what damage @p n is. */
RELOCO_EXPORT RELOCO_API void describe_damage(const output &out, std::size_t size, damage_kinds kinds,
                                              std::size_t n) noexcept;

/** @brief What the body gets: a text if the good input is one, otherwise bytes. */
template <typename Good>
using input_of = std::conditional_t<is_text<std::remove_cv_t<Good>>, string_view, span<const std::byte>>;

template <typename Good>
[[nodiscard]] span<const std::byte> good_bytes(const Good &good RELOCO_LIFETIMEBOUND) noexcept {
  if constexpr (is_text<Good>) {
    return as_text(good).as_bytes();
  } else {
    return good.as_span().as_bytes();
  }
}
template <typename Good>
[[nodiscard]] input_of<Good> as_input(span<const std::byte> bytes RELOCO_LIFETIMEBOUND) noexcept {
  if constexpr (std::is_same_v<input_of<Good>, string_view>) {
    return string_view::from_bytes(bytes);
  } else {
    return bytes;
  }
}

/** @brief Puts @p bytes into @p to, in a block without a byte more. */
inline result<void> make_exact(vector<std::byte> &to, span<const std::byte> bytes) noexcept {
  RELOCO_RETURN_IF_ERROR(to.try_assign(bytes));
  return to.capacity() == to.size() ? result<void>() : to.shrink_to_fit();
}

/** @brief One round of a `RELOCO_TEST_DAMAGED`: makes the input in a block that has just its size, so that
 * AddressSanitizer sees who reads behind it, and looks at what @p body says. */
RELOCO_EXPORT RELOCO_API void with_damage(const context &t, place where, span<const std::byte> good, damage_kinds kinds,
                                          function_ref<refusal(span<const std::byte>)> body) noexcept;

/** @brief Compares what was said about a row with the table. */
template <typename Printer, typename Row>
void check_refusal(const context &t, place where, const refusal &got, const Row &row) noexcept {
  const result<void> as_result = got.why.has_value() ? result<void>(unexpected(*got.why)) : result<void>();
  where.said = "this row, what the table says";
  if (!t.fails_with<Printer>(where, as_result, row.why)) {
    return;
  }
  if constexpr (has_where<Row>) {
    const optional<text_place> wanted = row.where;
    if (wanted.has_value()) {
      where.said = "its place, that of the table";
      t.compare<Printer, op::equal>(where, got.where, wanted);
    }
  }
}

// ---- tests of tests ----

/** @brief Lets `RELOCO_PLANTED(Tag)` be true on this thread as long as it lives. If nobody has asked until then, the
 * round counts as skipped: the test never came to the place of the mistake. */
template <typename Tag> class RELOCO_POINTER planted_mistake {
public:
  explicit planted_mistake(const context &t RELOCO_LIFETIMEBOUND) noexcept : ask_{t, {}}, armed_(ask_) {}
  ~planted_mistake() {
    if (!ask_.reached.load(std::memory_order_acquire)) {
      ask_.t.skip("the place of the mistake was not reached");
    }
  }
  planted_mistake(const planted_mistake &) = delete;
  planted_mistake &operator=(const planted_mistake &) = delete;

private:
  struct RELOCO_POINTER says_yes {
    const context &t;
    mutable sync_atomic<bool> reached;
    void operator()(bool &planted) const noexcept {
      planted = true;
      reached.store(true, std::memory_order_release);
    }
  };
  says_yes ask_;
  fault_injector<Tag, bool> armed_;
};

/** @brief Calls @p body with the mistake of this round, or with none in the first. */
template <typename... Tags> void with_mistake(const context &t, void (*body)(const context &)) noexcept {
  if (!t.round().variant.has_value()) {
    body(t);
    return;
  }
  const std::size_t wanted = *t.round().variant;
  std::size_t n = 0;
  auto offer = [&](auto tag) noexcept {
    if (n == wanted) {
      const planted_mistake<typename decltype(tag)::type> armed(t);
      body(t);
    }
    ++n;
  };
  (offer(type_row<Tags>{}), ...);
}

[[nodiscard]] inline test_extras variants_only(std::size_t count,
                                               void (*describe)(const output &out, std::size_t n) noexcept) noexcept {
  test_extras extras;
  extras.variants = test_rows{count, describe};
  return extras;
}
[[nodiscard]] inline test_extras says_only(const char *RELOCO_STATIC_STR text) noexcept {
  test_extras extras;
  extras.says = text;
  return extras;
}

} // namespace detail

} // namespace reloco::test

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "test_negative.ipp"
#endif

/**
 * @def RELOCO_TEST_REJECTS(suite, name, table)
 * @brief A test for each row of a table of `reloco::test::rejected`. Its body returns a `result`, for `row.text`, or a
 * result and a place: `return {doc, reloco::test::at(line, column)};`. This has to be the error of the row, and its
 * place, if it has one. What is accepted is a failure, and so is another error.
 */
#define RELOCO_TEST_REJECTS(suite, name, table)                                                                        \
  static ::reloco::test::refusal reloco_refusal_##suite##_##name(                                                      \
      const ::reloco::test::context &t, const ::reloco::test::detail::row_of<decltype(table)> &row);                   \
  RELOCO_TEST_EACH(suite, name, table) {                                                                               \
    ::reloco::test::detail::check_refusal<RELOCO_TEST_PRINTER>(t, {__FILE__, __LINE__, {}},                            \
                                                               reloco_refusal_##suite##_##name(t, row), row);          \
  }                                                                                                                    \
  static ::reloco::test::refusal reloco_refusal_##suite##_##name(                                                      \
      [[maybe_unused]] const ::reloco::test::context &t,                                                               \
      [[maybe_unused]] const ::reloco::test::detail::row_of<decltype(table)> &row)

/**
 * @def RELOCO_TEST_DAMAGED(suite, name, good, kinds)
 * @brief A test that gets `input`: first a copy of @p good, which it has to accept, then many damaged ones. Its body
 * returns the `result` for it. A damaged one may be refused or not, unless the kinds have `must_notice`, but what the
 * test checks has to hold, and no memory may be lost.
 *
 * @param good a text, or an array of bytes, of this file.
 * @param kinds `cut | flip_bits | edges | swap_parts`, or `all`; and `must_notice`.
 */
#define RELOCO_TEST_DAMAGED(suite, name, good, ...)                                                                    \
  static ::reloco::test::refusal reloco_body_##suite##_##name(const ::reloco::test::context &t,                        \
                                                              ::reloco::test::detail::input_of<decltype(good)> input); \
  static ::reloco::test::damage_kinds reloco_kinds_##suite##_##name() noexcept {                                       \
    using namespace ::reloco::test::damages;                                                                           \
    return __VA_ARGS__;                                                                                                \
  }                                                                                                                    \
  RELOCO_DETAIL_TEST(suite, name, variants,                                                                            \
                     ::reloco::test::detail::variants_only(                                                            \
                         ::reloco::test::detail::count_damages(::reloco::test::detail::good_bytes(good).size(),        \
                                                               reloco_kinds_##suite##_##name()),                       \
                         [](const ::reloco::test::output &out, std::size_t n) noexcept {                               \
                           ::reloco::test::detail::describe_damage(out,                                                \
                                                                   ::reloco::test::detail::good_bytes(good).size(),    \
                                                                   reloco_kinds_##suite##_##name(), n);                \
                         })) {                                                                                         \
    const auto reloco_body = [&t](::reloco::span<const std::byte> bytes) noexcept {                                    \
      return reloco_body_##suite##_##name(t, ::reloco::test::detail::as_input<decltype(good)>(bytes));                 \
    };                                                                                                                 \
    ::reloco::test::detail::with_damage(t, {__FILE__, __LINE__, {}}, ::reloco::test::detail::good_bytes(good),         \
                                        reloco_kinds_##suite##_##name(), reloco_body);                                 \
  }                                                                                                                    \
  static ::reloco::test::refusal reloco_body_##suite##_##name(                                                         \
      [[maybe_unused]] const ::reloco::test::context &t,                                                               \
      [[maybe_unused]] ::reloco::test::detail::input_of<decltype(good)> input)

/**
 * @def RELOCO_TEST_MUST_FAIL(suite, name, text)
 * @brief A test that passes only if a check in it fails, and what is printed has @p text in it. For functions that
 * check something, and call the checks themselves.
 */
#define RELOCO_TEST_MUST_FAIL(suite, name, text)                                                                       \
  RELOCO_DETAIL_TEST(suite, name, must_fail, ::reloco::test::detail::says_only(text))

/**
 * @def RELOCO_TEST_NOTICES(suite, name, ...)
 * @brief A test that runs once as it is, and then once with each of these mistakes planted: `RELOCO_PLANTED(Tag)` in
 * the tested code is true. With each it has to fail, or it would not see this mistake. Without
 * `RELOCO_ENABLE_FAULT_INJECTION` it only runs once.
 */
#if defined(RELOCO_ENABLE_FAULT_INJECTION)
#define RELOCO_TEST_NOTICES(suite, name, ...)                                                                          \
  static void reloco_body_##suite##_##name(const ::reloco::test::context &t);                                          \
  RELOCO_DETAIL_TEST(                                                                                                  \
      suite, name, notices,                                                                                            \
      ::reloco::test::detail::variants_only(::reloco::test::detail::count_types<__VA_ARGS__>,                          \
                                            [](const ::reloco::test::output &out, std::size_t n) noexcept {            \
                                              ::reloco::test::detail::write_part(out, #__VA_ARGS__, n);                \
                                            })) {                                                                      \
    ::reloco::test::detail::with_mistake<__VA_ARGS__>(t, &reloco_body_##suite##_##name);                               \
  }                                                                                                                    \
  static void reloco_body_##suite##_##name([[maybe_unused]] const ::reloco::test::context &t)
#else
#define RELOCO_TEST_NOTICES(suite, name, ...) RELOCO_TEST(suite, name)
#endif
