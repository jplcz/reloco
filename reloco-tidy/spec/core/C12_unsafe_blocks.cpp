// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule C12: unsafe code is marked RELOCO_UNSAFE("reason"), on a block or on a function, and nothing else marks it.
// The reason is required: a block says why its operations are sound, a function says what its callers must ensure.
// The same mark on a declaration vouches for what the declaration itself makes unsafe: a C array (this rule), a
// field of an unsafe type (rule C13), a mutable global (rule C14), an unsafe trait or a specialization of one (rule
// C16). A promise attribute carries its reason in RELOCO_UNSAFE_ATTR("reason") (rule C18).
// Inside a marked block the operations no check can prove are allowed: raw allocation (rule C10), calls to unsafe
// functions, and buffer use the language does not bound (pointer arithmetic, subscripts through a pointer or with an
// index not known to fit, the C library's raw memory and string functions). A marked function only makes calling it
// unsafe: its body is not unsafe code, so each such operation there needs its own block, which says why that
// operation is sound (Rust 2024: `unsafe_op_in_unsafe_fn`). The report's fix wraps the body in one block with the
// function's reason, as `cargo fix` does.
//
// Rust:      unsafe { ... } and unsafe fn, with a `// SAFETY:` comment and a `# Safety` section; slices instead of
//            pointer arithmetic. Edition 2024: an unsafe fn's body needs its own unsafe blocks.
// Prevents:  out-of-bounds access through a pointer, unsound code without a stated reason.
// Declared:  [[clang::annotate("reloco_unsafe", "reason")]] (RELOCO_UNSAFE("reason")), checked by reloco-unsafe.

// checks: reloco-unsafe

#include "rules.hpp"
#include "toy.hpp"

#include <new>

#include <cstring>

using rules::sink;

namespace c12 {
RULES_UNSAFE("callers pass a pointer to at least i + 1 ints") inline int at(const int *p, int i) {
  RULES_UNSAFE("the caller passes at least i + 1 ints") { return p[i]; }
}
} // namespace c12

// case: bad pointer_arithmetic
void bad_pointer_arithmetic(const int *p) {
  const int *q = p + 1; // expect: reloco-unsafe
  ++q;                  // expect: reloco-unsafe
  sink(q != nullptr);
}

// case: bad subscripts_the_language_does_not_bound
void bad_subscripts_the_language_does_not_bound(const int *p, int i) {
  const int a[4] = {1, 2, 3, 4}; // expect: reloco-unsafe
  sink(p[0]);                    // expect: reloco-unsafe
  sink(a[i]);                    // expect: reloco-unsafe
  sink(a[4 - 1]);
}

// case: bad raw_memory_functions
void bad_raw_memory_functions() {
  char a[4] = {};                         // expect: reloco-unsafe
  const char b[4] = {'x', 'y', 'z', 0};   // expect: reloco-unsafe
  std::memcpy(a, b, sizeof(a));           // expect: reloco-unsafe
  sink(static_cast<int>(std::strlen(a))); // expect: reloco-unsafe
}

// case: bad unsafe_function_called_from_safe_code
void bad_unsafe_function_called_from_safe_code() {
  const int a[2] = {1, 2}; // expect: reloco-unsafe
  sink(c12::at(a, 1));     // expect: reloco-unsafe
}

// case: good unsafe_block_vouches run
void good_unsafe_block_vouches() {
  RULES_UNSAFE("p points at a, which holds two ints") {
    const int a[2] = {1, 2};
    const int *p = a;
    sink(p[1] + *(p + 1) + c12::at(p, 0));
  }
}

// case: good unsafe_function_marks_its_own_operations run
RULES_UNSAFE("callers pass a buffer of at least two ints") inline void fill_two(int *p) {
  RULES_UNSAFE("the caller passes two ints") {
    p[0] = 1;
    p[1] = 2;
  }
}
void good_unsafe_function_marks_its_own_operations() {
  RULES_UNSAFE("a holds two ints") {
    int a[2] = {};
    fill_two(a);
    sink(a[1]);
  }
}

// case: bad unsafe_function_body_is_not_unsafe_code
// Rust 2024 (`unsafe_op_in_unsafe_fn`): the mark makes calling the function unsafe, not its body.
RULES_UNSAFE("callers pass a buffer of at least two ints") inline void fill_two_unmarked(int *p) {
  p[0] = 1; // expect: reloco-unsafe
  p[1] = 2; // expect: reloco-unsafe
}

// case: bad unsafe_block_without_reason
void bad_unsafe_block_without_reason() {
  const int a[2] = {1, 2};              // expect: reloco-unsafe
  RULES_UNSAFE(" ") { sink(*(a + 1)); } // expect: reloco-unsafe
}

// case: bad unsafe_function_without_reason
RULES_UNSAFE("") inline int first(const int *p) { return *p; } // expect: reloco-unsafe

// case: good unevaluated_and_generated_subscripts run
// Code that never runs as written needs no unsafe block: a subscript in decltype or sizeof, and the element-wise copy
// the compiler writes for an array member.
namespace c12 {
struct four {
  RULES_UNSAFE("copied whole and read at index 0 only") int data[4] = { 1, 2, 3, 4 };
};
inline int size_of_first(const int *p) { return static_cast<int>(sizeof(p[0])); }
template <class T> auto first_type(T *p) -> decltype(p[0]) {
  RULES_UNSAFE("callers pass a live object") { return *p; }
}
} // namespace c12
void good_unevaluated_and_generated_subscripts() {
  int x = 3;
  c12::four a;
  c12::four b = a;
  sink(c12::size_of_first(&x) + c12::first_type(&x) + *b.data);
}

// case: good dependent_container_subscript run
// In a template, `c[i]` on a class type is the class's operator[], however it is spelled before instantiation.
namespace c12 {
template <class C> int first_of(const C &c) { return c[0]; }
} // namespace c12
void good_dependent_container_subscript() {
  toy::vec<int> v;
  v.push(4);
  sink(c12::first_of(v));
}

// case: good dependent_container_subscript_with_a_class_for_an_index run
// The index is no integer: from the types of both sides, clang takes it for what is indexed.
namespace c12 {
struct place {
  int at;
};
template <class T> struct placed {
  toy::vec<T> items;
  T &operator[](place p) { return items[p.at]; }
};
template <class T> int at_place(placed<T> &all, place p) { return all[p]; }
} // namespace c12
void good_dependent_container_subscript_with_a_class_for_an_index() {
  c12::placed<int> all;
  all.items.push(4);
  sink(c12::at_place(all, c12::place{0}));
}

// case: bad dependent_pointer_subscript
namespace c12 {
template <class T> T second_of(const T *p) {
  return p[1]; // expect: reloco-unsafe
}
} // namespace c12

// case: good constant_index_into_member_array_in_template run
// A constant index within a fixed array's size is in bounds, also where a template leaves the decay unspelled.
namespace c12 {
template <class T> struct pair_holder {
  RULES_UNSAFE("read only at constant indexes below 2") T items[2] = {};
  T first() const { return this->items[0]; }
};
} // namespace c12
void good_constant_index_into_member_array_in_template() {
  c12::pair_holder<int> h;
  sink(h.first());
}

// case: good bounds_and_lifetime_proven_at_compile_time run
// An array the code names directly (a variable, a reference to an array, a member reached with `.` or `this`) is
// alive, and its size is in its type: a constant index or offset within it needs no unsafe block, however it is
// spelled. A pointer may also stop one past the end, though nothing may read there.
namespace c12 {
struct quad {
  RULES_UNSAFE("read only at constant indexes below 4") int v[4] = { 1, 2, 3, 4 };
  int sum() const { return *v + *(v + 1) + (v + 2)[1] + v[3] + (this->v + 1)[0]; }
};
} // namespace c12
void good_bounds_and_lifetime_proven_at_compile_time() {
  const c12::quad q;
  const int (&a)[4] = q.v;
  const int *end = a + 4;
  sink(*a + *(a + 3) + *(2 + a - 1) + q.sum() + *q.v + static_cast<int>(end != nullptr));
}

// case: bad bounds_or_lifetime_not_proven
void bad_bounds_or_lifetime_not_proven(const int (&a)[3], int k, const c12::quad *q) {
  sink(*(a + 3));       // expect: reloco-unsafe
  sink(*(a + k));       // expect: reloco-unsafe
  const int *p = a + 4; // expect: reloco-unsafe
  sink(*q->v);          // expect: reloco-unsafe
  sink(p != nullptr);
}

// case: bad call_through_unsafe_function_pointer
// A function pointer whose targets trust their arguments is held in a field or variable marked RELOCO_UNSAFE, as
// Rust types it `unsafe fn`: calling through it is unsafe. Other function pointers are called freely.
namespace c12 {
struct ops {
  RULES_UNSAFE("callers pass a pointer to at least one writable int") void (*fill)(int *p);
  int (*twice)(int v);
};
inline void fill_one(int *p) {
  RULES_UNSAFE("callers of ops::fill pass a writable int") { *p = 1; }
}
inline int double_it(int v) { return v * 2; }
} // namespace c12
void bad_call_through_unsafe_function_pointer() {
  const c12::ops o{&c12::fill_one, &c12::double_it};
  int x = 0;
  o.fill(&x); // expect: reloco-unsafe
  RULES_UNSAFE("x is a writable int") { o.fill(&x); }
  sink(o.twice(x));
}

// case: bad pointer_difference
// The distance between two pointers is undefined unless both point into one object (Rust's offset_from).
long bad_pointer_difference(const int *first, const int *last) {
  return last - first; // expect: reloco-unsafe
}

// case: bad raw_pointer_dereference
// Reading or writing through a raw pointer is unsafe, as dereferencing *const T / *mut T is in Rust: nothing proves
// the pointer is valid. Making the pointer, comparing it and passing it on are safe.
void bad_raw_pointer_dereference(int *p) {
  if (p != nullptr)
    *p = 1; // expect: reloco-unsafe
}

// case: bad raw_pointer_member_access
namespace c12 {
struct node {
  int value = 0;
  node *next = nullptr;
};
inline int next_value(const node &n) {
  return n.next->value; // expect: reloco-unsafe
}
} // namespace c12

// case: bad c_function_taking_a_pointer
// A C function that takes a raw pointer is foreign code (Rust's FFI): the caller vouches for the pointer.
extern "C" __attribute__((annotate("reloco_unsafe_attr", "the one definition of c12_fill"))) int c12_fill(int *out,
                                                                                                          int n);
extern "C" int c12_fill(int *out, int n) {
  RULES_UNSAFE("callers pass at least n writable ints") {
    for (int i = 0; i < n; ++i)
      out[i] = i;
  }
  return n;
}
void bad_c_function_taking_a_pointer() {
  int v = 0;
  sink(c12_fill(&v, 1)); // expect: reloco-unsafe
}

// case: good dereference_in_unsafe_block_and_range_for run
void good_dereference_in_unsafe_block_and_range_for() {
  int x = 2;
  int *p = &x;
  RULES_UNSAFE("p points to x, which is alive") { *p = 3; }
  int sum = 0;
  RULES_UNSAFE("walked only by range-for") int items[3] = {1, 2, 3};
  for (int i : items)
    sum += i;
  sink(sum + x);
}

// case: bad dependent_pointer_dereference
// In the template the operand's type is not known; the instantiation shows it is a raw pointer.
template <class T> T c12_read(T *p) {
  return *std::launder(p); // expect: reloco-unsafe
}
void bad_dependent_pointer_dereference(int *p) { sink(c12_read(p)); }

// case: good closure_made_in_unsafe_fn_is_safe_to_call run
// A closure written inside an unsafe function is not one: calling it, here from a generic helper, needs no unsafe
// code (Rust closures are never `unsafe fn`). Its body is the unsafe function's, so it may use the raw pointer.
template <class F> int c12_call(const F &f) { return f(); }
RULES_UNSAFE("callers pass a pointer to a live int") inline int c12_read_through(const int *p) {
  RULES_UNSAFE("this function's contract") {
    return c12_call([p] { return *p; });
  }
}
void good_closure_made_in_unsafe_fn_is_safe_to_call() {
  const int x = 4;
  RULES_UNSAFE("x is alive for the call") { sink(c12_read_through(&x)); }
}

// case: bad unsafe_fn_still_needs_unsafe_code_to_call
// The function itself is unsafe: calling it from safe code is reported, also from a closure.
void bad_unsafe_fn_still_needs_unsafe_code_to_call() {
  const int x = 5;
  sink(c12_call([&x] { return c12_read_through(&x); })); // expect: reloco-unsafe
}
