// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// More of rustc's tests of moving out of what the function does not own, E0507 (rust-lang/rust, tests/ui/borrowck
// and tests/ui/nll; MIT or Apache-2.0). Each case names the upstream test it comes from. `&mut T` is `T &`, `Fn`
// closures are lambdas capturing by reference or called more than once, `Rc<T>` is `reloco::rc<T>` or
// `std::shared_ptr<T>`, `Box<T>` is `toy::box<T>`.
//
// Not ported:
// - moves out of `&T` (`let &x = &s;`, borrowck-move-in-irrefut-pat.rs, const-cannot-move-shared-ref.rs,
//   access-mode-in-closures.rs with `&S`): `std::move` of a const object copies it, or does not compile.
// - moves of `&mut` references themselves (fn-closure-move-capture-no-reborrow-sugg.rs): a C++ reference is copied.
// - statics and consts (issue-17718-static-move.rs, borrowck-move-out-of-static-item.rs,
//   move-in-static-initializer-issue-38520.rs): a mutable global is unsafe code to touch at all (rule U).
// - enum patterns binding by value (borrowck-move-error-many-places.rs): the same move as move_out_of_reference.
//
// Rust:      E0507.
// Prevents:  an owner left holding a value another owner took, which it destroys or uses again.
// Derived:   see rule B5.

// checks: reloco-borrow

#include "../core/toy.hpp"
#include "rules.hpp"

#include <memory>
#include <optional>
#include <reloco/rc.hpp>
#include <utility>

using rules::sink;

namespace mo {
inline void consume(toy::vec<int> v) { sink(static_cast<long>(v.size())); }
struct S {
  toy::vec<int> v;
};
// `fn call<F>(f: F) where F: Fn()`
template <typename F> void call(F f) {
  f();
  f();
}
// `fn unpack<F>(_unpack: F) where F: FnOnce(&mut S) -> Vec<isize>`
template <typename F> void unpack(F f) {
  S s;
  consume(f(s));
}
struct Bar {
  toy::vec<int> field;
};
} // namespace mo

// case: bad access_mode_in_closures
// borrowck/access-mode-in-closures.rs: `|s| match *s { S(v) => v }` moves out of what the closure only borrows.
void bad_access_mode_in_closures() {
  mo::unpack([](mo::S &s) { return std::move(s.v); }); // expect: reloco-borrow
}

// case: good access_mode_in_closures_take
// The fix: take the value, leaving an empty one (Rust: `mem::take(&mut s.0)`).
void good_access_mode_in_closures_take() {
  mo::unpack([](mo::S &s) { return std::exchange(s.v, toy::vec<int>()); });
}

// case: bad borrowck_issue_2657_2
// borrowck/borrowck-issue-2657-2.rs: `Some(ref y) => { let _b = *y; }`
void bad_borrowck_issue_2657_2() {
  std::optional<toy::box<int>> x = toy::box<int>::make(1);
  if (x.has_value()) {
    toy::box<int> &y = x.value();
    const toy::box<int> b = std::move(y); // expect: reloco-borrow
    sink(*b);
  }
}

// case: bad move_upvar_from_non_once_closure
// borrowck/unboxed-closures-move-upvar-from-non-once-ref-closure.rs: `call(|| { y.into_iter(); })`
void bad_move_upvar_from_non_once_closure() {
  toy::vec<int> y;
  mo::call([&] { mo::consume(std::move(y)); }); // expect: reloco-borrow
}

// case: bad issue_52663_captured_field
// nll/issue-52663-span-decl-captured-variable.rs: `expect_fn(|| drop(x.0))`
void bad_issue_52663_captured_field() {
  std::pair<toy::vec<int>, toy::vec<int>> x;
  mo::call([&] { mo::consume(std::move(x.first)); }); // expect: reloco-borrow
}

// case: bad move_capture_out_of_closure_called_again
// borrowck/unboxed-closures-move-upvar-from-non-once-ref-closure.rs, with the vector moved into the closure: the
// closure is still called twice.
void bad_move_capture_out_of_closure_called_again() {
  toy::vec<int> y;
  mo::call([y = std::move(y)]() mutable { mo::consume(std::move(y)); }); // expect: reloco-borrow
}

// case: bad issue_52086_rc
// nll/issue-52086.rs: `drop(x.field)` with `x: Rc<Bar>`.
void bad_issue_52086_rc(reloco::rc<mo::Bar> x) {
  mo::consume(std::move((*x).field)); // expect: reloco-borrow
}

// case: bad issue_52086_rc_arrow
// nll/issue-52086.rs, through `->`.
void bad_issue_52086_rc_arrow(reloco::rc<mo::Bar> x) {
  mo::consume(std::move(x->field)); // expect: reloco-borrow
}

// case: bad issue_52086_arc
// nll/issue-52086.rs: `drop(y.field)` with `y: Arc<Bar>`.
void bad_issue_52086_arc(const std::shared_ptr<mo::Bar> &y) {
  mo::consume(std::move(y->field)); // expect: reloco-borrow
}

// case: bad move_out_of_overloaded_auto_deref
// borrowck/borrowck-move-out-of-overloaded-auto-deref.rs: `Rc::new(vec![1, 2]).into_iter()`
void bad_move_out_of_overloaded_auto_deref() {
  mo::consume(std::move(*std::make_shared<toy::vec<int>>())); // expect: reloco-borrow
}

// case: good move_out_of_box
// A Box is the only owner: moving out of `*b` consumes it (Rust allows `let v = *b;`).
void good_move_out_of_box() {
  toy::box<toy::vec<int>> b = toy::box<toy::vec<int>>::make();
  mo::consume(std::move(*b));
}

// case: bad for_loop_correct_cmt_for_pattern
// borrowck/borrowck-for-loop-correct-cmt-for-pattern.rs: `for &a in &f.a {}` moves each box out of the array.
void bad_for_loop_correct_cmt_for_pattern() {
  toy::vec<toy::box<int>> f;
  f.push(toy::box<int>::make(3));
  for (toy::box<int> &a : f) {
    const toy::box<int> b = std::move(a); // expect: reloco-borrow
    sink(*b);
  }
}

// case: good for_loop_by_reference
// The fix: `for a in &f.a`, reading through the reference.
void good_for_loop_by_reference() {
  toy::vec<toy::box<int>> f;
  f.push(toy::box<int>::make(3));
  for (const toy::box<int> &a : f)
    sink(*a);
}
