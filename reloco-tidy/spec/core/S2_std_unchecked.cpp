// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule S2: the standard library's unchecked operations are unsafe functions, stated in reloco-tidy's std model as
// Rust's standard library declares its own (get_unchecked, from_raw_parts, Box::from_raw).
//
//  * Element access without a bound or emptiness check: operator[] (except a map's, which inserts), front(),
//    back(), top(), pop_front(), pop_back() and pop() of sequences, strings, views and adaptors.
//  * Dereferencing what may be null or empty: operator* and operator-> of unique_ptr, shared_ptr, optional and
//    expected, and operator[] of unique_ptr<T[]> and shared_ptr<T[]>.
//  * Members that trust a raw pointer: a constructor or member of an owner or view with a raw object-pointer
//    parameter (string_view(p, n), string(p), span(p, n), unique_ptr(p), reset(p), shared_ptr's aliasing
//    constructor, ...), unless the argument is a string literal or null, with a length that is known to fit if one
//    goes with it (string_view("abc", 9) reads past the end). span's iterator-pair constructors too.
//  * Iterators: dereferencing, stepping and subtracting a standard iterator, and container members that take one
//    (erase(pos), insert(pos, ...)). Range-for and the algorithms walk them for the code, and stay safe. An output
//    iterator (an inserter, ostream_iterator) is not: its `*` gives itself and its `++` does nothing.
//  * Algorithms that trust an iterator to have enough elements behind it: the target of copy, transform, merge, the
//    second range of a three-iterator equal, the count of copy_n and fill_n. A target that grows (back_inserter) is
//    safe. So is no algorithm whose range begins in one container and ends in another.
//  * A null pointer as the text of a std::string.
//
// The same holds for reloco's own views: spec/library/S2_raw_views.cpp.
//
// Checked alternatives stay safe: at(), value(), find(), get(), comparisons, size(), empty(), range-for.
//
// Rust:      slice::get_unchecked, Option::unwrap_unchecked, str::from_raw_parts, Box::from_raw.
// Prevents:  out-of-bounds access, null and empty dereferences, iterators walked past their end.
// Stated:    reloco-tidy's StdModel.

// checks: reloco-unsafe

#include "rules.hpp"

#include <algorithm>
#include <array>
#include <deque>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

using rules::sink;

// case: bad unchecked_element_access
void bad_unchecked_element_access(std::vector<int> &v, const std::array<int, 2> &a, std::deque<int> &d) {
  sink(v[0]);     // expect: reloco-unsafe
  sink(v.front()); // expect: reloco-unsafe
  sink(a.back());  // expect: reloco-unsafe
  d.pop_front();   // expect: reloco-unsafe
}

// case: good checked_element_access
void good_checked_element_access(std::vector<int> &v, std::map<int, int> &m, const std::string &s) {
  sink(v.at(0) + static_cast<int>(v.size()) + m[1] + static_cast<int>(s.at(0)));
}

// case: bad members_taking_an_iterator
void bad_members_taking_an_iterator(std::vector<int> &v) {
  v.erase(v.begin());     // expect: reloco-unsafe
  v.insert(v.begin(), 1); // expect: reloco-unsafe
}

// case: bad nullable_dereference
void bad_nullable_dereference(const std::unique_ptr<int> &u, const std::shared_ptr<int> &s,
                              const std::optional<int> &o) {
  sink(*u); // expect: reloco-unsafe
  sink(*s); // expect: reloco-unsafe
  sink(*o); // expect: reloco-unsafe
}

// case: good checked_nullable_access
void good_checked_nullable_access(const std::unique_ptr<int> &u, const std::optional<int> &o) {
  sink(u != nullptr && o.has_value() && o.value() != 0 && u.get() != nullptr);
  sink(o.value_or(0));
}

// case: bad constructors_that_trust_a_pointer
void bad_constructors_that_trust_a_pointer(const char *text, int *items) {
  const std::string_view v(text, 3);       // expect: reloco-unsafe
  const std::string s(text);               // expect: reloco-unsafe
  const std::span<int> sp(items, 2);       // expect: reloco-unsafe
  const std::unique_ptr<int> owner(items); // expect: reloco-unsafe
  sink(v.size() + s.size() + sp.size() + (owner != nullptr ? 1U : 0U));
}

// case: good literals_and_containers_make_views
void good_literals_and_containers_make_views(std::vector<int> &v) {
  const std::string_view a = "abc";
  const std::string b("def");
  const std::span<int> sp(v);
  auto u = std::make_unique<int>(3);
  u.reset();
  sink(a.size() + b.size() + sp.size());
}

// case: bad iterator_steps
void bad_iterator_steps(const std::vector<int> &v) {
  auto it = v.begin();
  ++it;            // expect: reloco-unsafe
  sink(*it);       // expect: reloco-unsafe
  sink(v.end() - v.begin()); // expect: reloco-unsafe
}

// case: good output_iterator_steps
// `*it` on an output iterator gives the iterator itself and `++it` does nothing: neither can go out of bounds.
void good_output_iterator_steps(std::vector<int> &v, std::ostringstream &os) {
  std::back_insert_iterator<std::vector<int>> in(v);
  *in = 1;
  ++in;
  std::ostream_iterator<int> out(os, " ");
  *out++ = 2;
}

// case: bad input_stream_iterator_dereference
// An input stream iterator at the end of its stream has no value to give (Rust's `next()` returns `None`).
void bad_input_stream_iterator_dereference(std::istringstream &is) {
  std::istream_iterator<int> it(is);
  sink(*it); // expect: reloco-unsafe
}

// case: good range_for_and_algorithms
void good_range_for_and_algorithms(const std::vector<int> &v) {
  int sum = 0;
  for (const int x : v)
    sum += x;
  sink(sum + static_cast<int>(v.begin() == v.end()));
}

// case: bad literal_with_a_length_past_its_end
std::string bad_literal_with_a_length_past_its_end(std::size_t n) {
  std::string s("x", 5);             // expect: reloco-unsafe
  s += std::string_view("x", 5);     // expect: reloco-unsafe
  s += std::string_view("abc", n);   // expect: reloco-unsafe
  s.append("x", 9);                  // expect: reloco-unsafe
  s += std::string_view(nullptr, 1); // expect: reloco-unsafe
  return s;
}

// case: good literal_with_a_length_that_fits
std::string good_literal_with_a_length_that_fits(std::size_t n) {
  std::string s("a\0b", 3);
  s += std::string_view("abc").substr(0, n);
  s.append("ab", 3); // with its terminator
  s += std::string_view(nullptr, 0);
  return s.find("ab", 700) == n ? s : std::string("x"); // where to start, no length
}

// case: bad algorithms_that_trust_the_room
void bad_algorithms_that_trust_the_room(const std::vector<int> &from, std::vector<int> &to) {
  std::copy(from.begin(), from.end(), to.begin());                                    // expect: reloco-unsafe
  std::transform(from.begin(), from.end(), to.begin(), [](int x) { return x + 1; });  // expect: reloco-unsafe
  std::fill_n(to.begin(), 9, 0);                                                      // expect: reloco-unsafe
  sink(static_cast<int>(std::equal(from.begin(), from.end(), to.begin())));           // expect: reloco-unsafe
}

// case: good algorithms_that_know_the_room
void good_algorithms_that_know_the_room(const std::vector<int> &from, std::vector<int> &to) {
  std::copy(from.begin(), from.end(), std::back_inserter(to));
  std::fill(to.begin(), to.end(), 0);
  sink(static_cast<int>(std::equal(from.begin(), from.end(), to.begin(), to.end())));
}

// case: bad range_of_two_containers
void bad_range_of_two_containers(std::vector<int> &a, std::vector<int> &b) {
  std::sort(a.begin(), b.end()); // expect: reloco-unsafe
}

// case: good range_of_one_container
void good_range_of_one_container(std::vector<int> &a) { std::sort(a.begin(), a.end()); }

// case: bad string_of_null
std::string bad_string_of_null() {
  std::string s(nullptr); // expect: reloco-unsafe
  s = nullptr;            // expect: reloco-unsafe
  return s;
}
