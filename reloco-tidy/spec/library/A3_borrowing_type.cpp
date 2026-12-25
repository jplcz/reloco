// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule A3: a class with a field that refers to memory it does not own (a pointer, reference, view, or a class with
// such a field) is a borrower: its objects may not outlive what the field refers to, and copying one copies the
// borrow.
//
// Rust:      a struct with a reference field must declare a lifetime parameter: struct View<'a> { s: &'a [i32] }.
// Prevents:  reading through a field after its target died, in an object the analyzer would otherwise treat as an
//            independent value.
// Derived:   from the field types. A type-erased carrier (a container holding an allocator handle, a function wrapper
//            holding a closure) does not make the type a borrower statically; its borrows follow each object (B6).
//            A class that frees what a field points to in its destructor owns it.
// Hint:      RELOCO_POINTER (borrows) or RELOCO_OWNER (owns through a pointer) must be written, so Clang's
//            -Wdangling sees the class as gsl::Pointer / gsl::Owner.

// checks: reloco-borrow,reloco-send-sync,reloco-static-string,reloco-uninit,reloco-unsafe,reloco-annotation

#include "rules.hpp"

#include <reloco/lifetime.hpp>
#include <reloco/span.hpp>
#include <reloco/vector.hpp>

#include <string>

using rules::sink;

// case: bad span_field_without_hint run
namespace a3_span {
struct view_box { // expect: reloco-annotation
  reloco::span<int> s;
  view_box() noexcept = default;
  explicit view_box(reloco::vector<int> &v RELOCO_LIFETIMEBOUND) noexcept : s(v) {}
};
} // namespace a3_span
void bad_span_field_without_hint() {
  a3_span::view_box b;
  {
    reloco::vector<int> v;
    for (int i = 0; i < 8; ++i)
      (void)v.try_push_back(i);
    b = a3_span::view_box(v); // expect: reloco-borrow @dies
  }
  sink(b.s[0]); // expect: reloco-borrow @dies
}

// case: good span_field_hinted run
namespace a3_span_ok {
struct RELOCO_POINTER view_box {
  reloco::span<int> s;
  explicit view_box(reloco::vector<int> &v RELOCO_LIFETIMEBOUND) noexcept : s(v) {}
};
} // namespace a3_span_ok
void good_span_field_hinted() {
  reloco::vector<int> v;
  for (int i = 0; i < 8; ++i)
    (void)v.try_push_back(i);
  const a3_span_ok::view_box b(v);
  sink(b.s[0]);
}

// case: bad nested_borrower_without_hint
namespace a3_nested {
struct RELOCO_POINTER cursor {
  reloco::span<const char> text;
  explicit cursor(const std::string &t RELOCO_LIFETIMEBOUND) noexcept : text(t.data(), t.size()) {}
};
struct reader { // expect: reloco-annotation
  cursor at; // holds a borrower, so it borrows too
  int line = 0;
  explicit reader(const std::string &t RELOCO_LIFETIMEBOUND) noexcept : at(t) {}
};
} // namespace a3_nested

// case: bad template_view_field_without_hint
namespace a3_template {
template <typename T> struct slice_of { // expect: reloco-annotation
  reloco::span<T> items;
  explicit slice_of(const reloco::vector<std::remove_const_t<T>> &v RELOCO_LIFETIMEBOUND) noexcept : items(v) {}
};
inline long a3_sum(const reloco::vector<int> &v) {
  const slice_of<const int> s{v};
  return static_cast<long>(s.items.size());
}
} // namespace a3_template

// case: bad reference_field_without_hint
namespace a3_ref {
struct holder { // expect: reloco-annotation
  const std::string &s;
  explicit holder(const std::string &t RELOCO_LIFETIMEBOUND) noexcept : s(t) {}
};
} // namespace a3_ref

// case: good owning_fields
namespace a3_owner {
struct record {
  std::string name;
  reloco::vector<int> values; // a container that owns its elements, even if it allocates from a handle
  int id = 0;
};
} // namespace a3_owner

// case: good owner_hinted
namespace a3_own {
struct RELOCO_OWNER buffer {
  char *data_ = nullptr;
  RULES_UNSAFE("data_ is the buffer's own allocation, freed once by the destructor") buffer() noexcept {
    RULES_UNSAFE("data_ is the buffer's own allocation, freed once by the destructor") { data_ = new char[16]; }
  }
  buffer(const buffer &) = delete;
  buffer &operator=(const buffer &) = delete;
  RULES_UNSAFE("data_ is the buffer's own allocation, freed once here") ~buffer() {
    RULES_UNSAFE("data_ is the buffer's own allocation, freed once here") { delete[] data_; }
  }
  char &first() RELOCO_LIFETIMEBOUND {
    RULES_UNSAFE("data_ holds 16 chars this object owns") { return data_[0]; }
  }
};
} // namespace a3_own
