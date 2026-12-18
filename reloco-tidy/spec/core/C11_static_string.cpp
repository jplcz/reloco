// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule C11: a pointer type marked static (RELOCO_STATIC_STR) points at storage that lives for the whole program.
// It carries no borrow, so it may outlive anything; in exchange, every value that enters one must be static: a
// string literal, __func__, a null pointer, the address of an object with static storage (a reference template
// argument has it), or another static string.
//
// Rust:      &'static str: "borrowed value does not live long enough ... argument requires that `s` is borrowed
//            for `'static`".
// Prevents:  a name or message pointer that outlives the buffer it was taken from.
// Declared:  by the mark, which the check proves; nothing else makes a pointer static.

#include "rules.hpp"

#include <memory>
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
RULES_UNSAFE("a string literal's characters, never written") const char letters[] = "abc";
inline const char *C11_STATIC name_of(int i) { return i == 0 ? "zero" : "other"; }
struct notes {
  RULES_UNSAFE("read only at constant indexes below 2") const char *C11_STATIC items[2] = { "a", "b" };
  const char *C11_STATIC at(int i) const { return i == 0 ? items[0] : items[1]; }
};
inline const char *C11_STATIC digits(bool upper) {
  const char *C11_STATIC d = upper ? "0123456789ABCDEF" : "0123456789abcdef";
  return d;
}
} // namespace c11

template <typename T, int N> struct c11_fixed {
  RULES_UNSAFE("indexed only through operator[], which clamps the index") T items[N] = {};
  const T &operator[](int i) const {
    if (i < 0 || i >= N)
      i = 0;
    RULES_UNSAFE("i is in [0, N), clamped above") { return items[i]; }
  }
};

template <int N> struct notes_holder {
  c11_fixed<const char *C11_STATIC, N> notes{};
  const char *C11_STATIC newest() const { return notes[0]; }
};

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
  RULES_UNSAFE("each label holds a non-empty static string") {
    sink(*a.get() + *b.get() + *c.get() + *d.get() + *e.get() + *f.get() + *g.get());
  }
}

// case: good static_string_outlives_its_holder run
void good_static_string_outlives_its_holder() {
  const char *C11_STATIC kept = nullptr;
  {
    const c11::label l("kept");
    kept = l.get(); // carries no borrow of `l`
  }
  RULES_UNSAFE("kept is a string literal") { sink(*kept); }
}

// case: bad buffer_passed_as_static_string run
void bad_buffer_passed_as_static_string() {
  const char *C11_STATIC kept = nullptr;
  {
    const std::string s(64, 's');
    const c11::label l(s.c_str()); // expect: reloco-static-string
    kept = l.get();
  }
  RULES_UNSAFE("assumes the pointer is still valid: the borrow check shows it is not") { sink(*kept); }
}

// case: bad local_array_returned_as_static_string
const char *C11_STATIC bad_local_array_returned_as_static_string() {
  static_cast<void>(0);
  const char local[] = "local"; // expect: reloco-unsafe
  sink(local[0]);
  return local; // expect: reloco-static-string
}

// case: bad assigned_from_plain_pointer
void bad_assigned_from_plain_pointer(const char *p) {
  const char *C11_STATIC kept = "x";
  kept = p; // expect: reloco-static-string
  RULES_UNSAFE("assumes the pointer is still valid: the borrow check shows it is not") { sink(*kept); }
}

// case: good unsafe_code_vouches_for_its_value
void good_unsafe_code_vouches_for_its_value(const char *p) {
  RULES_UNSAFE("the caller promised p is a non-empty static string") {
    const char *C11_STATIC kept = p;
    sink(*kept);
  }
}

// case: good template_container_of_static_strings
void good_template_container_of_static_strings() {
  notes_holder<2> h;
  sink(h.newest() == nullptr);
}

// case: bad template_returns_plain_pointer_as_static
template <class P> const char *C11_STATIC c11_as_static(P p) { return p; } // expect: reloco-static-string
void bad_template_returns_plain_pointer_as_static(const char *p) { sink(c11_as_static(p) != nullptr); }

// case: good reference_template_argument_is_static
// A pointer to a reference template argument is static: the language requires the argument to have static storage,
// which is how a static reference to a table is made (reloco::static_ref<T>::of<table>()).
namespace c11_table {
struct ops {
  int version = 1;
};
inline constexpr ops table{};
template <typename T> class static_ref {
public:
  template <T &Object> static constexpr static_ref of() { return static_ref(std::addressof(Object)); }
  T &get() const {
    RULES_UNSAFE("made only from a reference template argument") { return *object_; }
  }

private:
  constexpr explicit static_ref(T *C11_STATIC object) : object_(object) {}
  T *C11_STATIC object_;
};
struct holder { // holds a static reference: it borrows nothing
  static_ref<const ops> o;
};
} // namespace c11_table
c11_table::holder good_reference_template_argument_is_static() {
  const c11_table::holder h{c11_table::static_ref<const c11_table::ops>::of<c11_table::table>()};
  sink(h.o.get().version);
  return h;
}

// case: bad address_of_a_local_is_not_static
void bad_address_of_a_local_is_not_static() {
  const int local = 3;
  const int *C11_STATIC p = std::addressof(local); // expect: reloco-static-string
  RULES_UNSAFE("p points at local, alive here") { sink(*p); }
}
