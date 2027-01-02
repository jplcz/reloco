// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file test.ipp
 * @brief The bodies of test.hpp that are no templates: how values become text, the list of all tests, and the text of a
 * failure. Included by test.hpp only, see RELOCO_SHARED_PROVIDE_DEFINITIONS in detail/compat.hpp.
 */

#include "array.hpp"
#include "text_diff.hpp"
#include "vector.hpp"

namespace reloco::test {

// ---- text ----

RELOCO_API void output::hex(std::uint64_t value, std::size_t digits) const noexcept {
  array<char, 16> room{};
  std::size_t begin = room.size();
  while (begin != 0 && (value != 0 || room.size() - begin < digits)) {
    room[--begin] = string_view("0123456789abcdef")[value % 16U];
    value /= 16U;
  }
  text("0x");
  text(string_view(room.as_span().subspan(begin)));
}

RELOCO_API void output::number(std::uint64_t value) const noexcept {
  const ::reloco::detail::decimal_text digits(value);
  text(digits.view());
}

RELOCO_API void output::number(std::int64_t value) const noexcept {
  if (value < 0) {
    text("-");
    number(std::uint64_t{0} - static_cast<std::uint64_t>(value)); // right for the smallest one, too
  } else {
    number(static_cast<std::uint64_t>(value));
  }
}

namespace detail {
/** @brief One character of a text in quotes, which end with @p quote. */
inline void write_escaped(const output &out, char c, char quote) noexcept {
  const auto byte = static_cast<unsigned char>(c);
  if (c == '\n') {
    out.text("\\n");
  } else if (c == '\t') {
    out.text("\\t");
  } else if (c == '\r') {
    out.text("\\r");
  } else if (c == '\\' || c == quote) {
    const array<char, 2> both{{'\\', c}};
    out.text(string_view(both.as_span()));
  } else if (byte < 0x20U || byte == 0x7FU) {
    const array<char, 4> code{
        {'\\', 'x', string_view("0123456789abcdef")[byte / 16U], string_view("0123456789abcdef")[byte % 16U]}};
    out.text(string_view(code.as_span()));
  } else {
    const array<char, 1> one{{c}};
    out.text(string_view(one.as_span()));
  }
}

/**
 * @brief The first argument in the text of a macro's arguments, and what is behind its comma.
 *
 * A comma counts if it is in no brackets and in no text. Those of a template's arguments cannot be told from an
 * operator `<`, so then the text is cut at the wrong place. It is only for people.
 */
struct RELOCO_POINTER first_argument {
  explicit first_argument(string_view all RELOCO_LIFETIMEBOUND) noexcept : rest(all) {
    std::size_t depth = 0;
    char quote = '\0';
    for (std::size_t i = 0; i < all.size(); ++i) {
      const char c = all[i];
      if (quote != '\0') {
        if (c == '\\') {
          ++i;
        } else if (c == quote) {
          quote = '\0';
        }
      } else if (c == '"' || c == '\'') {
        quote = c;
      } else if (c == '(' || c == '[' || c == '{') {
        ++depth;
      } else if ((c == ')' || c == ']' || c == '}') && depth != 0) {
        --depth;
      } else if (c == ',' && depth == 0) {
        text = all.substr(0, i);
        rest = all.substr(i + 1);
        while (rest.starts_with(" ")) {
          rest = rest.substr(1);
        }
        return;
      }
    }
    text = all;
    rest = string_view();
  }
  string_view text;
  string_view rest;
};

inline void write_place(const output &out, place where) noexcept {
  out.text("  ");
  out.text(where.file);
  out.text(":");
  out.number(static_cast<std::int64_t>(where.line));
  out.text(": ");
}

inline void write_values(const output &out, writer left, writer right) noexcept {
  out.text("    left:  ");
  left(out);
  out.text("\n    right: ");
  right(out);
  out.text("\n");
}

inline void write_notes(const output &out, writer notes) noexcept {
  // The first piece of a note is a space, so without one there is none.
  bool any = false;
  const auto behind_a_title = [&](string_view s) noexcept {
    if (!any) {
      out.text("    note:");
      any = true;
    }
    out.text(s);
  };
  const output to(behind_a_title);
  notes(to);
  if (any) {
    out.text("\n");
  }
}
} // namespace detail

RELOCO_API void output::quoted(string_view s) const noexcept {
  text("\"");
  for (const char c : s) {
    detail::write_escaped(*this, c, '"');
  }
  text("\"");
}

RELOCO_API void plain_printer::print_character(const output &out, char value) noexcept {
  out.text("'");
  detail::write_escaped(out, value, '\'');
  out.text("'");
}

// ---- the list of all tests ----

/** @brief The head of the list, and where the last one went: a file gives its tests in order, so the next one belongs
 * right behind it, and nobody walks through the list. */
struct test_case::all_of_them {
  optional<test_case &> first;
  optional<test_case &> latest;
};

RELOCO_UNSAFE("nobody changes the list after the constructors of the tests")
RELOCO_API test_case::all_of_them *test_case::all() noexcept {
  RELOCO_UNSAFE("only the constructors of tests change it, one after the other before main; then all only read") {
    static all_of_them list;
    return &list;
  }
}

RELOCO_API bool test_case::is_before(const test_case &other) const noexcept {
  return file_ == other.file_ ? line_ < other.line_ : file_ < other.file_;
}

RELOCO_API test_case::test_case(const char *RELOCO_STATIC_STR suite, const char *RELOCO_STATIC_STR name,
                                const char *RELOCO_STATIC_STR file, int line, function body, test_rounds rounds,
                                const test_extras &extras) noexcept
    : suite_(suite), name_(name), file_(file), line_(line), run_(body), rounds_(rounds), extras_(extras) {
  RELOCO_UNSAFE("a test is a static object, so it is there as long as the list, and does not move") {
    all_of_them &list = *all();
    optional<test_case &> before;
    if (list.latest.has_value() && list.latest->is_before(*this)) {
      before = list.latest;
    }
    optional<test_case &> after = list.first;
    if (before.has_value()) {
      after = before->next_;
    }
    while (after.has_value() && after->is_before(*this)) {
      before = after;
      after = after->next_;
    }
    next_ = after;
    if (before.has_value()) {
      before->next_ = optional<test_case &>(*this);
    } else {
      list.first = optional<test_case &>(*this);
    }
    list.latest = optional<test_case &>(*this);
  }
}

RELOCO_API void test_case::write_name(const output &out, optional<std::size_t> row) const noexcept {
  out.text(suite_);
  out.text(".");
  out.text(name_);
  if (row.has_value()) {
    out.text("/");
    out.number(static_cast<std::uint64_t>(*row) + 1);
  }
}

RELOCO_API optional<const test_case &> test_case::first() noexcept {
  RELOCO_UNSAFE("the tests are static objects, and the list does not change any more") { return all()->first; }
}

// ---- failures ----

RELOCO_API void context::skip(string_view why) const noexcept {
  const auto held = out_.lock();
  const output &out = *held;
  skipped_.store(true, std::memory_order_release);
  out.text("skipped ");
  which_.write_name(out, round_.row);
  out.text(": ");
  out.text(why);
  out.text("\n");
}

RELOCO_API void context::begin_report(const output &out) const noexcept {
  if (failures_.fetch_add(1, std::memory_order_acq_rel) == 0) {
    out.text("FAILED ");
    which_.write_name(out, round_.row);
    out.text("\n");
    write_round(out);
  }
}

RELOCO_API void context::write_round(const output &out) const noexcept {
  const optional<test_rows> rows = which_.rows();
  if (rows.has_value() && round_.row.has_value()) {
    out.text("  ");
    rows->describe(out, *round_.row);
    out.text("\n");
  }
  const optional<test_rows> variants = which_.variants();
  if (variants.has_value() && round_.variant.has_value()) {
    const std::uint64_t number = std::uint64_t{*round_.variant} + 1;
    out.text("  round ");
    out.number(number);
    out.text(" of ");
    out.number(static_cast<std::uint64_t>(variants->count));
    out.text(" (--round ");
    out.number(number);
    out.text("): ");
    variants->describe(out, *round_.variant);
    out.text("\n");
  }
  if (round_.drawn) {
    out.text("  a random input (--seed ");
    out.number(round_.seed);
    out.text(")\n");
  }
  const bool is_random = which_.rounds() == test_rounds::random;
  const fault_range failing = round_.failing;
  const optional<fault> first = plan_.first_fault();
  if (failing.count == 0 && !first.has_value()) {
    return;
  }
  if (failing.count == 0) {
    out.text("  with a fault");
  } else {
    const bool all_after = failing.count != 1;
    out.text(all_after ? string_view("  with every fault from ") : string_view("  with fault "));
    out.number(failing.first);
    if (!is_random) { // there the input says which one
      out.text(" of ");
      out.number(round_.steps);
      out.text(" (--fault ");
      out.number(failing.first);
      out.text(all_after ? string_view("-)") : string_view(")"));
    }
  }
  if (!first.has_value()) {
    out.text(", which has not happened yet\n");
    return;
  }
  out.text(": ");
  out.text(first->what);
  out.text(", ");
  plain_printer::print(out, first->why);
  if (first->where.has_value()) {
    out.text(", ");
    out.text(first->where.value().file);
    out.text(":");
    out.number(static_cast<std::int64_t>(first->where.value().line));
  }
  out.text("\n");
}

RELOCO_API void context::never_happened(place where) const noexcept {
  const auto nothing = [](const output &) noexcept {};
  report_one(where, " never failed: is this point still reached?", nothing, nothing);
}

RELOCO_API void context::check_round() const noexcept {
  const bool is_random = which_.rounds() == test_rounds::random; // nobody knows how many steps an input has
  if (is_random || round_.failing.count == 0 || plan_.steps() >= round_.failing.first) {
    return;
  }
  const auto held = out_.lock();
  const output &out = *held;
  begin_report(out);
  out.text("  this step was not reached: a test has to do the same in each round\n");
}

RELOCO_API void context::tell(writer what) const noexcept {
  if (!shows_.has_value()) {
    return;
  }
  const auto held = out_.lock();
  shows_->text("    ");
  what(*shows_);
  shows_->text("\n");
}
RELOCO_API void context::tell_value(place where, writer value) const noexcept {
  const auto line = [&](const output &out) noexcept {
    const detail::first_argument said(where.said);
    out.text(said.text);
    out.text(" = ");
    value(out);
  };
  tell(line);
}
RELOCO_API void context::report_one(place where, string_view what, writer why, writer notes) const noexcept {
  const auto held = out_.lock();
  const output &out = *held;
  begin_report(out);
  detail::write_place(out, where);
  const detail::first_argument said(where.said);
  out.text(said.text);
  out.text(what);
  why(out);
  out.text("\n");
  detail::write_notes(out, notes);
}

RELOCO_API void context::report_two(place where, string_view sign, writer left, writer right,
                                    writer notes) const noexcept {
  const auto held = out_.lock();
  const output &out = *held;
  begin_report(out);
  detail::write_place(out, where);
  const detail::first_argument a(where.said);
  const detail::first_argument b(a.rest);
  out.text(a.text);
  out.text(sign);
  out.text(b.text);
  out.text("\n");
  detail::write_values(out, left, right);
  detail::write_notes(out, notes);
}

RELOCO_API void context::report_texts(place where, string_view left, string_view right, writer notes) const noexcept {
  const auto held = out_.lock();
  const output &out = *held;
  begin_report(out);
  detail::write_place(out, where);
  const detail::first_argument a(where.said);
  const detail::first_argument b(a.rest);
  out.text(a.text);
  out.text(" == ");
  out.text(b.text);
  out.text("\n");
  if (!write_difference(out, left, right)) {
    const auto write_left = [left](const output &to) noexcept { to.quoted(left); };
    const auto write_right = [right](const output &to) noexcept { to.quoted(right); };
    detail::write_values(out, write_left, write_right);
  }
  detail::write_notes(out, notes);
}

/** @brief Two texts of several lines as a patch. False if they are none, or too long, or there is no memory: then they
 * are printed whole. */
RELOCO_API bool context::write_difference(const output &out, string_view left, string_view right) const noexcept {
  constexpr std::size_t most_lines = 2000;
  const auto lines_of = [](string_view text) noexcept {
    std::size_t n = text.empty() || text.ends_with("\n") ? 0U : 1U;
    for (const char c : text) {
      n += c == '\n' ? 1U : 0U;
    }
    return n;
  };
  const std::size_t of_left = lines_of(left);
  const std::size_t of_right = lines_of(right);
  if ((of_left < 2 && of_right < 2) || of_left > most_lines || of_right > most_lines) {
    return false;
  }
  vector<string_view> left_room(below_);
  vector<string_view> right_room(below_);
  vector<std::uint32_t> memory(below_);
  vector<diff_change> room(below_);
  const std::size_t most_changes = of_left + of_right + 1;
  if (!left_room.try_resize(of_left) || !right_room.try_resize(of_right) ||
      !memory.try_resize(diff_memory_for(of_left, of_right)) || !room.try_resize(most_changes)) {
    return false;
  }
  const auto before = split_lines(left, left_room);
  const auto after = split_lines(right, right_room);
  if (!before || !after) {
    return false;
  }
  const auto changes = diff<string_view>(*before, *after, memory, room);
  if (!changes) {
    return false;
  }
  out.text("    - left, + right:\n");
  // Each line of the patch is moved to the right. A piece may have an end of a line in its middle.
  bool at_begin = true;
  write_unified(*before, *after, *changes, 3, [&](string_view s) noexcept {
    while (!s.empty()) {
      const string_view line = ::reloco::detail::take_line(s);
      out.text(at_begin ? string_view("    ") : string_view());
      out.text(line);
      at_begin = line.ends_with("\n");
    }
  });
  return true;
}

RELOCO_API void context::report_element(place where, std::uint64_t index, writer left, writer right,
                                        writer notes) const noexcept {
  const auto held = out_.lock();
  const output &out = *held;
  begin_report(out);
  detail::write_place(out, where);
  const detail::first_argument a(where.said);
  const detail::first_argument b(a.rest);
  out.text(a.text);
  out.text(" == ");
  out.text(b.text);
  out.text(", but not in element ");
  out.number(index);
  out.text("\n");
  detail::write_values(out, left, right);
  detail::write_notes(out, notes);
}

RELOCO_API void context::not_checked(place where, string_view why) const noexcept {
  const auto held = out_.lock();
  const output &out = *held;
  out.text("not checked in ");
  which_.write_name(out, round_.row);
  out.text(": ");
  out.text(why);
  out.text("\n");
  detail::write_place(out, where);
  out.text(where.said);
  out.text("\n");
}

RELOCO_API void context::check_memory() const noexcept {
  const memory_stats left = memory_.stats();
  if (left.blocks == 0) {
    return;
  }
  const auto held = out_.lock();
  const output &out = *held;
  begin_report(out);
  out.text("  not freed: ");
  out.number(static_cast<std::uint64_t>(left.blocks));
  out.text(left.blocks == 1 ? string_view(" block with ") : string_view(" blocks with "));
  out.number(static_cast<std::uint64_t>(left.live));
  out.text(" bytes\n");
}

} // namespace reloco::test
