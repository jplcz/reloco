// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule S3: C++26 `std::optional<T&>` is a view of its referent, not an owner: it borrows what it refers to, and
// what it hands out (`value()`, `*o`) borrows that referent, not the optional. Assignment and `reset()` point it
// elsewhere.
//
// Rust:      Option<&'a T>, Option<&'a mut T>.
// Prevents:  an optional reference outliving its referent, and a write to the referent while it is viewed.
// Stated:    facts/std.rfacts (`class optional<&T>`, `class optional<&mut T>`).
//
// std: c++26
// requires: __cpp_lib_optional >= 202506L (std::optional<T&>)

#include "rules.hpp"

#include <functional>
#include <optional>
#include <string>

using rules::sink;

// case: bad optional_ref_outlives_its_referent run
void bad_optional_ref_outlives_its_referent() {
  std::optional<const std::string &> o;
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
  const std::optional<const std::string &> o(s);
  s.clear(); // expect: reloco-borrow
  sink(static_cast<long>(o.value().size()));
}

// case: bad optional_ref_escapes run
// The optional refers to a local: returning it is returning `&s` (Rust: E0515).
void bad_optional_ref_escapes() {
  const auto view_of_a_local = [] {
    const std::string s(40, 'x');
    return std::optional<const std::string &>(s); // expect: reloco-borrow
  };
  sink(view_of_a_local().value().at(0));
}

// case: good value_borrows_the_referent run
// `o.value()` is the string itself: it outlives the optional it came through (Rust: `*o.as_ref().unwrap()`, a
// `&'a String`).
void good_value_borrows_the_referent() {
  const std::string s(40, 'x');
  const std::string &r = [&]() -> const std::string & {
    const std::optional<const std::string &> o(s);
    return o.value();
  }();
  sink(r.at(0));
}

// case: good shared_copies_view_the_same_referent run
// `Option<&T>` is Copy: each copy views the referent on its own, so the original may be reset or dropped.
void good_shared_copies_view_the_same_referent() {
  const std::string s(40, 'x');
  std::optional<const std::string &> o(s);
  const std::optional<const std::string &> p = o;
  o.reset();
  sink(p.value().at(0));
}

// case: bad mutable_copy_reborrows_the_original
// `Option<&mut T>` is not Copy: the copy is a reborrow of `o` (`o.as_deref_mut()`), so `o` may not be changed while
// the copy is used (Rust: E0506).
void bad_mutable_copy_reborrows_the_original() {
  std::string s(40, 'x');
  std::optional<std::string &> o(s);
  const std::optional<std::string &> p = o;
  o.reset(); // expect: reloco-borrow
  p.value().push_back('y');
  sink(static_cast<long>(s.size()));
}
