// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule C11: a pointer type marked static (RELOCO_STATIC_STR) points at storage that lives for the whole program.
// It carries no borrow, so it may outlive anything; in exchange, every value that enters one must be static: a
// string literal, __func__, a null pointer, the address of an object with static storage, or another static
// string.
//
// Rust:      &'static str: "borrowed value does not live long enough ... argument requires that `s` is borrowed
//            for `'static`".
// Prevents:  a name or message pointer that outlives the buffer it was taken from.
// Declared:  by the mark, which the check proves; nothing else makes a pointer static.

#include "rules.hpp"

#include <string>

using rules::sink;

#define C11_STATIC [[clang::annotate_type("reloco_static_str")]]

namespace c11 {
struct label {
  const char *C11_STATIC text = "none";
  explicit label(const char *C11_STATIC t) : text(t) {}
  const char *C11_STATIC get() const { return text; }
};
constexpr const char *greeting = "hello";
const char letters[] = "abc";
inline const char *C11_STATIC name_of(int i) { return i == 0 ? "zero" : "other"; }
struct notes {
  const char *C11_STATIC items[2] = {"a", "b"};
  const char *C11_STATIC at(int i) const { return items[i]; }
};
inline const char *C11_STATIC digits(bool upper) {
  const char *C11_STATIC d = upper ? "0123456789ABCDEF" : "0123456789abcdef";
  return d;
}
} // namespace c11

// case: good literals_and_static_objects run
void good_literals_and_static_objects() {
  const c11::label a("literal");
  const c11::label b(__func__);
  const c11::label c(c11::greeting);
  const c11::label d(c11::letters);
  const c11::label e(c11::name_of(1));
  const c11::notes n;
  const c11::label f(n.at(1));
  const c11::label g(c11::digits(true));
  sink(a.get()[0] + b.get()[0] + c.get()[0] + d.get()[0] + e.get()[0] + f.get()[0] + g.get()[0]);
}

// case: good static_string_outlives_its_holder run
void good_static_string_outlives_its_holder() {
  const char *C11_STATIC kept = nullptr;
  {
    const c11::label l("kept");
    kept = l.get(); // carries no borrow of `l`
  }
  sink(kept[0]);
}

// case: bad buffer_passed_as_static_string run
void bad_buffer_passed_as_static_string() {
  const char *C11_STATIC kept = nullptr;
  {
    const std::string s(64, 's');
    const c11::label l(s.c_str()); // expect: reloco-static-string
    kept = l.get();
  }
  sink(kept[0]);
}

// case: bad local_array_returned_as_static_string
const char *C11_STATIC bad_local_array_returned_as_static_string() {
  static_cast<void>(0);
  const char local[] = "local";
  sink(local[0]);
  return local; // expect: reloco-static-string
}

// case: bad assigned_from_plain_pointer
void bad_assigned_from_plain_pointer(const char *p) {
  const char *C11_STATIC kept = "x";
  kept = p; // expect: reloco-static-string
  sink(kept[0]);
}

// case: good unsafe_code_vouches_for_its_value
void good_unsafe_code_vouches_for_its_value(const char *p) {
#pragma region reloco_unsafe_begin
  const char *C11_STATIC kept = p; // the caller promised `p` is static
#pragma endregion reloco_unsafe_end
  sink(kept[0]);
}
