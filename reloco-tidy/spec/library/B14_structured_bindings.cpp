// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule B14: a structured binding is a part of what it takes apart. A use of `a` in `auto [a, b] = f();` is a use of
// the first part of the hidden object, which holds the borrows of f()'s result. The parts are apart from each other.
//
// Rust:      let (a, b) = v.split_at(1);   let (a, b) = &mut pair;
// Prevents:  the errors of B1, B3, B4 and B5, when the values have been taken apart.
// Derived:   from the initializer; tuples (std::tuple_element), aggregates and arrays alike.

#include "rules.hpp"

#include <reloco/span.hpp>
#include <reloco/unique_ptr.hpp>
#include <reloco/vector.hpp>

#include <string>
#include <utility>
#include <vector>

using rules::sink;

namespace b14 {
struct halves {
  reloco::span<const int> a;
  reloco::span<const int> b;
};
inline halves cut(reloco::span<const int> s RELOCO_LIFETIMEBOUND) noexcept { return {s.first(1), s.subspan(1)}; }
} // namespace b14

// case: bad aggregate_parts_outlive_owner run
void bad_aggregate_parts_outlive_owner() {
  reloco::span<const int> kept;
  {
    const std::vector<int> v(64, 7);
    const auto [a, b] = b14::cut(v); // expect: reloco-borrow @dies
    kept = b;                        // expect: reloco-borrow @dies
  }
  sink(kept[0]); // expect: reloco-borrow @dies
}

// case: bad tuple_parts_outlive_owner run
void bad_tuple_parts_outlive_owner() {
  reloco::span<const int> kept;
  {
    const std::vector<int> v(64, 7);
    const auto [a, b] = reloco::span<const int>(v).split_at(1); // expect: reloco-borrow @dies
    kept = b;                                                   // expect: reloco-borrow @dies
  }
  sink(kept[0]); // expect: reloco-borrow @dies
}

// case: bad owner_changes_under_part run
void bad_owner_changes_under_part() {
  std::vector<int> v(64, 7);
  const auto [a, b] = reloco::span<const int>(v).split_at(1);
  v.resize(100000); // expect: reloco-borrow @grown
  sink(b[0]);       // expect: reloco-borrow @grown
}

// case: bad part_returned
reloco::span<const int> bad_part_returned() {
  const std::vector<int> v(64, 7);
  const auto [a, b] = reloco::span<const int>(v).split_at(1); // expect: reloco-borrow @out
  return a;                                                   // expect: reloco-borrow @out
}

// case: bad part_used_after_move
void bad_part_used_after_move(std::pair<reloco::unique_ptr<int>, int> p) {
  auto [x, y] = std::move(p);
  const auto z = std::move(x);
  sink(*x); // expect: reloco-borrow|reloco-unsafe
  sink(y);
}

// case: bad element_of_part_kept_while_it_grows
void bad_element_of_part_kept_while_it_grows(std::pair<std::vector<int>, int> &p) {
  auto &[x, y] = p;
  const int &first = x.at(0);
  x.push_back(1); // expect: reloco-borrow
  sink(first);
}

// case: bad views_of_the_same_part
void bad_views_of_the_same_part() {
  std::vector<int> v(64, 7);
  const auto [a, b] = reloco::span<int>(v).split_at(8);
  const reloco::span<int> to = b.subspan(1);
  const reloco::span<int> from = b.subspan(1);
  to[0] = 1; // expect: reloco-borrow
  sink(from[0]);
}

// case: bad views_of_either_part
void bad_views_of_either_part(bool first) {
  std::vector<int> v(64, 7);
  const auto [a, b] = reloco::span<int>(v).split_at(8);
  const reloco::span<int> to = b.subspan(1);
  const reloco::span<int> from = first ? a.subspan(0) : b.subspan(1);
  to[0] = 1; // expect: reloco-borrow
  sink(from[0]);
}

// case: bad view_set_to_the_other_part
void bad_view_set_to_the_other_part() {
  std::vector<int> v(64, 7);
  const auto [a, b] = reloco::span<int>(v).split_at(8);
  reloco::span<int> to = b.subspan(1);
  const reloco::span<int> from = a.subspan(0);
  to = a.subspan(0);
  to[0] = 1; // expect: reloco-borrow
  sink(from[0]);
}

// case: good owner_changes_after_last_use run
void good_owner_changes_after_last_use() {
  std::vector<int> v(64, 7);
  const auto [a, b] = reloco::span<const int>(v).split_at(1);
  sink(b[0]);
  v.resize(100000);
  sink(v.at(0));
}

// case: good tuple_parts_are_apart run
void good_tuple_parts_are_apart() {
  std::pair<std::vector<int>, std::vector<int>> p;
  auto &[x, y] = p;
  std::vector<int> &q = x;
  y.push_back(1);
  q.push_back(2);
  sink(x.at(0) + y.at(0));
}

// case: good aggregate_parts_are_apart
struct good_two {
  std::vector<int> a;
  std::vector<int> b;
};
void good_aggregate_parts_are_apart(good_two &p) {
  auto &[x, y] = p;
  std::vector<int> &q = x;
  y.push_back(1);
  q.push_back(2);
}

// case: good array_parts_are_apart
void good_array_parts_are_apart(std::vector<int> (&p)[2]) {
  auto &[x, y] = p;
  std::vector<int> &q = x;
  y.push_back(1);
  q.push_back(2);
}

// case: good loop_over_pairs run
void good_loop_over_pairs() {
  std::vector<std::pair<std::vector<int>, int>> all(3);
  for (auto &[list, count] : all) {
    list.push_back(count);
    ++count;
  }
  sink(all.at(0).second);
}

// case: good returned_part_of_parameter
reloco::span<const int> good_returned_part_of_parameter(reloco::span<const int> s RELOCO_LIFETIMEBOUND) noexcept {
  const auto [a, b] = s.split_at(1);
  return b;
}

// case: good views_of_two_parts run
void good_views_of_two_parts() {
  std::vector<int> v(64, 7);
  const auto [a, b] = reloco::span<int>(v).split_at(8);
  const reloco::span<int> to = b.subspan(1);
  for (const int x : a.subspan(1)) {
    to[0] = x;
  }
  for (const int x : a) {
    to[0] = x;
  }
  const reloco::span<int> from = a.subspan(1).first(2);
  to[1] = 2;
  sink(from[0]);
}

// case: good part_of_a_part_is_apart run
void good_part_of_a_part_is_apart() {
  std::vector<int> v(64, 7);
  const auto [a, rest] = reloco::span<int>(v).split_at(8);
  const auto [b, c] = rest.split_at(8);
  int &x = a[0];
  int &y = b[0];
  int &z = c[0];
  x = 1;
  y = 2;
  z = x;
  x = y;
  sink(z);
}

// case: bad part_of_a_part_overlaps_it
void bad_part_of_a_part_overlaps_it() {
  std::vector<int> v(64, 7);
  const auto [a, rest] = reloco::span<int>(v).split_at(8);
  const auto [b, c] = rest.split_at(8);
  int &x = rest[0];
  int &y = b[0];
  x = 1; // expect: reloco-borrow
  sink(y);
}

// case: good closures_with_a_part_each run
void good_closures_with_a_part_each() {
  std::vector<int> v(64, 7);
  const auto [a, b] = reloco::span<int>(v).split_at(8);
  int &x = a[0];
  int &y = b[0];
  const int by = 2;
  auto f = [&x, &by] { x += by; };
  auto g = [&y, &by] { y += by; };
  f();
  g();
  f();
  y = 1;
  f();
  sink(x);
}

// case: bad closures_with_the_same_part
void bad_closures_with_the_same_part() {
  std::vector<int> v(64, 7);
  const auto [a, b] = reloco::span<int>(v).split_at(8);
  int &x = b[0];
  int &y = b[1];
  auto f = [&x] { ++x; };
  y = 1; // expect: reloco-borrow
  f();
}

// case: bad closure_with_a_part_and_all_of_it
void bad_closure_with_a_part_and_all_of_it() {
  std::vector<int> v(64, 7);
  const auto [a, b] = reloco::span<int>(v).split_at(8); // expect: reloco-borrow @all
  int &x = a[0];
  int &y = b[0];
  auto f = [&x, &v] { x = v.at(20); }; // expect: reloco-borrow @all
  y = 1;                               // expect: reloco-borrow @all
  f();
}
