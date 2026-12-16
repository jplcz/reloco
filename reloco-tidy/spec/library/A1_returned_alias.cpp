// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule A1: a function whose result borrows an argument (or the object it is called on) lends that argument to the
// caller, and the caller may not let the argument die or change while the result is used.
//
// Rust:      fn first<'a>(v: &'a Vec<T>) -> &'a T, with lifetime elision for the obvious cases.
// Prevents:  use after free of a result that refers into a temporary or a dead local.
// Derived:   from the body: what each `return` refers into, including views and objects that carry a borrow
//            (a container built from an allocator handle). Callers are checked against what the body does.
// Hint:      RELOCO_LIFETIMEBOUND must be written where the body returns a borrow, so Clang and other tools see it.
//            A missing or misplaced hint is reported; the analyzer does not rely on it.

#include "rules.hpp"

#include <reloco/arena_allocator.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/vector.hpp>

#include <optional>
#include <string>
#include <vector>

using rules::sink;

// case: bad accessor_without_hint run
namespace a1_accessor {
struct box {
  std::vector<int> items{1, 2, 3};
  const std::vector<int> &get() const { return items; } // expect: reloco-lifetime-annotations
};
inline box make_box() { return box{}; }
} // namespace a1_accessor
void bad_accessor_without_hint() {
  long t = 0;
  for (int v : a1_accessor::make_box().get()) // expect: reloco-borrow-check
    t += v;
  sink(t);
}

// case: good accessor_with_hint run
namespace a1_accessor_ok {
struct box {
  std::vector<int> items{1, 2, 3};
  const std::vector<int> &get() const RELOCO_LIFETIMEBOUND { return items; }
};
inline box make_box() { return box{}; }
} // namespace a1_accessor_ok
void good_accessor_with_hint() {
  long t = 0;
  const a1_accessor_ok::box b = a1_accessor_ok::make_box();
  for (int v : b.get())
    t += v;
  sink(t);
}

// case: bad second_parameter_returned run
namespace a1_pick {
// Elision cannot choose between two reference parameters; the body returns the second.
inline const std::string &pick(const std::string &a, const std::string &b) { // expect: reloco-lifetime-annotations
  (void)a;
  return b;
}
} // namespace a1_pick
void bad_second_parameter_returned() {
  const std::string keep(40, 'x');
  const std::string &r = a1_pick::pick(keep, std::string(40, 'y'));
  sink(r[0]); // expect: reloco-borrow-check
}

// case: bad hint_on_wrong_parameter run
namespace a1_wrong {
// The hint names `a`, the body returns `b`: the hint disagrees with the body.
inline const std::string &pick(const std::string &a RELOCO_LIFETIMEBOUND, const std::string &b) { // expect: reloco-lifetime-annotations
  (void)a;
  return b;
}
} // namespace a1_wrong
void bad_hint_on_wrong_parameter() {
  const std::string keep(40, 'x');
  const std::string &r = a1_wrong::pick(keep, std::string(40, 'y'));
  sink(r[0]); // expect: reloco-borrow-check
}

// case: good both_parameters_hinted run
namespace a1_both {
// Over-constraining is allowed, as in Rust: the caller keeps both alive.
inline const std::string &longer(const std::string &a RELOCO_LIFETIMEBOUND, const std::string &b RELOCO_LIFETIMEBOUND) {
  return a.size() >= b.size() ? a : b;
}
} // namespace a1_both
void good_both_parameters_hinted() {
  const std::string x(40, 'x');
  const std::string y(20, 'y');
  sink(a1_both::longer(x, y)[0]);
}

// case: good returns_a_copy run
namespace a1_copy {
inline std::string first_word(const std::string &a, const std::string &b) { return a.size() > b.size() ? a : b; }
} // namespace a1_copy
void good_returns_a_copy() {
  const std::string w = a1_copy::first_word(std::string(40, 'x'), std::string(4, 'y'));
  sink(w[0]);
}

// case: bad carrier_factory_without_hint run
namespace a1_factory {
// The returned container allocates from `a`: it borrows the arena as surely as a reference would.
inline reloco::vector<int> make_vec(reloco::arena_allocator &a) noexcept { // expect: reloco-lifetime-annotations
  return reloco::vector<int>(a.ref());
}
} // namespace a1_factory
void bad_carrier_factory_without_hint() {
  std::optional<reloco::vector<int>> keep;
  {
    reloco::arena_allocator arena{reloco::arena_allocator_context(1024)};
    keep.emplace(a1_factory::make_vec(arena)); // expect: reloco-borrow-check @dies
    for (int i = 0; i < 8; ++i)
      (void)keep->try_push_back(i);
  }
  sink((*keep)[0]); // expect: reloco-borrow-check @dies
}

// case: good carrier_factory_with_hint run
namespace a1_factory_ok {
inline reloco::vector<int> make_vec(reloco::arena_allocator &a RELOCO_LIFETIMEBOUND) noexcept {
  return reloco::vector<int>(a.ref());
}
} // namespace a1_factory_ok
void good_carrier_factory_with_hint() {
  reloco::arena_allocator arena{reloco::arena_allocator_context(1024)};
  std::optional<reloco::vector<int>> keep;
  keep.emplace(a1_factory_ok::make_vec(arena));
  for (int i = 0; i < 8; ++i)
    (void)keep->try_push_back(i);
  sink((*keep)[0]);
}

// case: bad c_str_of_temporary run
void bad_c_str_of_temporary() {
  // std::string::c_str is the library's accessor; its borrow of the temporary ends with the full expression.
  const char *p = std::string(40, 'x').c_str();
  sink(p[0]); // expect: reloco-borrow-check
}

// case: good c_str_of_local run
void good_c_str_of_local() {
  const std::string s(40, 'x');
  const char *p = s.c_str();
  sink(p[0]);
}
