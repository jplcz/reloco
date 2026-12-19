// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule B7: a closure borrows what it captures by reference from its creation for as long as the closure lives,
// mutably (exclusively, B1) when its body writes the capture, and calling it does what its body does to those
// captures.
//
// Rust:      closures borrow their captures from creation; an FnMut captures by &mut.
// Prevents:  calling a closure after a captured local died; a call invalidating a reference into a capture.
// Derived:   captures and the closure body.

#include "rules.hpp"

#include <reloco/inplace_function.hpp>

#include <functional>
#include <string>
#include <vector>

using rules::sink;

// case: bad std_function_outlives_capture run
void bad_std_function_outlives_capture() {
  std::function<long()> f;
  {
    std::string s(40, 'x');
    f = [&s]() { return static_cast<long>(s.size()); }; // expect: reloco-borrow @dies
  }
  sink(f()); // expect: reloco-borrow @dies
}

// case: good std_function_captures_copy run
void good_std_function_captures_copy() {
  std::function<long()> f;
  {
    std::string s(40, 'x');
    f = [s]() { return static_cast<long>(s.size()); };
  }
  sink(f());
}

// case: bad inplace_function_outlives_capture run
void bad_inplace_function_outlives_capture() {
  reloco::inplace_function<long()> f;
  {
    std::string s(40, 'x');
    f = [&s]() noexcept { return static_cast<long>(s.size()); }; // expect: reloco-borrow @dies
  }
  sink(f()); // expect: reloco-borrow @dies
}

// case: bad call_invalidates_reference run
void bad_call_invalidates_reference() {
  std::vector<int> v(1, 7);
  auto grow = [&]() {
    for (int i = 0; i < 64; ++i)
      v.push_back(i);
  };
  int &r = v.at(0); // expect: reloco-borrow @a
  grow();           // expect: reloco-borrow @a
  sink(r);
}

// case: good call_before_reference run
void good_call_before_reference() {
  std::vector<int> v(1, 7);
  auto grow = [&]() {
    for (int i = 0; i < 64; ++i)
      v.push_back(i);
  };
  grow();
  int &r = v.at(0);
  sink(r);
}

// case: good reading_closure_with_reference run
void good_reading_closure_with_reference() {
  std::vector<int> v(1, 7);
  auto size = [&]() { return static_cast<long>(v.size()); };
  const int &r = v.at(0);
  sink(size() + r); // the call only reads `v`, and `r` is a shared borrow
}
