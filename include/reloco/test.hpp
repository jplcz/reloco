// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file test.hpp
 * @brief Unit tests: what a test is, and the checks in it. Runs them: `test_runner.hpp`, and `test_main.hpp` for a
 * program with a command line.
 *
 * @code
 * #include <reloco/test.hpp>
 *
 * RELOCO_TEST(vector, keeps_its_elements) {
 *   reloco::vector<int> v(t.allocator());          // what is not freed at the end is a failure
 *   RELOCO_REQUIRE_OK(v.try_push_back(7));          // ends the test if it fails, and says which error it was
 *   RELOCO_CHECK_EQ(v.size(), 1);                   // goes on
 *   RELOCO_CHECK_EQ(v[0], 7, "after one of", 1);    // what comes behind the two is printed with a failure
 * }
 * @endcode
 *
 * - `t` is the `test::context` of the test that runs. A function that helps takes a `const reloco::test::context &t`
 *   and uses the same macros. Threads may share it, if they end before the test does.
 * - A *check* goes on after a failure and gives a `bool`. A *requirement* ends the function with `return`, so the
 *   function has to return nothing. A test that returns a `result<void>` is `RELOCO_TEST_RESULT`.
 * - Integers are compared by their value, whatever their types: `-1` is not `4294967295U`. Texts are compared as
 *   texts, also literals and `const char *`.
 * - No exceptions, no RTTI, no memory but what the test asks for.
 */

#include "allocator.hpp"
#include "call_location.hpp"
#include "detail/compat.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "function_ref.hpp"
#include "guarded_mutex.hpp"
#include "lifetime.hpp"
#include "measured_allocator.hpp"
#include "optional.hpp"
#include "scope_guard.hpp"
#include "send_sync.hpp"
#include "spin_lock.hpp"
#include "string_view.hpp"
#include "sync_atomic.hpp"
#include "test_fault_plan.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <type_traits>
#include <utility>

namespace reloco::property {
class source;
} // namespace reloco::property

namespace reloco::test {

/** @brief Where the text of a failure goes: a function that takes pieces of text, and how values become text. */
class RELOCO_POINTER output {
public:
  explicit output(function_ref<void(string_view)> to RELOCO_LIFETIMEBOUND) noexcept : to_(to) {}

  /** @brief As it is. */
  void text(string_view s) const noexcept { to_(s); }
  /** @brief In quotes, with `\n`, `\x07` and the like for what cannot be seen. */
  RELOCO_EXPORT RELOCO_API void quoted(string_view s) const noexcept;
  RELOCO_EXPORT RELOCO_API void number(std::uint64_t value) const noexcept;
  RELOCO_EXPORT RELOCO_API void number(std::int64_t value) const noexcept;
  /** @brief `0x1f`, with at least @p digits digits. */
  RELOCO_EXPORT RELOCO_API void hex(std::uint64_t value, std::size_t digits = 1) const noexcept;

private:
  function_ref<void(string_view)> to_;
};

/**
 * @brief How a type of your own is printed when a check fails. Specialise it with
 * `static void write(const reloco::test::output &out, const T &value) noexcept`.
 */
template <typename T, typename = void> struct show;

/** @brief Something that writes one value. */
using writer = function_ref<void(const output &)>;

namespace detail {

template <typename T, typename = void> inline constexpr bool has_show = false;
template <typename T>
inline constexpr bool
    has_show<T, std::void_t<decltype(show<T>::write(std::declval<const output &>(), std::declval<const T &>()))>> =
        true;

template <typename T, typename = void> inline constexpr bool is_result = false;
template <typename T>
inline constexpr bool is_result<
    T, std::void_t<decltype(std::declval<const T &>().has_value()), decltype(std::declval<const T &>().error())>> =
    true;

template <typename T, typename = void> inline constexpr bool is_optional = false;
template <typename T>
inline constexpr bool
    is_optional<T, std::void_t<decltype(std::declval<const T &>().has_value()), decltype(*std::declval<const T &>())>> =
        !is_result<T>;

template <typename T, typename = void> inline constexpr bool is_range = false;
template <typename T>
inline constexpr bool
    is_range<T, std::void_t<decltype(std::begin(std::declval<const T &>()) != std::end(std::declval<const T &>()))>> =
        true;

/** @brief What is compared and printed as a text. `nullptr` is none, though a `string_view` can be made of it. */
template <typename T>
inline constexpr bool is_text =
    std::is_convertible_v<const T &, string_view> && !std::is_same_v<std::remove_cv_t<T>, std::nullptr_t>;

/** @brief Integers that are numbers: no `bool`, and none that does not fit into 64 bits. */
template <typename T>
inline constexpr bool is_number =
    std::is_integral_v<T> && !std::is_same_v<std::remove_cv_t<T>, bool> && sizeof(T) <= sizeof(std::uint64_t);

/** @brief The text of a value with is_text. */
template <typename T> [[nodiscard]] string_view as_text(const T &value RELOCO_LIFETIMEBOUND) noexcept {
  RELOCO_UNSAFE("a `const char *` in a check is a text that ends with a zero") { return string_view(value); }
}

/** @brief Whether @p a is less than @p b, as numbers. */
template <typename A, typename B> [[nodiscard]] constexpr bool number_less(A a, B b) noexcept {
  if constexpr (std::is_signed_v<A> && std::is_signed_v<B>) {
    return static_cast<std::int64_t>(a) < static_cast<std::int64_t>(b);
  } else if constexpr (std::is_signed_v<A>) {
    return a < 0 || static_cast<std::uint64_t>(a) < static_cast<std::uint64_t>(b);
  } else if constexpr (std::is_signed_v<B>) {
    return b >= 0 && static_cast<std::uint64_t>(a) < static_cast<std::uint64_t>(b);
  } else {
    return static_cast<std::uint64_t>(a) < static_cast<std::uint64_t>(b);
  }
}

template <typename A, typename B, typename = void> inline constexpr bool has_equal = false;
template <typename A, typename B>
inline constexpr bool has_equal<A, B, std::void_t<decltype(std::declval<const A &>() == std::declval<const B &>())>> =
    true;

/** @brief Whether the two are the same: numbers by value, texts by their characters, ranges without an `==` by their
 * elements, all else by `==`. */
template <typename A, typename B> [[nodiscard]] constexpr bool same(const A &a, const B &b) noexcept {
  if constexpr (is_number<A> && is_number<B>) {
    return !number_less(a, b) && !number_less(b, a);
  } else if constexpr (is_text<A> && is_text<B>) {
    return as_text(a) == as_text(b);
  } else if constexpr (!has_equal<A, B> && is_range<A> && is_range<B>) {
    auto i = std::begin(a);
    auto k = std::begin(b);
    for (; i != std::end(a) && k != std::end(b); ++i, ++k) {
      if (!same(*i, *k)) {
        return false;
      }
    }
    return !(i != std::end(a)) && !(k != std::end(b));
  } else {
    return static_cast<bool>(a == b);
  }
}
template <typename A, typename B> [[nodiscard]] constexpr bool less(const A &a, const B &b) noexcept {
  if constexpr (is_number<A> && is_number<B>) {
    return number_less(a, b);
  } else if constexpr (is_text<A> && is_text<B>) {
    return as_text(a) < as_text(b);
  } else {
    return static_cast<bool>(a < b);
  }
}

} // namespace detail

/** @brief The comparisons of the checks. */
namespace op {
struct equal {
  static constexpr string_view sign{" == "};
  template <typename A, typename B> [[nodiscard]] static constexpr bool holds(const A &a, const B &b) noexcept {
    return detail::same(a, b);
  }
};
struct not_equal {
  static constexpr string_view sign{" != "};
  template <typename A, typename B> [[nodiscard]] static constexpr bool holds(const A &a, const B &b) noexcept {
    return !detail::same(a, b);
  }
};
struct less {
  static constexpr string_view sign{" < "};
  template <typename A, typename B> [[nodiscard]] static constexpr bool holds(const A &a, const B &b) noexcept {
    return detail::less(a, b);
  }
};
struct less_equal {
  static constexpr string_view sign{" <= "};
  template <typename A, typename B> [[nodiscard]] static constexpr bool holds(const A &a, const B &b) noexcept {
    return !detail::less(b, a);
  }
};
struct greater {
  static constexpr string_view sign{" > "};
  template <typename A, typename B> [[nodiscard]] static constexpr bool holds(const A &a, const B &b) noexcept {
    return detail::less(b, a);
  }
};
struct greater_equal {
  static constexpr string_view sign{" >= "};
  template <typename A, typename B> [[nodiscard]] static constexpr bool holds(const A &a, const B &b) noexcept {
    return !detail::less(a, b);
  }
};
} // namespace op

namespace detail {
/** @brief A character in single quotes. */
RELOCO_EXPORT RELOCO_API void write_character(const output &out, char value) noexcept;
} // namespace detail

/**
 * @brief Prints values: numbers, `bool`, texts, enums as numbers, `error` by name, pointers, optionals, results, pairs,
 * ranges of these, and what has a `show`. Anything else is only named by its size, never by its bytes: those between
 * its members have no value.
 *
 * What is inside of an optional, a result, a pair or a range is printed by `Self`, which is derived from this. So a
 * printer that knows more types gives what it does not know to this one, and still prints a range of those it knows:
 *
 * @code
 * struct my_printer : reloco::test::basic_printer<my_printer> {
 *   template <typename T> static void print(const reloco::test::output &out, const T &value) noexcept {
 *     if constexpr (knows<T>) { ... } else { basic_printer<my_printer>::print(out, value); }
 *   }
 * };
 * @endcode
 */
template <typename Self> struct basic_printer {
  /** @brief So many elements of a range are printed. */
  static constexpr std::size_t most_elements = 32;

  template <typename T> static void print(const output &out, const T &value) noexcept {
    using plain = std::remove_cv_t<T>;
    if constexpr (detail::has_show<plain>) {
      show<plain>::write(out, value);
    } else if constexpr (std::is_same_v<plain, bool>) {
      out.text(value ? string_view("true") : string_view("false"));
    } else if constexpr (std::is_same_v<plain, std::nullptr_t>) {
      out.text("nullptr");
    } else if constexpr (std::is_same_v<plain, error>) {
      out.text("error::");
      out.text(error_name(value));
    } else if constexpr (std::is_same_v<plain, std::byte>) {
      out.hex(std::to_integer<std::uint8_t>(value), 2);
    } else if constexpr (std::is_same_v<plain, char>) {
      detail::write_character(out, value);
    } else if constexpr (detail::is_number<plain>) {
      if constexpr (std::is_signed_v<plain>) {
        out.number(static_cast<std::int64_t>(value));
      } else {
        out.number(static_cast<std::uint64_t>(value));
      }
    } else if constexpr (std::is_enum_v<plain>) {
      Self::print(out, static_cast<std::underlying_type_t<plain>>(value));
    } else if constexpr (detail::is_text<plain>) {
      out.quoted(detail::as_text(value));
    } else if constexpr (std::is_pointer_v<plain> && !std::is_function_v<std::remove_pointer_t<plain>>) {
      print_address(out, value);
    } else if constexpr (detail::is_result<plain>) {
      if (!value.has_value()) {
        out.text("failed: ");
        Self::print(out, value.error());
      } else if constexpr (std::is_void_v<typename plain::value_type>) {
        out.text("ok");
      } else {
        Self::print(out, *value);
      }
    } else if constexpr (detail::is_optional<plain>) {
      if (value.has_value()) {
        Self::print(out, *value);
      } else {
        out.text("nothing");
      }
    } else if constexpr (detail::is_range<plain>) {
      print_range(out, value);
    } else if constexpr (std::is_arithmetic_v<plain>) {
      print_bits(out, value);
    } else {
      out.text("(");
      out.number(static_cast<std::uint64_t>(sizeof(plain)));
      out.text(" bytes)");
    }
  }
  template <typename A, typename B> static void print(const output &out, const std::pair<A, B> &value) noexcept {
    out.text("(");
    Self::print(out, value.first);
    out.text(", ");
    Self::print(out, value.second);
    out.text(")");
  }

private:
  static void print_address(const output &out, const void *value) noexcept {
    if (value == nullptr) {
      out.text("nullptr");
    } else {
      RELOCO_UNSAFE("only the number is printed") { out.hex(reinterpret_cast<std::uintptr_t>(value)); }
    }
  }
  template <typename R> static void print_range(const output &out, const R &range) noexcept {
    std::size_t n = 0;
    out.text("[");
    for (const auto &element : range) {
      if (n == most_elements) {
        out.text(", ...");
        break;
      }
      out.text(n == 0 ? string_view() : string_view(", "));
      Self::print(out, element);
      ++n;
    }
    out.text("]");
  }
  // What is left are floats, which nothing here calculates with, and integers of 128 bits.
  template <typename F> static void print_bits(const output &out, const F &value) noexcept {
    if constexpr (sizeof(F) <= sizeof(std::uint64_t)) {
      std::uint64_t bits = 0;
      RELOCO_UNSAFE("the bytes of a float, which has none without a value, into a number that is not smaller") {
        if constexpr (sizeof(F) == sizeof(std::uint32_t)) {
          std::uint32_t half = 0;
          std::memcpy(&half, &value, sizeof(half));
          bits = half;
        } else {
          std::memcpy(&bits, &value, sizeof(value));
        }
      }
      out.text("the number with the bits ");
      out.hex(bits, sizeof(F) * 2);
    } else {
      out.text("a number with more than 64 bits");
    }
  }
};

/**
 * @brief How the checks print values, unless a file chooses another one: another library does that for its own checks
 * by defining `RELOCO_TEST_PRINTER` as such a type. The checks are templates of it, so two files of a program may print
 * the same type in two ways.
 */
struct plain_printer : basic_printer<plain_printer> {};

/** @brief Where a check stands, and what it says there. */
struct RELOCO_POINTER place {
  const char *RELOCO_STATIC_STR file;
  int line;
  string_view said; ///< The arguments of the check, as they are in the source.
};

class context;

/** @brief How often a test runs. */
enum class test_rounds : std::uint8_t {
  one,
  every_fault, ///< Once more for each step that can fail, see test_faults.hpp.
  variants,    ///< Once more for each variant, see `RELOCO_TEST_DAMAGED`.
  notices,     ///< The same, and it has to fail with each.
  must_fail,   ///< Once, and it has to fail.
  random,      ///< With many random inputs, see test_random.hpp.
};

/** @brief A test that runs once for each row of a table, or each type of a list; each of these is a test of its own,
 * with the name `suite.name/1` and so on. See test_cases.hpp. */
struct test_rows {
  std::size_t count;
  void (*describe)(const output &out, std::size_t row) noexcept; ///< Writes what the row is, which counts from 0.
};

/** @brief How many inputs a random test gets, and whether something fails with them, too. */
struct random_plan {
  // NOLINTNEXTLINE(google-explicit-constructor): a number in the macro is one
  constexpr random_plan(std::uint32_t inputs, bool faults = false) noexcept : runs(inputs), with_faults(faults) {}
  std::uint32_t runs;
  bool with_faults; ///< With most inputs, a step that can fail does.
};

/** @brief What a test with random inputs is made of. */
struct random_test {
  random_plan plan;
  void (*body)(const context &t, property::source &any) noexcept;
};

/** @brief What only some tests have. */
struct test_extras {
  optional<test_rows> rows{};
  optional<test_rows> variants{};          ///< In the same way, but these are rounds of one test.
  const char *RELOCO_STATIC_STR says = ""; ///< What a test that has to fail must print.
  optional<random_test> random{};
};

/** @brief A test: its name, its place, and its function. Exists for the whole program, and puts itself into a list. */
class test_case {
public:
  using function = void (*)(const context &t) noexcept;

  RELOCO_EXPORT RELOCO_API test_case(const char *RELOCO_STATIC_STR suite, const char *RELOCO_STATIC_STR name,
                                     const char *RELOCO_STATIC_STR file, int line, function run,
                                     test_rounds rounds = test_rounds::one, const test_extras &extras = {}) noexcept;
  test_case(const test_case &) = delete;
  test_case &operator=(const test_case &) = delete;

  [[nodiscard]] string_view suite() const noexcept RELOCO_LIFETIMEBOUND { return suite_; }
  [[nodiscard]] string_view name() const noexcept RELOCO_LIFETIMEBOUND { return name_; }
  [[nodiscard]] string_view file() const noexcept RELOCO_LIFETIMEBOUND { return file_; }
  [[nodiscard]] int line() const noexcept { return line_; }
  [[nodiscard]] test_rounds rounds() const noexcept { return rounds_; }
  [[nodiscard]] optional<test_rows> rows() const noexcept { return extras_.rows; }
  [[nodiscard]] optional<test_rows> variants() const noexcept { return extras_.variants; }
  [[nodiscard]] optional<random_test> random() const noexcept { return extras_.random; }
  [[nodiscard]] string_view says() const noexcept RELOCO_LIFETIMEBOUND { return extras_.says; }
  void run(const context &t) const noexcept { run_(t); }
  /** @brief Writes `suite.name`, and `/1` for the row 0. */
  RELOCO_EXPORT RELOCO_API void write_name(const output &out, optional<std::size_t> row) const noexcept;

  /** @brief The first test of the program: they are in the order of their files and lines. */
  [[nodiscard]] RELOCO_EXPORT RELOCO_API static optional<const test_case &> first() noexcept;
  [[nodiscard]] optional<const test_case &> next() const noexcept { return next_; }

private:
  struct all_of_them;
  RELOCO_UNSAFE("nobody changes the list after the constructors of the tests")
  [[nodiscard]] RELOCO_API static all_of_them *all() noexcept;
  [[nodiscard]] RELOCO_API bool is_before(const test_case &other) const noexcept;

  string_view suite_;
  string_view name_;
  string_view file_;
  int line_;
  function run_;
  test_rounds rounds_;
  test_extras extras_;
  optional<test_case &> next_;
};

/** @brief What a program of tests needs to start itself again, see test_process.hpp. */
struct child_plan {
  bool possible{false};             ///< Its command line is that of test_main.hpp.
  std::uint32_t seconds{300};       ///< So long may such a process run.
  bool is_child{false};             ///< This is a process for a `RELOCO_CHECK_STOPS`.
  optional<std::size_t> stops_at{}; ///< For this one of them, from 0 on; none in the rounds before it.
};

/** @brief One of the rounds of a test. */
struct test_round {
  fault_range failing{};           ///< None in the first one.
  std::uint64_t steps{0};          ///< How many there were in the first one.
  std::uint64_t seed{0};           ///< For what comes by chance.
  optional<std::size_t> variant{}; ///< Of a test with variants, from 0 on; none in the first round.
  optional<std::size_t> row{};     ///< Of a test with rows, from 0 on.
  bool drawn{false};               ///< Its input was drawn with `seed`, and is not one that was given.
  bool update{false};              ///< Files with expected answers are written again, see test_files.hpp.
  child_plan again{};
};

/** @brief The test that runs: its checks and its memory. Threads may share it. */
class RELOCO_POINTER context {
public:
  context(const test_case &which RELOCO_LIFETIMEBOUND, output out RELOCO_LIFETIMEBOUND,
          allocator_ref below RELOCO_LIFETIMEBOUND, const test_round &round = {},
          optional<output> shows RELOCO_LIFETIMEBOUND = {}) noexcept
      : which_(which), round_(round), out_(out), shows_(shows), below_(below), plan_(round.failing),
        faulty_(plan_, below), memory_("test", faulty_.ref()) {}
  context(const context &) = delete;
  context &operator=(const context &) = delete;

  /** @brief Memory for the test. What is still in use at its end is a failure. */
  [[nodiscard]] allocator_ref allocator() const noexcept RELOCO_LIFETIMEBOUND { return memory_.ref(); }
  /** @brief The one below it, for what prepares a test: it is not counted, and no fault of the plan is in it. */
  [[nodiscard]] allocator_ref calm_allocator() const noexcept RELOCO_LIFETIMEBOUND { return below_; }
  [[nodiscard]] memory_stats memory() const noexcept { return memory_.stats(); }
  /** @brief What can fail asks it, as `step("write of my_disk")`. In `RELOCO_TEST_EVERY_FAULT` another step fails in
   * each round. */
  [[nodiscard]] const fault_plan &faults() const noexcept RELOCO_LIFETIMEBOUND { return plan_; }
  [[nodiscard]] const test_round &round() const noexcept RELOCO_LIFETIMEBOUND { return round_; }
  [[nodiscard]] const test_case &which() const noexcept RELOCO_LIFETIMEBOUND { return which_; }

  [[nodiscard]] std::uint32_t failures() const noexcept { return failures_.load(std::memory_order_acquire); }
  [[nodiscard]] bool failed() const noexcept { return failures() != 0; }
  [[nodiscard]] bool skipped() const noexcept { return skipped_.load(std::memory_order_acquire); }
  /** @brief Says that the test cannot run here. It should return then. */
  RELOCO_EXPORT RELOCO_API void skip(string_view why) const noexcept;

  // The rest is what the macros call.

  /** @brief Lets @p what write a line on what the test does. Only some rounds are told, see `RELOCO_SHOW`. */
  RELOCO_EXPORT RELOCO_API void tell(writer what) const noexcept;
  /** @brief The same for a value, with its name in @p where. */
  template <typename Printer, typename T, typename... Notes>
  void show_value(place where, const T &value, const Notes &...notes) const noexcept {
    const auto text = [&](const output &out) noexcept {
      Printer::print(out, value);
      (write_note<Printer>(out, notes), ...);
    };
    tell_value(where, text);
  }

  /** @brief The number of this `RELOCO_CHECK_STOPS` in the round. */
  [[nodiscard]] std::size_t next_stop() const noexcept { return stops_.fetch_add(1, std::memory_order_relaxed); }
  /** @brief A failure of the expression in @p where: @p what comes behind it, and then what @p why writes. */
  void fail_with(place where, string_view what, writer why) const noexcept {
    const auto nothing = [](const output &) noexcept {};
    report_one(where, what, why, nothing);
  }
  /** @brief Says that a check could not be done here. That is no failure. */
  RELOCO_EXPORT RELOCO_API void not_checked(place where, string_view why) const noexcept;

  template <typename Printer, typename Op, typename A, typename B, typename... Notes>
  bool compare(place where, const A &a, const B &b, const Notes &...notes) const noexcept {
    if (Op::holds(a, b))
      RELOCO_LIKELY { return true; }
    const auto left = [&a](const output &out) noexcept { Printer::print(out, a); };
    const auto right = [&b](const output &out) noexcept { Printer::print(out, b); };
    const auto more = [&](const output &out) noexcept { (write_note<Printer>(out, notes), ...); };
    if constexpr (std::is_same_v<Op, op::equal> && detail::is_text<A> && detail::is_text<B>) {
      report_texts(where, detail::as_text(a), detail::as_text(b), more);
    } else {
      report_two(where, Op::sign, left, right, more);
    }
    return false;
  }
  template <typename Printer, typename T, typename... Notes>
  bool check(place where, const T &value, const Notes &...notes) const noexcept {
    if constexpr (detail::is_result<T>) {
      return ok<Printer>(where, value, notes...);
    } else {
      if (static_cast<bool>(value))
        RELOCO_LIKELY { return true; }
      const auto more = [&](const output &out) noexcept { (write_note<Printer>(out, notes), ...); };
      const auto nothing = [](const output &) noexcept {};
      report_one(where, " is false", nothing, more);
      return false;
    }
  }
  /** @brief Whether @p r, a result or an optional, has a value. */
  template <typename Printer, typename R, typename... Notes>
  bool ok(place where, const R &r, const Notes &...notes) const noexcept {
    if (r.has_value())
      RELOCO_LIKELY { return true; }
    const auto more = [&](const output &out) noexcept { (write_note<Printer>(out, notes), ...); };
    if constexpr (detail::is_result<R>) {
      const auto why = [&r](const output &out) noexcept { Printer::print(out, r.error()); };
      report_one(where, " failed: ", why, more);
    } else {
      const auto nothing = [](const output &) noexcept {};
      report_one(where, " is empty", nothing, more);
    }
    return false;
  }
  /** @brief Whether @p r failed with @p wanted, and not otherwise. */
  template <typename Printer, typename R, typename E, typename... Notes>
  bool fails_with(place where, const R &r, const E &wanted, const Notes &...notes) const noexcept {
    if (!r.has_value() && r.error() == wanted)
      RELOCO_LIKELY { return true; }
    const auto left = [&r](const output &out) noexcept {
      if (r.has_value()) {
        out.text("no error");
      } else {
        Printer::print(out, r.error());
      }
    };
    const auto right = [&wanted](const output &out) noexcept { Printer::print(out, wanted); };
    const auto more = [&](const output &out) noexcept { (write_note<Printer>(out, notes), ...); };
    report_two(where, " fails with ", left, right, more);
    return false;
  }
  /** @brief Whether two ranges have the same elements in the same order. */
  template <typename Printer, typename A, typename B, typename... Notes>
  bool same_range(place where, const A &a, const B &b, const Notes &...notes) const noexcept {
    const auto more = [&](const output &out) noexcept { (write_note<Printer>(out, notes), ...); };
    auto i = std::begin(a);
    auto k = std::begin(b);
    std::uint64_t n = 0;
    for (; i != std::end(a) && k != std::end(b); ++i, ++k, ++n) {
      RELOCO_UNSAFE("neither iterator is at its end, and both ranges are there while they are compared") {
        const auto &x = *i;
        const auto &y = *k;
        if (!detail::same(x, y)) {
          const auto left = [&x](const output &out) noexcept { Printer::print(out, x); };
          const auto right = [&y](const output &out) noexcept { Printer::print(out, y); };
          report_element(where, n, left, right, more);
          return false;
        }
      }
    }
    const bool a_ends = !(i != std::end(a));
    const bool b_ends = !(k != std::end(b));
    if (a_ends && b_ends)
      RELOCO_LIKELY { return true; }
    const auto left = [&](const output &out) noexcept { write_rest<Printer>(out, i, a_ends); };
    const auto right = [&](const output &out) noexcept { write_rest<Printer>(out, k, b_ends); };
    report_element(where, n, left, right, more);
    return false;
  }
  /** @brief A failure without a comparison. */
  template <typename Printer, typename... Notes> void fail(place where, const Notes &...notes) const noexcept {
    const auto nothing = [](const output &) noexcept {};
    const auto more = [&](const output &out) noexcept { (write_note<Printer>(out, notes), ...); };
    where.said = string_view();
    report_one(where, "failed", nothing, more);
  }
  /** @brief Like `ok`, but it is no failure if a fault of the plan has happened. Gives whether @p r has a value. */
  template <typename Printer, typename R, typename... Notes>
  bool ok_or_fault(place where, const R &r, const Notes &...notes) const noexcept {
    return r.has_value() || (!plan_.happened() && ok<Printer>(where, r, notes...));
  }
  /** @brief A failure if a fault has happened. */
  template <typename Printer, typename... Notes> void no_fault(place where, const Notes &...notes) const noexcept {
    if (plan_.happened()) {
      const auto nothing = [](const output &) noexcept {};
      const auto more = [&](const output &out) noexcept { (write_note<Printer>(out, notes), ...); };
      where.said = string_view();
      report_one(where, "nobody noticed the fault", nothing, more);
    }
  }
  /** @brief The end of a `RELOCO_TEST_RESULT`. */
  template <typename Printer, typename R> void finish(place where, const R &r) const noexcept {
    (void)ok<Printer>(where, r);
  }
  /** @brief The end of a `RELOCO_INJECT` whose fault point, named by @p where, let nothing fail. */
  RELOCO_EXPORT RELOCO_API void never_happened(place where) const noexcept;
  /** @brief The end of a round of `RELOCO_TEST_EVERY_FAULT`: a failure if the step was not reached that had to fail. */
  RELOCO_EXPORT RELOCO_API void check_round() const noexcept;
  /** @brief Writes which row it is, and which step failed, as `  with fault 7 of 23 (--fault 7): memory,
   * error::allocation_failed`; nothing if there is neither. */
  RELOCO_EXPORT RELOCO_API void write_round(const output &out) const noexcept;
  /** @brief The end of each test: a failure if memory is left. */
  RELOCO_EXPORT RELOCO_API void check_memory() const noexcept;

private:
  template <typename Printer, typename T> static void write_note(const output &out, const T &note) noexcept {
    out.text(" ");
    if constexpr (detail::is_text<T>) {
      out.text(detail::as_text(note));
    } else {
      Printer::print(out, note);
    }
  }
  template <typename Printer, typename I> static void write_rest(const output &out, const I &at, bool ends) noexcept {
    if (ends) {
      out.text("the end");
    } else {
      RELOCO_UNSAFE("the iterator is not at the end of its range") { Printer::print(out, *at); }
    }
  }

  RELOCO_EXPORT RELOCO_API RELOCO_COLD void report_one(place where, string_view what, writer why,
                                                       writer notes) const noexcept;
  RELOCO_EXPORT RELOCO_API RELOCO_COLD void report_two(place where, string_view sign, writer left, writer right,
                                                       writer notes) const noexcept;
  RELOCO_EXPORT RELOCO_API RELOCO_COLD void report_texts(place where, string_view left, string_view right,
                                                         writer notes) const noexcept;
  RELOCO_EXPORT RELOCO_API RELOCO_COLD void report_element(place where, std::uint64_t index, writer left, writer right,
                                                           writer notes) const noexcept;
  RELOCO_EXPORT RELOCO_API void tell_value(place where, writer value) const noexcept;
  RELOCO_API void begin_report(const output &out) const noexcept;
  [[nodiscard]] RELOCO_API bool write_difference(const output &out, string_view left, string_view right) const noexcept;

  const test_case &which_;
  test_round round_;
  guarded_mutex<output, spin_lock> out_; ///< Locked while a failure is printed, so that it stays in one piece.
  optional<output> shows_;               ///< Used only under the lock of `out_`.
  allocator_ref below_;
  fault_plan plan_;
  faulty_memory faulty_;
  measured_allocator memory_;
  mutable sync_atomic<std::uint32_t> failures_{0};
  mutable sync_atomic<bool> skipped_{false};
  mutable sync_atomic<std::size_t> stops_{0};
};

namespace detail {
/** @brief Takes the value out of a result or an optional that has one. */
template <typename R> [[nodiscard]] auto take_value(R &&r) noexcept {
  if constexpr (is_result<std::remove_cv_t<std::remove_reference_t<R>>>) {
    return ::reloco::detail::try_unwrap(std::forward<R>(r));
  } else {
    return *std::forward<R>(r);
  }
}
} // namespace detail

} // namespace reloco::test

namespace reloco {
/** @brief Threads of a test share its context. */
template <>
struct RELOCO_UNSAFE("counters are atomic and the output is behind a lock; run_options takes only a Send writer")
    is_sync<test::context> : std::true_type {};
} // namespace reloco

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "test.ipp"
#endif

/** @brief How the checks of this file print values. Another library may define it again. */
#if !defined(RELOCO_TEST_PRINTER)
#define RELOCO_TEST_PRINTER ::reloco::test::plain_printer
#endif

/** @brief A test that runs in some rounds, and for the rows that are given behind them. */
#define RELOCO_DETAIL_TEST(suite, name, ...)                                                                           \
  static void reloco_test_##suite##_##name(const ::reloco::test::context &t) noexcept;                                 \
  static ::reloco::test::test_case reloco_case_##suite##_##name(                                                       \
      #suite, #name, __FILE__, __LINE__, &reloco_test_##suite##_##name, ::reloco::test::test_rounds::__VA_ARGS__);     \
  static void reloco_test_##suite##_##name([[maybe_unused]] const ::reloco::test::context &t) noexcept

/** @def RELOCO_TEST(suite, name)
 * @brief A test, whose body follows. Both are names as for variables. */
#define RELOCO_TEST(suite, name) RELOCO_DETAIL_TEST(suite, name, one)

/** @def RELOCO_TEST_RESULT(suite, name)
 * @brief A test that returns a `reloco::result<void>`: `RELOCO_ASSIGN_OR_RETURN` and the like work in it, and an error
 * that it returns is a failure. At its end stands `return {};`. */
#define RELOCO_TEST_RESULT(suite, name)                                                                                \
  static ::reloco::result<void> reloco_body_##suite##_##name(const ::reloco::test::context &t) noexcept;               \
  RELOCO_TEST(suite, name) {                                                                                           \
    t.finish<RELOCO_TEST_PRINTER>({__FILE__, __LINE__, "the test"}, reloco_body_##suite##_##name(t));                  \
  }                                                                                                                    \
  static ::reloco::result<void> reloco_body_##suite##_##name([[maybe_unused]] const ::reloco::test::context &t) noexcept

/** @brief Each check takes its arguments and then, if you like, what is printed with a failure. It gives a `bool`. */
#define RELOCO_CHECK(...) t.check<RELOCO_TEST_PRINTER>({__FILE__, __LINE__, #__VA_ARGS__}, __VA_ARGS__)
#define RELOCO_CHECK_EQ(...)                                                                                           \
  t.compare<RELOCO_TEST_PRINTER, ::reloco::test::op::equal>({__FILE__, __LINE__, #__VA_ARGS__}, __VA_ARGS__)
#define RELOCO_CHECK_NE(...)                                                                                           \
  t.compare<RELOCO_TEST_PRINTER, ::reloco::test::op::not_equal>({__FILE__, __LINE__, #__VA_ARGS__}, __VA_ARGS__)
#define RELOCO_CHECK_LT(...)                                                                                           \
  t.compare<RELOCO_TEST_PRINTER, ::reloco::test::op::less>({__FILE__, __LINE__, #__VA_ARGS__}, __VA_ARGS__)
#define RELOCO_CHECK_LE(...)                                                                                           \
  t.compare<RELOCO_TEST_PRINTER, ::reloco::test::op::less_equal>({__FILE__, __LINE__, #__VA_ARGS__}, __VA_ARGS__)
#define RELOCO_CHECK_GT(...)                                                                                           \
  t.compare<RELOCO_TEST_PRINTER, ::reloco::test::op::greater>({__FILE__, __LINE__, #__VA_ARGS__}, __VA_ARGS__)
#define RELOCO_CHECK_GE(...)                                                                                           \
  t.compare<RELOCO_TEST_PRINTER, ::reloco::test::op::greater_equal>({__FILE__, __LINE__, #__VA_ARGS__}, __VA_ARGS__)
/** @brief A result or an optional has a value. */
#define RELOCO_CHECK_OK(...) t.ok<RELOCO_TEST_PRINTER>({__FILE__, __LINE__, #__VA_ARGS__}, __VA_ARGS__)
/** @brief `RELOCO_CHECK_ERROR(parse(text), reloco::error::bad_message)`: this error, and no other. */
#define RELOCO_CHECK_ERROR(...) t.fails_with<RELOCO_TEST_PRINTER>({__FILE__, __LINE__, #__VA_ARGS__}, __VA_ARGS__)
/** @brief Two ranges have the same elements. Says the first place where they differ. */
#define RELOCO_CHECK_RANGE_EQ(...) t.same_range<RELOCO_TEST_PRINTER>({__FILE__, __LINE__, #__VA_ARGS__}, __VA_ARGS__)

/** @def RELOCO_SHOW(value, ...)
 * @brief Prints `value = 7`, and the rest behind it, for the smallest input that fails in a random test
 * (test_random.hpp), and always with `--verbose`. Otherwise it does nothing: it is no check. */
#define RELOCO_SHOW(...) t.show_value<RELOCO_TEST_PRINTER>({__FILE__, __LINE__, #__VA_ARGS__}, __VA_ARGS__)

/** @brief As the checks, and end the function if they fail. */
#define RELOCO_DETAIL_REQUIRE(...)                                                                                     \
  do {                                                                                                                 \
    if (!(__VA_ARGS__)) {                                                                                              \
      return;                                                                                                          \
    }                                                                                                                  \
  } while (0)
#define RELOCO_REQUIRE(...)                                                                                            \
  RELOCO_DETAIL_REQUIRE(t.check<RELOCO_TEST_PRINTER>({__FILE__, __LINE__, #__VA_ARGS__}, __VA_ARGS__))
#define RELOCO_REQUIRE_EQ(...)                                                                                         \
  RELOCO_DETAIL_REQUIRE(                                                                                               \
      t.compare<RELOCO_TEST_PRINTER, ::reloco::test::op::equal>({__FILE__, __LINE__, #__VA_ARGS__}, __VA_ARGS__))
#define RELOCO_REQUIRE_NE(...)                                                                                         \
  RELOCO_DETAIL_REQUIRE(                                                                                               \
      t.compare<RELOCO_TEST_PRINTER, ::reloco::test::op::not_equal>({__FILE__, __LINE__, #__VA_ARGS__}, __VA_ARGS__))
#define RELOCO_REQUIRE_LT(...)                                                                                         \
  RELOCO_DETAIL_REQUIRE(                                                                                               \
      t.compare<RELOCO_TEST_PRINTER, ::reloco::test::op::less>({__FILE__, __LINE__, #__VA_ARGS__}, __VA_ARGS__))
#define RELOCO_REQUIRE_LE(...)                                                                                         \
  RELOCO_DETAIL_REQUIRE(                                                                                               \
      t.compare<RELOCO_TEST_PRINTER, ::reloco::test::op::less_equal>({__FILE__, __LINE__, #__VA_ARGS__}, __VA_ARGS__))
#define RELOCO_REQUIRE_GT(...)                                                                                         \
  RELOCO_DETAIL_REQUIRE(                                                                                               \
      t.compare<RELOCO_TEST_PRINTER, ::reloco::test::op::greater>({__FILE__, __LINE__, #__VA_ARGS__}, __VA_ARGS__))
#define RELOCO_REQUIRE_GE(...)                                                                                         \
  RELOCO_DETAIL_REQUIRE(t.compare<RELOCO_TEST_PRINTER, ::reloco::test::op::greater_equal>(                             \
      {__FILE__, __LINE__, #__VA_ARGS__}, __VA_ARGS__))
#define RELOCO_REQUIRE_OK(...)                                                                                         \
  RELOCO_DETAIL_REQUIRE(t.ok<RELOCO_TEST_PRINTER>({__FILE__, __LINE__, #__VA_ARGS__}, __VA_ARGS__))
#define RELOCO_REQUIRE_ERROR(...)                                                                                      \
  RELOCO_DETAIL_REQUIRE(t.fails_with<RELOCO_TEST_PRINTER>({__FILE__, __LINE__, #__VA_ARGS__}, __VA_ARGS__))

/** @def RELOCO_REQUIRE_VALUE(lhs, ...)
 * @brief `RELOCO_REQUIRE_VALUE(auto v, try_make())`: takes the value out of a result or an optional, or ends the
 * function with a failure. */
#define RELOCO_REQUIRE_VALUE(lhs, ...)                                                                                 \
  auto RELOCO_CONCAT(reloco_value_, __LINE__) = (__VA_ARGS__);                                                         \
  if (!t.ok<RELOCO_TEST_PRINTER>({__FILE__, __LINE__, #__VA_ARGS__}, RELOCO_CONCAT(reloco_value_, __LINE__))) {        \
    return;                                                                                                            \
  }                                                                                                                    \
  lhs = ::reloco::test::detail::take_value(std::move(RELOCO_CONCAT(reloco_value_, __LINE__)))

/** @brief A failure, with what is given printed, and the end of the function. */
#define RELOCO_FAIL(...)                                                                                               \
  do {                                                                                                                 \
    t.fail<RELOCO_TEST_PRINTER>({__FILE__, __LINE__, {}}, __VA_ARGS__);                                                \
    return;                                                                                                            \
  } while (0)
