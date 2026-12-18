// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule C2: every element access in safe code checks its index. An access that does not (std operator[], data()[i],
// raw pointer arithmetic) and C arrays, which carry no bounds, belong to unsafe code, however well the index is
// guarded around them.
//
// Rust:      indexing panics when out of range; get_unchecked, pointer offsets and C arrays behind raw pointers are
//            unsafe.
// Prevents:  buffer overflow and underflow.
// Derived:   which accessors check (their bodies, the standard library's table).

#include "rules.hpp"

#include <reloco/array.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/vector.hpp>

#include <cstddef>
#include <vector>

using rules::sink;

// case: bad c_array_overflow run
void bad_c_array_overflow() {
  int a[4] = {1, 2, 3, 4}; // expect: reloco-unsafe
  for (int i = 0; i <= 4; ++i)
    sink(a[i]); // expect: reloco-unsafe
}

// case: good fixed_array_in_range run
void good_fixed_array_in_range() {
  reloco::array<int, 4> a{1, 2, 3, 4};
  for (std::size_t i = 0; i < a.size(); ++i)
    sink(a[i]);
}

// case: bad negative_index run
void bad_negative_index() {
  std::vector<int> v(4, 7);
  const int i = rules::zero_int() - 1;
  sink(v[i]); // expect: reloco-unsafe
}

// case: bad unchecked_operator run
namespace c2_buf {
class RELOCO_OWNER buffer {
public:
  buffer() noexcept : v_(4, 7) {}
  int &operator[](std::size_t i) noexcept { return v_.data()[i]; } // expect: reloco-unsafe
private:
  std::vector<int> v_;
};
} // namespace c2_buf
void bad_unchecked_operator() {
  c2_buf::buffer b;
  sink(b[4]); // the unchecked access is inside the operator, where it is reported
}

// case: bad index_past_size run
void bad_index_past_size() {
  std::vector<int> v(4, 7);
  for (std::size_t i = 0; i <= v.size(); ++i)
    sink(v[i]); // expect: reloco-unsafe
}

// case: good index_below_size run
void good_index_below_size() {
  std::vector<int> v(4, 7);
  for (std::size_t i = 0; i < v.size(); ++i)
    sink(v.at(i)); // checked, as Rust's v[i]: the loop bound is not a proof the analyzer relies on
}

// case: good checked_access
void good_checked_access() {
  reloco::vector<int> v;
  (void)v.try_push_back(1);
  if (auto got = v.try_at(3))
    sink(got->get());
}
