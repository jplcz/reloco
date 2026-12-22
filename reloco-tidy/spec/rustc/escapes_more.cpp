// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// More of rustc's tests of borrows that escape a closure, and of values moved while a result that captured a
// borrow of them is still used (rust-lang/rust, tests/ui/borrowck; MIT or Apache-2.0). Each case names the upstream
// test it comes from. A function from another crate is a declaration whose body is unseen: its lifetimebound
// parameters say what its result borrows, as an `impl Trait` result capturing a lifetime does. `String` is
// `toy::str`.
//
// Not ported:
// - `impl Sized + Captures<'_> + 'static` results (rpit-static.rs) and associated types that relate several
//   lifetimes (cycles.rs same_args, differing_args): a C++ result type is concrete and carries no lifetimes.
//
// Rust:      E0505, E0521.
// Prevents:  a closure keeping the reference it was called with after the call; a value moved away while a result
//            still points into it.
// Derived:   see rules B5, B7 and D4.

// checks: reloco-borrow

#include "../core/toy.hpp"
#include "rules.hpp"

#include <utility>

using rules::sink;

// case: bad closure_pushes_its_argument_into_capture
// borrowck/issue-7573.rs: `let push_id = |installed_id: &CrateId| lines_to_use.push(installed_id);` keeps each
// argument, a local of `list_database`, in the captured vector (E0521).
namespace em {
// borrowck/issue-7573.rs: `struct CrateId { local_path: String, junk: String }`
struct crate_id {
  int n = 0;
};
// `fn list_database<F: FnMut(&CrateId)>(mut f: F)`: calls `f` with references to its own temporaries.
template <typename F> void list_database(F f) {
  for (int i = 0; i < 2; ++i) {
    const crate_id id{i};
    f(id); // expect: reloco-borrow
  }
}
} // namespace em

void bad_closure_pushes_its_argument_into_capture() {
  toy::vec<toy::ref<em::crate_id>> lines_to_use;
  em::list_database(
      [&lines_to_use](const em::crate_id &installed_id) { lines_to_use.push(toy::ref<em::crate_id>(installed_id)); });
  for (toy::ref<em::crate_id> &l : lines_to_use)
    sink(l.get().n);
}

// case: good closure_pushes_copies_into_capture
// borrowck/issue-7573.rs, keeping copies.
void good_closure_pushes_copies_into_capture() {
  toy::vec<int> lines_to_use;
  em::list_database([&lines_to_use](const em::crate_id &installed_id) { lines_to_use.push(installed_id.n); });
  sink(static_cast<int>(lines_to_use.size()));
}

namespace em_cross {
// borrowck/alias-liveness/captured-args-cross-crate.rs: functions of another crate whose results capture their
// argument (`late`, `early`, `type_param`), and one whose result does not (`uncaptured`).
toy::ref<toy::str> late(const toy::str &s [[clang::lifetimebound]]);
int uncaptured(toy::str &s);
inline void drop_str(toy::str s) { sink(s.size()); }
} // namespace em_cross

// case: bad moved_while_unseen_result_borrows_it
// borrowck/alias-liveness/captured-args-cross-crate.rs (late, early, type_param, rpitit_late, rpitit_early),
// alias-liveness/cycles.rs (grows_in_self_type): `let val = late(&s); drop(s); drop(val);` (E0505).
void bad_moved_while_unseen_result_borrows_it() {
  toy::str s(2);
  toy::ref<toy::str> val = em_cross::late(s); // expect: reloco-borrow @a
  em_cross::drop_str(std::move(s));           // expect: reloco-borrow @a
  sink(val.get().size());                     // expect: reloco-borrow @a
}

// case: good moved_while_unseen_result_borrows_nothing
// borrowck/alias-liveness/captured-args-cross-crate.rs (uncaptured)
void good_moved_while_unseen_result_borrows_nothing() {
  toy::str s(2);
  const int val = em_cross::uncaptured(s);
  em_cross::drop_str(std::move(s));
  sink(val);
}

// case: good closure_pushes_a_copy_into_capture
// borrowck/issue-7573.rs, fixed: the closure keeps a copy of the argument's value, which borrows nothing.
namespace em {
template <typename F> void list_numbers(F f) {
  for (int i = 0; i < 2; ++i) {
    const crate_id id{i};
    f(id);
  }
}
} // namespace em
void good_closure_pushes_a_copy_into_capture() {
  toy::vec<int> lines_to_use;
  em::list_numbers([&lines_to_use](const em::crate_id &installed_id) { lines_to_use.push(installed_id.n); });
  sink(static_cast<int>(lines_to_use.size()));
}
