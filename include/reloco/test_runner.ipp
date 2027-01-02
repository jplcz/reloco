// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file test_runner.ipp
 * @brief The bodies of test_runner.hpp: which tests run and in which order, and the text around them. Included by
 * test_runner.hpp only, see RELOCO_SHARED_PROVIDE_DEFINITIONS in detail/compat.hpp.
 */

#include "detail/assert.hpp"
#include "glob.hpp"
#include "inline_string.hpp"
#include "random.hpp"
#include "sync_atomic.hpp"
#include "value_ref.hpp"
#include "vector.hpp"

namespace reloco::test {

namespace detail {

/** @brief The name of a test as a user sees it, `suite.name`, in pieces. */
inline void write_name(const output &out, const test_case &one) noexcept {
  out.text(one.suite());
  out.text(".");
  out.text(one.name());
}

/** @brief Whether @p name fits one of the patterns in @p list, which have commas between them. */
inline bool fits_one(string_view list, string_view name) noexcept {
  while (!list.empty()) {
    const first_argument pattern(list);
    if (glob_match(pattern.text, name)) {
      return true;
    }
    list = pattern.rest;
  }
  return false;
}

/** @brief Calls @p each for each test that is chosen. They are counted for the parts after the patterns, so that the
 * parts are equally large also if only some tests are chosen. */
template <typename Each> void for_each_chosen(const run_options &options, Each &&each) noexcept {
  RELOCO_ASSERT(options.part != 0 && options.part <= options.parts, "a part is a number from 1 to `parts`");
  std::size_t next_part = 1;
  for (optional<const test_case &> one = test_case::first(); one.has_value(); one = one->next()) {
    inline_string<256> name;
    const bool complete = name.try_append(one->suite()).has_value() && name.try_append(".").has_value() &&
                          name.try_append(one->name()).has_value();
    RELOCO_ASSERT(complete, "the name of a test has more than 255 characters");
    if ((!options.only.empty() && !fits_one(options.only, name.view())) || fits_one(options.except, name.view())) {
      continue;
    }
    if (next_part == options.part) {
      each(*one);
    }
    next_part = next_part == options.parts ? 1 : next_part + 1;
  }
}

/** @brief Says which tests have the name of another one, which a user could not choose. */
inline bool has_twins(const output &out) noexcept {
  bool any = false;
  for (optional<const test_case &> one = test_case::first(); one.has_value(); one = one->next()) {
    for (optional<const test_case &> other = one->next(); other.has_value(); other = other->next()) {
      if (one->name() == other->name() && one->suite() == other->suite()) {
        out.text("two tests are called ");
        write_name(out, *one);
        out.text(": ");
        out.text(one->file());
        out.text(" and ");
        out.text(other->file());
        out.text("\n");
        any = true;
      }
    }
  }
  return any;
}

#if !defined(RELOCO_KERNEL)
/** @brief The test that runs, for an assertion that fails in it. */
struct RELOCO_POINTER running_test {
  const test_case &which;
  const output &out;
  assert_handler_t below; ///< The handler that was there before; it is called, too.
};
/** @brief Null between two tests. */
RELOCO_API sync_atomic<const running_test *> &running_slot() noexcept {
  static sync_atomic<const running_test *> slot{nullptr};
  return slot;
}

/** @brief Says in which test an assertion failed. The program ends behind it, so it says all it knows, and takes no
 * lock: this thread may have it already. */
RELOCO_API void failed_in_test(const char *expression, const char *file, int line, const char *message) {
  RELOCO_UNSAFE("the slot is null or points to the object in run_one(), which waits for the test that failed here; the "
                "texts are those of the macro, which end with a zero") {
    const running_test *const now = running_slot().load(std::memory_order_acquire);
    if (now != nullptr) {
      now->out.text("FAILED ");
      write_name(now->out, now->which);
      now->out.text("\n  ");
      now->out.text(file);
      now->out.text(":");
      now->out.number(static_cast<std::int64_t>(line));
      now->out.text(": assertion failed: ");
      now->out.text(expression);
      now->out.text("\n    note: ");
      now->out.text(message);
      now->out.text("\n");
      now->below(expression, file, line, message);
    }
  }
}

/** @brief Puts a test into the slot, and the handler in place, as long as it lives. */
class RELOCO_POINTER running_guard {
public:
  explicit running_guard(const running_test &now RELOCO_LIFETIMEBOUND) noexcept : now_(now) {
    RELOCO_UNSAFE("the destructor takes it out again, and `now` outlives this") {
      running_slot().store(&now, std::memory_order_release);
    }
    set_assert_handler(&failed_in_test);
  }
  ~running_guard() {
    set_assert_handler(now_.below);
    running_slot().store(nullptr, std::memory_order_release);
  }
  running_guard(const running_guard &) = delete;
  running_guard &operator=(const running_guard &) = delete;

private:
  const running_test &now_;
};
#endif

/** @brief Runs one test and counts how it ended. */
inline void run_one(const test_case &one, const run_options &options, const output &out, summary &sum) noexcept {
  if (options.verbose) {
    out.text("runs ");
    write_name(out, one);
    out.text("\n");
  }
  const context t(one, out, options.allocator);
  {
#if !defined(RELOCO_KERNEL)
    const running_test now{one, out, ::reloco::detail::get_handler_ptr()};
    const running_guard guard(now);
#endif
    one.run(t);
  }
  t.check_memory();
  if (t.failed()) {
    ++sum.failed;
  } else if (t.skipped()) {
    ++sum.skipped;
  } else {
    ++sum.passed;
  }
}

/** @brief Runs the chosen tests in an order of their own. False without memory for the list. */
inline bool run_shuffled(const run_options &options, xoshiro256ss &rng, const output &out, summary &sum) noexcept {
  vector<value_ref<const test_case>> order(options.allocator);
  bool complete = true;
  for_each_chosen(options, [&](const test_case &one) noexcept {
    complete = complete && order.try_push_back(value_ref<const test_case>(one)).has_value();
  });
  if (!complete) {
    return false;
  }
  shuffle(span<value_ref<const test_case>>(order), rng);
  for (const value_ref<const test_case> &one : order) {
    run_one(*one, options, out, sum);
  }
  return true;
}

} // namespace detail

RELOCO_API summary list(const run_options &options) noexcept {
  const output out(options.out);
  summary sum;
  sum.broken = detail::has_twins(out);
  detail::for_each_chosen(options, [&](const test_case &one) noexcept {
    detail::write_name(out, one);
    out.text("\n");
    ++sum.passed;
  });
  return sum;
}

RELOCO_API summary run(const run_options &options) noexcept {
  const output out(options.out);
  summary sum;
  // To look for twins needs time for each pair, and who chooses a few runs the program again and again.
  sum.broken = options.only.empty() && detail::has_twins(out);
  xoshiro256ss rng = xoshiro256ss(options.seed);
  if (options.shuffle) {
    out.text("shuffled with the seed ");
    out.number(options.seed);
    out.text("\n");
  }
  for (std::uint32_t round = 0; round < options.repeat; ++round) {
    if (!options.shuffle) {
      detail::for_each_chosen(options, [&](const test_case &one) noexcept { detail::run_one(one, options, out, sum); });
    } else if (!detail::run_shuffled(options, rng, out, sum)) {
      out.text("no memory for the list of tests\n");
      sum.broken = true;
      break;
    }
  }
  out.text("reloco-test: ");
  out.number(std::uint64_t{sum.passed});
  out.text(" passed, ");
  out.number(std::uint64_t{sum.failed});
  out.text(" failed, ");
  out.number(std::uint64_t{sum.skipped});
  out.text(" skipped\n");
  return sum;
}

} // namespace reloco::test
