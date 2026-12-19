// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Port of rustc's UI tests for moves, borrows across loop iterations and drop check (rust-lang/rust, tests/ui/moves,
// tests/ui/span and tests/ui/dropck; MIT or Apache-2.0). Each case names the upstream test it comes from; a Rust
// test that expects an error is a bad case, code it accepts a good one. A Rust `Drop` impl is a C++ destructor; a
// destructor that touches nothing its object borrows is not a use of those borrows (rule B8), where Rust assumes
// every `Drop` impl may use them.
//
// Rust:      the borrow checker's own test suite.
// Prevents:  whatever those tests guard against.
// Derived:   see the B rules.

#include "../core/toy.hpp"
#include "rules.hpp"

#include <thread>
#include <utility>

using rules::sink;

namespace ml {
template <typename T> void drop(T) {}
struct boxed_pair {
  toy::box<int> f;
  int copied = 0;
};
} // namespace ml

// case: bad drop_with_active_borrows
// dropck/drop-with-active-borrows-1.rs (E0505): moving a string out while views of it are alive.
void bad_drop_with_active_borrows() {
  toy::str a(4);
  toy::vec<const char *> b;
  b.push(a.c_str());
  ml::drop(std::move(a));     // expect: reloco-borrow @a
  sink(b.size() > 0 ? 1 : 0); // expect: reloco-borrow @a
}

// case: bad view_of_local_returned_in_vector
// dropck/drop-with-active-borrows-2.rs (E0515)
toy::vec<const char *> bad_view_of_local_returned_in_vector_impl() {
  toy::str raw(5);
  toy::vec<const char *> out;
  out.push(raw.c_str()); // expect: reloco-borrow @a
  return out;            // expect: reloco-borrow @a
}
void bad_view_of_local_returned_in_vector() {
  sink(static_cast<long>(bad_view_of_local_returned_in_vector_impl().size()));
}

// case: bad move_out_of_field_twice
// moves/move-out-of-tuple-field.rs
void bad_move_out_of_field_twice() {
  ml::boxed_pair x{toy::box<int>::make(1), 0};
  auto y = std::move(x.f);
  auto z = std::move(x.f); // expect: reloco-borrow
  sink(*y + *z);
}

// case: bad struct_update_moves_field_twice
// moves/moves-sru-moved-field.rs: `Foo { noncopyable: g, ..f }` twice moves `f.moved` twice.
void bad_struct_update_moves_field_twice(ml::boxed_pair f) {
  ml::boxed_pair b{std::move(f.f), f.copied};
  ml::boxed_pair c{std::move(f.f), f.copied}; // expect: reloco-borrow
  sink(*b.f + *c.f);
}

// case: good struct_update_copies_copy_field_twice
// moves/moves-sru-moved-field.rs (test0): only the copied field is taken twice.
void good_struct_update_copies_copy_field_twice(ml::boxed_pair f) {
  ml::boxed_pair b{toy::box<int>::make(1), f.copied};
  ml::boxed_pair c{toy::box<int>::make(2), f.copied};
  sink(*b.f + *c.f);
}

// case: bad pointer_into_vector_then_write_in_loop
// span/regions-escape-loop-via-vec.rs: `x` is written while the vector holds `&mut x`, and each iteration's local
// is pushed into a vector that outlives it.
void bad_pointer_into_vector_then_write_in_loop() {
  int x = 3;
  toy::vec<int *> y;
  y.push(&x);
  while (x < 10) {
    int z = x;
    y.push(&z); // expect: reloco-borrow @z
    x += 1;     // expect: reloco-borrow
  } // expect: reloco-borrow @z
}

// case: bad pointer_to_iteration_local_read_next_iteration
// span/regions-escape-loop-via-variable.rs
void bad_pointer_to_iteration_local_read_next_iteration() {
  const int x = 3;
  const int *p = &x;
  for (int i = 0; i < 3; ++i) {
    int x2 = 0;
    RULES_UNSAFE("reads through a pointer the borrow check shows dangling") { x2 = 1 + *p; } // expect: reloco-borrow @a
    p = &x2;                                                                                 // expect: reloco-borrow @a
  }
}

// case: bad move_into_closure_in_loop
// moves/issue-75904-move-closure-loop.rs, nll/closures-in-loops.rs (repreated_move)
void bad_move_into_closure_in_loop() {
  toy::str a(1);
  for (int i = 0; i < 2; ++i) {
    auto f = [a = std::move(a)] { return a.size(); }; // expect: reloco-borrow
    sink(static_cast<long>(f()));
  }
}

// case: bad write_element_of_moved_vector
// moves/move-into-dead-array-2.rs
void bad_write_element_of_moved_vector(toy::vec<int> a, std::size_t i) {
  ml::drop(std::move(a));
  a[i] = 1; // expect: reloco-borrow
}

// case: bad later_local_borrowed_by_value_with_destructor
// dropck/let-else-more-permissive.rs: `short1` is declared after `long1`, so it dies first, and `long1`'s
// destructor still reads it.
namespace ml {
class reader {
  const int *p_;

public:
  explicit reader(const int &x [[clang::lifetimebound]]) : p_(&x) {}
  void set(const int &x [[clang::lifetime_capture_by(this)]]) { p_ = &x; }
  ~reader() {
    RULES_UNSAFE("p_ is the int this object borrows, kept alive by the borrow check") { sink(*p_); }
  }
};
} // namespace ml
void bad_later_local_borrowed_by_value_with_destructor() {
  const int zero = 0;
  ml::reader long1(zero);
  const int short1 = 1;
  long1.set(short1); // expect: reloco-borrow
}

// case: bad moved_in_previous_iteration
// moves/issue-72649-uninit-in-loop.rs (moved_here_2), moves/recreating-value-in-loop-condition.rs
void bad_moved_in_previous_iteration() {
  toy::str value(1);
  for (int i = 0; i < 2; ++i) {
    toy::str used = std::move(value); // expect: reloco-borrow
    sink(static_cast<long>(used.size()));
  }
}

// case: good made_and_moved_in_each_iteration
// moves/issue-72649-uninit-in-loop.rs (good)
void good_made_and_moved_in_each_iteration() {
  for (int i = 0; i < 2; ++i) {
    toy::str value(1);
    toy::str used = std::move(value);
    sink(static_cast<long>(used.size()));
  }
}

// case: bad moved_twice_in_one_iteration
// moves/issue-72649-uninit-in-loop.rs (moved_here_1)
void bad_moved_twice_in_one_iteration() {
  for (int i = 0; i < 2; ++i) {
    toy::str value(1);
    toy::str used = std::move(value);
    toy::str used2 = std::move(value); // expect: reloco-borrow
    sink(static_cast<long>(used.size() + used2.size()));
  }
}

// case: bad span_of_block_local_vector_outlives_it
// span/slice-borrow.rs
void bad_span_of_block_local_vector_outlives_it() {
  toy::span<int> y;
  {
    toy::vec<int> x;
    x.push(1);
    y = toy::span<int>(x); // expect: reloco-borrow @a
  }
  sink(static_cast<long>(y.size())); // expect: reloco-borrow @a
}

// case: bad closure_copies_pointer_into_block_local
// span/regionck-unboxed-closure-lifetimes.rs: a `move` closure copies a reference to a local of an inner block.
void bad_closure_copies_pointer_into_block_local() {
  toy::fn<int()> f;
  {
    const int c = 1;
    const int *c_ref = &c; // expect: reloco-borrow @a
    f = toy::fn<int()>([c_ref] {
      RULES_UNSAFE("reads through a pointer the borrow check tracks") { return *c_ref; }
    });
  }
  sink(f()); // expect: reloco-borrow @a
}

// case: bad borrow_of_iteration_box_used_after_loop
// span/regions-infer-borrow-scope-within-loop.rs
void bad_borrow_of_iteration_box_used_after_loop() {
  const int *y = nullptr;
  for (int i = 0; i < 2; ++i) {
    auto x = toy::box<int>::make(i);
    y = &*x; // expect: reloco-borrow @a
    RULES_UNSAFE("reads through a pointer to the box, alive here") { sink(*y); }
  }
  RULES_UNSAFE("reads through a pointer the borrow check shows dangling") { sink(*y); } // expect: reloco-borrow @a
}

// case: bad bag_with_destructor_outlives_its_elements
// span/vec_refs_data_with_early_death.rs: `x` and `y` are declared after the bag, so they die first; the bag's
// destructor reads them.
namespace ml {
class bag {
  toy::vec<const int *> items_;

public:
  void push(const int &t [[clang::lifetime_capture_by(this)]]) { items_.push(&t); }
  ~bag() {
    for (const int *p : items_)
      RULES_UNSAFE("the ints this bag borrows, kept alive by the borrow check") { sink(*p); }
  }
};
} // namespace ml
void bad_bag_with_destructor_outlives_its_elements() {
  ml::bag v;
  const int x = 3;
  const int y = 4;
  v.push(x); // expect: reloco-borrow @a
  v.push(y); // expect: reloco-borrow @a
}

// case: good bag_with_destructor_outlived_by_its_elements
// span/vec_refs_data_with_early_death.rs, with the declarations in the order Rust accepts.
void good_bag_with_destructor_outlived_by_its_elements() {
  const int x = 3;
  const int y = 4;
  ml::bag v;
  v.push(x);
  v.push(y);
}

// case: bad use_after_move_into_thread
// moves/moves-based-on-type-capture-clause-bad.rs
void bad_use_after_move_into_thread() {
  toy::str x(12);
  std::thread t([x = std::move(x)] { sink(static_cast<long>(x.size())); });
  sink(static_cast<long>(x.size())); // expect: reloco-borrow
  t.join();
}

// case: bad borrow_of_value_moved_into_aggregate
// moves/moves-based-on-type-distribute-copy-over-paren.rs (f00, f05)
namespace ml {
struct holder {
  toy::str f;
};
inline void touch(const toy::str &s) { sink(static_cast<long>(s.size())); }
} // namespace ml
void bad_borrow_of_value_moved_into_aggregate() {
  toy::str x(2);
  ml::holder y{std::move((x))};
  ml::touch(x); // expect: reloco-borrow
  ml::touch(y.f);
}

// case: good borrow_of_value_cloned_into_aggregate
// moves/moves-based-on-type-distribute-copy-over-paren.rs (f10, f20)
void good_borrow_of_value_cloned_into_aggregate() {
  toy::str x(2);
  ml::holder y{toy::str(x.size(), x[0])};
  ml::touch(x);
  ml::touch(y.f);
}
