// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Port of rustc's two-phase-borrow tests and of code non-lexical lifetimes accept (rust-lang/rust, tests/ui/borrowck
// and tests/ui/nll; MIT or Apache-2.0). Most cases here are good: the analyzer must not report what Rust accepts.
// Each case names the upstream test it comes from.
//
// Rust:      the borrow checker's own test suite.
// Prevents:  false positives on code Rust accepts.
// Derived:   see the B rules.

#include "../core/toy.hpp"
#include "rules.hpp"

#include <string>
#include <string_view>
#include <utility>

using rules::sink;

namespace tp {
inline void use_mut(int &x) { x += 1; }
inline void read(const int &x) { sink(x); }
inline bool maybe() { return rules::zero_int() != 0; }
} // namespace tp

// case: good control_flow_split_before_activation
// borrowck/two-phase-control-flow-split-before-activation.rs
void good_control_flow_split_before_activation() {
  int a = 0;
  int b = 0;
  int &p = tp::maybe() ? a : b;
  tp::use_mut(p);
  sink(a + b);
}

// case: bad read_during_reservation
// borrowck/two-phase-allow-access-during-reservation.rs: both reads while `p` is alive (E0503; two-phase borrows
// apply only to a method's own receiver).
void bad_read_during_reservation() {
  int i = 0;
  int &p = i;
  const int j = i; // expect: reloco-borrow
  p += 1;
  const int k = i; // expect: reloco-borrow
  p += 1;
  sink(j + k + p);
}

// case: bad mutable_borrow_taken_while_shared_one_lives
// borrowck/two-phase-reservation-sharing-interference.rs: `delay = &mut vec` while `shared` is still used (E0502).
void bad_mutable_borrow_taken_while_shared_one_lives() {
  toy::vec<int> vec;
  vec.push(0);
  toy::vec<int> *delay = nullptr;
  {
    const toy::vec<int> &shared = vec;
    delay = &vec; // expect: reloco-borrow
    sink(shared[0]);
  }
  RULES_UNSAFE("delay points to vec, alive here") { delay->push(2); }
}

// case: bad shared_borrow_used_before_activation
// borrowck/two-phase-activation-sharing-interference.rs (ok, should_be_ok_with_nll): the shared borrow is taken
// while `y` is alive (E0502).
void bad_shared_borrow_used_before_activation() {
  int x = 3;
  int &y = x;
  const int &z = x; // expect: reloco-borrow
  tp::read(z);
  y += 1;
}

// case: good shared_borrow_before_mutable_one
// borrowck/two-phase-activation-sharing-interference.rs, reordered: the shared borrow ends first.
void good_shared_borrow_before_mutable_one() {
  int x = 3;
  const int &z = x;
  tp::read(z);
  int &y = x;
  y += 1;
}

// case: bad shared_borrow_used_after_activation
// borrowck/two-phase-activation-sharing-interference.rs (not_ok)
void bad_shared_borrow_used_after_activation() {
  int x = 3;
  int &y = x;
  const int &z = x; // expect: reloco-borrow @a
  y += 1;           // expect: reloco-borrow @a
  tp::read(z);      // expect: reloco-borrow @a
}

// case: good push_own_length
// borrowck/two-phase-baseline.rs
void good_push_own_length() {
  toy::vec<int> v;
  v.push(0);
  v.push(static_cast<int>(v.size()));
}

// case: bad method_gets_its_own_object_mutably
// borrowck/two-phase-multi-mut.rs: `foo.method(&mut foo)`.
namespace tp {
struct foo {
  int n = 0;
  void method(foo &other) {
    n += 1;
    other.n += 1;
  }
};
} // namespace tp
void bad_method_gets_its_own_object_mutably() {
  tp::foo f;
  f.method(f); // expect: reloco-borrow
}

// case: good result_of_mutating_accessor_kept_across_loop
// borrowck/two-phase-across-loop.rs: Rust rejects it (E0499) because `get_string(&mut self)` lends `foo` mutably for
// as long as its result lives. reloco-tidy derives what a member function does from its body: this one writes
// nothing, so its results are shared borrows. A deliberate divergence, from deriving rather than trusting `const`.
namespace tp {
struct holder {
  toy::str x{12};
  const toy::str &get_string() { return x; }
};
} // namespace tp
void good_result_of_mutating_accessor_kept_across_loop() {
  tp::holder f;
  toy::vec<const toy::str *> strings;
  for (;;) {
    strings.push(&f.get_string());
    if (strings.size() > 2)
      break;
  }
}

// case: good field_of_receiver_passed_with_receiver
// borrowck/two-phase-method-receivers.rs: `Foo::method(a, a.x)`.
namespace tp {
struct receiver {
  int x = 22;
  void method(int v) { x += v; }
};
} // namespace tp
void good_field_of_receiver_passed_with_receiver() {
  tp::receiver r;
  tp::receiver &a = r;
  a.method(a.x);
}

// case: good compound_assignment_with_own_field
// borrowck/two-phase-bin-ops.rs: `a += a.0`.
namespace tp {
struct num {
  int v = 10;
  num &operator+=(int rhs) {
    v = rhs;
    return *this;
  }
};
} // namespace tp
void good_compound_assignment_with_own_field() {
  tp::num a;
  a += a.v;
  sink(a.v);
}

// case: good initialised_on_both_branches
// borrowck/lazy-init.rs
void good_initialised_on_both_branches() {
  int x;
  if (tp::maybe())
    x = 12;
  else
    x = 10;
  sink(x);
}

// case: good view_reassigned_to_part_of_itself
// borrowck/incorrect-loan-error-on-local-update-5550.rs
void good_view_reassigned_to_part_of_itself() {
  const std::string s = "foobar";
  std::string_view t = s;
  t = t.substr(0, 3);
  sink(static_cast<long>(t.size()));
}

// case: good index_with_own_element
// borrowck/index-self-with-arithmetic-on-self-item.rs
void good_index_with_own_element() {
  toy::vec<int> i;
  i.push(1);
  i.push(2);
  i.push(3);
  i[static_cast<std::size_t>(i[0])] = 0;
  i[static_cast<std::size_t>(i[0])] = 0;
}

// case: good closure_returns_borrow_of_capture
// nll/issue-40510-2.rs, nll/issue-40510-4.rs
void good_closure_returns_borrow_of_capture() {
  auto x = toy::box<int>::make(1);
  auto f = [&x]() -> const toy::box<int> & { return x; };
  auto g = [&x] { return [&x] { return *x; }; };
  sink(*f() + g()());
}

// case: good borrow_dead_before_assignment
// nll/borrow-use-issue-46875.rs
void good_borrow_dead_before_assignment() {
  toy::vec<char> x;
  x.push('c');
  const toy::vec<char> &y = x;
  (void)y;
  x = toy::vec<char>();
  int n = 5;
  const int &m = n;
  (void)m;
  n = 7;
  sink(n);
}

// case: good pointer_assigned_to_itself
// nll/self-assign-ref-mut.rs
void good_pointer_assigned_to_itself() {
  int x = 1;
  {
    int *y = &x;
    y = y;
    (void)y;
  }
  sink(x);
}

// case: good assign_to_subfields
// borrowck/borrowck-assign-to-subfield.rs
namespace tp {
struct inner {
  int a = 1;
};
struct outer {
  int a = 1;
  inner w;
};
} // namespace tp
void good_assign_to_subfields() {
  tp::outer p;
  p.a = 2;
  p.w.a = 2;
  sink(p.a + p.w.a);
}

// case: good disjoint_fields_borrowed_through_box
// borrowck/issue-17263.rs
namespace tp {
struct two {
  int a = 1;
  int b = 2;
};
} // namespace tp
void good_disjoint_fields_borrowed_through_box() {
  auto x = toy::box<tp::two>::make();
  int &a = x->a;
  int &b = x->b;
  auto foo = toy::box<tp::two>::make();
  int &c = foo->a;
  const int &d = foo->b;
  tp::read(d);
  tp::use_mut(c);
  tp::use_mut(b);
  tp::use_mut(a);
}

// case: good two_closures_read_one_capture
// borrowck/borrowck-closures-two-imm.rs
void good_two_closures_read_one_capture() {
  int x = 3;
  x += 1;
  auto c1 = [&x] { return x * 4; };
  auto c2 = [&x] { return x * 5; };
  sink(c1() * c2() * x);
}

// case: good shared_reborrow_of_mutable_reference
// borrowck/borrowck-uniq-via-ref.rs, borrowck/borrowck-lend-args.rs
namespace tp {
struct rec {
  toy::box<int> f = toy::box<int>::make(1);
};
inline void box_mut_rec(rec &v) { read(*v.f); }
} // namespace tp
void good_shared_reborrow_of_mutable_reference() {
  tp::rec r;
  tp::box_mut_rec(r);
}

// case: good move_one_field_through_box_read_another
// borrowck/borrowck-box-sensitivity.rs (copy_after_move): what a box owns is the box's, moved field by field.
namespace tp {
struct a_rec {
  toy::box<int> x = toy::box<int>::make(0);
  int y = 1;
};
} // namespace tp
void good_move_one_field_through_box_read_another() {
  auto a = toy::box<tp::a_rec>::make();
  auto x = std::move(a->x);
  const int y = a->y;
  sink(*x + y);
}

// case: good value_moved_into_itself
// nll/issue-50461-used-mut-from-moves.rs: `foo = foo`.
void good_value_moved_into_itself(toy::box<int> foo) {
  foo = std::move(foo);
  sink(foo.get() != nullptr ? 1 : 0);
}

// case: good cursor_reassigned_through_itself
// NLL's problem case #4 (a cursor walking a list by `&mut`): assigning the cursor ends the borrows of what it pointed
// to before, so writing through its new value does not conflict with them.
namespace tp {
struct link_node {
  int value = 0;
  link_node *next = nullptr;
};
} // namespace tp
void good_cursor_reassigned_through_itself(tp::link_node *&first, tp::link_node &entry) {
  RULES_UNSAFE("the list links only live nodes") {
    for (tp::link_node **link = &first; *link != nullptr; link = &(*link)->next)
      if (*link == &entry) {
        *link = entry.next;
        entry.next = nullptr;
        return;
      }
  }
}
