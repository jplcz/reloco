// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule C14: operations that alias memory the type system cannot see are unsafe code.
//
//  * Casts that alias: reinterpret_cast (except between a pointer and an integer: an address makes a raw pointer,
//    which aliases nothing until it is dereferenced, as Rust's `addr as *const T`), const_cast, static_cast from `void *` to
//    an object pointer, a cast down a class hierarchy (static_cast or C-style), and C-style or functional casts that
//    do any of these. dynamic_cast checks, and std::bit_cast copies: both stay safe.
//  * Reading a union member: nothing records which member is alive. Assigning one, and taking its address, are safe.
//  * Any use of a mutable global or static variable: every thread and every caller share it. Constants of Sync types
//    (a const global holding a cell changes through shared access, so it is not one), atomics, the standard
//    synchronization types, classes built only of these (an array of atomics) and thread_local variables stay safe.
//
// Rust:      transmute and pointer-to-reference casts are unsafe; reading a union field is unsafe; using a
//            `static mut` is unsafe; a `static` must be Sync.
// Prevents:  type confusion, writing through a const view, reading the wrong union member, data races on globals.
// Derived:   from the casts' kinds and the declarations' types; nothing is declared.

// checks: reloco-unsafe

#include "rules.hpp"

#include <atomic>
#include <bit>
#include <cstdint>
#include <mutex>

using rules::sink;

namespace c14 {
struct base {
  virtual ~base() = default;
  int b = 1;
};
struct derived : base {
  int d = 2;
};
union word {
  int i;
  float f;
};
int counter = 0;
const int limit = 10;
constexpr int width = 4;
std::atomic<int> hits{0};
std::mutex lock;
thread_local int per_thread = 0;
} // namespace c14

// case: bad reinterpret_cast_between_types
void bad_reinterpret_cast_between_types(float &f) {
  int &i = reinterpret_cast<int &>(f); // expect: reloco-unsafe
  sink(i != 0);
}

// case: bad const_cast_away_const
void bad_const_cast_away_const(const int &x) {
  int &y = const_cast<int &>(x); // expect: reloco-unsafe
  sink(y);
}

// case: bad static_cast_down_the_hierarchy
void bad_static_cast_down_the_hierarchy(c14::base &b) {
  auto &d = static_cast<c14::derived &>(b); // expect: reloco-unsafe
  sink(d.d);
}

// case: bad static_cast_from_void_pointer
void bad_static_cast_from_void_pointer(void *p) {
  const int *q = static_cast<int *>(p); // expect: reloco-unsafe
  sink(q != nullptr);
}

// case: bad c_style_cast_that_aliases
void bad_c_style_cast_that_aliases(const float &f, c14::base &b) {
  const auto *i = (const int *)&f;            // expect: reloco-unsafe
  auto *d = (c14::derived *)&b;               // expect: reloco-unsafe
  using iptr = int *;
  const int *j = iptr(const_cast<float *>(&f)); // expect: reloco-unsafe
  sink(i != nullptr && d != nullptr && j != nullptr);
}

// case: good checked_and_copying_casts
void good_checked_and_copying_casts(c14::base &b, const float f, const int *p) {
  const auto *d = dynamic_cast<c14::derived *>(&b);
  const auto bits = std::bit_cast<std::uint32_t>(f);
  const auto address = reinterpret_cast<std::uintptr_t>(p);
  const c14::base &up = static_cast<c14::base &>(b);
  const double wide = static_cast<double>(f);
  sink(d != nullptr && bits != 0 && address != 0 && up.b != 0 && wide > 0);
}

// case: good pointer_made_from_an_address
// Making a raw pointer from an address is safe, as in Rust; reading through it is unsafe (C3).
void good_pointer_made_from_an_address(std::uintptr_t address) {
  const auto *p = reinterpret_cast<const int *>(address);
  const void *q = (const void *)0x20000000;
  sink(p != nullptr && q != nullptr);
}

// case: bad dereference_of_a_pointer_made_from_an_address
void bad_dereference_of_a_pointer_made_from_an_address(std::uintptr_t address) {
  const auto *p = reinterpret_cast<const int *>(address);
  sink(*p); // expect: reloco-unsafe
}

// case: bad union_member_read
int bad_union_member_read(const c14::word &w) {
  return w.i; // expect: reloco-unsafe
}

// case: good union_member_write_and_address
void good_union_member_write_and_address(c14::word &w) {
  w.f = 1.0F;
  const float *p = &w.f;
  sink(p != nullptr);
}

// case: good union_member_read_in_unsafe_block
int good_union_member_read_in_unsafe_block(c14::word &w) {
  w.i = 3;
  RULES_UNSAFE("i was the member written last") { return w.i; }
}

// case: bad mutable_global
void bad_mutable_global() {
  c14::counter += 1; // expect: reloco-unsafe
}

// case: bad mutable_static_local
namespace c14 {
inline int next_id() {
  static int last = 0;
  return ++last; // expect: reloco-unsafe
}
} // namespace c14
void bad_mutable_static_local() { sink(c14::next_id()); }

// case: good constants_atomics_and_thread_locals
void good_constants_atomics_and_thread_locals() {
  c14::hits.fetch_add(1);
  const std::lock_guard<std::mutex> g(c14::lock);
  c14::per_thread += 1;
  sink(c14::limit + c14::width + c14::per_thread);
}

// case: good static_aggregate_of_atomics
// Every part changes only atomically, as a Rust `static` of `[AtomicUsize; N]`: no part can be written plainly.
namespace c14 {
template <typename T, unsigned N> struct fixed_array {
  RULES_UNSAFE("indexed only through operator[], whose callers keep the index below N") T items[N];
  T &operator[](unsigned i) noexcept {
    RULES_UNSAFE("callers keep i below N") { return items[i]; }
  }
};
struct stats {
  std::atomic<long> hits;
  const long limit = 4;
};
inline fixed_array<std::atomic<long>, 4> slots{};
inline stats totals{};
} // namespace c14
void good_static_aggregate_of_atomics() {
  c14::slots[1].store(2);
  c14::totals.hits.fetch_add(1);
  sink(c14::totals.limit);
}

// case: bad static_aggregate_with_plain_field
// One plain field makes the whole static `static mut`.
namespace c14 {
struct tally {
  std::atomic<long> hits;
  long misses;
};
inline tally tallies{};
} // namespace c14
void bad_static_aggregate_with_plain_field() {
  c14::tallies.hits.fetch_add(1); // expect: reloco-unsafe
}

// case: bad const_global_with_interior_mutability
// A const global is a Rust `static`, whose type must be Sync: a `mutable` member changes through it unsynchronized
// (E0277 for `static C: Cell<i32>`).
namespace c14 {
struct bumped {
  RULES_UNSAFE("changed only through bump, on one thread") mutable long n = 0;
  void bump() const noexcept {
    RULES_UNSAFE("one thread") { ++n; }
  }
};
inline const bumped bumps{};
} // namespace c14
void bad_const_global_with_interior_mutability() {
  c14::bumps.bump(); // expect: reloco-unsafe
}

// case: good const_global_of_sync_type
// Immutable, or changing only atomically: a Sync `static`.
namespace c14 {
struct config {
  long width = 8;
  std::atomic<long> uses{0};
};
inline const config settings{};
} // namespace c14
void good_const_global_of_sync_type() {
  sink(c14::settings.width);
  sink(c14::settings.uses.load());
}

// case: good mutable_global_in_unsafe_block
void good_mutable_global_in_unsafe_block() {
  RULES_UNSAFE("only the main thread calls this, before any other starts") { c14::counter = 0; }
}

// case: good generic_static_decided_per_instantiation
// A function-local static of a template's own type: its type is known only per instantiation, so each one is
// checked with its own (a `const` table of a Sync type is a Rust `static`).
namespace c14 {
template <typename T> struct shared_table {
  T slot;
  static const shared_table &get() {
    static const shared_table instance{};
    return instance;
  }
};
} // namespace c14
void good_generic_static_decided_per_instantiation() {
  sink(c14::shared_table<long>::get().slot);
  sink(c14::shared_table<std::atomic<long>>::get().slot.load());
}

// case: bad generic_static_mut_instantiated
// The same function-local static, non-const, instantiated with a plain field: a `static mut`.
namespace c14 {
template <typename T> struct counter_table {
  T slot;
  static counter_table &get() {
    static counter_table instance{};
    return instance; // expect: reloco-unsafe
  }
};
} // namespace c14
void bad_generic_static_mut_instantiated() { c14::counter_table<long>::get().slot = 1; }

// case: bad cast_from_void_pointer_in_uninstantiated_template
// A class template nothing instantiates still checks what holds for every instantiation: a cast from `void *` to a
// pointer to the class (or to a type parameter) aliases whatever the arguments are.
namespace c14 {
template <typename T> struct trampoline_owner {
  T value;
  static T &self_value(void *ctx) {
    return static_cast<trampoline_owner *>(ctx)->value; // expect: reloco-unsafe
  }
  static T &as_value(void *ctx) {
    return *static_cast<T *>(ctx); // expect: reloco-unsafe
  }
};
} // namespace c14

// case: good dependent_cast_to_void_pointer
// Into `void *` hides the type but aliases nothing, in a template as anywhere.
namespace c14 {
template <typename T> struct erases {
  static void *erase(T *p) { return static_cast<void *>(p); }
};
} // namespace c14
void good_dependent_cast_to_void_pointer() {
  int x = 0;
  sink(c14::erases<int>::erase(&x) != nullptr);
}
