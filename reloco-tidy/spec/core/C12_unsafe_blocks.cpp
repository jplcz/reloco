// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule C12: unsafe code is marked RELOCO_UNSAFE("reason"), on a block or on a function, and nothing else marks it.
// The reason is required: a block says why its operations are sound, a function says what its callers must ensure.
// Inside a marked block or function the operations no check can prove are allowed: raw allocation (rule C10),
// calls to unsafe functions, and buffer use the language does not bound (pointer arithmetic, subscripts through a
// pointer or with an index not known to fit, the C library's raw memory and string functions).
//
// Rust:      unsafe { ... } and unsafe fn, with a `// SAFETY:` comment and a `# Safety` section; slices instead of
//            pointer arithmetic.
// Prevents:  out-of-bounds access through a pointer, unsound code without a stated reason.
// Declared:  [[clang::annotate("reloco_unsafe", "reason")]] (RELOCO_UNSAFE("reason")), checked by reloco-unsafe.

// checks: reloco-unsafe

#include "rules.hpp"
#include "toy.hpp"

#include <cstring>

using rules::sink;


namespace c12 {
RULES_UNSAFE("callers pass a pointer to at least i + 1 ints") inline int at(const int *p, int i) { return p[i]; }
} // namespace c12

// case: bad pointer_arithmetic
void bad_pointer_arithmetic(const int *p) {
  const int *q = p + 1; // expect: reloco-unsafe
  ++q; // expect: reloco-unsafe
  sink(*q);
}

// case: bad subscripts_the_language_does_not_bound
void bad_subscripts_the_language_does_not_bound(const int *p, int i) {
  const int a[4] = {1, 2, 3, 4};
  sink(p[0]); // expect: reloco-unsafe
  sink(a[i]); // expect: reloco-unsafe
  sink(a[4 - 1]);
}

// case: bad raw_memory_functions
void bad_raw_memory_functions() {
  char a[4] = {};
  const char b[4] = {'x', 'y', 'z', 0};
  std::memcpy(a, b, sizeof(a)); // expect: reloco-unsafe
  sink(static_cast<int>(std::strlen(a))); // expect: reloco-unsafe
}

// case: bad unsafe_function_called_from_safe_code
void bad_unsafe_function_called_from_safe_code() {
  const int a[2] = {1, 2};
  sink(c12::at(a, 1)); // expect: reloco-unsafe
}

// case: good unsafe_block_vouches run
void good_unsafe_block_vouches() {
  const int a[2] = {1, 2};
  const int *p = a;
  RULES_UNSAFE("p points at a, which holds two ints") {
    sink(p[1] + *(p + 1) + c12::at(p, 0));
  }
}

// case: good unsafe_function_body_is_unsafe_code run
RULES_UNSAFE("callers pass a buffer of at least two ints") inline void fill_two(int *p) {
  p[0] = 1;
  p[1] = 2;
}
void good_unsafe_function_body_is_unsafe_code() {
  int a[2] = {};
  RULES_UNSAFE("a holds two ints") { fill_two(a); }
  sink(a[1]);
}

// case: bad unsafe_block_without_reason
void bad_unsafe_block_without_reason() {
  const int a[2] = {1, 2};
  RULES_UNSAFE(" ") { sink(*(a + 1)); } // expect: reloco-unsafe
}

// case: bad unsafe_function_without_reason
RULES_UNSAFE("") inline int first(const int *p) { return *p; } // expect: reloco-unsafe

// case: good unevaluated_and_generated_subscripts run
// Code that never runs as written needs no unsafe block: a subscript in decltype or sizeof, and the element-wise copy
// the compiler writes for an array member.
namespace c12 {
struct four {
  int data[4] = {1, 2, 3, 4};
};
inline int size_of_first(const int *p) { return static_cast<int>(sizeof(p[0])); }
template <class T> auto first_type(T *p) -> decltype(p[0]) { return *p; }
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
  T items[2] = {};
  T first() const { return this->items[0]; }
};
} // namespace c12
void good_constant_index_into_member_array_in_template() {
  c12::pair_holder<int> h;
  sink(h.first());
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
extern "C" int c12_fill(int *out, int n);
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
  int items[3] = {1, 2, 3};
  for (int i : items)
    sum += i;
  sink(sum + x);
}
