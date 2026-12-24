// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule B5: an object that was moved from may not be used again until it is assigned; a borrow of it taken before
// the move may not be used after it either.
//
// Rust:      "borrow of moved value", "cannot move out of `x` because it is borrowed".
// Prevents:  dereferencing the empty state a move leaves behind; reading through a borrow of contents that moved.
// Derived:   moves from std::move / std::forward and from passing to by-value or rvalue-reference parameters.
//            A Copy type is never moved from (Rust: a move of an i32 or an Option<i32> copies it): one that is
//            trivially copyable and trivially destructible (Rust's Copy cannot have Drop, E0184).

#include "rules.hpp"
#include "toy.hpp"

#include <utility>

using rules::sink;

// case: bad use_after_move run
void bad_use_after_move() {
  toy::box<toy::str> a = toy::box<toy::str>::make(40);
  toy::box<toy::str> b = std::move(a);
  sink(static_cast<long>(a->size())); // expect: reloco-borrow
}

// case: good reassigned_after_move run
void good_reassigned_after_move() {
  toy::box<toy::str> a = toy::box<toy::str>::make(40);
  toy::box<toy::str> b = std::move(a);
  a = toy::box<toy::str>::make(10);
  sink(static_cast<long>(a->size() + b->size()));
}

// case: bad borrow_used_after_move_and_drop run
void bad_borrow_used_after_move_and_drop() {
  toy::vec<int> v;
  v.push(1);
  int &r = v[0];
  {
    toy::vec<int> w = std::move(v); // expect: reloco-borrow
  }
  sink(r);
}

// case: bad moved_on_one_branch run
void bad_moved_on_one_branch() {
  toy::box<toy::str> a = toy::box<toy::str>::make(40);
  toy::box<toy::str> b;
  if (rules::zero_int() == 0)
    b = std::move(a);
  sink(static_cast<long>(a->size())); // expect: reloco-borrow
}

// case: bad moved_into_by_value_parameter run
namespace b5_take {
inline long take(toy::box<toy::str> b) { return static_cast<long>(b->size()); }
} // namespace b5_take
void bad_moved_into_by_value_parameter() {
  toy::box<toy::str> a = toy::box<toy::str>::make(40);
  sink(b5_take::take(std::move(a)));
  sink(static_cast<long>(a->size())); // expect: reloco-borrow
}

// case: good moved_in_loop_with_reassignment run
void good_moved_in_loop_with_reassignment() {
  toy::box<toy::str> a = toy::box<toy::str>::make(40);
  for (int i = 0; i < 3; ++i) {
    toy::box<toy::str> b = std::move(a);
    a = toy::box<toy::str>::make(10);
    sink(static_cast<long>(b->size()));
  }
}

// case: good copy_type_used_after_move run
// Rust: `let b = a;` copies an Option<i32>, and `a` stays usable.
namespace b5_copy {
struct maybe_int {
  int value = 0;
  bool valid = false;
};
} // namespace b5_copy
void good_copy_type_used_after_move() {
  b5_copy::maybe_int a{7, true};
  b5_copy::maybe_int b = std::move(a);
  int n = 3;
  int m = std::move(n);
  sink(static_cast<long>(a.value + b.value + n + m));
}

// case: bad type_with_destructor_used_after_move
// A destructor makes a type not Copy (Rust: Copy cannot be implemented for a type with Drop), even if its fields are.
namespace b5_copy {
struct counted {
  int value = 0;
  explicit counted(int v) : value(v) {}
  counted(counted &&) = default;
  counted &operator=(counted &&) = default;
  ~counted() { sink(static_cast<long>(value)); }
};
} // namespace b5_copy
void bad_type_with_destructor_used_after_move() {
  b5_copy::counted a(7);
  b5_copy::counted b = std::move(a);
  sink(static_cast<long>(a.value + b.value)); // expect: reloco-borrow
}

// A type whose copy is deleted is not Copy, even if it is trivially copyable in C++ (Rust: Copy is opted into, and
// a type that cannot be copied never is). A transaction that only moves is consumed by its `&&` methods.
namespace b5_tx {
class tx {
public:
  tx() noexcept = default;
  tx(const tx &) = delete;
  tx &operator=(const tx &) = delete;
  tx(tx &&) noexcept = default;
  tx &operator=(tx &&) noexcept = default;
  void write(long n) noexcept { size_ += n; }
  [[nodiscard]] long size() const noexcept { return size_; }
  [[nodiscard]] long commit() && noexcept { return size_; }

private:
  long size_ = 0;
};
inline void take(tx t) { sink(std::move(t).commit()); }
} // namespace b5_tx

// case: bad move_only_trivial_type_used_after_move
void bad_move_only_trivial_type_used_after_move() {
  b5_tx::tx a;
  b5_tx::take(std::move(a));
  a.write(1); // expect: reloco-borrow
}

// case: bad transaction_used_after_commit
void bad_transaction_used_after_commit() {
  b5_tx::tx t;
  t.write(3);
  sink(std::move(t).commit());
  t.write(1); // expect: reloco-borrow
}

// case: bad transaction_committed_twice
void bad_transaction_committed_twice() {
  b5_tx::tx t;
  sink(std::move(t).commit());
  sink(std::move(t).commit()); // expect: reloco-borrow
}

// case: bad transaction_committed_on_one_branch
void bad_transaction_committed_on_one_branch(bool flush) {
  b5_tx::tx t;
  if (flush)
    sink(std::move(t).commit());
  sink(t.size()); // expect: reloco-borrow
}

// case: bad transaction_committed_in_a_loop
void bad_transaction_committed_in_a_loop() {
  b5_tx::tx t;
  for (int i = 0; i < 3; ++i) {
    t.write(i); // expect: reloco-borrow
    sink(std::move(t).commit());
  }
}

// case: good transaction_begun_again_after_commit
void good_transaction_begun_again_after_commit() {
  long committed = 0;
  b5_tx::tx t;
  for (int i = 0; i < 3; ++i) {
    t.write(i);
    committed += std::move(t).commit();
    t = b5_tx::tx();
  }
  sink(committed);
}

// case: good transaction_committed_once
void good_transaction_committed_once() {
  b5_tx::tx t;
  t.write(2);
  sink(t.size());
  sink(std::move(t).commit());
}

// case: bad transaction_member_committed_through_a_reference
// Rust: E0507, a field behind `&mut self` cannot be moved out (Option::take moves it out and leaves None).
namespace b5_tx {
struct holder {
  tx pending;
  void flush() noexcept { sink(std::move(pending).commit()); } // expect: reloco-borrow
};
} // namespace b5_tx

namespace b5_base {
// A base whose reset gives it a value again; derived classes with and without members of their own.
struct slot {
  toy::box<toy::str> value = toy::box<toy::str>::make(1);
  [[clang::reinitializes]] void reset() noexcept { value = toy::box<toy::str>::make(1); }
};
struct same : slot {};
struct more : slot {
  toy::box<toy::str> extra = toy::box<toy::str>::make(2);
};
} // namespace b5_base

// case: good base_reset_reinitialises_a_class_adding_no_members
// The base is the whole object: its reset gives the moved-from object a value again.
void good_base_reset_reinitialises_a_class_adding_no_members() {
  b5_base::same a;
  b5_base::same b = std::move(a);
  a.reset();
  sink(static_cast<long>(a.value->size() + b.value->size()));
}

// case: bad base_reset_leaves_the_derived_members_moved
// The base is only part of the object: its reset is a call on a moved-from value (Rust: E0382), not an assignment.
void bad_base_reset_leaves_the_derived_members_moved() {
  b5_base::more a;
  b5_base::more b = std::move(a);
  a.reset(); // expect: reloco-borrow
  sink(static_cast<long>(b.extra->size()));
}
