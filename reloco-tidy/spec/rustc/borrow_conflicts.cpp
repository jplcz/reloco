// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Port of rustc's borrow-conflict UI tests (rust-lang/rust, tests/ui/borrowck and tests/ui/nll; MIT or Apache-2.0):
// E0499 (two mutable borrows), E0502 (a mutable and a shared borrow), E0503 (a write while mutably borrowed),
// E0506 (assigning to a borrowed place). `&T` is `const T &`, `&mut T` is `T &`, `Vec<T>` is `toy::vec<T>`,
// `&[T]` is `toy::span<T>`, `Option<T>` is `std::optional<T>`, a struct with a lifetime keeps a reference. rustc
// reports the conflicting access; reloco-tidy may report the later use of the borrow instead, so both lines form one
// group.
//
// Not ported:
// - loops reborrowing a list through a pair or array of `&mut` (issue-62007-assign-differing-fields.rs,
//   issue-62007-assign-const-index.rs), and threads (borrowck-loan-blocks-move-cc.rs: see closure_borrow_then_move).
// - `&mut` borrows never written through (borrow-tuple-fields.rs): see rule B1; the cases write them.
// - a read through a slice taken from `&mut v` in the arguments of `v.push(..)`
//   (borrowck-vec-pattern-loan-from-mut.rs): a C++ reference or span is exclusive once written through (rule B1);
//   this one is only read, before the call changes `v`.
// - `BinaryHeap::peek_mut` guards, `Option::take` through a match binding, generic slices of tuples
//   (issue-85581.rs, issue-47646.rs, issue-51117.rs, wrong-loop-explain-borrow-error-issue-164169.rs).
//
// Rust:      E0499, E0502, E0503, E0506.
// Prevents:  a reference reading memory that a write through another path freed or changed under it.
// Derived:   see the B rules.

#include "../core/toy.hpp"
#include "rules.hpp"

#include <cstddef>
#include <optional>
#include <utility>

using rules::sink;

namespace bc {
struct Point {
  long x;
  long y;
};
// `struct Wrap<'a> { w: &'a mut u32 }`
struct Wrap {
  unsigned &w;
};
// `struct Wrap<'p> { p: &'p mut i32 }` with `impl Drop`: its destructor writes through the reference.
struct WrapDrop {
  int &p;
  ~WrapDrop() { p += 1; }
};
struct Foo {
  toy::str a;
  WrapDrop b;
};
// `struct S<'a> { pointer: &'a mut isize }`
struct S {
  long &pointer;
};
// `fn copy_borrowed_ptr<'a>(p: &'a mut S<'a>) -> S<'a> { S { pointer: &mut *p.pointer } }`
inline S copy_borrowed_ptr(S &p [[clang::lifetimebound]]) { return S{p.pointer}; }
struct Y {
  std::size_t first;
  std::size_t second;
};
// `impl Index<usize> for MyVec<T>` and `impl Deref for MyPtr<T>`, each handing out its field.
template <typename T> struct MyPtr {
  T x;
  const T &operator*() const [[clang::lifetimebound]] { return x; }
};
template <typename T> struct MyVec {
  T x;
  const T &operator[](std::size_t) const [[clang::lifetimebound]] { return x; }
};
struct HasF {
  std::size_t f;
};
} // namespace bc

// case: bad immutable_borrow_prevents_mut_method
// borrowck/immutable-borrow-prevents-mut-method.rs: `let _a = &collection; collection.swap(1, 2); _a.use_ref();`
namespace bc {
inline void do_something(toy::vec<int> &collection) {
  const toy::vec<int> &a = collection; // expect: reloco-borrow @a
  collection.push(1);                  // expect: reloco-borrow @a
  sink(static_cast<long>(a.size()));   // expect: reloco-borrow @a
}
} // namespace bc
void bad_immutable_borrow_prevents_mut_method() {
  toy::vec<int> v;
  bc::do_something(v);
}

// case: bad reference_carried_through_struct_field
// nll/reference-carried-through-struct-field.rs: `x += 1` while `wrapper.w` borrows `x` mutably, used after.
void bad_reference_carried_through_struct_field() {
  unsigned x = 22;
  const bc::Wrap wrapper{x}; // expect: reloco-borrow @a
  x += 1;                    // expect: reloco-borrow @a
  wrapper.w += 1;            // expect: reloco-borrow @a
}

// case: bad borrowck_pat_reassign_binding
// borrowck/borrowck-pat-reassign-binding.rs and borrowck-lend-flow-match.rs: `Some(ref i) => { x = Some(*i + 1);
// drop(i); }`
void bad_borrowck_pat_reassign_binding() {
  std::optional<long> x = 1;
  if (x) {
    const long &i = x.value(); // expect: reloco-borrow @a
    x = i + 1;                 // expect: reloco-borrow @a
    sink(i);                   // expect: reloco-borrow @a
  }
}

// case: bad mut_borrow_outside_loop
// borrowck/mut-borrow-outside-loop.rs: `let first = &mut void; let second = &mut void;`, both used.
void bad_mut_borrow_outside_loop() {
  int v = 0;
  int &first = v;  // expect: reloco-borrow @a
  int &second = v; // expect: reloco-borrow @a
  first += 1;      // expect: reloco-borrow @a
  second += 1;     // expect: reloco-borrow @a
}

// case: bad mut_borrow_inside_loop
// borrowck/mut-borrow-outside-loop.rs: the same with the variable declared in the loop.
void bad_mut_borrow_inside_loop() {
  for (int k = 0; k < 2; ++k) {
    int inner = 0;
    int &inner_first = inner;  // expect: reloco-borrow @a
    int &inner_second = inner; // expect: reloco-borrow @a
    inner_second += 1;         // expect: reloco-borrow @a
    inner_first += 1;          // expect: reloco-borrow @a
  }
}

// case: good one_mutable_borrow_at_a_time
// The fix: the first borrow's last use comes before the second is made (NLL).
void good_one_mutable_borrow_at_a_time() {
  int v = 0;
  int &first = v;
  first += 1;
  int &second = v;
  second += 1;
  sink(v);
}

// case: bad maybe_initialized_drop_with_fragment
// nll/maybe-initialized-drop-with-fragment.rs: `foo.a` moved out, but `foo.b`'s destructor still writes `x` when
// `foo` goes, after `x = 1`.
void bad_maybe_initialized_drop_with_fragment() {
  int x = 0;
  bc::Foo foo{toy::str(3), bc::WrapDrop{x}}; // expect: reloco-borrow @a
  const toy::str a = std::move(foo.a);
  sink(static_cast<long>(a.size()));
  x = 1; // expect: reloco-borrow @a
} // expect: reloco-borrow @a

// case: bad borrowed_mut_pointer_assign_overflow
// borrowck/borrowed-mut-pointer-assign-overflow-off.rs: `*y.pointer += 1` while `z`, made from `&mut y`, is used.
void bad_borrowed_mut_pointer_assign_overflow() {
  long x = 1;
  bc::S y{x};
  const bc::S z = bc::copy_borrowed_ptr(y); // expect: reloco-borrow @a
  y.pointer += 1;                           // expect: reloco-borrow @a
  z.pointer += 1;                           // expect: reloco-borrow @a
}

// case: bad borrowck_assign_comp_field
// borrowck/borrowck-assign-comp.rs (a): `let q = &p; p.x = 5; q.x;`
void bad_borrowck_assign_comp_field() {
  bc::Point p{3, 4};
  const bc::Point &q = p; // expect: reloco-borrow @a
  p.x = 5;                // expect: reloco-borrow @a
  sink(q.x);              // expect: reloco-borrow @a
}

// case: bad borrowck_assign_comp_whole
// borrowck/borrowck-assign-comp.rs (c): `let q = &p.y; p = Point {x: 5, y: 7}; *q;`
void bad_borrowck_assign_comp_whole() {
  bc::Point p{3, 4};
  const long &q = p.y; // expect: reloco-borrow @a
  p = bc::Point{5, 7}; // expect: reloco-borrow @a
  sink(q);             // expect: reloco-borrow @a
}

// case: bad borrowck_assign_comp_same_field
// borrowck/borrowck-assign-comp.rs (d): `let q = &p.y; p.y = 5; *q;`
void bad_borrowck_assign_comp_same_field() {
  bc::Point p{3, 4};
  const long &q = p.y; // expect: reloco-borrow @a
  p.y = 5;             // expect: reloco-borrow @a
  sink(q);             // expect: reloco-borrow @a
}

// case: good borrowck_anon_fields_distinct
// borrowck/borrowck-anon-fields-struct.rs and -tuple.rs (distinct_variant): mutable borrows of different fields.
void good_borrowck_anon_fields_distinct() {
  bc::Y y{1, 2};
  std::size_t &a = y.first;
  std::size_t &b = y.second;
  a += 1;
  b += 1;
  sink(static_cast<long>(y.first + y.second));
}

// case: bad borrowck_anon_fields_same
// borrowck/borrowck-anon-fields-struct.rs and -tuple.rs (same_variant): two mutable borrows of one field.
void bad_borrowck_anon_fields_same() {
  bc::Y y{1, 2};
  std::size_t &a = y.first; // expect: reloco-borrow @a
  std::size_t &b = y.first; // expect: reloco-borrow @a
  a += 1;                   // expect: reloco-borrow @a
  b += 1;                   // expect: reloco-borrow @a
}

// case: bad borrowck_overloaded_index_and_overloaded_deref
// borrowck/borrowck-overloaded-index-and-overloaded-deref.rs: `let i = &v[0].f;` through Index and Deref, then
// `v = MyVec { ... }` while `i` is read later.
void bad_borrowck_overloaded_index_and_overloaded_deref() {
  bc::MyVec<bc::MyPtr<bc::HasF>> v{bc::MyPtr<bc::HasF>{bc::HasF{22}}};
  const std::size_t &i = (*v[0]).f;                                      // expect: reloco-borrow @a
  v = bc::MyVec<bc::MyPtr<bc::HasF>>{bc::MyPtr<bc::HasF>{bc::HasF{23}}}; // expect: reloco-borrow @a
  sink(static_cast<long>(i));                                            // expect: reloco-borrow @a
}

// case: bad element_borrow_then_push_through_reference
// borrowck/immutable-borrow-prevents-mut-method.rs, with a vector only ever reached through a reference: its
// destructor, which says it owns the elements, is seen only in the class template.
void bad_element_borrow_then_push_through_reference(toy::vec<toy::vec<char>> &v) {
  const toy::vec<char> &first = v[0];    // expect: reloco-borrow @a
  v.push(toy::vec<char>());              // expect: reloco-borrow @a
  sink(static_cast<long>(first.size())); // expect: reloco-borrow @a
}

namespace bc {
inline void take(toy::box<int> b) { sink(*b); }
inline long add(const long &v, toy::box<long> w) { return v + *w; }
template <typename F> void borrow(const int &v, F f) { f(v); }
template <typename F> void borrow_slice(toy::span<int> s, F f) {
  sink(static_cast<long>(s.size()));
  f();
}
struct Node {
  toy::box<int> a;
  toy::box<Node> *next = nullptr;
};
struct Pair {
  toy::box<int> first;
  long second;
};
} // namespace bc

// case: bad move_from_subpath_of_borrowed_path
// borrowck/borrowck-move-from-subpath-of-borrowed-path.rs: `let b = &a; let z = *a; b.use_ref();`
void bad_move_from_subpath_of_borrowed_path() {
  toy::box<toy::box<int>> a = toy::box<toy::box<int>>::make(toy::box<int>::make(2));
  const toy::box<toy::box<int>> &b = a;  // expect: reloco-borrow @a
  const toy::box<int> z = std::move(*a); // expect: reloco-borrow @a
  sink(**b);                             // expect: reloco-borrow @a
  sink(*z);
}

// case: bad borrowck_unary_move
// borrowck/borrowck-unary-move.rs: `let y = &*x; free(x); *y`
void bad_borrowck_unary_move() {
  toy::box<int> x = toy::box<int>::make(1);
  const int &y = *x;      // expect: reloco-borrow @a
  bc::take(std::move(x)); // expect: reloco-borrow @a
  sink(y);                // expect: reloco-borrow @a
}

// case: bad borrowck_issue_2657_1
// borrowck/borrowck-issue-2657-1.rs: `Some(ref _y) => { let _a = x; _y.use_ref(); }`
void bad_borrowck_issue_2657_1() {
  std::optional<toy::box<int>> x = toy::box<int>::make(1);
  if (x.has_value()) {
    const toy::box<int> &y = x.value();                  // expect: reloco-borrow @a
    const std::optional<toy::box<int>> a = std::move(x); // expect: reloco-borrow @a
    sink(*y);                                            // expect: reloco-borrow @a
    sink(a.has_value() ? 1 : 0);
  }
}

// case: bad borrowck_loan_blocks_move
// borrowck/borrowck-loan-blocks-move.rs: `let w = &v; take(v); w.use_ref();`
void bad_borrowck_loan_blocks_move() {
  toy::box<int> v = toy::box<int>::make(3);
  const toy::box<int> &w = v; // expect: reloco-borrow @a
  bc::take(std::move(v));     // expect: reloco-borrow @a
  sink(*w);                   // expect: reloco-borrow @a
}

// case: good borrowck_loan_ends_before_move
// The fix: the borrow's last use comes first.
void good_borrowck_loan_ends_before_move() {
  toy::box<int> v = toy::box<int>::make(3);
  const toy::box<int> &w = v;
  sink(*w);
  bc::take(std::move(v));
}

// case: bad guarantor_issue_46974
// nll/guarantor-issue-46974.rs: `let t = &mut *s; let x = &t.0; *s = (2,); *x`
namespace bc {
inline long guarantor(Point &s) {
  Point &t = s;
  const long &x = t.x; // expect: reloco-borrow @a
  s = Point{2, 0};     // expect: reloco-borrow @a
  return x;            // expect: reloco-borrow @a
}
} // namespace bc
void bad_guarantor_issue_46974() {
  bc::Point p{0, 0};
  sink(bc::guarantor(p));
}

// case: bad borrowck_loan_blocks_mut_uniq
// borrowck/borrowck-loan-blocks-mut-uniq.rs: `borrow(&*v, |w| { v = Box::new(4); ... *w })`
void bad_borrowck_loan_blocks_mut_uniq() {
  toy::box<int> v = toy::box<int>::make(3);
  bc::borrow(*v, [&](const int &w) { // expect: reloco-borrow @a
    v = toy::box<int>::make(4);      // expect: reloco-borrow @a
    sink(w);
  });
}

// case: bad borrowck_closures_unique_imm
// borrowck/borrowck-closures-unique-imm.rs: inside a closure, `let p = &this.x; &mut this.x; p.use_ref();`
void bad_borrowck_closures_unique_imm() {
  bc::Point self{1, 2};
  auto r = [&] {
    const long &p = self.x; // expect: reloco-borrow @a
    long &m = self.x;       // expect: reloco-borrow @a
    m = 2;                  // expect: reloco-borrow @a
    sink(p);                // expect: reloco-borrow @a
  };
  r();
}

// case: bad borrowck_no_cycle_in_exchange_heap
// borrowck/borrowck-no-cycle-in-exchange-heap.rs: `match *x { Node(ref mut y) => y.a = x }` moves the box into
// what it owns.
void bad_borrowck_no_cycle_in_exchange_heap() {
  toy::box<bc::Pair> x = toy::box<bc::Pair>::make(bc::Pair{toy::box<int>::make(1), 0});
  bc::Pair &y = *x;                        // expect: reloco-borrow @a
  toy::box<bc::Pair> moved = std::move(x); // expect: reloco-borrow @a
  y.second = 1;                            // expect: reloco-borrow @a
  sink(moved->second);
}

// case: bad issue_54556_wrap_it_up
// nll/issue-54556-wrap-it-up.rs: `foo` keeps `wrap`, whose destructor writes `x`, until the end of the scope.
void bad_issue_54556_wrap_it_up() {
  int x = 0;
  const bc::Foo foo{toy::str(3), bc::WrapDrop{x}}; // expect: reloco-borrow @a
  x = 1;                                           // expect: reloco-borrow @a
} // expect: reloco-borrow @a

// case: bad borrowck_bad_nested_calls_move
// borrowck/borrowck-bad-nested-calls-move.rs: `add(&*a, a)` moves the box while the first argument borrows it.
void bad_borrowck_bad_nested_calls_move() {
  toy::box<long> a = toy::box<long>::make(1);
  sink(bc::add(*a, std::move(a))); // expect: reloco-borrow
}

// case: bad borrowck_assign_comp_idx
// borrowck/borrowck-assign-comp-idx.rs (a): `let q = &p[0]; p[0] = 5; println!("{}", *q);`
void bad_borrowck_assign_comp_idx() {
  toy::vec<int> p;
  p.push(1);
  const int &q = p[0]; // expect: reloco-borrow @a
  p[0] = 5;            // expect: reloco-borrow @a
  sink(q);             // expect: reloco-borrow @a
}

// case: bad borrowck_assign_comp_idx_closure
// borrowck/borrowck-assign-comp-idx.rs (b): `borrow(&p, || p[0] = 5)`
void bad_borrowck_assign_comp_idx_closure() {
  toy::vec<int> p;
  p.push(1);
  bc::borrow_slice(toy::span<int>(p), [&] { p[0] = 5; }); // expect: reloco-borrow
}

// case: good borrowck_assign_comp_idx_after
// borrowck/borrowck-assign-comp-idx.rs (c): the closure does not touch `p`; `p` is written after the call.
void good_borrowck_assign_comp_idx_after() {
  toy::vec<int> p;
  p.push(1);
  bc::borrow_slice(toy::span<int>(p), [] {});
  p[0] = 5;
}

// case: bad borrow_tuple_fields_move
// borrowck/borrow-tuple-fields.rs: `let r = &x.0; let y = x; r.use_ref();`
void bad_borrow_tuple_fields_move() {
  bc::Pair x{toy::box<int>::make(1), 2};
  const toy::box<int> &r = x.first; // expect: reloco-borrow @a
  const bc::Pair y = std::move(x);  // expect: reloco-borrow @a
  sink(*r);                         // expect: reloco-borrow @a
  sink(y.second);
}

// case: bad borrow_tuple_fields_shared_then_mut
// borrowck/borrow-tuple-fields.rs: `let a = &x.0; let b = &mut x.0; a.use_ref();`, `b` written.
void bad_borrow_tuple_fields_shared_then_mut() {
  bc::Point x{1, 2};
  const long &a = x.x; // expect: reloco-borrow @a
  long &b = x.x;       // expect: reloco-borrow @a
  b = 3;               // expect: reloco-borrow @a
  sink(a);             // expect: reloco-borrow @a
}

// case: bad borrowed_match_issue_45045
// nll/borrowed-match-issue-45045.rs: `let f = &mut e; let g = f; match e { .. }; *g = Xyz::B;`
namespace bc {
enum class Xyz { A, B };
} // namespace bc
void bad_borrowed_match_issue_45045() {
  bc::Xyz e = bc::Xyz::A;
  bc::Xyz &f = e;
  bc::Xyz &g = f;                // expect: reloco-borrow @a
  sink(e == bc::Xyz::A ? 1 : 2); // expect: reloco-borrow @a
  g = bc::Xyz::B;                // expect: reloco-borrow @a
}

// case: bad borrowck_match_already_borrowed
// borrowck/borrowck-match-already-borrowed.rs: `let r = &mut x; match x { x => x + 1, .. }; drop(r);`, `r` used
// mutably after the read.
void bad_borrowck_match_already_borrowed() {
  int x = 1;
  int &r = x;  // expect: reloco-borrow @a
  sink(x + 1); // expect: reloco-borrow @a
  r = 2;       // expect: reloco-borrow @a
}

// case: good read_after_mutable_borrow_ends
// The fix: the mutable borrow's last use comes before the read (NLL).
void good_read_after_mutable_borrow_ends() {
  int x = 1;
  int &r = x;
  r = 2;
  sink(x + 1);
}
