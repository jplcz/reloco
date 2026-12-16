// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule C2: every element access is in bounds: an index the analyzer proves in range, or an access that checks it.
// Raw pointer arithmetic and C arrays, which carry no bounds, belong to unsafe code.
//
// Rust:      indexing panics when out of range; get_unchecked and pointer offsets are unsafe.
// Prevents:  buffer overflow and underflow.
// Derived:   value ranges of indices (loop bounds, comparisons with size()); which operators check (their bodies).
// Hint:      RELOCO_CHECKED on an operator that checks its argument.

#include "rules.hpp"

#include <reloco/array.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/vector.hpp>

#include <cstddef>
#include <vector>

using rules::sink;

// case: bad c_array_overflow run
void bad_c_array_overflow() {
  int a[4] = {1, 2, 3, 4}; // expect: reloco-no-c-array
  for (int i = 0; i <= 4; ++i)
    sink(a[i]);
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
  sink(v[i]); // expect: reloco-signed-index
}

// case: bad unchecked_operator run
namespace c2_buf {
class RELOCO_OWNER buffer {
public:
  buffer() noexcept : v_(4, 7) {}
  int &operator[](std::size_t i) noexcept { return v_.data()[i]; } // expect: reloco-checked-operator
private:
  std::vector<int> v_;
};
} // namespace c2_buf
void bad_unchecked_operator() {
  c2_buf::buffer b;
  sink(b[4]); // expect: reloco-checked-operator
}

// case: bad index_past_size run
void bad_index_past_size() {
  std::vector<int> v(4, 7);
  for (std::size_t i = 0; i <= v.size(); ++i)
    sink(v[i]); // expect: reloco-checked-operator|reloco-signed-index
}

// case: good index_below_size run
void good_index_below_size() {
  std::vector<int> v(4, 7);
  for (std::size_t i = 0; i < v.size(); ++i)
    sink(v[i]);
}

// case: good checked_access
void good_checked_access() {
  reloco::vector<int> v;
  (void)v.try_push_back(1);
  if (auto got = v.try_at(3))
    sink(got->get());
}
