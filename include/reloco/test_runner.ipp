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
#include "instant.hpp"
#include "int_ops.hpp"
#include "random.hpp"
#include "string.hpp"
#include "sync_atomic.hpp"
#include "value_ref.hpp"
#include "vector.hpp"

namespace reloco::test {

namespace detail {

/** @brief A test, or one row of it. */
struct chosen_test {
  value_ref<const test_case> test;
  optional<std::size_t> row{};
};

/** @brief The name of a test as a user sees it, `suite.name` or `suite.name/1`, in pieces. */
inline void write_name(const output &out, const chosen_test &one) noexcept { one.test->write_name(out, one.row); }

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

/** @brief Puts the name of a test behind what is in @p name. */
inline void append_name(inline_string<256> &name, const test_case &test, optional<std::size_t> row) noexcept {
  bool complete = true;
  auto append = [&](string_view s) noexcept { complete = complete && name.try_append(s).has_value(); };
  test.write_name(output(append), row);
  RELOCO_ASSERT(complete, "the name of a test has more than 255 characters");
}

/** @brief Whether @p options want this test. A pattern for a test with rows may name all of them (`suite.name`) or one
 * (`suite.name/1`). */
inline bool is_chosen(const run_options &options, const chosen_test &one) noexcept {
  inline_string<256> name;
  append_name(name, *one.test, {});
  const std::size_t without_row = name.size();
  if (one.row.has_value()) {
    name.clear();
    append_name(name, *one.test, one.row);
  }
  const string_view full = name.view();
  const string_view all_rows = full.substr(0, without_row);
  const auto fits = [&](string_view list) noexcept { return fits_one(list, full) || fits_one(list, all_rows); };
  return (options.only.empty() || fits(options.only)) && !fits(options.except);
}

/** @brief Calls @p each for each test that is chosen, and for each row of one with rows. They are counted for the parts
 * after the patterns, so that the parts are equally large also if only some tests are chosen. A table without rows
 * gives one test without a row, which fails. */
template <typename Each> void for_each_chosen(const run_options &options, Each &&each) noexcept {
  RELOCO_ASSERT(options.part != 0 && options.part <= options.parts, "a part is a number from 1 to `parts`");
  std::size_t next_part = 1;
  auto offer = [&](const chosen_test &one) noexcept {
    if (!is_chosen(options, one)) {
      return;
    }
    if (next_part == options.part) {
      each(one);
    }
    next_part = next_part == options.parts ? 1 : next_part + 1;
  };
  for (optional<const test_case &> one = test_case::first(); one.has_value(); one = one->next()) {
    const optional<test_rows> rows = one->rows();
    if (!rows.has_value() || rows->count == 0) {
      offer(chosen_test{value_ref<const test_case>(*one)});
      continue;
    }
    for (std::size_t row = 0; row < rows->count; ++row) {
      offer(chosen_test{value_ref<const test_case>(*one), row});
    }
  }
}

/** @brief Says which tests have the name of another one, which a user could not choose. */
inline bool has_twins(const output &out) noexcept {
  bool any = false;
  for (optional<const test_case &> one = test_case::first(); one.has_value(); one = one->next()) {
    for (optional<const test_case &> other = one->next(); other.has_value(); other = other->next()) {
      if (one->name() == other->name() && one->suite() == other->suite()) {
        out.text("two tests are called ");
        one->write_name(out, {});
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
  const context &t;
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
      now->t.which().write_name(now->out, now->t.round().row);
      now->out.text("\n");
      now->t.write_round(now->out);
      now->out.text("  ");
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

/** @brief Whether @p round is the one that `--fault` and `--round` choose, and not one before it. */
inline bool is_asked_for(const test_round &round, const run_options &options) noexcept {
  const fault_range fault = options.fault.value_or(fault_range{});
  const bool same_variant = options.round.has_value()
                                ? round.variant.has_value() && std::uint64_t{*round.variant} + 1 == *options.round
                                : !round.variant.has_value();
  return same_variant && round.failing.first == fault.first && round.failing.count == fault.count;
}

/** @brief Runs a test once. The result has the number of its steps that could have failed. */
struct round_result {
  outcome end;
  std::uint64_t steps;
};
/** @param out where a failed assertion goes, which ends the program. @param report where all else goes. */
inline round_result run_round(const chosen_test &one, const run_options &options, const output &out,
                              const output &report, const test_round &wanted) noexcept {
  test_round round = wanted;
  if (round.again.is_child && !is_asked_for(round, options)) {
    round.again.stops_at.reset(); // the rounds before the one in which the other process is
  }
  if (options.verbose) {
    out.text("runs ");
    write_name(out, one);
    if (round.failing.count != 0) {
      out.text(round.failing.count == 1 ? string_view(" with fault ") : string_view(" with every fault from "));
      out.number(round.failing.first);
    }
    if (round.variant.has_value()) {
      out.text(", round ");
      out.number(std::uint64_t{*round.variant} + 1);
    }
    out.text("\n");
  }
  const context t(*one.test, report, options.allocator, round);
  {
#if !defined(RELOCO_KERNEL)
    const running_test now{t, out, ::reloco::detail::get_handler_ptr()};
    const running_guard guard(now);
#endif
    [[maybe_unused]] const auto armed = t.faults().on_this_thread();
    one.test->run(t);
  }
  t.check_memory();
  if (!t.failed()) {
    t.check_round();
  }
  return {t.failed() ? outcome::failed : t.skipped() ? outcome::skipped : outcome::passed, t.faults().steps()};
}

inline round_result run_round(const chosen_test &one, const run_options &options, const output &out,
                              const test_round &round) noexcept {
  return run_round(one, options, out, out, round);
}

/** @brief A round of @p one without anything special. */
inline test_round plain_round(const chosen_test &one, const run_options &options) noexcept {
  test_round round;
  round.seed = options.seed;
  round.row = one.row;
  round.update = options.update;
  round.again = options.again;
  return round;
}

/** @brief `FAILED suite.name`, for a failure that no check has reported. */
inline void begin_failure(const output &out, const chosen_test &one) noexcept {
  out.text("FAILED ");
  write_name(out, one);
  out.text("\n  ");
}

/** @brief Calls @p fails with the numbers from 0 to @p count, until it says yes. If these are more than `most_rounds`,
 * with some of them that are drawn, and it says so. Gives whether one failed. */
template <typename Fails>
bool any_round_fails(const chosen_test &one, const run_options &options, const output &out, std::uint64_t count,
                     Fails &&fails) noexcept {
  if (count <= options.most_rounds) {
    for (std::uint64_t n = 0; n < count; ++n) {
      if (fails(n)) {
        return true;
      }
    }
    return false;
  }
  write_name(out, one);
  out.text(": only ");
  out.number(options.most_rounds);
  out.text(" of ");
  out.number(count);
  out.text(" rounds, chosen with the seed ");
  out.number(options.seed);
  out.text("\n");
  xoshiro256ss rng(options.seed);
  for (std::uint64_t n = 0; n < options.most_rounds; ++n) {
    if (fails(uniform_below(rng, count))) {
      return true;
    }
  }
  return false;
}

/**
 * @brief Runs a `RELOCO_TEST_EVERY_FAULT`, until a round fails.
 *
 * The first round has no fault and counts the steps that could have one. Then there are two rounds for each step: in
 * one only this step fails, as when memory is short for a moment, and in the other all from it on, as when a disk is
 * gone. Some mistakes show only in one of them. Round `2 * (n - 1)` is the first kind for step n, and the next one the
 * second.
 */
inline outcome run_every_fault(const chosen_test &one, const run_options &options, const output &out) noexcept {
  const round_result calm = run_round(one, options, out, plain_round(one, options));
  if (calm.end != outcome::passed) {
    return calm.end;
  }
  if (calm.steps == 0) {
    begin_failure(out, one);
    out.text("nothing in it can fail: does it use t.allocator() or t.faults()?\n");
    return outcome::failed;
  }
  const auto fails_with = [&](fault_range failing) noexcept {
    test_round round = plain_round(one, options);
    round.failing = failing;
    round.steps = calm.steps;
    return run_round(one, options, out, round).end == outcome::failed;
  };
  if (options.fault.has_value()) {
    return fails_with(*options.fault) ? outcome::failed : outcome::passed;
  }
  const auto fails = [&](std::uint64_t n) noexcept {
    return fails_with(fault_range{n / 2 + 1, n % 2 == 0 ? 1 : fault_range::all});
  };
  const std::uint64_t rounds = saturating_mul(calm.steps, std::uint64_t{2});
  return any_round_fails(one, options, out, rounds, fails) ? outcome::failed : outcome::passed;
}

/** @brief Runs a round that has to fail and keeps what it says. */
struct RELOCO_OWNER captured_round {
  captured_round(const chosen_test &one, const run_options &options, const output &out,
                 const test_round &round) noexcept
      : said(options.allocator) {
    auto keep = [this](string_view s) noexcept { complete = said.try_append(s).has_value() && complete; };
    end = run_round(one, options, out, output(keep), round).end;
  }
  string said;
  bool complete{true}; ///< There was memory for all of it.
  outcome end{outcome::passed};
};

/** @brief Runs a `RELOCO_TEST_MUST_FAIL`: a failure if it passes, or fails and says something else. */
inline outcome run_must_fail(const chosen_test &one, const run_options &options, const output &out) noexcept {
  test_round round = plain_round(one, options);
  round.update = false; // it would make the failure go away
  const captured_round got(one, options, out, round);
  if (got.end == outcome::skipped) {
    out.text(got.said.view());
    return outcome::skipped;
  }
  const string_view wanted = one.test->says();
  if (got.end == outcome::failed && got.said.view().contains(wanted)) {
    return outcome::passed;
  }
  begin_failure(out, one);
  if (got.end == outcome::passed) {
    out.text("it passed, but it has to fail\n");
    return outcome::failed;
  }
  out.text(got.complete ? string_view("it does not say ")
                        : string_view("not enough memory for all it said; missing is "));
  out.quoted(wanted);
  out.text(" but:\n");
  string_view rest = got.said.view();
  while (!rest.empty()) {
    out.text("    ");
    out.text(::reloco::detail::take_line(rest));
  }
  return outcome::failed;
}

/**
 * @brief Runs a test with variants: first without one, which has to succeed, then with each. These have to succeed too,
 * or, for a `RELOCO_TEST_NOTICES`, to fail: each variant is a mistake then, and the test has to see it.
 */
inline outcome run_variants(const chosen_test &one, const run_options &options, const output &out) noexcept {
  const optional<test_rows> variants = one.test->variants();
  const round_result calm = run_round(one, options, out, plain_round(one, options));
  if (calm.end != outcome::passed) {
    return calm.end;
  }
  if (!variants.has_value() || variants->count == 0) {
    begin_failure(out, one);
    out.text("there are no variants of it\n");
    return outcome::failed;
  }
  const bool has_to_fail = one.test->rounds() == test_rounds::notices;
  const auto fails = [&](std::uint64_t n) noexcept {
    test_round round = plain_round(one, options);
    round.variant = static_cast<std::size_t>(n);
    if (!has_to_fail) {
      return run_round(one, options, out, round).end == outcome::failed;
    }
    const captured_round got(one, options, out, round);
    if (got.end == outcome::failed) {
      return false;
    }
    begin_failure(out, one);
    out.text("it does not notice ");
    variants->describe(out, static_cast<std::size_t>(n));
    out.text(got.end == outcome::skipped ? string_view(", whose place was never reached\n") : string_view("\n"));
    return true;
  };
  if (options.round.has_value()) {
    if (*options.round == 0 || *options.round > variants->count) {
      begin_failure(out, one);
      out.text("it has only ");
      out.number(static_cast<std::uint64_t>(variants->count));
      out.text(" rounds\n");
      return outcome::failed;
    }
    return fails(*options.round - 1) ? outcome::failed : outcome::passed;
  }
  return any_round_fails(one, options, out, std::uint64_t{variants->count}, fails) ? outcome::failed : outcome::passed;
}

/** @brief Runs a test in all its rounds. */
inline outcome run_rounds(const chosen_test &one, const run_options &options, const output &out) noexcept {
  switch (one.test->rounds()) {
  case test_rounds::one:
    break;
  case test_rounds::every_fault:
    return run_every_fault(one, options, out);
  case test_rounds::variants:
  case test_rounds::notices:
    return run_variants(one, options, out);
  case test_rounds::must_fail:
    return run_must_fail(one, options, out);
  }
  return run_round(one, options, out, plain_round(one, options)).end;
}

/** @brief The time now, for how long a test takes. */
inline std::uint64_t now_in_millis() noexcept {
#if defined(RELOCO_INSTANT_CLOCK_TAG)
  return instant_clock_traits<RELOCO_INSTANT_CLOCK_TAG>::now().as_nanos() / 1'000'000;
#else
  return 0;
#endif
}

/** @brief Runs a test, in this process or as `instead` does it, and tells `report` of it. */
inline outcome run_and_report(const chosen_test &one, const run_options &options, const output &out) noexcept {
  const auto run_it = [&](const output &to) noexcept {
    return options.instead.has_value() ? (*options.instead)(*one.test, one.row, to) : run_rounds(one, options, to);
  };
  if (!options.report.has_value()) {
    return run_it(out);
  }
  string said(options.allocator);
  bool complete = true;
  auto both = [&](string_view s) noexcept {
    out.text(s);
    complete = said.try_append(s).has_value() && complete;
  };
  const std::uint64_t begin = now_in_millis();
  const outcome end = run_it(output(both));
  const std::uint64_t millis = now_in_millis() - begin;
  (*options.report)(test_report{*one.test, one.row, end,
                                complete ? said.view() : string_view("there was no memory for what it said"), millis});
  return end;
}

/** @brief Runs one test and counts how it ended. */
inline void run_one(const chosen_test &one, const run_options &options, const output &out, summary &sum) noexcept {
  if (one.test->rows().has_value() && !one.row.has_value()) {
    begin_failure(out, one);
    out.text("its table has no rows, so it tests nothing\n");
    ++sum.failed;
    return;
  }
  const outcome end = run_and_report(one, options, out);
  switch (end) {
  case outcome::passed:
    ++sum.passed;
    break;
  case outcome::failed:
    ++sum.failed;
    break;
  case outcome::skipped:
    ++sum.skipped;
    break;
  }
}

/** @brief Runs the chosen tests in an order of their own. False without memory for the list. */
inline bool run_shuffled(const run_options &options, xoshiro256ss &rng, const output &out, summary &sum) noexcept {
  vector<chosen_test> order(options.allocator);
  bool complete = true;
  for_each_chosen(
      options, [&](const chosen_test &one) noexcept { complete = complete && order.try_push_back(one).has_value(); });
  if (!complete) {
    return false;
  }
  shuffle(span<chosen_test>(order), rng);
  for (const chosen_test &one : order) {
    run_one(one, options, out, sum);
  }
  return true;
}

} // namespace detail

RELOCO_API summary list(const run_options &options) noexcept {
  const output out(options.out);
  summary sum;
  sum.broken = detail::has_twins(out);
  detail::for_each_chosen(options, [&](const detail::chosen_test &one) noexcept {
    detail::write_name(out, one);
    const optional<test_rows> rows = one.test->rows();
    if (options.verbose && rows.has_value() && one.row.has_value()) {
      out.text("  # ");
      rows->describe(out, *one.row);
    }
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
      detail::for_each_chosen(
          options, [&](const detail::chosen_test &one) noexcept { detail::run_one(one, options, out, sum); });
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

namespace detail {

#if defined(RELOCO_ENABLE_FAULT_INJECTION)

/** @brief Whether @p a comes before @p b: by the file, the line and then the name. */
inline bool is_before(const fault_site &a, const fault_site &b) noexcept {
  const string_view file(a.file);
  const string_view other_file(b.file);
  if (file != other_file) {
    return file < other_file;
  }
  return a.line != b.line ? a.line < b.line : string_view(a.tag) < string_view(b.tag);
}

/** @brief All records of one place together, as a template has one for each of its instances. */
struct fault_counts {
  fault_site site;
  std::uint64_t reached{0};
  std::uint64_t failed{0};
};

/** @brief The next place behind @p before in the order of `is_before`: needs no memory, as a sorted list would. */
inline optional<fault_counts> next_fault_point(const optional<fault_counts> &before, string_view patterns) noexcept {
  optional<fault_counts> best;
  for (auto at = fault_record::first(); at.has_value(); at = at->next()) {
    const fault_site &site = at->site();
    if (!fits_one(patterns, site.tag) || (before.has_value() && !is_before(before->site, site))) {
      continue;
    }
    if (!best.has_value() || is_before(site, best->site)) {
      best = fault_counts{site};
    }
    if (!is_before(best->site, site)) { // the same place
      best->reached += at->reached();
      best->failed += at->failed();
    }
  }
  return best;
}

/** @brief Prints those that failed, or those that did not. Gives their number. */
inline std::size_t write_points(const output &out, string_view patterns, bool which_failed) noexcept {
  std::size_t count = 0;
  for (auto one = next_fault_point(nullopt, patterns); one.has_value(); one = next_fault_point(one, patterns)) {
    if ((one->failed != 0) != which_failed) {
      continue;
    }
    if (++count == 1) {
      out.text(which_failed ? string_view("fault points that failed in a test:\n")
                            : string_view("fault points that never failed:\n"));
    }
    write_place(out, place{one->site.file, one->site.line, {}});
    out.text(one->site.tag);
    if (one->reached == 0) {
      out.text(", never reached\n");
      continue;
    }
    out.text(", reached ");
    out.number(one->reached);
    if (which_failed) {
      out.text(", failed ");
      out.number(one->failed);
    }
    out.text("\n");
  }
  return count;
}

#endif

} // namespace detail

RELOCO_API fault_point_counts write_fault_points([[maybe_unused]] const output &out,
                                                 [[maybe_unused]] string_view patterns) noexcept {
#if defined(RELOCO_ENABLE_FAULT_INJECTION)
  fault_point_counts counts;
  counts.failed = detail::write_points(out, patterns, true);
  counts.never = detail::write_points(out, patterns, false);
  return counts;
#else
  return {};
#endif
}

} // namespace reloco::test
