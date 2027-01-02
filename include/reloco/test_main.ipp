// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file test_main.ipp
 * @brief The bodies of test_main.hpp: the command line of a program of tests, and its output. Included by test_main.hpp
 * only, see RELOCO_SHARED_PROVIDE_DEFINITIONS in detail/compat.hpp.
 */

#include "array.hpp"
#include "command_options.hpp"
#include "detail/system_random.hpp"
#include "instant.hpp"
#include "optional.hpp"
#include "test_junit.hpp"
#include "test_process.hpp"
#include "vector.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>

namespace reloco::test {

namespace detail {

/** @brief The options of a program of tests. */
inline constexpr array<command_option, 21> program_options{{
    {"--list", "-l", "", "Only print the names of the tests"},
    {"--only", "-o", "PATTERNS", "Run those that fit one of these, such as \"vector.*,list.grows\""},
    {"--except", "-x", "PATTERNS", "Do not run those that fit one of these"},
    {"--part", "-p", "K/N", "Run only the part K of N"},
    {"--repeat", "-r", "N", "Run all of it N times"},
    {"--shuffle", "-s", "", "Run them in a random order"},
    {"--seed", "", "N", "The order of --shuffle, and the first random input, as they were printed"},
    {"--fault", "-f", "N", "Of the tests with every fault, only the round with fault N, or from it on: N-"},
    {"--round", "", "N", "Of the tests with damaged inputs or mistakes, only round N"},
    {"--rounds", "", "N", "At most N rounds of such a test, or inputs of a random one"},
    {"--choices", "", "N,N", "Of the random tests, only the input that a failure printed in this way"},
    {"--update", "", "", "Write the expected answers of the tests over folders again"},
    {"--each-alone", "-e", "", "Run each test in a process of its own, so that a crash ends only one"},
    {"--limit", "", "SECONDS", "Such a process is ended after that time: 300"},
    {"--faults", "", "PATTERNS", "Print what tests did with the fault points that fit one of these, such as \"my::*\""},
    {"--need-faults", "", "PATTERNS", "The same, and it is a failure if one of them never failed"},
    {"--junit", "-j", "FILE", "Write a report for a CI system"},
    {"--child", "", "N", "Given to the processes that a program of tests starts: no window waits for an answer there"},
    {"--stops-at", "", "N", "Given to those of RELOCO_CHECK_STOPS"},
    {"--verbose", "-v", "", "Print the name of each test before it runs"},
    {"--help", "-h", "", "Print this text"},
}};

/** @brief Writes to the standard output. Each line leaves at once, as a test may end the program. */
inline void put_text(string_view s) noexcept {
  RELOCO_UNSAFE("fwrite reads the characters of the text, and the standard output is always there") {
    (void)std::fwrite(s.data(), 1, s.size(), stdout);
    if (s.ends_with("\n")) {
      (void)std::fflush(stdout);
    }
  }
}

/** @brief Reads `K/N` into the part that runs. False if it is none. */
inline bool take_part(string_view text, run_options &options) noexcept {
  const auto slash = text.find('/');
  if (slash == string_view::npos) {
    return false;
  }
  const auto part = text.substr(0, slash).try_parse<std::uint32_t>();
  const auto parts = text.substr(slash + 1).try_parse<std::uint32_t>();
  if (!part || !parts || *part == 0 || *part > *parts) {
    return false;
  }
  options.part = *part;
  options.parts = *parts;
  return true;
}

/** @brief Reads `7`, the fault that happens, or `7-`, for all from it on. */
inline optional<fault_range> take_fault(string_view text) noexcept {
  const bool all_after = text.ends_with("-");
  const auto first = (all_after ? text.substr(0, text.size() - 1) : text).try_parse<std::uint64_t>();
  if (!first || *first == 0) {
    return nullopt;
  }
  return fault_range{*first, all_after ? fault_range::all : 1};
}

/** @brief Reads `3,0,7`. False if it is no such list, or there is no memory for it. */
inline bool take_choices(string_view text, vector<std::uint64_t> &choices) noexcept {
  for (bool more = true; more;) {
    const std::size_t end = std::min(text.find(','), text.size());
    const auto number = text.substr(0, end).try_parse<std::uint64_t>();
    if (!number || !choices.try_push_back(*number)) {
      return false;
    }
    const string_view rest = text.substr(end);
    more = !rest.empty();
    text = more ? rest.substr(1) : rest;
  }
  return true;
}

} // namespace detail

RELOCO_API int run_program(const command_line &line, allocator_ref memory) noexcept {
  const auto put = [](string_view s) noexcept { detail::put_text(s); };
  return run_program(line, run_options(put, memory));
}

RELOCO_API int run_program(const command_line &line, const run_options &defaults) noexcept {
  run_options options = defaults;
  const auto put = options.out;
  const allocator_ref memory = options.allocator;
  constexpr int wrong_usage = 2;
  const command_options given(line, detail::program_options.as_span());
  if (const auto mistake = given.problem()) {
    const auto text = mistake->try_message(memory);
    put(text ? text->view() : string_view("wrong option"));
    put("; --help says which ones there are\n");
    return wrong_usage;
  }
  if (const auto extra = given.positional(0)) {
    put("what is ");
    put(*extra);
    put("? --only chooses tests\n");
    return wrong_usage;
  }
  if (given.has("--help")) {
    const auto text = given.try_help("[options]", "Runs the tests of this program.", memory);
    put(text ? text->view() : string_view());
    return 0;
  }

  options.only = given.value_of("--only").value_or(options.only);
  options.except = given.value_of("--except").value_or(options.except);
  options.shuffle = options.shuffle || given.has("--shuffle");
  options.update = options.update || given.has("--update");
  options.verbose = options.verbose || given.has("--verbose");
  if (const auto part = given.value_of("--part"); part && !detail::take_part(*part, options)) {
    put("--part needs two numbers such as 2/8\n");
    return wrong_usage;
  }
  if (given.has("--repeat")) {
    const auto times = given.integer_of<std::uint32_t>("--repeat");
    if (!times) {
      put("--repeat needs a number\n");
      return wrong_usage;
    }
    options.repeat = *times;
  }
  if (const auto fault = given.value_of("--fault")) {
    options.fault = detail::take_fault(*fault);
    if (!options.fault.has_value()) {
      put("--fault needs a number, such as 7 or 7-\n");
      return wrong_usage;
    }
  }
  if (given.has("--round")) {
    const auto round = given.integer_of<std::uint64_t>("--round");
    if (!round || *round == 0) {
      put("--round needs a number\n");
      return wrong_usage;
    }
    options.round = *round;
  }
  if (given.has("--child")) {
    const auto generation = given.integer_of<std::uint32_t>("--child");
    if (!generation) {
      put("--child needs a number\n");
      return wrong_usage;
    }
    detail::generation.store(*generation, std::memory_order_relaxed);
    detail::ask_nobody();
  }
  options.again.possible = RELOCO_TEST_HAS_PROCESSES != 0;
  if (given.has("--limit")) {
    const auto seconds = given.integer_of<std::uint32_t>("--limit");
    if (!seconds || *seconds == 0) {
      put("--limit needs a number of seconds\n");
      return wrong_usage;
    }
    options.again.seconds = *seconds;
  }
  if (given.has("--stops-at")) {
    const auto stop = given.integer_of<std::size_t>("--stops-at");
    if (!stop) {
      put("--stops-at needs a number\n");
      return wrong_usage;
    }
    options.again.is_child = true;
    options.again.stops_at = *stop;
  }
  if (given.has("--rounds")) {
    const auto most = given.integer_of<std::uint64_t>("--rounds");
    if (!most || *most == 0) {
      put("--rounds needs a number\n");
      return wrong_usage;
    }
    options.most_rounds = *most;
  }
  vector<std::uint64_t> choices(memory);
  if (const auto list = given.value_of("--choices")) {
    if (!detail::take_choices(*list, choices)) {
      put("--choices needs numbers with commas between them\n");
      return wrong_usage;
    }
    options.choices = span<const std::uint64_t>(choices);
  }
  if (given.has("--seed")) {
    const auto seed = given.integer_of<std::uint64_t>("--seed");
    if (!seed) {
      put("--seed needs a number\n");
      return wrong_usage;
    }
    options.seed = *seed;
  } else if (options.shuffle) {
#if defined(RELOCO_INSTANT_CLOCK_TAG)
    options.seed = instant_clock_traits<RELOCO_INSTANT_CLOCK_TAG>::now().as_nanos();
#endif
    options.seed = ::reloco::detail::mix_system_random(options.seed);
  }
  if (given.has("--list")) {
    return list(options).exit_code();
  }
  const auto alone = [&options](const test_case &test, optional<std::size_t> row, const output &out) noexcept {
    return detail::run_alone(test, row, options, out);
  };
  const bool needs_faults = given.has("--need-faults");
  const auto patterns = given.value_of(needs_faults ? string_view("--need-faults") : string_view("--faults"));
  if (patterns && given.has("--each-alone")) {
    put("with --each-alone nobody knows what the other processes reached, so there are no --faults\n");
    return wrong_usage;
  }
  run_options all = options;
  if (given.has("--each-alone")) {
    if (!options.again.possible) {
      put("this system has no processes for --each-alone\n");
      return wrong_usage;
    }
    all.instead = alone;
  }
  const auto finish = [&](int code) noexcept {
    if (!patterns) {
      return code;
    }
    const output out(options.out);
#if defined(RELOCO_ENABLE_FAULT_INJECTION)
    const fault_point_counts points = write_fault_points(out, *patterns);
    if (points.failed == 0 && points.never == 0) {
      out.text("no fault point fits --faults or --need-faults\n");
      return wrong_usage;
    }
    return code == 0 && needs_faults && points.never != 0 ? 1 : code;
#else
    out.text("this program has no fault points: it was built without RELOCO_ENABLE_FAULT_INJECTION\n");
    return wrong_usage;
#endif
  };
  const auto file = given.value_of("--junit");
  if (!file) {
    return finish(run(all).exit_code());
  }
  junit_report junit(memory);
  auto add = [&junit](const test_report &one) noexcept { junit.add(one); };
  all.report = add;
  const int code = finish(run(all).exit_code());
  if (const auto written = junit.write(*file); !written) {
    put("cannot write the report: ");
    put(error_name(written.error()));
    put("\n");
    return wrong_usage;
  }
  return code;
}

} // namespace reloco::test
