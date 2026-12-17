// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule C18: a promise to the optimizer and a way out of the language's rules are unsafe code. A promise
// ([[assume]], __builtin_assume, __builtin_unreachable, std::unreachable, std::assume_aligned,
// __builtin_assume_aligned) is undefined behaviour when it is false, and the compiler removes the checks it makes
// redundant. Inline assembly does what no check sees; setjmp and longjmp skip the destructors between them; va_arg
// reads an argument as whatever type it names. A promise attribute on a function (assume_aligned, returns_nonnull,
// nonnull, alloc_size, alloc_align) is trusted the same way: it carries the reason it holds, in
// annotate("reloco_unsafe_attr", "why"), which reloco's macros for them take (Rust 2024's unsafe attributes).
//
// Rust:      core::hint::assert_unchecked, unreachable_unchecked and asm! are unsafe; there is no longjmp, and
//            VaList::arg is unsafe.
// Prevents:  a false promise turning into a removed bounds check; leaked or double-freed resources across a
//            longjmp; an argument read as the wrong type.
// Instead:   RELOCO_ASSERT checks the condition, so a false one stops the program instead of being trusted.

// checks: reloco-unsafe

#include "rules.hpp"

#include <csetjmp>
#include <cstdarg>
#include <memory>
#include <utility>

using rules::sink;

// case: bad assume_attribute
void bad_assume_attribute(int n) {
  [[assume(n > 0)]]; // expect: reloco-unsafe
  sink(n);
}

// case: bad builtin_assume
void bad_builtin_assume(int n) {
  __builtin_assume(n > 0); // expect: reloco-unsafe
  sink(n);
}

// case: bad unreachable
int bad_unreachable(int n) {
  switch (n & 1) {
  case 0:
    return 1;
  case 1:
    return 2;
  }
  __builtin_unreachable(); // expect: reloco-unsafe
}

// case: bad assume_aligned
void bad_assume_aligned(int *p) {
  int *q = std::assume_aligned<16>(p); // expect: reloco-unsafe
  sink(q != nullptr ? 1 : 0);
}

// case: good promise_in_unsafe_code
void good_promise_in_unsafe_code(int n) {
  if (n <= 0)
    return;
  RULES_UNSAFE("n > 0, checked above") { __builtin_assume(n > 0); }
  sink(n);
}

// case: good checked_instead_of_assumed
void good_checked_instead_of_assumed(int n) {
  if (n <= 0)
    std::abort();
  sink(n);
}

// case: bad inline_assembly
void bad_inline_assembly() {
  asm volatile("" ::: "memory"); // expect: reloco-unsafe
  sink(1);
}

// case: bad longjmp
void bad_longjmp(int n) {
  RULES_UNSAFE("a jmp_buf is the C library's array type") std::jmp_buf env;
  if (setjmp(env) == 0) // expect: reloco-unsafe
    if (n > 0)
      std::longjmp(env, 1); // expect: reloco-unsafe
  sink(n);
}

// case: bad va_arg
namespace c18_va {
inline int first(int count, ...) {
  RULES_UNSAFE("a va_list is the C library's array type") va_list ap;
  va_start(ap, count);
  const int v = va_arg(ap, int); // expect: reloco-unsafe
  va_end(ap);
  return v;
}
} // namespace c18_va
void bad_va_arg() { sink(c18_va::first(1, 7)); }

// case: bad promise_attribute_without_a_reason
namespace c18_attr {
RULES_UNSAFE("indexed only by first(), at 0") alignas(16) inline int pool[4] = {};
__attribute__((assume_aligned(16))) inline int *first() { // expect: reloco-unsafe
  RULES_UNSAFE("pool is an array, so its first element is a valid pointer") { return pool; }
}
} // namespace c18_attr
void bad_promise_attribute_without_a_reason() {
  RULES_UNSAFE("first() points into pool") { sink(*c18_attr::first()); }
}

// case: good promise_attribute_with_a_reason
namespace c18_attr2 {
RULES_UNSAFE("indexed only by first(), at 0") alignas(16) inline int pool[4] = {};
__attribute__((assume_aligned(16), annotate("reloco_unsafe_attr", "pool is declared alignas(16)"))) inline int *
first() {
  RULES_UNSAFE("pool is an array, so its first element is a valid pointer") { return pool; }
}
} // namespace c18_attr2
void good_promise_attribute_with_a_reason() {
  RULES_UNSAFE("first() points into pool") { sink(*c18_attr2::first()); }
}
