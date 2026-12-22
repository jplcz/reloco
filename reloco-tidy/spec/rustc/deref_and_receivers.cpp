// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// rustc's tests of borrows through `Deref` and method calls, and of the receiver borrowed before a call's
// arguments (rust-lang/rust, tests/ui/borrowck; MIT or Apache-2.0). Each case names the upstream test it comes from.
// `Deref::deref` is a lifetimebound accessor or `operator->`, `&mut T` is `T &` written through (rule B1), `Box<T>`
// is `toy::box<T>`.
//
// Not ported:
// - reborrowing or swapping the `&mut` references themselves (borrowck-mut-borrow-of-mut-base-ptr.rs,
//   borrowck-swap-mut-base-ptr.rs): a C++ reference cannot be rebound or borrowed.
// - closures of distinct types pushed into one container (mut-borrow-conflict-in-closures-vec.rs): a container
//   holds one element type; two closures writing one capture are closure_borrows_twice.
// - `x += x` with `AddAssign` taking `self` by value (augmented-assignments.rs): moves of the receiver into its
//   own argument are moved_values' use_after_move.
//
// Rust:      E0499, E0502, E0503, E0506.
// Prevents:  a write to an object while a borrow taken through its accessor is in use; an argument that changes
//            the object a call is made on before the call runs.
// Derived:   see rules B1 and B2.

// checks: reloco-borrow

#include "../core/toy.hpp"
#include "rules.hpp"

#include <utility>

void sink(int);
void sink(bool);

namespace dr {
struct DerefTarget {
  bool target_field = false;
  const bool &get() const [[clang::lifetimebound]] { return target_field; }
};
// `impl Deref for Container { type Target = DerefTarget; }`
struct Container {
  DerefTarget target;
  bool container_field = false;
  const DerefTarget &deref() const [[clang::lifetimebound]] { return target; }
  const DerefTarget *operator->() const [[clang::lifetimebound]] { return &target; }

  void bad_borrow_through_deref();
  void bad_borrow_through_deref_method();
  void bad_borrow_through_arrow();
};
} // namespace dr

// case: bad issue_81365_through_deref
// issue-81365-1.rs, -9.rs, -10.rs: `let first = &self.target_field; self.container_field = true; first;` in a
// `&mut self` method, `target_field` reached through `Deref`: the borrow is of all of `self`.
void dr::Container::bad_borrow_through_deref() {
  const bool &first = deref().target_field; // expect: reloco-borrow @a
  container_field = true;                   // expect: reloco-borrow @a
  sink(first);
}
void bad_issue_81365_through_deref() {
  dr::Container c;
  c.bad_borrow_through_deref();
}

// case: bad issue_81365_through_deref_method
// issue-81365-5.rs: `let first = self.get();` with `get` a method of the `Deref` target.
void dr::Container::bad_borrow_through_deref_method() {
  const bool &first = deref().get(); // expect: reloco-borrow @a
  container_field = true;            // expect: reloco-borrow @a
  sink(first);
}
void bad_issue_81365_through_deref_method() {
  dr::Container c;
  c.bad_borrow_through_deref_method();
}

// case: bad issue_81365_through_arrow
// issue-81365-1.rs with the implicit deref written as `(*this)->`; issue-81365-8.rs (`&(*self).target_field`).
void dr::Container::bad_borrow_through_arrow() {
  const bool &first = (*this)->target_field; // expect: reloco-borrow @a
  container_field = true;                    // expect: reloco-borrow @a
  sink(first);
}
void bad_issue_81365_through_arrow() {
  dr::Container c;
  c.bad_borrow_through_arrow();
}

// case: bad issue_81365_through_a_field
// issue-81365-2.rs: `let first = &self.container.target_field; self.container.container_field = true;`.
namespace dr {
struct Outer {
  Container container;
  void bad_borrow() {
    const bool &first = container.deref().target_field; // expect: reloco-borrow @a
    container.container_field = true;                   // expect: reloco-borrow @a
    sink(first);
  }
};
} // namespace dr
void bad_issue_81365_through_a_field() {
  dr::Outer o;
  o.bad_borrow();
}

// case: bad issue_81365_through_two_derefs
// issue-81365-3.rs, issue-81365-4.rs: `Outer: Deref<Target = Container>`, `let first = &self.target_field;`
// through both.
namespace dr {
struct Outer2 {
  Container container;
  const Container &deref() const [[clang::lifetimebound]] { return container; }
  void bad_borrow() {
    const bool &first = deref().deref().target_field; // expect: reloco-borrow @a
    container.container_field = true;                 // expect: reloco-borrow @a
    sink(first);
  }
};
} // namespace dr
void bad_issue_81365_through_two_derefs() {
  dr::Outer2 o;
  o.bad_borrow();
}

// case: bad issue_81365_through_a_parameter
// issue-81365-7.rs: `fn bad_borrow(c: &mut Container) { let first = &c.target_field; c.container_field = true; }`.
void bad_issue_81365_through_a_parameter(dr::Container &c) {
  const bool &first = c->target_field; // expect: reloco-borrow @a
  c.container_field = true;            // expect: reloco-borrow @a
  sink(first);
}

// case: bad issue_81365_index_through_deref
// issue-81365-6.rs: `Container: Deref<Target = [()]>`, `let first = &self[0]; self.container_field = true;`.
namespace dr {
struct VecContainer {
  toy::vec<int> target;
  bool container_field = false;
  const toy::vec<int> &deref() const [[clang::lifetimebound]] { return target; }
  void bad_borrow() {
    const int &first = deref()[0]; // expect: reloco-borrow @a
    container_field = true;        // expect: reloco-borrow @a
    sink(first);
  }
};
} // namespace dr
void bad_issue_81365_index_through_deref() {
  dr::VecContainer c;
  c.target.push(1);
  c.bad_borrow();
}

// case: bad issue_81365_through_deref_mut
// issue-81365-11.rs: `let first = &mut self.target_field;` through `DerefMut`, written after the assignment.
namespace dr {
struct MutContainer {
  DerefTarget target;
  bool container_field = false;
  DerefTarget &deref_mut() [[clang::lifetimebound]] { return target; }
  void bad_borrow() {
    bool &first = deref_mut().target_field; // expect: reloco-borrow @a
    container_field = true;                 // expect: reloco-borrow @a
    first = false;                          // expect: reloco-borrow @a
  }
};
} // namespace dr
void bad_issue_81365_through_deref_mut() {
  dr::MutContainer c;
  c.bad_borrow();
}

// case: good field_borrowed_directly
// Without `Deref` the field borrow is of that field alone (Rust: disjoint fields).
void good_field_borrowed_directly(dr::Container &c) {
  const bool &first = c.target.target_field;
  c.container_field = true;
  sink(first);
}

// case: bad borrow_mut_object_twice
// borrowck-borrow-mut-object-twice.rs: `let y = x.f1(); x.f2(); y.use_ref();` with `f1(&mut self) -> &()`.
namespace dr {
struct Foo {
  virtual const int &f1() [[clang::lifetimebound]] = 0;
  virtual void f2() = 0;
  virtual ~Foo() = default;
};
} // namespace dr
void bad_borrow_mut_object_twice(dr::Foo &x) {
  const int &y = x.f1(); // expect: reloco-borrow @a
  x.f2();                // expect: reloco-borrow @a
  sink(y);
}

// case: bad multiple_mutable_borrows_65131
// multiple-mutable-borrows-error-65131.rs: `get_pair(&mut x, &mut x)`.
namespace dr {
void get_pair(int &a, int &b);
} // namespace dr
void bad_multiple_mutable_borrows_65131() {
  int x = 1;
  dr::get_pair(x, x); // expect: reloco-borrow
}

// case: bad receiver_changed_by_its_argument
// suggest-local-var-double-mut.rs: `self.foo(self.bar())` with `foo(&mut self, f32)` and `bar(&mut self)`: the
// receiver is borrowed before the argument (two-phase), which may only read it.
namespace dr {
struct Dm {
  float f = 0;
  int foo(float v) {
    f = v;
    return 0;
  }
  float bar() { return f += 1; }
  int cfoo(float v) const { return static_cast<int>(f + v); }
  void baz() {
    foo(bar()); // expect: reloco-borrow
  }
  void baz_shared() {
    cfoo(bar()); // expect: reloco-borrow
  }
};
} // namespace dr
void bad_receiver_changed_by_its_argument() {
  dr::Dm d;
  d.baz();
  d.baz_shared();
}

// case: bad receiver_changed_by_its_argument_through_a_parameter
// suggest-local-var-imm-and-mut.rs: `d.foo(d.bar())` on a parameter.
void bad_receiver_changed_by_its_argument_through_a_parameter(dr::Dm &d) {
  d.foo(d.bar()); // expect: reloco-borrow
}

// case: good receiver_read_by_its_argument
// Two-phase borrows: `v.push(v.len())`, the argument only reads the receiver.
void good_receiver_read_by_its_argument(toy::vec<int> &v) { v.push(static_cast<int>(v.size())); }

// case: bad move_mut_base_ptr
// borrowck-move-mut-base-ptr.rs: `let p = &*t0; let t1 = t0; *t1 = 22; p.use_ref();`.
void bad_move_mut_base_ptr(int &t0) {
  const int &p = t0; // expect: reloco-borrow @a
  int &t1 = t0;      // expect: reloco-borrow @a
  t1 = 22;           // expect: reloco-borrow @a
  sink(p);
}

// case: bad closure_borrow_conflict_11192
// closure-borrow-conflict-11192.rs: a closure assigning `ptr` called with `&*ptr`, which it reads after.
namespace dr {
struct F11 {
  int x = 0;
};
} // namespace dr
void bad_closure_borrow_conflict_11192() {
  toy::box<dr::F11> ptr = toy::box<dr::F11>::make();
  auto test = [&](const dr::F11 &foo) {
    sink(foo.x);
    ptr = toy::box<dr::F11>::make();
    sink(foo.x);
  };
  test(*ptr); // expect: reloco-borrow
}

// case: bad issue_82462
// issue-82462.rs: `for x in DroppingSlice(&*v).iter() { v.push(*x); }` with `iter(&self) -> Iter<'_, i32>` and a
// `Drop` for `DroppingSlice`: the iterator borrows the temporary. Rust keeps the temporary to the loop's end and
// reports the push (E0502); C++17 destroys it before the loop runs, so the loop uses a destroyed object.
namespace dr {
struct DroppingSlice {
  toy::vec<int> &v;
  ~DroppingSlice();
  toy::vec<int> &iter() const [[clang::lifetimebound]] { return v; }
};
} // namespace dr
void bad_issue_82462() {
  toy::vec<int> v;
  for (int x : dr::DroppingSlice{v}.iter()) { // expect: reloco-borrow
    v.push(x);
    break;
  }
}

// case: bad deref_and_mut_borrow_conflict
// deref-and-mut-borrow-conflict.rs: `MyPtr(s).poke(s)`, `MyPtr` holding `s` and `poke(&self, &mut usize)`.
namespace dr {
struct MyPtr {
  int &p;
  const int &deref() const [[clang::lifetimebound]] { return p; }
};
void poke(const int &self, int &s);
} // namespace dr
void bad_deref_and_mut_borrow_conflict(int &s) {
  dr::poke(dr::MyPtr{s}.deref(), s); // expect: reloco-borrow
}

// case: bad borrowed_mut_pointer_assign
// borrowed-mut-pointer-assign-overflow-on.rs: `let z = copy_borrowed_ptr(&mut y); *y.pointer += 1; *z.pointer += 1;`.
namespace dr {
struct S {
  int &pointer;
};
inline S copy_borrowed_ptr(S &p [[clang::lifetimebound]]) { return S{p.pointer}; }
} // namespace dr
void bad_borrowed_mut_pointer_assign() {
  int x = 1;
  dr::S y{x};
  dr::S z = dr::copy_borrowed_ptr(y);
  y.pointer += 1; // expect: reloco-borrow
  z.pointer += 1;
}

// case: bad issue_25793
// issue-25793.rs: `let r = &mut *self; r.get_size(self.width)`: the argument reads `self` while `r` holds it.
namespace dr {
struct HasInfo {
  int width = 0;
  int last = 0;
  int get_size(int n) { return last = n; }
  int get_other() {
    HasInfo &r = *this;
    return r.get_size(width); // expect: reloco-borrow
  }
};
} // namespace dr
void bad_issue_25793() {
  dr::HasInfo h;
  sink(h.get_other());
}

// case: bad autoref_3261
// borrowck-autoref-3261.rs: `x.with(|opt| { x = X(..); })`: the closure assigns `x` while `with` borrows it.
namespace dr {
struct X3 {
  int e = 0;
  template <typename F> void with(F &&blk) const { blk(e); }
};
} // namespace dr
void bad_autoref_3261() {
  dr::X3 x;
  x.with([&](const int &opt) { // expect: reloco-borrow
    x = dr::X3{};
    sink(opt);
  });
}
