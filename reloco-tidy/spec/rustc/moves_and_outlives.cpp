// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Port of rustc's borrow-check UI tests (rust-lang/rust, tests/ui/borrowck and tests/ui/nll; MIT or Apache-2.0):
// use after move (E0382, E0505), values that do not live long enough (E0597, E0716), references returned to a
// local or a temporary (E0515), and closures that outlive what they capture (E0373). Each case names the upstream
// test it comes from. A Rust move is `std::move` into a by-value parameter; a moved-from object may only be
// assigned or destroyed (rule B5). `Box<T>` is `toy::box<T>`, `String` is `toy::str`, `Vec<T>` is `toy::vec<T>`.
//
// Rust:      the borrow checker's own test suite.
// Prevents:  whatever those tests guard against.
// Derived:   see the B rules.

#include "../core/toy.hpp"
#include "rules.hpp"

#include <utility>

using rules::sink;

namespace mo {
template <typename T> void drop(T) {}
struct pair_of {
  toy::vec<int> a;
  int b = 0;
};
struct one {
  unsigned v;
};
inline const unsigned &gimme(const one &x [[clang::lifetimebound]]) { return x.v; }
inline const int &first_or(const toy::vec<int> &v [[clang::lifetimebound]], const int &d [[clang::lifetimebound]]) {
  return v.size() > 0 ? v[0] : d;
}
inline int id(int x) { return x; }
} // namespace mo

// case: bad move_subpaths_moves_root
// nll/move-subpaths-moves-root.rs: moving a part, then the whole.
void bad_move_subpaths_moves_root() {
  mo::pair_of x;
  mo::drop(std::move(x.a));
  mo::drop(std::move(x)); // expect: reloco-borrow
}

// case: bad use_after_move_after_reinit_and_move
// borrowck/borrowck-reinit.rs
void bad_use_after_move_after_reinit_and_move() {
  auto x = toy::box<int>::make(0);
  auto u = std::move(x);
  x = toy::box<int>::make(1);
  mo::drop(std::move(x));
  sink(*x); // expect: reloco-borrow
  sink(*u);
}

// case: good reinit_after_move
// borrowck/borrowck-reinit.rs: the reinitialisation itself is fine.
void good_reinit_after_move() {
  auto x = toy::box<int>::make(0);
  auto u = std::move(x);
  x = toy::box<int>::make(1);
  sink(*x + *u);
}

// case: bad borrow_of_moved_vector
// borrowck/borrow-of-moved-value-in-for-loop-61108.rs: `for l in bad_letters` moves the vector.
void bad_borrow_of_moved_vector() {
  toy::vec<char> bad_letters;
  bad_letters.push('e');
  mo::drop(std::move(bad_letters));
  bad_letters.push('s'); // expect: reloco-borrow
}

// case: bad moved_value_captured_by_closure
// borrowck/moved-value-in-closure-suggestion-64559.rs
void bad_moved_value_captured_by_closure() {
  toy::vec<bool> orig;
  mo::drop(std::move(orig));
  auto closure = [o = std::move(orig)]() { return o.size(); }; // expect: reloco-borrow
  sink(static_cast<long>(closure()));
}

// case: bad temporary_default_outlived
// borrowck/issue-11493.rs: `x.as_ref().unwrap_or(&id(5))`, the temporary dies with the statement.
void bad_temporary_default_outlived() {
  toy::vec<int> x;
  const int &y = mo::first_or(x, mo::id(5)); // expect: reloco-borrow @a
  sink(y);                                   // expect: reloco-borrow @a
}

// case: bad borrow_of_block_local_escapes_block
// borrowck/borrow-checker-lifetime-error-46471.rs, nll/issue-52534-2.rs
void bad_borrow_of_block_local_escapes_block() {
  const int *y = nullptr;
  {
    int z = 0;
    y = &z; // expect: reloco-borrow @a
  }
  RULES_UNSAFE("reads through a pointer the borrow check shows dangling") { sink(*y); } // expect: reloco-borrow @a
}

// case: good parameter_returned_while_local_borrow_ends
// nll/issue-52534-2.rs: returning the parameter itself is fine.
const unsigned &good_parameter_returned_impl(const unsigned &x [[clang::lifetimebound]]) {
  {
    const unsigned z = 32;
    const unsigned &y = z;
    sink(y);
  }
  return x;
}
void good_parameter_returned_while_local_borrow_ends() {
  const unsigned v = 1;
  sink(good_parameter_returned_impl(v));
}

// case: bad borrowed_local_error
// nll/borrowed-local-error.rs: the argument is a local of a block that ends before the result is used.
void bad_borrowed_local_error() {
  const unsigned *x = nullptr;
  {
    const mo::one v{22};
    x = &mo::gimme(v); // expect: reloco-borrow @a
  }
  RULES_UNSAFE("reads through a pointer the borrow check shows dangling") { sink(*x); } // expect: reloco-borrow @a
}

// case: bad borrowed_temporary_error
// nll/borrowed-temporary-error.rs, nll/borrowed-universal-error.rs
void bad_borrowed_temporary_error() {
  const unsigned &x = mo::gimme(mo::one{22}); // expect: reloco-borrow @a
  sink(x);                                    // expect: reloco-borrow @a
}

// case: bad use_of_field_after_whole_moved
// nll/issue-52669.rs
namespace mo {
struct a_struct {
  toy::str b;
};
inline void foo(a_struct) {}
} // namespace mo
void bad_use_of_field_after_whole_moved() {
  mo::a_struct a{toy::str(1)};
  a.b = toy::str(2);
  mo::foo(std::move(a));
  sink(static_cast<long>(a.b.size())); // expect: reloco-borrow
}

// case: good reference_iterated_twice
// borrowck/issue-83924.rs: Rust moves `v: &mut Vec` into the first loop, and accepts `&mut *v`. A C++ reference is
// not a value that moves; iterating it twice is the reborrow Rust's fix writes out.
void good_reference_iterated_twice() {
  toy::vec<int> values;
  values.push(10);
  values.push(11);
  toy::vec<int> &v = values;
  int max = 0;
  for (int n : v)
    max = n > max ? n : max;
  for (int &n : v)
    n = 100 * n / max;
  sink(values[0]);
}

// case: bad use_after_move_into_closure
// nll/closure-move-spans.rs (move_after_move, borrow_after_move)
void bad_use_after_move_into_closure(toy::str x) {
  auto f = [x = std::move(x)]() { return x.size(); };
  sink(static_cast<long>(x.size())); // expect: reloco-borrow
  sink(static_cast<long>(f()));
}

// case: good copy_outlives_original
// borrowck/clone-on-ref.rs (qux): a clone made through a reference does not borrow.
void good_copy_outlives_original() {
  toy::str x(3);
  const toy::str &a = x;
  toy::str b(a.size(), a[0]);
  mo::drop(std::move(x));
  sink(static_cast<long>(b.size()));
}

// case: bad field_of_moved_out_value_assigned
// borrowck/issue-54499-field-mutation-of-moved-out-with-mut.rs: Rust rejects assigning a part of a moved-out value.
namespace mo {
struct spair {
  toy::str x;
  int y = 0;
};
} // namespace mo
void bad_field_of_moved_out_value_assigned() {
  mo::spair v{toy::str(1), 0};
  mo::drop(std::move(v));
  v.x = toy::str(2);                         // expect: reloco-borrow @a
  v.y = 2;                                   // expect: reloco-borrow @a
  sink(static_cast<long>(v.x.size()) + v.y); // expect: reloco-borrow @a
}

// case: bad moved_on_one_branch_reinit_on_another
// borrowck/issue-83760.rs (test2)
void bad_moved_on_one_branch_reinit_on_another(bool cond) {
  auto foo = toy::box<int>::make(1);
  auto x = std::move(foo);
  if (cond)
    foo = toy::box<int>::make(2);
  auto y = std::move(foo); // expect: reloco-borrow
  sink(*x + *y);
}

// case: bad return_reference_to_local
// borrowck/borrowck-local-borrow-outlives-fn.rs, borrowck/issue-46471.rs, nll/borrowed-universal-error-2.rs
const int &bad_return_reference_to_local_impl() {
  const int x = 0;
  return x; // expect: reloco-borrow
}
void bad_return_reference_to_local() { sink(bad_return_reference_to_local_impl()); }

// case: bad return_reference_to_parameter_copy
// borrowck/borrowck-return-variable-on-stack-via-clone.rs: `(&x).clone()` of a by-value `x`.
const toy::str &bad_return_reference_to_parameter_copy_impl(toy::str x) {
  const toy::str &r = x; // expect: reloco-borrow @a
  return r;              // expect: reloco-borrow @a
}
void bad_return_reference_to_parameter_copy() {
  sink(static_cast<long>(bad_return_reference_to_parameter_copy_impl(toy::str(2)).size()));
}

// case: bad return_reference_into_temporary
// nll/return-ref-mut-issue-46557.rs, borrowck/return-ref-to-temporary.rs, borrowck/borrowck-borrow-from-temporary.rs
const unsigned &bad_return_reference_into_temporary_impl() {
  const unsigned &x = mo::gimme(mo::one{3}); // expect: reloco-borrow @a
  return x;                                  // expect: reloco-borrow @a
}
void bad_return_reference_into_temporary() { sink(bad_return_reference_into_temporary_impl()); }

// case: bad local_stored_through_out_parameter
// borrowck/borrowck-local-borrow-with-panic-outlives-fn.rs: `*x = Some(&mut z.1)` into a caller's slot.
void bad_local_stored_through_out_parameter_impl(const int *&x) {
  const int z = 0;
  x = &z; // expect: reloco-borrow
}
void bad_local_stored_through_out_parameter() {
  const int *p = nullptr;
  bad_local_stored_through_out_parameter_impl(p);
  sink(p != nullptr ? 1 : 0);
}

// case: bad moved_value_moved_into_second_closure
// borrowck/borrowck-move-moved-value-into-closure.rs
namespace mo {
template <typename F> int call_f(F f) { return f(); }
} // namespace mo
void bad_moved_value_moved_into_second_closure() {
  auto t = toy::box<int>::make(3);
  sink(mo::call_f([t = std::move(t)]() { return *t + 1; }));
  sink(mo::call_f([t = std::move(t)]() { return *t + 1; })); // expect: reloco-borrow
}

// case: bad returned_closure_captures_parameter_reference
// borrowck/suggest-lt-on-ty-alias-w-generics.rs: a closure that reads through a borrowed parameter, returned. Rust
// asks for `'static`; in C++ the result borrows the argument, so a caller that keeps it past the argument's life
// reads a dead object.
toy::fn<int()> returned_closure_captures_parameter_reference_impl(const int &x [[clang::lifetimebound]]) {
  return toy::fn<int()>([&x] { return x; });
}
void bad_returned_closure_captures_parameter_reference() {
  toy::fn<int()> g;
  {
    const int v = 1;
    g = returned_closure_captures_parameter_reference_impl(v); // expect: reloco-borrow @a
  }
  sink(g()); // expect: reloco-borrow @a
}

// case: bad temporary_stored_in_container
// borrowck/borrowck-borrowed-uniq-rvalue.rs: `map.insert(42, &*Box::new(1))`.
void bad_temporary_stored_in_container() {
  toy::vec<const int *> buggy;
  buggy.push(&*toy::box<int>::make(1)); // expect: reloco-borrow @a
  auto tmp = toy::box<int>::make(2);
  buggy.push(&*tmp);
  RULES_UNSAFE("reads through a pointer the borrow check shows dangling") {
    sink(*buggy[0]);
  } // expect: reloco-borrow @a
}

// case: good owned_box_stored_in_container
// borrowck/borrowck-borrowed-uniq-rvalue.rs: the named box lives as long as the container uses it.
void good_owned_box_stored_in_container() {
  auto tmp = toy::box<int>::make(2);
  toy::vec<const int *> map;
  map.push(&*tmp);
  RULES_UNSAFE("reads through a pointer to the box, alive here") { sink(*map[0]); }
}

// case: bad assign_part_of_moved_value_with_destructor
// borrowck/borrowck-partial-reinit-3.rs
namespace mo {
struct test {
  unsigned f;
  explicit test(unsigned v) : f(v) {}
  test(test &&) = default; // move-only, as a Rust struct
  ~test() { sink(f); }
};
struct two_tests {
  test a, b;
};
} // namespace mo
void bad_assign_part_of_moved_value_with_destructor() {
  mo::two_tests x{mo::test(2), mo::test(4)};
  mo::drop(std::move(x.a));
  x.a.f = 3; // expect: reloco-borrow
}

// case: bad spawned_thread_borrows_local
// borrowck/borrowck-escaping-closure-error-1.rs (E0373)
#include <thread>
void bad_spawned_thread_borrows_local() {
  toy::vec<int> books;
  books.push(1);
  std::thread t([&books] { books.push(4); }); // expect: reloco-borrow|reloco-send-sync
  t.detach();
}

// case: bad move_out_while_borrowed
// borrowck/borrowck-move-subcomponent.rs (E0505)
void bad_move_out_while_borrowed() {
  mo::pair_of a;
  const mo::pair_of &pb = a;
  toy::vec<int> ax = std::move(a.a); // expect: reloco-borrow @a
  sink(pb.b);                        // expect: reloco-borrow @a
  sink(static_cast<long>(ax.size()));
}

// case: bad use_after_struct_moved_into_method
// borrowck/ownership-struct-update-moved-error.rs
namespace mo {
struct mine {
  toy::str test;
  int other_val = 0;
};
inline mine make_string_bar(mine m) {
  m.test = toy::str(3);
  return m;
}
} // namespace mo
void bad_use_after_struct_moved_into_method() {
  mo::mine start{toy::str(3), 0};
  mo::mine end = mo::make_string_bar(std::move(start));
  sink(static_cast<long>(start.test.size())); // expect: reloco-borrow
  sink(end.other_val);
}

// case: bad mutable_reference_moved_into_block
// borrowck/borrowck-issue-48962.rs: `{src};` moves the `&mut`. A C++ reference cannot move; a pointer the port
// moves out of (`std::exchange`) is null, as Option::take leaves None.
void bad_mutable_reference_moved_into_block() {
  mo::pair_of node;
  auto src = toy::box<mo::pair_of>::make();
  {
    auto taken = std::move(src);
  }
  src->b = 66; // expect: reloco-borrow|reloco-unsafe
  sink(node.b);
}

// case: bad use_of_moved_field
// borrowck/borrowck-uninit-field-access.rs, borrowck/borrowck-field-sensitivity.rs
namespace mo {
struct line {
  pair_of origin, middle;
};
} // namespace mo
void bad_use_of_moved_field() {
  mo::line line1;
  auto moved = std::move(line1.origin);
  sink(static_cast<long>(line1.origin.a.size())); // expect: reloco-borrow
  sink(moved.b);
}

// case: good use_of_other_field_after_move
// borrowck/borrowck-field-sensitivity.rs: moving one field leaves the others usable.
void good_use_of_other_field_after_move() {
  mo::line line1;
  auto moved = std::move(line1.origin);
  sink(static_cast<long>(line1.middle.a.size()) + moved.b);
}

// case: bad closure_borrow_then_move
// nll/closure-borrow-spans.rs (move_while_borrowed)
void bad_closure_borrow_then_move(toy::str x) {
  auto f = [&x] { return x.size(); };
  toy::str y = std::move(x);    // expect: reloco-borrow @a
  sink(static_cast<long>(f())); // expect: reloco-borrow @a
  sink(static_cast<long>(y.size()));
}

// case: good closure_borrow_then_assign
// nll/closure-borrow-spans.rs (assign_while_borrowed): Rust rejects it (E0506), as creating the closure borrows `x`.
// reloco-tidy's rule B7 lowers a closure's calls to what its body does and lets it touch nothing in between, so the
// call reads the new value: a deliberate divergence.
void good_closure_borrow_then_assign(int x) {
  auto f = [&x] { return x; };
  x = 1;
  sink(f());
}

// case: bad closure_outlives_captured_local
// nll/closure-borrow-spans.rs (drop_while_borrowed)
void bad_closure_outlives_captured_local() {
  toy::fn<int()> f;
  {
    const int x = 1;
    f = toy::fn<int()>([&x] { return x; }); // expect: reloco-borrow @a
  }
  sink(f()); // expect: reloco-borrow @a
}

// case: bad closure_capture_while_mutably_borrowed
// nll/closure-access-spans.rs (closure_mut_capture_conflict)
void bad_closure_capture_while_mutably_borrowed(int x) {
  int &r = x;
  [&x] { x = 2; }(); // expect: reloco-borrow @a
  r += 1;            // expect: reloco-borrow @a
}
