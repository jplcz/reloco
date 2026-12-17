// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule C16: a trait whose specializations make a promise other code relies on for soundness is an unsafe trait,
// marked RELOCO_UNSAFE("what a specialization promises") on its primary template; a specialization that can be
// true is an unsafe implementation, marked RELOCO_UNSAFE("why it holds"). One that only says no (std::false_type)
// promises nothing. A class declared Sync (RELOCO_SYNC) promises that every change to it is synchronized, and is
// marked the same way.
//
// Rust:      unsafe trait / unsafe impl (Send, Sync, GlobalAlloc); negative impls (impl !Send) are safe.
// Prevents:  memory errors in code that trusts the promise: relocating an object by copying its bytes when it
//            refers to its own address, sharing an object between threads when its changes race.
// Declared:  [[clang::annotate("reloco_unsafe", "reason")]] (RELOCO_UNSAFE("reason")) on the class.

// checks: reloco-unsafe

#include "rules.hpp"

#include <type_traits>

using rules::sink;

namespace c16 {
template <typename T>
struct RULES_UNSAFE("a true specialization promises that copying the object's bytes to a new address moves it")
    relocatable : std::is_trivially_copyable<T> {};
template <typename T> struct ordered : std::false_type {}; // a safe trait: a wrong answer is a wrong answer
template <typename T> inline constexpr bool relocatable_v = relocatable<T>::value;

struct handle {
  int *p = nullptr;
  ~handle() {}
};
} // namespace c16

// case: bad unmarked_specialization
namespace c16_bad {
struct owner {
  ~owner() {}
};
} // namespace c16_bad
template <> struct c16::relocatable<c16_bad::owner> : std::true_type {}; // expect: reloco-unsafe
void bad_unmarked_specialization() { sink(c16::relocatable_v<c16_bad::owner> ? 1 : 0); }

// case: good marked_specialization
template <>
struct RULES_UNSAFE("handle holds only a pointer to memory it does not own, never to itself")
    c16::relocatable<c16::handle> : std::true_type {};
void good_marked_specialization() { sink(c16::relocatable_v<c16::handle> ? 1 : 0); }

// case: good negative_specialization
namespace c16_self {
struct self_ref {
  self_ref *me = this;
};
} // namespace c16_self
template <> struct c16::relocatable<c16_self::self_ref> : std::false_type {};
void good_negative_specialization() { sink(c16::relocatable_v<c16_self::self_ref> ? 1 : 0); }

// case: bad conditional_specialization
namespace c16_box {
template <typename T> struct box {
  T *p = nullptr;
  ~box() {}
};
} // namespace c16_box
template <typename T> struct c16::relocatable<c16_box::box<T>> : c16::relocatable<T> {}; // expect: reloco-unsafe
void bad_conditional_specialization() { sink(c16::relocatable_v<c16_box::box<int>> ? 1 : 0); }

// case: good specialization_of_a_safe_trait
template <> struct c16::ordered<int> : std::true_type {};
void good_specialization_of_a_safe_trait() { sink(c16::ordered<int>::value ? 1 : 0); }

// case: bad sync_without_reason
namespace c16_sync {
struct [[clang::annotate("reloco_sync")]] counter { // expect: reloco-unsafe
  int hits = 0;
};
} // namespace c16_sync
void bad_sync_without_reason() { sink(c16_sync::counter{}.hits); }

// case: good sync_with_reason
namespace c16_sync_ok {
struct [[clang::annotate("reloco_sync")]] RULES_UNSAFE("hits is changed only under the caller's lock") counter {
  int hits = 0;
};
} // namespace c16_sync_ok
void good_sync_with_reason() { sink(c16_sync_ok::counter{}.hits); }
