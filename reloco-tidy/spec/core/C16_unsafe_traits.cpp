// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule C16: a trait whose specializations make a promise other code relies on for soundness is an unsafe trait,
// marked RELOCO_UNSAFE("what a specialization promises") on its primary template; a specialization that can be
// true is an unsafe implementation, marked RELOCO_UNSAFE("why it holds"). One that only says no (std::false_type)
// promises nothing. A class declared Sync (RELOCO_SYNC) promises that every change to it is synchronized, and is
// marked the same way.
//
// reloco::is_from_bytes (every bit pattern is a value, zerocopy's FromBytes) is such a trait whose specializations
// are derived, as #[derive(FromBytes)] is: one for a class whose bases and fields are all from bytes needs no mark.
//
// Rust:      unsafe trait / unsafe impl (Send, Sync, GlobalAlloc); negative impls (impl !Send) are safe;
//            #[derive(FromBytes)] checks every field.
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

namespace reloco {
template <typename T>
struct RULES_UNSAFE("a true specialization promises that every bit pattern of the type's size is one of its values")
    is_from_bytes : std::bool_constant<std::is_arithmetic_v<T> && !std::is_same_v<T, bool>> {};
template <typename T>
inline constexpr bool is_from_bytes_v = is_from_bytes<std::remove_cv_t<std::remove_all_extents_t<T>>>::value;
} // namespace reloco

namespace c16_bytes {
struct header {
  unsigned magic;
  unsigned short version;
  RULES_UNSAFE("a fixed tag the spec only reads") unsigned char tag[2];
};
struct packet {
  header head;
  RULES_UNSAFE("a fixed set the spec only reads") float values[4];
};
struct flagged {
  unsigned id;
  bool live;
};
struct linked {
  unsigned id;
  linked *next;
};
struct plain {
  unsigned id;
};
struct wraps {
  header head;
  plain extra;
};
enum class kind : unsigned char { a, b };
struct tagged {
  kind k;
  unsigned value;
};
template <typename T> struct box {
  T *p = nullptr;
};
} // namespace c16_bytes

// case: good from_bytes_derived_from_fields
template <> struct reloco::is_from_bytes<c16_bytes::header> : std::true_type {};
template <> struct reloco::is_from_bytes<c16_bytes::packet> : std::true_type {};
template <> struct reloco::is_from_bytes<c16_bytes::tagged> : std::true_type {};
void good_from_bytes_derived_from_fields() {
  sink(reloco::is_from_bytes_v<c16_bytes::packet> && reloco::is_from_bytes_v<const c16_bytes::header[3]>);
}

// case: bad from_bytes_with_a_bool_field
template <> struct reloco::is_from_bytes<c16_bytes::flagged> : std::true_type {}; // expect: reloco-unsafe
void bad_from_bytes_with_a_bool_field() { sink(reloco::is_from_bytes<c16_bytes::flagged>::value); }

// case: bad from_bytes_with_a_pointer_field
template <> struct reloco::is_from_bytes<c16_bytes::linked> : std::true_type {}; // expect: reloco-unsafe
void bad_from_bytes_with_a_pointer_field() { sink(reloco::is_from_bytes<c16_bytes::linked>::value); }

// case: bad from_bytes_with_an_undeclared_class_field
// wraps holds a plain, which is not declared from bytes: derive(FromBytes) needs each field FromBytes.
template <> struct reloco::is_from_bytes<c16_bytes::wraps> : std::true_type {}; // expect: reloco-unsafe
void bad_from_bytes_with_an_undeclared_class_field() { sink(reloco::is_from_bytes<c16_bytes::wraps>::value); }

// case: bad from_bytes_forwarded_for_another_type
template <typename T>
struct reloco::is_from_bytes<c16_bytes::box<T>> : reloco::is_from_bytes<T> {}; // expect: reloco-unsafe
void bad_from_bytes_forwarded_for_another_type() { sink(reloco::is_from_bytes<c16_bytes::box<int>>::value); }

// case: good from_bytes_unsafe_impl
namespace c16_bytes_unsafe {
struct state {
  unsigned id;
  bool live;
};
} // namespace c16_bytes_unsafe
template <>
struct RULES_UNSAFE("only ever read from a device that writes live as 0 or 1")
    reloco::is_from_bytes<c16_bytes_unsafe::state> : std::true_type {};
void good_from_bytes_unsafe_impl() { sink(reloco::is_from_bytes<c16_bytes_unsafe::state>::value); }

// case: good from_bytes_declared_by_macro
// RELOCO_FROM_BYTES(T) is the specialization, as #[derive(FromBytes)]; it is checked the same way.
#define RULES_FROM_BYTES(...)                                                                                          \
  template <> struct reloco::is_from_bytes<__VA_ARGS__> : std::true_type {}
namespace c16_bytes_macro {
struct sample {
  unsigned short channel;
  float level;
};
struct holder {
  sample *last;
};
} // namespace c16_bytes_macro
RULES_FROM_BYTES(c16_bytes_macro::sample);
void good_from_bytes_declared_by_macro() { sink(reloco::is_from_bytes_v<c16_bytes_macro::sample>); }

// case: bad from_bytes_macro_on_a_pointer_holder
RULES_FROM_BYTES(c16_bytes_macro::holder); // expect: reloco-unsafe
void bad_from_bytes_macro_on_a_pointer_holder() { sink(reloco::is_from_bytes_v<c16_bytes_macro::holder>); }

// case: good from_bytes_field_covered_by_a_generic_impl
// An impl for every `addr32<T>` (Rust: `unsafe impl<T> FromBytes for Addr32<T>`) covers a field of `addr32<const char>`.
namespace c16_bytes_generic {
template <typename T> struct addr32 {
  unsigned value;
};
template <typename A, typename B> struct both {
  A first;
  B second;
};
struct task {
  unsigned id;
  addr32<const char> name;
  addr32<void> stack;
};
struct mixed_task {
  both<unsigned, float> ids;
};
} // namespace c16_bytes_generic
template <typename T>
struct RULES_UNSAFE("its only field is an address, which any bits are")
    reloco::is_from_bytes<c16_bytes_generic::addr32<T>> : std::true_type {};
template <typename T>
struct RULES_UNSAFE("both halves are the same from-bytes type")
    reloco::is_from_bytes<c16_bytes_generic::both<T, T>> : reloco::is_from_bytes<T> {};
RULES_FROM_BYTES(c16_bytes_generic::task);
void good_from_bytes_field_covered_by_a_generic_impl() { sink(reloco::is_from_bytes_v<c16_bytes_generic::task>); }

// case: bad from_bytes_field_outside_the_generic_impl
// The impl for `both<T, T>` says nothing of `both<unsigned, float>`.
RULES_FROM_BYTES(c16_bytes_generic::mixed_task); // expect: reloco-unsafe
void bad_from_bytes_field_outside_the_generic_impl() {
  sink(reloco::is_from_bytes_v<c16_bytes_generic::mixed_task>);
}

// case: good from_bytes_field_of_a_forwarding_impl
// An impl that forwards to its element (Rust: `impl<T: FromBytes, const N: usize> FromBytes for [T; N]`) covers a
// field of `buffer<char, 16>`: char is from bytes, for any length.
namespace c16_bytes_forward {
template <typename T, unsigned N> struct buffer {
  RULES_UNSAFE("indexed only within N") T items[N];
};
struct named {
  unsigned id;
  buffer<char, 16> name;
};
struct flagged {
  buffer<bool, 4> flags;
};
} // namespace c16_bytes_forward
template <typename T, unsigned N>
struct RULES_UNSAFE("its only field is its N elements")
    reloco::is_from_bytes<c16_bytes_forward::buffer<T, N>> : reloco::is_from_bytes<std::remove_cv_t<T>> {};
RULES_FROM_BYTES(c16_bytes_forward::named);
void good_from_bytes_field_of_a_forwarding_impl() { sink(reloco::is_from_bytes_v<c16_bytes_forward::named>); }

// case: bad from_bytes_field_the_forwarding_impl_refuses
// The same impl forwards `buffer<bool, 4>` to bool, which is not from bytes.
RULES_FROM_BYTES(c16_bytes_forward::flagged); // expect: reloco-unsafe
void bad_from_bytes_field_the_forwarding_impl_refuses() {
  sink(reloco::is_from_bytes_v<c16_bytes_forward::flagged>);
}
