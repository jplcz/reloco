// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Pilot port of rustc's borrow-check UI tests (rust-lang/rust, tests/ui/borrowck and tests/ui/nll; MIT or
// Apache-2.0): errors E0499 (two mutable borrows), E0502 (a mutable and a shared borrow) and E0506 (assigning to a
// borrowed place), and the code non-lexical lifetimes accept. Each case names the upstream test it comes from; a
// Rust test that expects an error is a bad case, code it accepts a good one. `&T` is `const T &`, `&mut T` is
// `T &`, `Vec<T>` is `toy::vec<T>`, `&mut [T]` is `toy::span<T>`, a struct with a lifetime keeps a pointer or
// reference. rustc reports the conflicting access; reloco-tidy may report the later use of the borrow instead, so
// both lines form one group.
//
// Rust:      the borrow checker's own test suite.
// Prevents:  whatever those tests guard against.
// Derived:   see the B rules.

#include "../core/toy.hpp"
#include "rules.hpp"

using rules::sink;

namespace rc {
inline void capitalize(char &) {}
inline void capitalize(toy::span<char>) {}
inline void use(const int &x) { sink(x); }
inline void use_mut(int &x) { x += 1; }
template <typename T> void use_mut_of(T &) {}
} // namespace rc

// case: bad suggest_storing_local_var_for_vector
// borrowck/suggest-storing-local-var-for-vector.rs: `vec[vec.len() - 1] = 123` is fine in C++, where the index is
// evaluated before the element is borrowed; the Rust error is about IndexMut's two-phase autoref, so the port
// writes the borrow out.
void bad_suggest_storing_local_var_for_vector() {
  toy::vec<unsigned> vec;
  vec.push(0);
  unsigned &last = vec[0];
  vec.push(1); // expect: reloco-borrow @a
  last = 123;  // expect: reloco-borrow @a
}

// case: bad for_loop_head_linkage
// borrowck/borrowck-for-loop-head-linkage.rs
void bad_for_loop_head_linkage() {
  toy::vec<int> vector;
  vector.push(1);
  vector.push(2);
  for (int &x : vector) { // expect: reloco-borrow @a
    sink(x);
    vector.push(0); // expect: reloco-borrow @a
  }
}

// case: bad imm_ref_to_mut_rec_field
// borrowck/borrowck-imm-ref-to-mut-rec-field-issue-3162-c.rs
void bad_imm_ref_to_mut_rec_field() {
  int a = 3;
  int &b = a;
  {
    const int &c = b;
    a = 4;   // expect: reloco-borrow @a
    sink(c); // expect: reloco-borrow @a
  }
  sink(b);
}

// case: bad borrowck_scans_children
// borrowck/issue-58776-borrowck-scans-children.rs
void bad_borrowck_scans_children() {
  toy::str greeting(12, 'h');
  const toy::str &res = [&greeting]() -> const toy::str & {
    return [&greeting]() -> const toy::str & { return greeting; }();
  }();
  greeting = toy::str(11, 'd'); // expect: reloco-borrow @a
  sink(res.size());             // expect: reloco-borrow @a
}

// case: bad assign_through_reference_while_reborrowed
// nll/issue-57989.rs: `*x = 0` with `x: &i32` is also E0594 (writing through a shared reference), which C++ rejects
// as a const violation; the port keeps the E0506 part: a borrow of the reference itself (`let g = &x`).
void bad_assign_through_reference_while_reborrowed(int &x) {
  int &g = x;
  const int &h = g;
  x = 0;   // expect: reloco-borrow @a
  sink(h); // expect: reloco-borrow @a
}

// case: bad flatten_keeps_the_inner_borrow
// nll/issue-48803.rs
namespace rc {
template <typename T> const T &flatten(const T *const &x [[clang::lifetimebound]]) {
  RULES_UNSAFE("x points to a live T: the caller's borrow") { return *x; }
}
} // namespace rc
void bad_flatten_keeps_the_inner_borrow() {
  int x = 1;
  const int *y = &x;
  const int &w = rc::flatten(y);
  x = 2;   // expect: reloco-borrow @a
  sink(w); // expect: reloco-borrow @a
}

// case: bad two_phase_sneaky
// borrowck/two-phase-sneaky.rs: the argument mutates the vector whose element the call borrows.
namespace rc {
inline int push_and_get(toy::vec<int> &v) {
  v.push(9);
  return 1;
}
inline void add(int &to, int n) { to += n; }
} // namespace rc
void bad_two_phase_sneaky() {
  toy::vec<int> v;
  v.push(0);
  int &first = v[0];
  rc::add(first, rc::push_and_get(v)); // expect: reloco-borrow
}

// case: bad maybe_initialized_drop
// nll/maybe-initialized-drop.rs: a value with a destructor that uses its borrow keeps it until it is destroyed.
namespace rc {
class wrap {
  int *p;

public:
  explicit wrap(int &x [[clang::lifetimebound]]) : p(&x) {}
  wrap(const wrap &) = delete;
  wrap &operator=(const wrap &) = delete;
  ~wrap() {
    RULES_UNSAFE("p is the int this object borrows, kept alive by the borrow check") { *p += 1; }
  }
};
} // namespace rc
void bad_maybe_initialized_drop() {
  int x = 0;
  rc::wrap w(x);
  x = 1; // expect: reloco-borrow
}

// case: good maybe_initialized_drop_after_scope
// The same without the destructor in the way: the wrapper ends first.
void good_maybe_initialized_drop_after_scope() {
  int x = 0;
  {
    rc::wrap w(x);
  }
  x = 1;
  sink(x);
}

// case: bad drop_in_loop
// borrowck/drop-in-loop.rs: reassigning a guard in a loop; its old value's destructor still uses the borrow.
namespace rc {
struct wrapper_with_drop {
  bool *p;
  explicit wrapper_with_drop(bool &b [[clang::lifetimebound]]) : p(&b) {}
  wrapper_with_drop &operator=(wrapper_with_drop &&o) noexcept {
    p = o.p;
    return *this;
  }
  ~wrapper_with_drop() {
    RULES_UNSAFE("p is the bool this object borrows, kept alive by the borrow check") { sink(*p ? 1 : 0); }
  }
};
} // namespace rc
void bad_drop_in_loop() {
  bool base = true;
  rc::wrapper_with_drop wrapper(base);
  for (int i = 0; i < 2; ++i) {
    base = false; // expect: reloco-borrow @a
    // E0499 too: the old wrapper, dropped by the assignment, still holds base.
    wrapper = rc::wrapper_with_drop(base); // expect: reloco-borrow @a
  }
}

// case: bad unboxed_closure_read_while_borrowed_mutably
// borrowck/borrowck-unboxed-closures.rs (a): calling a closure while `g = &mut f` is alive. Rust rejects it (E0502)
// for the declared `&mut`, whatever `use_mut_of` does with it.
void bad_unboxed_closure_read_while_borrowed_mutably() {
  int n = 0;
  auto f = [&n](int a, int b) { return n + a + b; };
  auto &g = f;
  sink(f(1, 2)); // expect: reloco-borrow
  rc::use_mut_of(g);
}

// case: bad assign_while_borrowed_then_returned
// borrowck/issue-52713-bug.rs
int bad_assign_while_borrowed_then_returned_impl(bool early) {
  int x = 22;
  const int &y = x;
  if (early)
    return x;
  x += 1;  // expect: reloco-borrow @a
  sink(y); // expect: reloco-borrow @a
  return 0;
}
void bad_assign_while_borrowed_then_returned() { sink(bad_assign_while_borrowed_then_returned_impl(false)); }

// case: bad shared_reborrow_while_outer_is_mutably_borrowed
// nll/borrowed-referent-issue-38899.rs
namespace rc {
struct block {
  const unsigned char *current;
  const unsigned char *unrelated;
};
} // namespace rc
void bad_shared_reborrow_while_outer_is_mutably_borrowed(rc::block *&b) {
  rc::block *&x = b;
  const unsigned char *const *p = nullptr;
  RULES_UNSAFE("b points to a live block") { p = &b->current; } // expect: reloco-borrow @a
  x = nullptr;                                                  // expect: reloco-borrow @a
  sink(p != nullptr ? 1 : 0);                                   // expect: reloco-borrow @a
}

// case: bad cannot_nest_mut_self_calls
// borrowck/two-phase-cannot-nest-mut-self-calls.rs
namespace rc {
inline std::size_t push_index(toy::vec<int> &v) {
  v.push(2);
  return 0;
}
inline int get(const toy::vec<int> &v, const int &at, std::size_t) { return v.size() > 0 ? at : 0; }
} // namespace rc
void bad_cannot_nest_mut_self_calls() {
  toy::vec<int> vec;
  vec.push(0);
  sink(rc::get(vec, vec[0], rc::push_index(vec))); // expect: reloco-borrow
}

// case: bad drop_of_moved_out_part
// nll/maybe-initialized-drop-implicit-fragment-drop.rs: the part moved out still borrows until it dies.
namespace rc {
struct foo {
  toy::str a;
  wrap b;
};
} // namespace rc
void bad_drop_of_moved_out_part() {
  int x = 0;
  rc::foo f{toy::str(3), rc::wrap(x)};
  x = 1; // expect: reloco-borrow
}

// case: bad raw_address_of_borrowed
// borrowck/borrow-raw-address-of-borrowed.rs: taking a pointer is a borrow too.
void bad_raw_address_of_borrowed() {
  int x = 0;
  int &y = x;
  const int *p = &x;                                                                      // expect: reloco-borrow @a
  y = 1;                                                                                  // expect: reloco-borrow @a
  RULES_UNSAFE("reads through a pointer the borrow check knows is aliased") { sink(*p); } // expect: reloco-borrow @a
}

// case: bad assign_borrowed_ref_in_slice
// borrowck/cannot-assign-borrowed-ref-in-slice.rs
void bad_assign_borrowed_ref_in_slice() {
  int init = 0;
  int refr = 1;
  toy::vec<const int *> out;
  out.push(&init);
  for (const int *&val : out)
    val = &refr;
  refr = 3;                                                                     // expect: reloco-borrow @a
  RULES_UNSAFE("reads through the pointer the vector keeps") { sink(*out[0]); } // expect: reloco-borrow @a
}

// case: bad mutate_vec_while_iterating
// borrowck/mutate-vec-while-iterating.rs (both functions)
void bad_mutate_vec_while_iterating() {
  toy::vec<int> values;
  values.push(1);
  values.push(2);
  for (const int &value : values) { // expect: reloco-borrow @a
    if (value == 2)
      values.push(4); // expect: reloco-borrow @a
  }
}

// case: bad closure_use_after_assign
// nll/closure-use-spans.rs: a closure that uses a borrow is a use of it.
void bad_closure_use_after_assign(int x) {
  const int &y = x;
  x = 0;                      // expect: reloco-borrow @a
  sink([&y] { return y; }()); // expect: reloco-borrow @a
}

// case: bad closure_use_of_mutable_borrow_after_assign
// nll/closure-use-spans.rs (use_as_borrow_mut_capture)
void bad_closure_use_of_mutable_borrow_after_assign(int x) {
  int &y = x;
  x = 0;             // expect: reloco-borrow @a
  [&y] { y = 1; }(); // expect: reloco-borrow @a
}

// case: bad copied_struct_keeps_the_borrow
// borrowck/borrowck-assign-to-andmut-in-borrowed-loc.rs
namespace rc {
class s {
  int *pointer_;

public:
  explicit s(int &x [[clang::lifetimebound]]) : pointer_(&x) {}
  int &pointer() const {
    RULES_UNSAFE("pointer_ is the int this object borrows") { return *pointer_; }
  }
};
inline s copy_borrowed_ptr(s &p [[clang::lifetimebound]]) { return s(p.pointer()); }
} // namespace rc
void bad_copied_struct_keeps_the_borrow() {
  int x = 1;
  rc::s y(x);
  rc::s z = rc::copy_borrowed_ptr(y);
  y.pointer() += 1; // expect: reloco-borrow @a
  z.pointer() += 1; // expect: reloco-borrow @a
}

// case: good loan_vec_content_closure_reads
// borrowck/borrowck-loan-vec-content.rs (has_mut_vec_and_does_not_try_to_change_it)
namespace rc {
template <typename F> void takes_imm_elt(const int &v, F f) {
  sink(v);
  f();
}
} // namespace rc
void good_loan_vec_content_closure_reads() {
  toy::vec<int> v;
  v.push(1);
  v.push(2);
  rc::takes_imm_elt(v[0], [] {});
}

// case: bad loan_vec_content_closure_writes
// borrowck/borrowck-loan-vec-content.rs (has_mut_vec_but_tries_to_change_it)
void bad_loan_vec_content_closure_writes() {
  toy::vec<int> v;
  v.push(1);
  v.push(2);
  rc::takes_imm_elt(v[0], [&v] { v.push(4); }); // expect: reloco-borrow
}

// case: bad closures_in_loops_mutable_borrow
// nll/closures-in-loops.rs (repreated_mut_borrow)
void bad_closures_in_loops_mutable_borrow() {
  int x = 0;
  toy::vec<toy::fn<void()>> v;
  for (int i = 0; i < 2; ++i)
    v.push(toy::fn<void()>([&x] { x = 1; })); // expect: reloco-borrow
}

// case: bad mut_borrow_in_loop
// borrowck/mut-borrow-in-loop.rs: a function that keeps its mutable argument, called in a loop.
namespace rc {
struct keeper {
  int *at = nullptr;
  void keep(int &x [[clang::lifetime_capture_by(this)]]) { at = &x; }
};
} // namespace rc
void bad_mut_borrow_in_loop() {
  int arg = 0;
  rc::keeper k;
  for (int i = 0; i < 2; ++i) {
    k.keep(arg); // expect: reloco-borrow @a
    arg += 1;    // expect: reloco-borrow @a
  }
}

// case: bad two_phase_double_conflict
// borrowck/two-phase-reservation-sharing-interference-2.rs (double_conflicts)
namespace rc {
inline void extend(toy::vec<int> &v, const toy::vec<int> &from) {
  for (std::size_t i = 0; i < from.size(); ++i)
    v.push(from[i]);
}
} // namespace rc
void bad_two_phase_double_conflict() {
  toy::vec<int> v;
  v.push(0);
  const toy::vec<int> &shared = v;
  rc::extend(v, shared); // expect: reloco-borrow
}

// case: good two_phase_reservation_allowed
// borrowck/two-phase-reservation-sharing-interference-2.rs (reservation_allowed)
void good_two_phase_reservation_allowed() {
  toy::vec<int> v;
  v.push(0);
  const toy::vec<int> &shared = v;
  v.push(static_cast<int>(shared.size()));
}

// case: bad loan_ends_mid_block_pair
// nll/loan_ends_mid_block_pair.rs (nll_fail)
namespace rc {
struct triple {
  char a, b, c;
};
} // namespace rc
void bad_loan_ends_mid_block_pair() {
  rc::triple data{'a', 'b', 'c'};
  char &c = data.a;
  rc::capitalize(c);
  data.a = 'e';      // expect: reloco-borrow @a
  data.a = 'f';      // expect: reloco-borrow @a
  rc::capitalize(c); // expect: reloco-borrow @a
}

// case: good loan_ends_mid_block_pair
// nll/loan_ends_mid_block_pair.rs (nll_ok)
void good_loan_ends_mid_block_pair() {
  rc::triple data{'a', 'b', 'c'};
  char &c = data.a;
  rc::capitalize(c);
  data.a = 'e';
  data.a = 'f';
  sink(data.a);
}

// case: bad loan_ends_mid_block_vec
// nll/loan_ends_mid_block_vec.rs (nll_fail)
void bad_loan_ends_mid_block_vec() {
  toy::vec<char> data;
  data.push('a');
  toy::span<char> slice(data);
  rc::capitalize(slice);
  data.push('d');        // expect: reloco-borrow @a
  rc::capitalize(slice); // expect: reloco-borrow @a
}

// case: good loan_ends_mid_block_vec
// nll/loan_ends_mid_block_vec.rs (nll_ok)
void good_loan_ends_mid_block_vec() {
  toy::vec<char> data;
  data.push('a');
  toy::span<char> slice(data);
  rc::capitalize(slice);
  data.push('d');
  data.push('e');
}

// case: good region_ends_after_if_condition
// nll/region-ends-after-if-condition.rs (foo1)
namespace rc {
struct my_struct {
  toy::str field;
};
} // namespace rc
void good_region_ends_after_if_condition() {
  rc::my_struct m{toy::str(5)};
  const toy::str &value = m.field;
  if (value.size() == 0)
    m.field = toy::str(13);
}

// case: bad region_used_after_if_body
// nll/region-ends-after-if-condition.rs (foo2)
void bad_region_used_after_if_body() {
  rc::my_struct m{toy::str(5)};
  const toy::str &value = m.field;
  if (value.size() == 5)
    m.field = toy::str(13); // expect: reloco-borrow @a
  sink(value.size());       // expect: reloco-borrow @a
}

// case: bad return_from_loop
// nll/return_from_loop.rs (nll_fail)
void bad_return_from_loop() {
  rc::my_struct m{toy::str(5)};
  toy::str &value = m.field;
  for (;;) {
    m.field = toy::str(13); // expect: reloco-borrow @a
    sink(value.size());     // expect: reloco-borrow @a
    return;
  }
}

// case: good return_from_loop
// nll/return_from_loop.rs (nll_ok)
void good_return_from_loop() {
  rc::my_struct m{toy::str(5)};
  toy::str &value = m.field;
  (void)value;
  for (;;) {
    m.field = toy::str(13);
    return;
  }
}
