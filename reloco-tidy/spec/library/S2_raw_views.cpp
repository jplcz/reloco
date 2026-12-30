// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule S2, for reloco's own views: a `reloco::span` or `reloco::string_view` made from a raw pointer is an unsafe
// operation, as one of the standard library's is (spec/core/S2_std_unchecked.cpp), because its length, or the NUL that
// ends it, is only a claim. A literal, a container, an array and another view know their length, and stay safe.
//
// Rust:      slice::from_raw_parts, CStr::from_ptr.
// Prevents:  reads and writes past the end of what the pointer refers to.
// Derived:   from the class marked RELOCO_POINTER whose constructor takes an object pointer.

// checks: reloco-unsafe

#include "rules.hpp"

#include <reloco/array.hpp>
#include <reloco/span.hpp>
#include <reloco/string_view.hpp>

// case: bad span_of_a_pointer_and_a_length
std::size_t bad_span_of_a_pointer_and_a_length(const int *p, std::size_t n) {
  const reloco::span<const int> s(p, n); // expect: reloco-unsafe
  return s.size();
}

// case: bad text_of_a_pointer
std::size_t bad_text_of_a_pointer(const char *text) {
  const reloco::string_view s(text); // expect: reloco-unsafe
  return s.size();
}

// case: bad argument_that_becomes_a_text
std::size_t length_of(reloco::string_view s) { return s.size(); }
std::size_t bad_argument_that_becomes_a_text(const char *text) {
  return length_of(text); // expect: reloco-unsafe
}

// case: bad length_of_another_container
std::size_t bad_length_of_another_container(const reloco::array<char, 8> &a, const reloco::array<char, 16> &b) {
  const reloco::string_view s(a.data(), b.size()); // expect: reloco-unsafe
  return s.size();
}

// case: good literals_and_containers
std::size_t good_literals_and_containers(const reloco::array<char, 8> &a) {
  const reloco::string_view literal("text");
  const reloco::string_view all(a.as_span());
  const reloco::span<const char> some = a.as_span().first(3);
  return literal.size() + all.size() + some.size() + length_of("literal");
}

// case: good claim_that_is_stated
std::size_t good_claim_that_is_stated(const int *p, std::size_t n) {
  RULES_UNSAFE("the caller passes n elements at p") {
    const reloco::span<const int> s(p, n);
    return s.size();
  }
}
