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

// checks: reloco-annotation

#include "rules.hpp"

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

#pragma region reloco_unsafe_begin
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
#pragma endregion reloco_unsafe_end
} // namespace d1
