// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule C10: raw allocation and release are unsafe operations: `new`, `delete`, the `operator new` and
// `operator delete` functions, and the C allocator. They are trivial to misuse (a double free, the wrong form of
// delete, freeing what the code does not own, leaking on an early return) and nothing can check them, so they
// belong to owner types, written as unsafe code; safe code allocates through those owners. So is `alloca`: nothing
// compares its size with the room that the stack has.
//
// Rust:      Box::new is safe; std::alloc::alloc / dealloc and Box::from_raw are `unsafe`.
// Prevents:  double free, mismatched release, release of memory the code does not own.
// Also:      calling into the unsafe tier is unsafe code, as calling an `unsafe fn` is in Rust.
// Not code:  a coroutine's frame allocation and release, which the compiler writes around the body, as it writes
//            a Rust async fn's state machine.
// Exempt:    unsafe code: a RELOCO_UNSAFE("reason") block or function (rule C12). Unsafe code is still
//            borrow-checked; the analyzer trusts only what it allows: a class that releases a member owns it (B6).

#include "rules.hpp"
#include "toy.hpp"

#include <array>
#include <coroutine>
#include <cstdlib>
#include <new>
#include <span>

using rules::sink;

// case: bad naked_new_and_delete
void bad_naked_new_and_delete() {
  int *p = new int(4); // expect: reloco-unsafe
  sink(p != nullptr);
  delete p; // expect: reloco-unsafe
}

// case: bad array_new_and_delete
void bad_array_new_and_delete() {
  char *p = new char[8]; // expect: reloco-unsafe
  sink(p != nullptr);
  delete[] p; // expect: reloco-unsafe
}

// case: bad allocation_functions
void bad_allocation_functions() {
  void *p = ::operator new(16); // expect: reloco-unsafe
  ::operator delete(p);         // expect: reloco-unsafe
}

// case: bad c_allocator
void bad_c_allocator() {
  void *p = std::malloc(16); // expect: reloco-unsafe
  std::free(p);              // expect: reloco-unsafe
}

// case: bad placement_new
void bad_placement_new() {
  alignas(int) unsigned char storage[sizeof(int)] = {}; // expect: reloco-unsafe
  int *p = new (storage) int(3);                        // expect: reloco-unsafe
  sink(p != nullptr);
}

// case: good through_owner_types run
void good_through_owner_types() {
  const toy::box<int> b = toy::box<int>::make(4);
  const toy::unique<toy::str> s = toy::unique<toy::str>::make(8);
  sink(*b + static_cast<long>((*s).size()));
}

// case: good inside_unsafe_block run
void good_inside_unsafe_block() {
  RULES_UNSAFE("allocated and released here, once, with the matching form") {
    int *p = new int(4);
    sink(*p);
    delete p;
  }
}

// case: bad buffer_usage_region_is_not_unsafe_code
// Clang's opt-out from -Wunsafe-buffer-usage silences a warning about pointer arithmetic; it vouches for nothing.
void bad_buffer_usage_region_is_not_unsafe_code() {
#pragma clang unsafe_buffer_usage begin
  int *p = new int(4); // expect: reloco-unsafe
  sink(p != nullptr);
  delete p; // expect: reloco-unsafe
#pragma clang unsafe_buffer_usage end
}

// case: bad safe_code_calls_unsafe_tier
namespace c10 {
// An unsafe function: its callers take over the duty.
RULES_UNSAFE("callers free the int once, with delete") inline int *unsafe_leak_int(int v) {
  RULES_UNSAFE("callers free the int once, with delete") { return new int(v); }
}
} // namespace c10
void bad_safe_code_calls_unsafe_tier() {
  int *p = c10::unsafe_leak_int(5); // expect: reloco-unsafe
  sink(p != nullptr);
}

// case: good unsafe_tier_function run
namespace c10 {
// Unsafe functions: their callers take over the duty.
RULES_UNSAFE("callers free the int once, with unsafe_release_int") inline int *unsafe_make_int(int v) {
  RULES_UNSAFE("callers free the int once, with unsafe_release_int") { return new int(v); }
}
RULES_UNSAFE("callers pass an int from unsafe_make_int, not freed yet") inline void unsafe_release_int(int *p) {
  RULES_UNSAFE("callers pass an int from unsafe_make_int, not freed yet") { delete p; }
}
} // namespace c10
void good_unsafe_tier_function() {
  RULES_UNSAFE("the int is made, read and released here, once") {
    int *p = c10::unsafe_make_int(5); // calling an unsafe function is itself unsafe code
    sink(*p);
    c10::unsafe_release_int(p);
  }
}

// case: good raw_pointer_handed_back_keeps_nothing run
// A raw pointer handed to an unsafe function carries no lifetime, as Allocator::deallocate's `NonNull<u8>` in
// Rust: a pool that lists a cell it handed out does not borrow from itself.
namespace c10 {
struct pool {
  std::array<int, 2> cells{};
  std::array<int *, 2> free_list{};
  std::span<int> take() [[clang::lifetimebound]] { return std::span<int>(cells).first(1); }
  RULES_UNSAFE("callers pass a cell of this pool that is not listed yet") void release(int *cell) noexcept {
    free_list.at(0) = cell;
  }
};
} // namespace c10
void good_raw_pointer_handed_back_keeps_nothing() {
  c10::pool pool;
  const std::span<int> cell = pool.take();
  RULES_UNSAFE("the cell came from this pool and is listed once") { pool.release(cell.data()); }
  sink(pool.cells.at(0));
}

// case: bad unsafe_block_is_still_borrow_checked
// Not run: it is a use after free. An unsafe block permits the unsafe operations; it switches no check off, as
// `unsafe` in Rust leaves the borrow checker on.
void bad_unsafe_block_is_still_borrow_checked() {
  RULES_UNSAFE("wrongly assumes r stays valid after the release") {
    int *p = new int(4);
    const int &r = *p;
    delete p; // expect: reloco-borrow
    sink(r);
  }
}

struct spec_task {
  struct promise_type {
    spec_task get_return_object() noexcept { return {}; }
    std::suspend_never initial_suspend() noexcept { return {}; }
    std::suspend_never final_suspend() noexcept { return {}; }
    void return_void() noexcept {}
    void unhandled_exception() noexcept {}
  };
};

// case: good coroutine_frame_is_not_code
spec_task good_coroutine_frame_is_not_code(int n) {
  sink(n > 0);
  co_return;
}

// case: bad raw_new_in_coroutine_body
spec_task bad_raw_new_in_coroutine_body() {
  int *p = new int(1); // expect: reloco-unsafe
  sink(p != nullptr);
  co_return;
}

// case: bad stack_of_any_size
int bad_stack_of_any_size(int n) {
  return __builtin_alloca(static_cast<unsigned>(n)) != nullptr ? 1 : 0; // expect: reloco-unsafe
}
