// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule A6: `reloco::optional<T&>` is a view of its referent, not an owner: it borrows what it refers to, and what it
// hands out (`value()`, `*o`, `o->`) borrows that referent, not the optional. Assignment and `reset()` point it
// elsewhere. The same cases as rule S3, for reloco's own optional reference.
//
// Rust:      Option<&'a T>, Option<&'a mut T>.
// Prevents:  an optional reference outliving its referent, and a write to the referent while it is viewed.
// Derived:   from reloco/optional_ref.hpp: a pointer class (RELOCO_POINTER) made from a reference it borrows.

#include "rules.hpp"

#include <reloco/optional.hpp>

#include <string>

using rules::sink;

// case: bad optional_ref_outlives_its_referent run
void bad_optional_ref_outlives_its_referent() {
  reloco::optional<const std::string &> o;
  {
    const std::string s(40, 'x');
    o = s; // expect: reloco-borrow
  }
  sink(o.value().at(0));
}

// case: bad referent_written_while_viewed
// Rust's E0502: `o` is a shared borrow of `s` while `s` is changed. The optional refers to the string object, not
// its buffer, so this is no memory error at run time; a view taken through it would be.
void bad_referent_written_while_viewed() {
  std::string s(40, 'x');
  const reloco::optional<const std::string &> o(s);
  s.clear(); // expect: reloco-borrow
  sink(static_cast<long>(o.value().size()));
}

// case: bad view_through_the_optional_outlives_a_write run
// A view of the referent's buffer, taken through the optional, while the referent is changed (E0502).
void bad_view_through_the_optional_outlives_a_write() {
  std::string s(40, 'x');
  const reloco::optional<const std::string &> o(s);
  const char *const text = o->c_str();
  s.assign(400, 'y'); // expect: reloco-borrow
  RULES_UNSAFE("text is a C string, read at its first character") { sink(*text); }
}

// case: bad optional_ref_escapes run
// The optional refers to a local: returning it is returning `&s` (Rust: E0515).
void bad_optional_ref_escapes() {
  const auto view_of_a_local = [] {
    const std::string s(40, 'x');
    return reloco::optional<const std::string &>(s); // expect: reloco-borrow
  };
  sink(view_of_a_local().value().at(0));
}

// case: good value_borrows_the_referent run
// `o.value()` is the string itself: it outlives the optional it came through (Rust: `*o.as_ref().unwrap()`, a
// `&'a String`).
void good_value_borrows_the_referent() {
  const std::string s(40, 'x');
  const std::string &r = [&]() -> const std::string & {
    const reloco::optional<const std::string &> o(s);
    return o.value();
  }();
  sink(r.at(0));
}

// case: good shared_copies_view_the_same_referent run
// `Option<&T>` is Copy: each copy views the referent on its own, so the original may be reset or dropped.
void good_shared_copies_view_the_same_referent() {
  const std::string s(40, 'x');
  reloco::optional<const std::string &> o(s);
  const reloco::optional<const std::string &> p = o;
  o.reset();
  sink(p.value().at(0));
}

// case: bad mutable_copy_reborrows_the_original
// `Option<&mut T>` is not Copy: the copy is a reborrow of `o` (`o.as_deref_mut()`), so `o` may not be changed while
// the copy is used (Rust: E0506).
void bad_mutable_copy_reborrows_the_original() {
  std::string s(40, 'x');
  reloco::optional<std::string &> o(s);
  const reloco::optional<std::string &> p = o;
  o.reset(); // expect: reloco-borrow
  p.value().push_back('y');
  sink(static_cast<long>(s.size()));
}
