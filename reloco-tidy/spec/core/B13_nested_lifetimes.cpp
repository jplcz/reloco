// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule B13: a borrow has depth. A view of a table borrows the table; an element copied out of the table carries
// only what the element borrows. A result built from such copies outlives the table, but not what its elements
// refer to; a result that refers into the table (the view itself, a reference to an element) borrows the table.
// Using a borrow of the table also uses what the table holds (the table must not outlive its own borrows).
//
// Rust:      fn f<'t, 's>(ops: &'t [Op<'s>]) -> Error<'s>: the result names the elements' lifetime, not the
//            table's; and &'t [Op<'s>] requires 's: 't.
// Prevents:  a result read out of a table's elements outliving the strings they refer to; false alarms when the
//            table dies before such a result.
// Derived:   how deep below each argument (and below a member function's object) the result's borrows sit: a copy
//            of a value read through a view or pointer goes one level down, a reference or a copy of the view
//            stays at the table.

#include "rules.hpp"
#include "toy.hpp"

#include <array>
#include <cstddef>
#include <cstdlib>
#include <functional>
#include <span>
#include <string>
#include <string_view>

using rules::sink;

namespace b13 {
struct op {
  std::string_view text;
  int precedence = 0;
};

// The spelling of the first operator: a copy of an element's view, which borrows what the element borrows.
inline std::string_view first_text(std::span<const op> ops) {
  if (ops.empty())
    return {};
  RULES_UNSAFE("ops is not empty") { return ops[0].text; }
}
// The first operator itself: a reference into the table.
inline const op &first_op(std::span<const op> ops [[clang::lifetimebound]]) {
  if (ops.empty())
    std::abort();
  RULES_UNSAFE("ops is not empty") { return ops[0]; }
}

// A view written by hand, as a library's span is.
class op_table {
public:
  op_table() = default;
  RULES_UNSAFE("callers pass n live operators that outlive the table")
  op_table(const op *p, std::size_t n) : p_(p), n_(n) {}
  const op &operator[](std::size_t i) const {
    if (i >= n_)
      std::abort();
    RULES_UNSAFE("i < n_, checked above") { return p_[i]; }
  }
  std::size_t size() const { return n_; }

private:
  const op *p_ = nullptr;
  std::size_t n_ = 0;
};

// An object that views the table and hands out what it finds in it, as an expression parser does.
class matcher {
public:
  explicit matcher(std::span<const op> ops [[clang::lifetimebound]]) : ops_(ops) {}
  std::string_view spelling(std::size_t i) const {
    if (i >= ops_.size())
      return {};
    RULES_UNSAFE("i < size, checked above") { return ops_[i].text; }
  }
  std::span<const op> table() const { return ops_; }

private:
  std::span<const op> ops_;
};

inline std::string_view first_in(const op_table &t) { return t.size() > 0 ? t[0].text : std::string_view{}; }
} // namespace b13

// case: good element_copy_outlives_the_table run
void good_element_copy_outlives_the_table() {
  const std::string plus = "+";
  std::string_view spelling;
  {
    const std::array<b13::op, 1> ops{{{plus, 10}}};
    spelling = b13::first_text(ops);
  }
  sink(static_cast<int>(spelling.size()));
}

// case: bad element_copy_outlives_its_source
void bad_element_copy_outlives_its_source() {
  std::string_view spelling;
  {
    const std::string plus = "+";
    const std::array<b13::op, 1> ops{{{plus, 10}}}; // expect: reloco-borrow
    spelling = b13::first_text(ops);
  }
  sink(static_cast<int>(spelling.size()));
}

// case: bad reference_into_the_table
void bad_reference_into_the_table() {
  static const b13::op none{};
  const std::string plus = "+";
  std::reference_wrapper<const b13::op> first = none;
  {
    const std::array<b13::op, 1> ops{{{plus, 10}}};
    first = b13::first_op(ops); // expect: reloco-borrow
  }
  sink(first.get().precedence);
}

// case: good member_result_copies_an_element run
// The matcher and its table die first: the spelling borrows only the string.
void good_member_result_copies_an_element() {
  const std::string plus = "+";
  std::string_view spelling;
  {
    const std::array<b13::op, 1> ops{{{plus, 10}}};
    const b13::matcher m(ops);
    spelling = m.spelling(0);
  }
  sink(static_cast<int>(spelling.size()));
}

// case: bad member_result_is_the_view
void bad_member_result_is_the_view() {
  const std::string plus = "+";
  std::span<const b13::op> table;
  {
    const std::array<b13::op, 1> ops{{{plus, 10}}};
    const b13::matcher m(ops); // expect: reloco-borrow
    table = m.table();
  }
  sink(static_cast<int>(table.size()));
}

// case: good copied_out_of_a_written_view run
void good_copied_out_of_a_written_view() {
  const std::string plus = "+";
  std::string_view spelling;
  {
    const std::array<b13::op, 1> ops{{{plus, 10}}};
    RULES_UNSAFE("ops outlives the table, which dies with this block") {
      const b13::op_table t(ops.data(), 1);
      spelling = b13::first_in(t);
    }
  }
  sink(static_cast<int>(spelling.size()));
}

// case: bad table_outlives_what_it_holds
// The result borrows the table, and the table holds a string that died: using the result uses that string.
void bad_table_outlives_what_it_holds() {
  static const b13::op none{};
  std::array<b13::op, 1> ops{};
  std::reference_wrapper<const b13::op> first = none;
  {
    const std::string plus = "+";
    ops.at(0) = b13::op{plus, 10}; // expect: reloco-borrow
    first = b13::first_op(ops);
  }
  sink(first.get().precedence);
}

// case: bad element_written_through_a_view
// Writing an element through a view stores into the table it views (Rust's `*view.index_mut(0) = s` needs `s` to
// outlive the view's element lifetime): the table keeps the string's borrow.
void bad_element_written_through_a_view() {
  toy::vec<std::string_view> table;
  table.push("a literal");
  const toy::span<std::string_view> view(table);
  {
    const std::string text = "temporary";
    view[0] = text; // expect: reloco-borrow
  }
  sink(static_cast<int>(table[0].size()));
}

// case: good view_writes_what_outlives_the_table run
void good_view_writes_what_outlives_the_table() {
  toy::vec<std::string_view> table;
  table.push("a literal");
  const toy::span<std::string_view> view(table);
  view[0] = "another literal";
  sink(static_cast<int>(table[0].size()));
}

// case: bad element_written_through_an_accessor
// Writing an element stores into the container (Rust's IndexMut): the container keeps the string's borrow.
void bad_element_written_through_an_accessor() {
  std::array<b13::op, 1> ops{};
  {
    const std::string plus = "+";
    ops.at(0) = b13::op{plus, 10}; // expect: reloco-borrow
  }
  sink(static_cast<int>(ops.at(0).text.size()));
}

// case: good reference_member_hands_out_what_object_borrows run
// A reference member refers to what the object borrows: handed out, it outlives the object (Rust's
// `fn text(&self) -> &'s Str` of a `Cursor<'s> { s: &'s Str }`).
class str_cursor {
public:
  explicit str_cursor(const toy::str &s [[clang::lifetimebound]]) : s_(s) {}
  const toy::str &text() const { return s_; }

private:
  const toy::str &s_;
};
const toy::str &text_of(const toy::str &s [[clang::lifetimebound]]) {
  str_cursor c{s};
  return c.text();
}
void good_reference_member_hands_out_what_object_borrows() {
  toy::str s(8);
  sink(static_cast<long>(text_of(s).size()));
}
