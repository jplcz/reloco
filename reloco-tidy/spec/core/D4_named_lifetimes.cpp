// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule D4: named lifetimes say what a signature borrows where clang's lifetimebound cannot: a result that borrows
// what the object borrows (its input), not the object, as Rust's `fn next(&mut self) -> Event<'input>`.
//
//  * RELOCO_LT(a) on a field: the field holds the borrow named `a`.
//  * RELOCO_LT_RETURN(a) on a function: its result borrows `a`; RELOCO_LT_THIS(a) names the object itself.
//  * RELOCO_LT_INNER(a) on a parameter: what its referents borrow (an element of a table it views) is `a`, so the
//    result may outlive the table itself (Rust's `&'t [Op<'a>] -> Error<'a>`, rule B13).
//  * The object itself and parameters are said by lifetimebound, which clang reads too.
//
// Rust:      explicit lifetime parameters, written where elision (the result borrows `self`) would be wrong.
// Prevents:  false alarms when the object dies before its input (elision overstates), and dangling results when
//            the input dies first (no hint at all understates).
// Required:  on a declaration whose definition is in another file (a library's source): its callers see only the
//            declaration. Elsewhere the body is seen and the borrow derived; a name the body contradicts is reported.
// Honored:   a written name binds callers, as a Rust signature does: it can only add a borrow.
//            Of what an object borrows, the result has what the named fields hold, and what its body is seen to read.

// checks: reloco-annotation,reloco-borrow

#include "rules.hpp"

#include <array>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#define D4_LT(n) [[clang::annotate("reloco_lt:" #n)]]
#define D4_LT_RETURN(n) [[clang::annotate("reloco_lt_return:" #n)]]
#define D4_LT_THIS(n) [[clang::annotate("reloco_lt_this:" #n)]]
#define D4_LT_INNER(n) [[clang::annotate("reloco_lt_inner:" #n)]]

using rules::sink;

// case: bad unseen_result_borrows_input_unnamed
namespace d4 {
class plain_reader {
public:
  explicit plain_reader(const char *text [[clang::lifetimebound]]) : at_(text) {}
  const char *peek() const; // expect: reloco-annotation

private:
  const char *at_;
};
} // namespace d4

// case: good unseen_result_borrows_named_input
namespace d4 {
class reader {
public:
  explicit reader(const char *text [[clang::lifetimebound]]) : at_(text) {}
  D4_LT_RETURN(input) const char *peek() const;

private:
  const char *at_ D4_LT(input);
};
} // namespace d4

// case: good named_result_outlives_its_reader run
void good_named_result_outlives_its_reader() {
  const char text[] = "ab";
  const char *p = nullptr;
  {
    const d4::reader r(text);
    p = r.peek();
  }
  RULES_UNSAFE("p points into text, which is alive") { sink(*p); }
}

// case: bad named_result_outlives_its_input run
void bad_named_result_outlives_its_input() {
  const char *p = nullptr;
  {
    const char text[] = "ab"; // expect: reloco-borrow @dies
    const d4::reader r(text); // expect: reloco-borrow @dies
    p = r.peek(); // expect: reloco-borrow @dies
  }
  RULES_UNSAFE("assumes text is still alive: the borrow check shows it is not") { sink(*p); } // expect: reloco-borrow @dies
}

// case: bad named_return_misses_the_object
namespace d4 {
class buffer {
public:
  D4_LT_RETURN(input) const char *first() const; // expect: reloco-annotation

private:
  char own_[4] = {'a', 'b', 'c', 0};
  const char *in_ D4_LT(input) = nullptr;
};
} // namespace d4

// case: good result_borrows_input_and_object
// The result is the object's own storage or its input: lifetimebound for the object (clang reads it), the name
// for the input.
namespace d4 {
class named_buffer {
public:
  D4_LT_RETURN(input) const char *first() const [[clang::lifetimebound]];

private:
  char own_[4] = {'a', 'b', 'c', 0};
  const char *in_ D4_LT(input) = nullptr;
};
} // namespace d4

// case: bad field_name_no_result_uses
namespace d4 {
class idle_reader {
public:
  explicit idle_reader(const char *text [[clang::lifetimebound]]) : at_(text) {}
  bool empty() const { return at_ == nullptr; }

private:
  const char *at_ D4_LT(input); // expect: reloco-annotation
};
} // namespace d4

// case: good elided_borrow_of_the_object_overstates
// Lifetimebound (the object) instead of the name: stricter than the body needs, which Rust allows.
namespace d4 {
class pool_reader {
public:
  explicit pool_reader(const char *text [[clang::lifetimebound]]) : at_(text) {}
  const char *peek() const [[clang::lifetimebound]];

private:
  const char *at_;
};
} // namespace d4

// Inner names: a result copied out of a table's elements.
namespace d4 {
struct op {
  std::string_view text;
};
} // namespace d4

// case: bad unseen_inner_flow_unnamed
namespace d4 {
std::string_view first_text(std::span<const op> ops); // expect: reloco-annotation
} // namespace d4

// case: good unseen_inner_flow_named
namespace d4 {
D4_LT_RETURN(spelling) std::string_view named_text(std::span<const op> ops D4_LT_INNER(spelling));
} // namespace d4

// case: good named_inner_result_outlives_its_table run
void good_named_inner_result_outlives_its_table() {
  const std::string plus = "+";
  std::string_view spelling;
  {
    const std::array<d4::op, 1> ops{{{plus}}};
    spelling = d4::named_text(ops);
  }
  sink(static_cast<int>(spelling.size()));
}

// case: bad named_inner_result_outlives_its_source run
void bad_named_inner_result_outlives_its_source() {
  std::string_view spelling;
  {
    const std::string plus = "+";
    const std::array<d4::op, 1> ops{{{plus}}}; // expect: reloco-borrow
    spelling = d4::named_text(ops);
  }
  sink(static_cast<int>(spelling.front()));
}

// case: bad inner_name_the_body_contradicts
namespace d4 {
D4_LT_RETURN(spelling) const op &first_op(std::span<const op> ops D4_LT_INNER(spelling)); // expect: reloco-annotation
} // namespace d4

// A view type whose reads borrow the memory it views, not the view: Rust's `struct View<'m> { mem: &'m [u8] }`
// with `fn text(&self) -> &'m str`. A function taking the view by reference and passing such a read on borrows
// `'m` too: `fn name<'v, 'm>(v: &'v View<'m>) -> &'m str`.
namespace d4v {
class [[gsl::Pointer]] view {
public:
  explicit view(std::span<const char> memory [[clang::lifetimebound]]) : memory_(memory) {}
  D4_LT_RETURN(memory) std::string_view text() const;

private:
  std::span<const char> memory_ D4_LT(memory);
};
} // namespace d4v


// A member copied out of a local carries only the borrows its own slot holds, as a field of a Rust struct carries
// only the lifetime parameters its type names: `struct Builder<'a, 'r> { a: &'a Arena, list: &'r [i32] }`, so
// `let out = b.list;` borrows `'r`, not the arena.
namespace d4f {
struct arena {
  int n = 0;
  void touch() { n += 1; }
};
struct pair_view { // two carriers: its slots are its own members
  std::span<const int> first{};
  std::span<const int> second{};
};
struct [[gsl::Pointer]] builder {
  explicit builder(const arena &a [[clang::lifetimebound]]) : a_(a) {}
  const arena &a_;
  std::span<const int> list_{};
  pair_view pair_{};
};
struct [[gsl::Pointer]] listing {
  explicit listing(std::span<const int> s [[clang::lifetimebound]]) : list_(s) {}
  std::span<const int> list_;
  int count = 0;
};
} // namespace d4f

// case: good member_copied_out_keeps_only_its_own_borrows run
void good_member_copied_out_keeps_only_its_own_borrows() {
  d4f::arena a;
  std::array<int, 2> xs{1, 2};
  std::span<const int> out;
  {
    d4f::builder b(a);
    b.list_ = xs;
    out = b.list_;
  }
  a.touch(); // the arena was lent to `a_` only
  sink(out[0]);
}

// case: good member_of_several_slots_copied_out run
void good_member_of_several_slots_copied_out() {
  d4f::arena a;
  std::array<int, 2> xs{1, 2};
  d4f::pair_view out;
  {
    d4f::builder b(a);
    b.pair_.first = xs;
    out = b.pair_;
  }
  a.touch();
  sink(out.first[0]);
}

// case: bad member_copied_out_keeps_the_borrow_assigned_to_it
void bad_member_copied_out_keeps_the_borrow_assigned_to_it() {
  d4f::arena a;
  std::array<int, 2> xs{1, 2};
  std::span<const int> out;
  {
    d4f::builder b(a);
    b.list_ = xs;
    out = b.list_;
  }
  xs[0] = 3; // expect: reloco-borrow
  sink(out[0]);
}

// case: bad member_copied_out_keeps_the_borrow_its_constructor_stored
void bad_member_copied_out_keeps_the_borrow_its_constructor_stored() {
  std::array<int, 2> xs{1, 2};
  std::span<const int> out;
  {
    const d4f::listing l(xs);
    out = l.list_;
  }
  xs[0] = 3; // expect: reloco-borrow
  sink(out[0]);
}

// case: good inner_name_through_a_view_read
namespace d4v {
D4_LT_RETURN(memory) inline std::string_view name(const view &v D4_LT_INNER(memory)) { return v.text(); }
} // namespace d4v

// case: good view_read_outlives_the_view run
void good_view_read_outlives_the_view() {
  const std::array<char, 3> bytes{'a', 'b', 0};
  std::string_view text;
  {
    const d4v::view v(bytes);
    text = d4v::name(v);
  }
  sink(static_cast<int>(text.size()));
}

// case: bad view_read_outlives_the_memory run
void bad_view_read_outlives_the_memory() {
  std::string_view text;
  {
    const std::array<char, 3> bytes{'a', 'b', 0};
    const d4v::view v(bytes); // expect: reloco-borrow
    text = d4v::name(v);
  }
  sink(static_cast<int>(text.front()));
}

// Rule D4, slots: an object that borrows several things tells them apart by its fields, as Rust's `Cutter<'p, 'm>`
// does by its lifetime parameters. A result borrows what the fields that RELOCO_LT_RETURN names borrow, or what the
// fields that its body reads do.
namespace d4 {
class [[gsl::Pointer]] pair_reader {
public:
  pair_reader(std::span<const int> left [[clang::lifetimebound]], std::span<const int> right [[clang::lifetimebound]])
      : left_(left), right_(right), again_(right) {}
  D4_LT_RETURN(left) std::span<const int> left() const;
  D4_LT_RETURN(right) std::span<const int> right() const;
  std::span<const int> either(bool first) const { return first ? right_ : again_; }

private:
  std::span<const int> left_ D4_LT(left);
  std::span<const int> right_ D4_LT(right);
  std::span<const int> again_; // the same argument, kept twice
};
std::span<const int> right_of(std::span<const int> left, std::span<const int> right [[clang::lifetimebound]]) {
  const pair_reader r(left, right);
  return r.right();
}
} // namespace d4

// case: good named_result_does_not_borrow_the_other_field
std::span<const int> good_named_result_does_not_borrow_the_other_field(std::span<const int> kept
                                                                       [[clang::lifetimebound]]) {
  const std::array<int, 2> local{1, 2};
  const d4::pair_reader r(local, kept);
  return r.right();
}

// case: bad named_result_borrows_its_own_field
std::span<const int> bad_named_result_borrows_its_own_field(std::span<const int> other) {
  const std::array<int, 2> local{1, 2};
  const d4::pair_reader r(local, other); // expect: reloco-borrow
  return r.left();
}

// case: good result_read_from_two_fields_of_one_argument
std::span<const int> good_result_read_from_two_fields(std::span<const int> kept [[clang::lifetimebound]]) {
  const std::array<int, 2> local{1, 2};
  const d4::pair_reader r(local, kept);
  return r.either(true);
}

// case: good other_field_through_a_function
std::span<const int> good_other_field_through_a_function(std::span<const int> kept [[clang::lifetimebound]]) {
  const std::array<int, 2> local{1, 2};
  return d4::right_of(local, kept);
}

// case: bad own_field_through_a_function
std::span<const int> bad_own_field_through_a_function(std::span<const int> other) {
  const std::array<int, 2> local{1, 2};
  return d4::right_of(other, local); // expect: reloco-borrow
}

// case: bad name_of_another_field_than_the_body_reads
namespace d4 {
class [[gsl::Pointer]] mislabelled {
public:
  mislabelled(std::span<const int> a [[clang::lifetimebound]], std::span<const int> b [[clang::lifetimebound]])
      : a_(a), b_(b) {}
  D4_LT_RETURN(b) std::span<const int> get() const { return a_; } // expect: reloco-annotation

private:
  std::span<const int> a_;
  std::span<const int> b_ D4_LT(b);
};
} // namespace d4

// Fields between which the class passes borrows have one lifetime: Rust refuses `self.b = self.a` for two.
namespace d4 {
class [[gsl::Pointer]] mixer {
public:
  mixer(std::span<const int> a [[clang::lifetimebound]], std::span<const int> b [[clang::lifetimebound]])
      : a_(a), b_(b) {}
  void swap() {
    const std::span<const int> t = a_;
    a_ = b_;
    b_ = t;
  }
  std::span<const int> b() const { return b_; }

private:
  std::span<const int> a_;
  std::span<const int> b_;
};
} // namespace d4

// case: bad borrow_that_a_member_moved_to_the_other_field
std::span<const int> bad_borrow_that_a_member_moved(std::span<const int> kept [[clang::lifetimebound]]) {
  const std::array<int, 2> local{1, 2};
  d4::mixer m(local, kept); // expect: reloco-borrow
  m.swap();
  return m.b();
}

// case: good aggregate_keeps_its_borrows_apart
namespace d4 {
struct [[gsl::Pointer]] two_views {
  std::span<const int> a;
  std::span<const int> b;
  std::span<const int> second() const { return b; }
};
} // namespace d4
std::span<const int> good_aggregate_keeps_its_borrows_apart(std::span<const int> kept [[clang::lifetimebound]]) {
  const std::array<int, 2> local{1, 2};
  const d4::two_views v{local, kept};
  return v.second();
}

// case: good member_without_borrows_is_copied
namespace d4 {
struct item {
  int number = 0;
};
struct text {
  explicit text(std::span<const int> m [[clang::lifetimebound]]) : memory(m) {}
  std::span<const int> memory;
  std::optional<item> one; // a value: copying it borrows nothing
  std::optional<std::span<const int>> part;
};
text copy_of(const text &from, std::span<const int> memory [[clang::lifetimebound]]) {
  text to(memory);
  to.one = from.one;
  return to;
}
class [[gsl::Pointer]] copier {
public:
  copier(const text &from [[clang::lifetimebound]], std::span<const int> memory [[clang::lifetimebound]])
      : from_(from), memory_(memory) {}
  D4_LT_RETURN(memory) text copy() const { return copy_of(from_, memory_); }

private:
  const text &from_;
  std::span<const int> memory_ D4_LT(memory);
};
} // namespace d4
d4::text good_member_without_borrows_is_copied(std::span<const int> kept [[clang::lifetimebound]]) {
  const std::array<int, 1> local{1};
  const d4::text from(local);
  return d4::copier(from, kept).copy();
}

// case: bad member_with_a_borrow_is_copied
namespace d4 {
text with_part(std::span<const int> part [[clang::lifetimebound]]) {
  text to({});
  to.part = part;
  return to;
}
} // namespace d4
d4::text bad_member_with_a_borrow_is_copied() {
  const std::array<int, 1> local{1};
  return d4::with_part(local); // expect: reloco-borrow
}

// case: bad own_field_of_a_temporary
std::span<const int> bad_own_field_of_a_temporary(std::span<const int> other) {
  const std::array<int, 2> local{1, 2};
  return d4::pair_reader(local, other).left(); // expect: reloco-borrow
}

// case: good other_field_of_a_temporary
std::span<const int> good_other_field_of_a_temporary(std::span<const int> kept [[clang::lifetimebound]]) {
  const std::array<int, 2> local{1, 2};
  return d4::pair_reader(local, kept).right();
}

#include "D4_named_lifetimes.inc"
