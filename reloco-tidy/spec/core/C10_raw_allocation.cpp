// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule C10: raw allocation and release are unsafe operations: `new`, `delete`, the `operator new` and
// `operator delete` functions, and the C allocator. They are trivial to misuse (a double free, the wrong form of
// delete, freeing what the code does not own, leaking on an early return) and nothing can check them, so they
// belong to owner types, written as unsafe code; safe code allocates through those owners.
//
// Rust:      Box::new is safe; std::alloc::alloc / dealloc and Box::from_raw are `unsafe`.
// Prevents:  double free, mismatched release, release of memory the code does not own.
// Also:      calling into the unsafe tier is unsafe code, as calling an `unsafe fn` is in Rust.
// Exempt:    an unsafe region (RELOCO_BEGIN_UNSAFE_CODE), the unsafe tier (unsafe_* functions, namespace unsafe).
//            The analyzer trusts what unsafe code does: a class that releases a member owns it (rule B6).

#include "rules.hpp"
#include "toy.hpp"

#include <cstdlib>
#include <new>

using rules::sink;

// case: bad naked_new_and_delete
void bad_naked_new_and_delete() {
  int *p = new int(4); // expect: reloco-unsafe
  sink(*p);
  delete p; // expect: reloco-unsafe
}

// case: bad array_new_and_delete
void bad_array_new_and_delete() {
  char *p = new char[8]; // expect: reloco-unsafe
  p[0] = 'a';
  sink(p[0]);
  delete[] p; // expect: reloco-unsafe
}

// case: bad allocation_functions
void bad_allocation_functions() {
  void *p = ::operator new(16); // expect: reloco-unsafe
  ::operator delete(p); // expect: reloco-unsafe
}

// case: bad c_allocator
void bad_c_allocator() {
  void *p = std::malloc(16); // expect: reloco-unsafe
  std::free(p); // expect: reloco-unsafe
}

// case: bad placement_new
void bad_placement_new() {
  alignas(int) unsigned char storage[sizeof(int)];
  int *p = new (storage) int(3); // expect: reloco-unsafe
  sink(*p);
}

// case: good through_owner_types run
void good_through_owner_types() {
  const toy::box<int> b = toy::box<int>::make(4);
  const toy::unique<toy::str> s = toy::unique<toy::str>::make(8);
  sink(*b + static_cast<long>((*s).size()));
}

// case: good inside_unsafe_region run
void good_inside_unsafe_region() {
#pragma region reloco_unsafe_begin
  // Sound: allocated and released here, once, with the matching form.
  int *p = new int(4);
  sink(*p);
  delete p;
#pragma endregion reloco_unsafe_end
}

#define C10_PRAGMA(x) _Pragma(#x)
#define C10_BEGIN_UNSAFE_CODE C10_PRAGMA(region reloco_unsafe_begin)
#define C10_END_UNSAFE_CODE C10_PRAGMA(endregion reloco_unsafe_end)

// case: bad buffer_usage_region_is_not_unsafe_code
// Clang's opt-out from -Wunsafe-buffer-usage silences a warning about pointer arithmetic; it vouches for nothing.
void bad_buffer_usage_region_is_not_unsafe_code() {
#pragma clang unsafe_buffer_usage begin
  int *p = new int(4); // expect: reloco-unsafe
  sink(*p);
  delete p; // expect: reloco-unsafe
#pragma clang unsafe_buffer_usage end
}

// case: good inside_stringized_region_macro run
void good_inside_stringized_region_macro() {
  C10_BEGIN_UNSAFE_CODE
  int *p = new int(6); // as RELOCO_BEGIN_UNSAFE_CODE spells it
  sink(*p);
  delete p;
  C10_END_UNSAFE_CODE
}

// case: bad safe_code_calls_unsafe_tier
namespace c10 {
inline int *unsafe_leak_int(int v) { return new int(v); } // the unsafe tier: its callers take over the duty
} // namespace c10
void bad_safe_code_calls_unsafe_tier() {
  int *p = c10::unsafe_leak_int(5); // expect: reloco-unsafe
  sink(*p);
}

// case: good unsafe_tier_function run
namespace c10 {
inline int *unsafe_make_int(int v) { return new int(v); } // the unsafe tier: its callers take over the duty
inline void unsafe_release_int(int *p) { delete p; }
} // namespace c10
void good_unsafe_tier_function() {
#pragma region reloco_unsafe_begin
  int *p = c10::unsafe_make_int(5); // calling into the unsafe tier is itself unsafe code
  sink(*p);
  c10::unsafe_release_int(p);
#pragma endregion reloco_unsafe_end
}

// case: good unsafe_region_is_trusted
// Not run: it is a use after free. Unsafe code is the author's responsibility; no check reports inside it.
void good_unsafe_region_is_trusted() {
#pragma region reloco_unsafe_begin
  int *p = new int(4);
  const int &r = *p;
  delete p;
  sink(r);
#pragma endregion reloco_unsafe_end
}
