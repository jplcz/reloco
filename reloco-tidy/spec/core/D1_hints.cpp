// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule D1: the lifetime hints other tools read say what the code does. Clang's dangling checks see only the hints;
// reloco-tidy derives the facts, so it requires each hint the code needs and rejects each the code contradicts.
// A hint is never taken as a fact.
//
//  * [[clang::lifetimebound]] on a parameter: the result refers to the argument (a reference parameter) or to
//    what it refers to (a view by value); on a constructor parameter: the object keeps it.
//  * [[clang::lifetimebound]] after the parameter list: the result refers to the object. Not needed for
//    `T &operator=` and its kind, which return the object for chaining.
//  * [[clang::lifetime_capture_by(this)]]: a member function stores the argument in the object.
//  * [[gsl::Owner]]: the class owns memory and hands out references into it. Allowed, not required, on a class
//    that hands out references into storage it holds inline.
//  * [[gsl::Pointer]]: the class borrows what it is built from.
//
// Rust:      lifetime parameters and elision, written where the compiler cannot infer them.
// Prevents:  dangling the compiler could have caught, and false alarms from hints that overstate.
// Derived:   from the same facts the borrow check uses; a template is judged over its instantiations.
// Generic:   a copy of a template-typed value (`T`, `optional<T>`, an `Upstream` iterator) keeps only what its type
//            borrows, as Rust's `Skip<I>` borrows what `I` does: no hint, since lifetimebound cannot say "if T
//            borrows". A kept reference, a pointer, or a [[gsl::Pointer]] template of `T` (a span) always borrows.

// checks: reloco-annotation

#include "rules.hpp"

#include <type_traits>
#include <algorithm>
#include <bit>
#include <cstdlib>
#include <functional>
#include <iterator>
#include <span>
#include <string>
#include <string_view>

namespace d1 {
struct vec {
  int items[4] = {1, 2, 3, 4};
  const int &operator[](int i) const [[clang::lifetimebound]] { return items[i]; }
};
struct view {
  const int *at = nullptr;
};
} // namespace d1

// case: bad result_refers_to_unmarked_parameter
const int &d1_first(const d1::vec &v) { return v[0]; } // expect: reloco-annotation

// case: good result_refers_to_marked_parameter
const int &d1_first_marked(const d1::vec &v [[clang::lifetimebound]]) { return v[0]; }

// case: bad marked_parameter_never_returned
int d1_size_of(const d1::vec &v [[clang::lifetimebound]]) { return v[0] > 0 ? 4 : 0; } // expect: reloco-annotation

// case: bad view_by_value_returned_unmarked
d1::view d1_same(d1::view v) { return v; } // expect: reloco-annotation

// case: good view_by_value_returned_marked
d1::view d1_same_marked(d1::view v [[clang::lifetimebound]]) { return v; }

// case: good template_marked_over_its_instantiations
template <typename T> const T &d1_pick(const T &a [[clang::lifetimebound]], const T &) { return a; }
inline int d1_use_pick() { return d1_pick(1, 2); }

namespace d1 {
// case: bad member_result_refers_to_object_unmarked
struct cell {
  int value = 0;
  const int &get() const { return value; } // expect: reloco-annotation
};

// case: good member_result_marked_and_assignment_unmarked
struct marked_cell {
  int value = 0;
  const int &get() const [[clang::lifetimebound]] { return value; }
  marked_cell &operator=(const marked_cell &other) {
    value = other.value;
    return *this;
  }
};

// case: good copies_and_moves_take_no_hint
struct [[gsl::Pointer]] span_like {
  const int *at = nullptr;
  span_like() = default;
  span_like(const span_like &other) : at(other.at) {}
  span_like &operator=(span_like &&other) {
    at = other.at;
    return *this;
  }
};

// case: bad stored_argument_unmarked
struct watcher {
  const int *seen = nullptr;
  void watch(const int &x) { seen = &x; } // expect: reloco-annotation
};

// case: good stored_argument_marked
struct marked_watcher {
  const int *seen = nullptr;
  void watch(const int &x [[clang::lifetime_capture_by(this)]]) { seen = &x; }
};

// case: bad constructor_keeps_unmarked_argument
struct [[gsl::Pointer]] pin {
  const int *at;
  explicit pin(const int &x) : at(&x) {} // expect: reloco-annotation
};

// case: bad borrowing_class_not_marked_pointer
struct handle { // expect: reloco-annotation
  const int *at;
  explicit handle(const int &x [[clang::lifetimebound]]) : at(&x) {}
};

// case: bad pointer_mark_on_class_that_borrows_nothing
struct [[gsl::Pointer]] counter { // expect: reloco-annotation
  int n = 0;
};

// case: good inline_storage_may_be_marked_owner
struct [[gsl::Owner]] inline_cells {
  int items[2] = {0, 0};
  int &first() [[clang::lifetimebound]] { return items[0]; }
};

// case: bad owning_class_not_marked_owner
struct box { // expect: reloco-annotation
  int *p = new int(0);
  box() = default;
  box(const box &) = delete;
  box &operator=(const box &) = delete;
  ~box() { delete p; }
  int &get() [[clang::lifetimebound]] { return *p; }
};

// case: good owning_class_marked_owner
struct [[gsl::Owner]] marked_box {
  int *p = new int(0);
  marked_box() = default;
  marked_box(const marked_box &) = delete;
  marked_box &operator=(const marked_box &) = delete;
  ~marked_box() { delete p; }
  int &get() [[clang::lifetimebound]] { return *p; }
};

// case: good generic_value_copied_needs_no_hint
template <typename I> struct skip_iter {
  I upstream;
  explicit skip_iter(I u) : upstream(u) {}
};
inline int use_skip_iter() {
  int x = 1;
  skip_iter<view> s(view{&x});
  return *s.upstream.at;
}

// case: bad generic_class_keeps_reference_unmarked
template <typename T> struct [[gsl::Pointer]] ref_box {
  const T *at;
  explicit ref_box(const T &v) : at(&v) {} // expect: reloco-annotation
};
inline int use_ref_box() {
  int x = 1;
  ref_box<int> r(x);
  return *r.at;
}

template <typename T> struct [[gsl::Pointer]] slice_of {
  const T *at = nullptr;
};

// case: bad generic_view_of_t_kept_unmarked
template <typename T> struct slice_holder {
  slice_of<T> s;
  explicit slice_holder(slice_of<T> v) : s(v) {} // expect: reloco-annotation
};
inline int use_slice_holder() {
  int x = 1;
  slice_holder<int> h(slice_of<int>{&x});
  return *h.s.at;
}

// case: good view_subview_borrows_what_the_view_borrows
struct [[gsl::Pointer]] chars {
  const char *at = nullptr;
  int n = 0;
  chars tail() const { return chars{n > 0 ? at + 1 : at, n > 0 ? n - 1 : 0}; }
};
inline int use_chars() {
  static const char text[] = "ab";
  return chars{text, 2}.tail().n;
}

// case: good unsafe_raw_result_carries_no_lifetime
struct holder {
  int value = 0;
  RULES_UNSAFE("callers use the pointer only while the holder lives") int *raw() { return &value; }
};

// case: good forwarded_value_needs_no_hint
template <typename T> struct boxed_value {
  T value;
  template <typename U> explicit boxed_value(U &&u) : value(static_cast<U &&>(u)) {}
};
inline int use_boxed_value() {
  const int one = 1;
  return boxed_value<int>(one).value;
}

// case: bad forwarded_reference_returned_unmarked
template <typename U> U &&pass_on(U &&u) { return static_cast<U &&>(u); } // expect: reloco-annotation
inline int use_pass_on() {
  int one = 1;
  return pass_on(one);
}

// case: good owner_taken_by_value_needs_no_hint
struct [[gsl::Owner]] word_buffer {
  int *words = nullptr;
  word_buffer() = default;
  word_buffer(word_buffer &&o) noexcept : words(o.words) { o.words = nullptr; }
  ~word_buffer() { delete words; }
  int &operator*() [[clang::lifetimebound]] { return *words; }
};
struct word_filter {
  word_buffer words;
  explicit word_filter(word_buffer w) : words(static_cast<word_buffer &&>(w)) {}
};

// case: good call_through_borrowed_pointer_borrows_its_target
struct numbers {
  int items[2] = {1, 2};
  const int &front() const [[clang::lifetimebound]] { return items[0]; }
};
struct [[gsl::Pointer]] numbers_ref {
  const numbers *p = nullptr;
  const int &front() const { return p->front(); }
};

// case: good pointer_to_object_kept_through_a_wrapper
// `ptr()` points into the object; a wrapper holding a copy of that pointer, kept in a local, still does.
template <typename T> struct maybe {
  T value;
  T &operator*() [[clang::lifetimebound]] { return value; }
};
struct slot_cell {
  int stored = 0;
  int *ptr() [[clang::lifetimebound]] { return &stored; }
  maybe<int *> find() [[clang::lifetimebound]] { return maybe<int *>{ptr()}; }
  int &get() [[clang::lifetimebound]] {
    maybe<int *> found = find();
    RULES_UNSAFE("find() points at stored") { return **found; }
  }
};

// case: good copy_of_the_object_does_not_borrow_it
// A copy of the object (an adaptor taking `*this`, a postfix increment) carries what the object borrows, not the
// object: `fn skip(self) -> Skip<Self>` in Rust.
struct cursor_of_ints {
  const int *at = nullptr;
  cursor_of_ints moved_on() const {
    cursor_of_ints next = *this;
    RULES_UNSAFE("callers keep at within its array") { ++next.at; }
    return next;
  }
};

// case: good item_of_a_borrowed_range_is_not_the_adaptor
// An adaptor over a cursor hands out what the cursor points at: what the adaptor borrows, not the adaptor.
struct [[gsl::Pointer]] int_handle {
  const int *at = nullptr;
};
struct int_walker {
  const int *at = nullptr;
  const int &operator*() const { return *at; }
};
template <typename T> struct maybe_item {
  T item;
};
struct walk_adaptor {
  int_walker cur;
  maybe_item<int_handle> next() const {
    const int &r = *cur;
    const int_handle h{&r};
    return maybe_item<int_handle>{h};
  }
};

// case: good definition_later_in_the_same_file_is_seen
// Every caller sees a definition later in the same file (a template's in its header): what the result borrows is
// derived from it, so no RELOCO_LT names are needed.
struct [[gsl::Pointer]] text_ref {
  const char *at = nullptr;
  const char *where() const;
};
inline const char *text_ref::where() const { return at; }

// case: good value_moved_out_needs_no_hint
// Moving the held value out (Rust's into_inner(self)) gives a value that keeps only what it borrows, even when it
// owns memory: the result does not refer to the object.
struct owned_int {
  int *p = nullptr;
  owned_int() = default;
  owned_int(owned_int &&o) noexcept : p(o.p) { o.p = nullptr; }
  ~owned_int() { delete p; }
};
template <typename T> struct holder_of {
  T held;
  T take() && { return static_cast<T &&>(held); }
};
inline bool use_holder_of() { return holder_of<owned_int>{}.take().p == nullptr; }
} // namespace d1

// case: good output_iterator_from_copy_keeps_nothing_of_the_input
// std::copy returns the output iterator: storing it keeps nothing of the range it read (the standard library's own
// declarations name the output parameter, which the std model finds).
namespace d1_copy {
template <typename It> class appender {
public:
  explicit appender(It it) : it_(it) {}
  void append(std::string_view text) noexcept { it_ = std::copy(text.begin(), text.end(), it_); }

private:
  It it_;
};
} // namespace d1_copy
void good_output_iterator_from_copy_keeps_nothing_of_the_input() {
  std::string out;
  d1_copy::appender<std::back_insert_iterator<std::string>> a(std::back_inserter(out));
  a.append("abc");
  rules::sink(static_cast<int>(out.size()));
}

// case: bad iterator_from_find_keeps_the_input
namespace d1_find {
class finder {
public:
  void remember(std::string_view text) noexcept { // expect: reloco-annotation
    at_ = std::find(text.begin(), text.end(), 'x');
  }

private:
  std::string_view::const_iterator at_{};
};
} // namespace d1_find
void bad_iterator_from_find_keeps_the_input() {
  d1_find::finder f;
  f.remember("xyz");
  rules::sink(1);
}

// Rule B13 seen from the signature: a result copied out of a table's elements carries only what they borrow, which
// lifetimebound (a borrow of the argument) cannot say. None is needed; one written overstates it, and clang would
// then reject callers whose table dies first.
namespace d1_inner {
struct op {
  std::string_view text;
};
} // namespace d1_inner

// case: good element_copy_needs_no_hint
std::string_view good_element_copy_needs_no_hint(std::span<const d1_inner::op> ops) {
  if (ops.empty())
    return {};
  RULES_UNSAFE("ops is not empty") { return ops[0].text; }
}

// case: bad element_copy_marked_lifetimebound
// clang-format off
std::string_view bad_element_copy_marked_lifetimebound(std::span<const d1_inner::op> ops // expect: reloco-annotation
                                                       [[clang::lifetimebound]]) {
  // clang-format on
  if (ops.empty())
    return {};
  RULES_UNSAFE("ops is not empty") { return ops[0].text; }
}

// case: bad reference_into_the_table_needs_the_hint
const d1_inner::op &
bad_reference_into_the_table_needs_the_hint(std::span<const d1_inner::op> ops) { // expect: reloco-annotation
  if (ops.empty())
    std::abort();
  RULES_UNSAFE("ops is not empty") { return ops[0]; }
}

// The facts about a function do not depend on which caller asked first. Asked from deep inside another
// function's analysis (a0's, whose call chain runs into the analyzer's depth cutoff, so its conservative mark
// stays), a1 ... a7 get that cutoff's conservative answer; that answer is not what their own definitions are
// judged by.
namespace d1_order {
struct chain {
  std::string_view f0() const;
  std::string_view f1() const;
  std::string_view f2() const;
  std::string_view f3() const;
  std::string_view f4() const;
};
} // namespace d1_order

// case: good facts_do_not_depend_on_who_asked_first
namespace d1_order {
struct asker {
  chain c;
  std::string_view a0() const [[clang::lifetimebound]] { return a1(); }
  std::string_view a1() const { return a2(); }
  std::string_view a2() const { return a3(); }
  std::string_view a3() const { return a4(); }
  std::string_view a4() const { return a5(); }
  std::string_view a5() const { return a6(); }
  std::string_view a6() const { return a7(); }
  std::string_view a7() const { return c.f0(); }
};
std::string_view chain::f0() const { return f1(); }
std::string_view chain::f1() const { return f2(); }
std::string_view chain::f2() const { return f3(); }
std::string_view chain::f3() const { return f4(); }
std::string_view chain::f4() const { return "a literal"; }
} // namespace d1_order

namespace d1_member {
struct entry {
  std::string_view key;
  int length = 0;
};
} // namespace d1_member

// case: bad member_of_returned_local_unmarked
// A value stored in a member of a local the function returns is in the result, as `Entry { key, .. }` is in Rust.
d1_member::entry d1_member_entry(std::string_view key) { // expect: reloco-annotation
  d1_member::entry e;
  e.key = key;
  return e;
}

// case: good member_of_returned_local_marked
d1_member::entry d1_member_entry_marked(std::string_view key [[clang::lifetimebound]]) {
  d1_member::entry e;
  e.key = key;
  return e;
}

// case: good number_computed_from_parameter_carries_nothing
// A member holding a number carries no borrow, whatever it was computed from.
d1_member::entry d1_member_length(std::string_view key) {
  d1_member::entry e;
  e.length = static_cast<int>(key.size());
  return e;
}

namespace d1_handle {
struct node {
  int items[4] = {1, 2, 3, 4};
};
} // namespace d1_handle

// case: good copy_handle_hands_out_what_it_points_to
// A Copy handle (an iterator over nodes it does not own): what it reaches through its pointer is the node's, not
// the handle's, as Rust's `Iter<'a, T>` yields `&'a T`.
namespace d1_handle {
class [[gsl::Pointer]] cursor {
public:
  explicit cursor(const node &n [[clang::lifetimebound]]) : node_(&n) {}
  const int &operator*() const {
    RULES_UNSAFE("node_ is the node this cursor was built from") { return *(node_->items + index_); }
  }

private:
  const node *node_;
  int index_ = 0;
};
} // namespace d1_handle
int d1_cursor_reads(const d1_handle::node &n) {
  const d1_handle::cursor c(n);
  return *c;
}

// case: bad guard_hands_out_a_borrow_of_itself
// A guard ends a lease when it goes (a lock guard): what it hands out borrows the guard, as MutexGuard's deref does.
namespace d1_handle {
class [[gsl::Pointer]] guard {
public:
  explicit guard(node &n [[clang::lifetimebound]]) : node_(&n) {}
  guard(const guard &) = delete;
  guard &operator=(const guard &) = delete;
  ~guard() {
    RULES_UNSAFE("node_ is the node this guard was built from") { node_->items[0] = 0; }
  }
  int &operator*() const { // expect: reloco-annotation
    RULES_UNSAFE("node_ is the node this guard was built from") { return node_->items[1]; }
  }

private:
  node *node_;
};
} // namespace d1_handle
int d1_guard_reads(d1_handle::node &n) {
  const d1_handle::guard g(n);
  return *g;
}

// case: bad reference_wrapper_local_needs_the_hint
// A reference_wrapper built from the argument hands the argument itself back.
int &d1_through_wrapper(int &x) { // expect: reloco-annotation
  std::reference_wrapper<int> w(x);
  return w;
}

// case: bad statement_expression_needs_the_hint
// A GNU statement expression (as RELOCO_TRY expands to) is its last expression.
std::string_view d1_through_statement_expression(std::string_view text) { // expect: reloco-annotation
  std::string_view head = __extension__({
    std::string_view rest = text;
    rest.substr(0, 1);
  });
  return head;
}

// case: bad unbound_result_on_a_safe_function
// Only an unsafe function may detach its result from every borrow: on a safe one the mark is refused.
template <typename View> RULES_UNBOUND_RESULT View d1_unbound(View view) noexcept { // expect: reloco-annotation
  return view;
}
inline const char *bad_unbound_result_on_a_safe_function(const char *name [[clang::lifetimebound]]) {
  return d1_unbound(name);
}

// case: good unbound_view_stored_through_a_parameter
// What an unsafe RELOCO_UNBOUND_RESULT function returns borrows nothing, so storing it keeps no parameter.
namespace d1u {
template <typename View>
RULES_UNSAFE("callers ensure what view refers to outlives every use of the result")
RULES_UNBOUND_RESULT View unbound(View view) noexcept {
  return view;
}
struct report {
  const char *name = nullptr;
};
} // namespace d1u
inline void good_unbound_view_stored_through_a_parameter(const char *const &name, d1u::report &out) {
  RULES_UNSAFE("the caller's name outlives the report (its contract)") { out = d1u::report{d1u::unbound(name)}; }
}

// case: good plain_fields_of_a_view_stored_through_a_parameter
// An integer read out of a view carries no borrow: building a carrier from such fields alone keeps no parameter.
namespace d1u {
struct [[gsl::Pointer]] found {
  unsigned id = 0;
  const char *name = nullptr;
};
class table {
public:
  [[nodiscard]] found lookup() const [[clang::lifetimebound]] { return found{1, name_}; }

private:
  char name_[4] = {'a', 0, 0, 0};
};
} // namespace d1u
inline void good_plain_fields_of_a_view_stored_through_a_parameter(const d1u::table *t, d1u::found &out) {
  RULES_UNSAFE("t points at a live table (the caller's contract)") {
    const d1u::found f = t->lookup();
    out = d1u::found{.id = f.id};
  }
}

// case: bad view_field_stored_through_a_parameter
// The view itself, stored the same way, keeps what the pointer points to.
inline void bad_view_field_stored_through_a_parameter(const d1u::table *t, // expect: reloco-annotation
                                                      d1u::found &out) {
  RULES_UNSAFE("t points at a live table (the caller's contract)") {
    const d1u::found f = t->lookup();
    out = d1u::found{.id = f.id, .name = f.name};
  }
}

// case: good pointer_from_a_computed_address
// An integer local carries no borrow, whatever it was computed from: a pointer made from it borrows no parameter.
inline void *good_pointer_from_a_computed_address(unsigned long (*lookup)(const char *), const char *name) {
  const unsigned long address = lookup(name);
  RULES_UNSAFE("for the analysis: the address names memory that outlives the call") {
    return std::bit_cast<void *>(address);
  }
}

// case: good capture_by_kept_by_some_instantiations
// What the template keeps depends on its argument (`if constexpr`): the instantiation that keeps nothing does not
// refute the mark, which the other instantiation needs.
namespace d1c {
struct holder {
  const int *seen = nullptr;
};
struct keeps {};
struct drops {};
template <typename Tag> void put(const int &x [[clang::lifetime_capture_by(h)]], holder &h) {
  if constexpr (std::is_same_v<Tag, keeps>)
    h.seen = &x;
  else
    (void)x;
}
} // namespace d1c
inline void good_capture_by_kept_by_some_instantiations(const int &x [[clang::lifetime_capture_by(h)]],
                                                        const int &y [[clang::lifetime_capture_by(h)]],
                                                        d1c::holder &h) {
  d1c::put<d1c::keeps>(x, h);
  d1c::put<d1c::drops>(y, h);
}

// case: good capture_by_of_a_generic_store
// Here nothing keeps the arguments, but the calls depend on the type, and another one may: the mark is part of the
// generic signature, as a Rust generic's holds for every type.
namespace d1g {
struct forgets {
  template <typename Slot> void store(const int &, Slot &) const {}
};
struct slot {
  const int *seen = nullptr;
};
template <typename Store> void put(const Store &s, const int &x [[clang::lifetime_capture_by(into)]], slot &into) {
  s.store(x, into);
}
template <typename Store> class [[gsl::Pointer]] entry {
public:
  void put(const Store &s, const int &x [[clang::lifetime_capture_by(this)]]) { s.store(x, slot_); }

private:
  slot slot_;
};
} // namespace d1g
inline void good_capture_by_of_a_generic_store() {
  const int x = 1;
  d1g::slot s;
  d1g::entry<d1g::forgets> e;
  d1g::put(d1g::forgets(), x, s);
  e.put(d1g::forgets(), x);
}

// case: bad capture_by_that_nothing_keeps
namespace d1f {
struct slot {
  const int *seen = nullptr;
};
template <typename T>
void look(const int &x [[clang::lifetime_capture_by(into)]], T, slot &into) { // expect: reloco-annotation
  into.seen = nullptr;
  (void)x;
}
} // namespace d1f
inline void bad_capture_by_that_nothing_keeps() {
  const int x = 1;
  d1f::slot s;
  d1f::look(x, 1, s);
}

// case: good operator_on_this_copies_the_borrow
// `*this + n` is a call on the object itself, as `operator+(n)` is: what a view's own operator gives is another view
// of the same thing, and borrows what the view borrows, not the view.
namespace d1i {
struct [[gsl::Pointer]] step {
  const int *at;
  explicit step(const int *p [[clang::lifetimebound]]) : at(p) {}
  step operator+(int n) const {
    RULES_UNSAFE("the caller stays within the array") { return step(at + n); }
  }
  step operator-(int n) const { return *this + (-n); }
};
} // namespace d1i
inline int good_operator_on_this_copies_the_borrow(const int (&all)[3]) {
  RULES_UNSAFE("within the array") { return *(d1i::step(&all[2]) - 1).at; }
}

// case: good pointer_template_that_holds_an_owner_for_some_arguments
// A Pointer template stays a Pointer when one instantiation holds an owning value inline (Rust: `Ref<'b, Box<T>>`):
// Owner is not asked for, and its accessor says what it lends.
namespace d1p {
struct [[gsl::Owner]] box {
  RULES_UNSAFE("owned, and never null") int *p;
  explicit box(int v) : p(new int(v)) {}
  box(box &&other) noexcept : p(other.p) { other.p = nullptr; }
  box(const box &) = delete;
  box &operator=(const box &) = delete;
  ~box() {
    RULES_UNSAFE("made by the constructor, freed once") { delete p; }
  }
};
template <typename T> class [[gsl::Pointer]] lent {
  using stored = std::conditional_t<std::is_lvalue_reference_v<T>, std::remove_reference_t<T> *, T>;

public:
  lent(int &count [[clang::lifetimebound]], stored value) : count_(&count), value_(static_cast<stored &&>(value)) {}
  lent(const lent &) = delete;
  lent &operator=(const lent &) = delete;
  ~lent() {
    RULES_UNSAFE("count_ is the constructor's argument, which outlives this") { --*count_; }
  }
  const stored &get() const [[clang::lifetimebound]] { return value_; }

private:
  int *count_;
  stored value_;
};
} // namespace d1p
inline bool good_pointer_template_that_holds_an_owner_for_some_arguments() {
  int count = 2;
  const d1p::lent<int> plain(count, 1);
  const d1p::lent<d1p::box> owning(count, d1p::box(1));
  return plain.get() == 1 && owning.get().p != nullptr;
}

// case: bad store_through_an_accessor_reaches_the_result
// What is stored through `->`, `*` or a reference to what a local holds is in the local, as in `held.seen = v`: the
// result carries what `v` borrows.
namespace d1h {
struct [[gsl::Pointer]] entry {
  d1::view seen;
};
template <typename T> class [[gsl::Pointer]] holder {
public:
  T *operator->() [[clang::lifetimebound]] { return &value_; }
  T &operator*() [[clang::lifetimebound]] { return value_; }
  T &value() [[clang::lifetimebound]] { return value_; }

private:
  T value_{};
};
using held = holder<entry>;
} // namespace d1h
inline d1h::held d1h_arrow(int, d1::view v) { // expect: reloco-annotation
  d1h::held out;
  out->seen = v;
  return out;
}
inline d1h::held d1h_star(int, d1::view v) { // expect: reloco-annotation
  d1h::held out;
  (*out).seen = v;
  return out;
}
inline d1h::held d1h_call(int, d1::view v) { // expect: reloco-annotation
  d1h::held out;
  out.value().seen = v;
  return out;
}
inline d1h::held d1h_reference(int, d1::view v) { // expect: reloco-annotation
  d1h::held out;
  d1h::entry &inside = *out;
  inside.seen = v;
  return out;
}

// case: good store_through_an_accessor_with_hints
inline d1h::held d1h_marked(int, d1::view v [[clang::lifetimebound]]) {
  d1h::held out;
  out->seen = v;
  return out;
}

// case: bad store_by_a_method_of_the_result
namespace d1m {
class [[gsl::Pointer]] parsed {
public:
  static parsed of(int, d1::view v) { // expect: reloco-annotation
    parsed out;
    out.read(v);
    return out;
  }
  static parsed marked(int, d1::view v [[clang::lifetimebound]]) {
    parsed out;
    if (!out.read_outer(v))
      return parsed();
    return out;
  }
  // Only looked at, not kept.
  static parsed other(int, d1::view v) {
    parsed out;
    out.look(v);
    return out;
  }

private:
  void read(d1::view v [[clang::lifetime_capture_by(this)]]) { seen_ = v; }
  bool read_outer(d1::view v [[clang::lifetime_capture_by(this)]]) {
    read(v);
    return true;
  }
  void look(d1::view v) { used_ = sizeof(v) != 0; }
  d1::view seen_;
  bool used_ = false;
};
} // namespace d1m

// case: bad mark_on_what_a_method_does_not_keep
namespace d1n {
class [[gsl::Pointer]] parsed {
public:
  static parsed of(int, d1::view v [[clang::lifetimebound]]) { // expect: reloco-annotation
    parsed out;
    out.look(v);
    return out;
  }

private:
  void look(d1::view v) { used_ = sizeof(v) != 0; }
  d1::view seen_;
  bool used_ = false;
};
} // namespace d1n

// case: good store_by_a_method_through_a_reference_into_the_object
namespace d1r {
class [[gsl::Pointer]] slot {
public:
  void bind(d1::view v [[clang::lifetime_capture_by(this)]]) { seen_ = v; }

private:
  d1::view seen_;
};
class [[gsl::Pointer]] table {
public:
  slot &acquire(d1::view v [[clang::lifetime_capture_by(this)]]) [[clang::lifetimebound]] {
    slot &s = slot_;
    s.bind(v);
    return s;
  }

private:
  slot slot_;
};
} // namespace d1r

// case: good argument_for_a_member_of_a_parameter_type
namespace d1i {
struct settings {
  int n = 0;
};
class copies {
public:
  explicit copies(const settings &s) : n_(s.n) {}

private:
  int n_;
};
// Another operation may keep them, so the hint is that of the generic signature.
template <typename Operation> class awaiter {
public:
  template <typename With> explicit awaiter(const With &with [[clang::lifetimebound]]) : operation_(with) {}

private:
  Operation operation_;
};
void use() {
  const settings s;
  const awaiter<copies> a(s);
  (void)a;
}
} // namespace d1i

// case: bad argument_for_a_member_of_a_known_type
namespace d1i {
template <typename T> class knows {
public:
  explicit knows(const settings &s [[clang::lifetimebound]]) : copy_(s) {} // expect: reloco-annotation

private:
  copies copy_;
  T more_{};
};
void use_known() {
  const settings s;
  const knows<int> k(s);
  (void)k;
}
} // namespace d1i

// case: good borrow_through_many_steps
namespace d1m {
struct [[gsl::Pointer]] got {
  d1::view v;
  explicit got(d1::view x [[clang::lifetimebound]]) : v(x) {}
};
// However many locals there are between the parameter and the result, it refers to it.
inline d1::view last(d1::view in [[clang::lifetimebound]], bool c) {
  const got a(in);
  const got b = c ? got(a.v) : got(d1::view());
  const got d = c ? got(b.v) : got(d1::view());
  const got e = c ? got(d.v) : got(d1::view());
  const got f = c ? got(e.v) : got(d1::view());
  d1::view out;
  out = f.v;
  return out;
}
} // namespace d1m

// case: good kept_by_a_call_in_an_initializer
namespace d1n {
class [[gsl::Pointer]] reader {
public:
  explicit reader(d1::view in [[clang::lifetimebound]]) : ok_(open(in)) {}

private:
  bool open(d1::view in [[clang::lifetime_capture_by(this)]]) {
    kept_ = in;
    return true;
  }
  d1::view kept_;
  bool ok_;
};
} // namespace d1n

// case: bad kept_by_a_call_in_an_initializer_without_a_hint
namespace d1n {
class [[gsl::Pointer]] forgets {
public:
  explicit forgets(d1::view in) : ok_(open(in)) {} // expect: reloco-annotation

private:
  bool open(d1::view in [[clang::lifetime_capture_by(this)]]) {
    kept_ = in;
    return true;
  }
  d1::view kept_;
  bool ok_;
};
} // namespace d1n

// case: good many_locals_made_from_one_another
namespace d1o {
// Each made from the two before it: 2^24 ways lead to the first, which the analyzer must not walk one by one.
inline int longest(d1::view in, bool c) {
  const d1::view v0 = in;
  const d1::view v1 = in;
  const d1::view v2 = c ? v1 : v0;
  const d1::view v3 = c ? v2 : v1;
  const d1::view v4 = c ? v3 : v2;
  const d1::view v5 = c ? v4 : v3;
  const d1::view v6 = c ? v5 : v4;
  const d1::view v7 = c ? v6 : v5;
  const d1::view v8 = c ? v7 : v6;
  const d1::view v9 = c ? v8 : v7;
  const d1::view v10 = c ? v9 : v8;
  const d1::view v11 = c ? v10 : v9;
  const d1::view v12 = c ? v11 : v10;
  const d1::view v13 = c ? v12 : v11;
  const d1::view v14 = c ? v13 : v12;
  const d1::view v15 = c ? v14 : v13;
  const d1::view v16 = c ? v15 : v14;
  const d1::view v17 = c ? v16 : v15;
  const d1::view v18 = c ? v17 : v16;
  const d1::view v19 = c ? v18 : v17;
  const d1::view v20 = c ? v19 : v18;
  const d1::view v21 = c ? v20 : v19;
  const d1::view v22 = c ? v21 : v20;
  const d1::view v23 = c ? v22 : v21;
  const d1::view v24 = c ? v23 : v22;
  const d1::view v25 = c ? v24 : v23;
  const d1::view v26 = c ? v25 : v24;
  d1::view out;
  out = v26;
  return static_cast<int>(sizeof(out)) + (c ? 1 : 0);
}
inline d1::view last(d1::view in [[clang::lifetimebound]], bool c) {
  d1::view a = in;
  d1::view b = in;
  d1::view d = in;
  for (int i = 0; i < 3; ++i) { // and in a circle
    a = c ? b : d;
    b = c ? d : a;
    d = c ? a : b;
  }
  return d;
}
} // namespace d1o

// case: good borrow_that_a_callees_unsafe_code_hides
namespace d1p {
using find_fn = const void *(*)(const void *);
class store {
public:
  const int &at(const d1::vec &table [[clang::lifetimebound]]) const {
    return *static_cast<const int *>(find_(&table)); // an int of the table, which this body does not show
  }
  const int &own() const [[clang::lifetimebound]] {
    return *static_cast<const int *>(find_(this)); // an int of this object, which this body does not show
  }

private:
  find_fn find_ = nullptr;
};
inline const int &own_of(const store &s [[clang::lifetimebound]]) { return s.own(); }
class holder {
public:
  const int &own() const [[clang::lifetimebound]] { return store_.own(); }

private:
  store store_;
};
} // namespace d1p

// case: bad callee_declares_no_borrow
namespace d1q {
inline int count(const d1p::store &s) { return s.own(); }
inline d1::view none(const d1p::store &s [[clang::lifetimebound]]) { // expect: reloco-annotation
  return count(s) > 0 ? d1::view{} : d1::view{nullptr};
}
} // namespace d1q

// case: good kept_in_one_of_two_members
namespace d1r {
class [[gsl::Pointer]] pair {
public:
  void take(d1::view in [[clang::lifetime_capture_by(this)]], bool first) { (first ? a_ : b_) = in; }

private:
  d1::view a_{};
  d1::view b_{};
};
} // namespace d1r

// case: bad kept_in_one_of_two_members_without_saying_so
namespace d1s {
class [[gsl::Pointer]] pair {
public:
  void take(d1::view in, bool first) { (first ? a_ : b_) = in; } // expect: reloco-annotation

private:
  d1::view a_{};
  d1::view b_{};
};
} // namespace d1s
