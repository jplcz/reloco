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

#include <reloco/array.hpp>
#include <reloco/inplace_function.hpp>
#include <reloco/span.hpp>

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

// case: good closure_reading_through_a_value_accessor run
// `buf.as_span()` taken as `span<const char>` is Rust's `buf.as_slice()`: the closure borrows buf shared, so buf is
// still readable while the closure lives.
void good_closure_reading_through_a_value_accessor() {
  reloco::array<char, 8> buf{};
  auto length = [&buf]() noexcept {
    const reloco::span<const char> chars = buf.as_span();
    return chars.size();
  };
  const std::size_t a = buf.size();
  sink(static_cast<long>(a + length()));
}

// case: bad closure_reading_buffer_written_after_creation
// The closure borrows buf from its creation: writing buf before calling it is Rust's E0506.
void bad_closure_reading_buffer_written_after_creation() {
  reloco::array<char, 8> buf{};
  auto length = [&buf]() noexcept {
    const reloco::span<const char> chars = buf.as_span();
    return chars.size();
  };
  buf[0] = 'x'; // expect: reloco-borrow
  sink(static_cast<long>(length()));
}

// case: good closure_calls_its_object_and_writes_another_capture run
// In a lambda's body, `this` is the enclosing object reached through the captured `this`, not the closure: calling
// a member on it while writing through another capture touches two different things (Rust: `|| { self.f(out) }`
// with `self` and `out` borrowed separately).
namespace b7_this {
struct writer {
  int scale = 2;
  void put(std::vector<int> &out, int v) const { out.push_back(v * scale); }
  void run(std::vector<int> &out) const {
    auto each = [this, &out](int v) { put(out, v); };
    each(1);
    each(2);
  }
};
} // namespace b7_this
void good_closure_calls_its_object_and_writes_another_capture() {
  std::vector<int> out;
  const b7_this::writer w;
  w.run(out);
  sink(static_cast<long>(out.size()));
}

// case: good closure_reads_elements_of_its_object
// A `[this]` closure that only reads elements of a member container (`items_[i].n`, `items_[i] == items_[j]`)
// borrows the object shared (Rust: `|i| self.items[i].n`, an `Fn` closure), though clang picks the mutable
// `operator[]` where the object is not const.
namespace b7_read {
struct item {
  int n = 0;
  bool operator==(const item &o) const { return n == o.n; }
};
struct holder {
  reloco::array<item, 2> items_{};
  int count_ = 0;
  void run() {
    const auto same = [this](std::size_t i, std::size_t j) noexcept {
      return items_[i].n == items_[j].n && items_[i] == items_[j];
    };
    if (same(0, 1))
      count_ = 1;
  }
};
} // namespace b7_read
void good_closure_reads_elements_of_its_object() {
  b7_read::holder h;
  h.run();
  sink(static_cast<long>(h.count_));
}
