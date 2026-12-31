// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule B2: an argument the callee may change may not alias another argument of the same call, the object a member
// is called on included: while the call runs, the other arguments' borrows are held.
//
// Rust:      "cannot borrow `v` as immutable because it is also borrowed as mutable" in `v.extend(&v)`, and in
//            `grow(&mut v, || v[0])` (a closure, or any argument holding a borrow, keeps it for the whole call); a
//            value copied out before the call is fine (two-phase borrows: `v.push(v[0])`).
// Prevents:  a callee reading memory it frees or moves through the other parameter.
// Derived:   which parameters the callee writes, from its body (Facts::writesParam, writesObject).

#include "rules.hpp"
#include "toy.hpp"

using rules::sink;

namespace b2 {
// Reads `x` after the first push may have moved the elements to new storage.
void append_twice(toy::vec<int> &dst, const int &x) {
  dst.push(x);
  dst.push(x);
}
// Walks `src` while it grows `dst`.
void append_all(toy::vec<int> &dst, toy::vec<int> &src) {
  for (int &x : src)
    dst.push(x);
}
// Grows `dst` while it holds what `f` returned: a closure that reads `dst` returns an element that moves.
template <class F> void grow_holding(toy::vec<int> &dst, F &&f) {
  const int &x = f();
  for (int i = 0; i < 64; ++i)
    dst.push(i);
  sink(x);
}
// A first element of a vector, held by reference.
struct first_of {
  const toy::vec<int> &v;
  const int &get() const { return v[0]; }
};
void grow_holding_first(toy::vec<int> &dst, const first_of &first) {
  const int &x = first.get();
  for (int i = 0; i < 64; ++i)
    dst.push(i);
  sink(x);
}
// Calls both, so what one of them changes the other one sees.
template <class F, class G> void run_both(F &&f, G &&g) {
  f();
  sink(static_cast<long>(g()));
}
template <class F, class G> void run_both_by_value(F f, G g) {
  f();
  sink(static_cast<long>(g()));
}
struct two_vecs {
  toy::vec<int> a;
  toy::vec<int> b;
};
inline int sizes(const two_vecs &p) { return static_cast<int>(p.a.size() + p.b.size()); }
} // namespace b2

// case: bad element_of_the_vector_it_grows run
void bad_element_of_the_vector_it_grows() {
  toy::vec<int> v;
  v.push(7);
  b2::append_twice(v, v[0]); // expect: reloco-borrow
  sink(v[2]);
}

// case: good copy_of_the_element run
void good_copy_of_the_element() {
  toy::vec<int> v;
  v.push(7);
  const int copy = v[0];
  b2::append_twice(v, copy);
  sink(v[2]);
}

// case: bad vector_appended_to_itself run
void bad_vector_appended_to_itself() {
  toy::vec<int> v;
  v.push(7);
  v.push(8);            // full: the first push in append_all moves the elements the loop still walks
  b2::append_all(v, v); // expect: reloco-borrow
  sink(static_cast<long>(v.size()));
}

// case: good vector_appended_from_another run
void good_vector_appended_from_another() {
  toy::vec<int> v;
  toy::vec<int> w;
  v.push(7);
  w.push(8);
  b2::append_all(v, w);
  sink(v[1]);
}

// case: good value_copied_before_the_call run
void good_value_copied_before_the_call() {
  toy::vec<int> v;
  v.push(7);
  v.push(v[0]);
  sink(v[1]);
}

// case: bad closure_reading_the_vector_it_grows run
void bad_closure_reading_the_vector_it_grows() {
  toy::vec<int> v;
  v.push(7);
  b2::grow_holding(v, [&v]() -> const int & { return v[0]; }); // expect: reloco-borrow
  sink(v[2]);
}

// case: bad named_closure_reading_the_vector_it_grows run
void bad_named_closure_reading_the_vector_it_grows() {
  toy::vec<int> v;
  v.push(7);
  auto first = [&v]() -> const int & { return v[0]; };
  b2::grow_holding(v, first); // expect: reloco-borrow
  sink(v[2]);
}

// case: bad holder_of_the_vector_it_grows run
void bad_holder_of_the_vector_it_grows() {
  toy::vec<int> v;
  v.push(7);
  b2::grow_holding_first(v, b2::first_of{v}); // expect: reloco-borrow
  sink(v[2]);
}

// case: good closure_reading_another_vector run
void good_closure_reading_another_vector() {
  toy::vec<int> v;
  toy::vec<int> w;
  w.push(7);
  b2::grow_holding(v, [&w]() -> const int & { return w[0]; });
  sink(v[1]);
}

// The object of a call may itself be what a call lent: its borrow is live until the outer call.
namespace b2 {
struct part {
  int value = 0;
  void take(int &out) noexcept { out = ++value; }
  void look(const int &in) noexcept { value += in; }
};
class whole {
public:
  whole &self() noexcept [[clang::lifetimebound]] { return *this; }
  part &inner() noexcept [[clang::lifetimebound]] { return part_; }
  void take(int &out) noexcept { out = ++count_; }
  void bad_takes_its_own_field() noexcept;
  void bad_part_takes_a_field() noexcept;
  void bad_part_looks_at_a_field() noexcept;
  void bad_part_from_a_function() noexcept;
  void good_disjoint_fields() noexcept;
  void good_other_places(int &out) noexcept;

private:
  part part_;
  int count_ = 0;
  int last_ = 0;
};
} // namespace b2

// case: bad object_lent_by_a_call_takes_its_own_field
void b2::whole::bad_takes_its_own_field() noexcept {
  self().take(last_); // expect: reloco-borrow
}

// case: bad object_lent_by_a_call_takes_a_field_beside_it
void b2::whole::bad_part_takes_a_field() noexcept {
  inner().take(last_); // expect: reloco-borrow
}

// case: bad object_lent_by_a_call_reads_a_field_beside_it
void b2::whole::bad_part_looks_at_a_field() noexcept {
  inner().look(last_); // expect: reloco-borrow
}

namespace b2 {
inline whole &same(whole &w [[clang::lifetimebound]]) noexcept { return w; }
} // namespace b2

// case: bad object_lent_by_a_function_takes_a_field_of_it
void b2::whole::bad_part_from_a_function() noexcept {
  b2::same(*this).take(last_); // expect: reloco-borrow
}

// case: good object_that_is_a_field_beside_the_argument
void b2::whole::good_disjoint_fields() noexcept {
  part_.take(last_);
  part_.look(last_);
}

// case: good object_lent_by_a_call_and_other_places
void b2::whole::good_other_places(int &out) noexcept {
  int local = 0;
  self().take(local);
  self().self().take(out);
  inner().take(local);
  inner().look(local);
}

// What a handle hands out is not borrowed from the handle: two of them may be apart (Rust: `let [a, b] = refs`).
namespace b2 {
struct handle {
  int &to;
  int &get() const noexcept { return to; }
};
inline void swap(int &a, int &b) noexcept {
  const int t = a;
  a = b;
  b = t;
}
} // namespace b2

// case: good references_handed_out_apart run
void good_references_handed_out_apart() {
  int a = 1;
  int b = 2;
  const b2::handle one{a};
  const b2::handle two{b};
  b2::swap(one.get(), two.get());
  sink(a);
  sink(b);
}

// case: bad closure_that_writes_before_one_that_reads
void bad_closure_that_writes_before_one_that_reads() {
  toy::vec<int> v;
  b2::run_both([&v] { v.push(1); }, [&v] { return v.size(); }); // expect: reloco-borrow
}

// case: bad closure_that_reads_before_one_that_writes
void bad_closure_that_reads_before_one_that_writes() {
  toy::vec<int> v;
  b2::run_both_by_value([&v] { return v.size(); }, // expect: reloco-borrow
                        [&v] {                     // expect: reloco-borrow
                          v.push(1);
                          return 0;
                        });
}

// case: bad closures_by_value_that_write_and_read
void bad_closures_by_value_that_write_and_read() {
  toy::vec<int> v;
  b2::run_both_by_value([&v] { v.push(1); }, [&v] { return v.size(); }); // expect: reloco-borrow
}

// case: bad closures_that_both_write
void bad_closures_that_both_write() {
  int n = 0;
  b2::run_both([&n] { n = 1; }, [&n] { return n = 2; }); // expect: reloco-borrow
  sink(n);
}

// case: bad closures_that_both_change_an_owner
void bad_closures_that_both_change_an_owner() {
  toy::vec<int> v;
  b2::run_both([&v] { v.push(1); }, // expect: reloco-borrow
               [&v] {
                 v.push(2);
                 return 0;
               });
}

// case: good closures_that_write_their_own
void good_closures_that_write_their_own() {
  int a = 0;
  int b = 0;
  b2::run_both([&a] { a = 1; }, [&b] { return b = 2; });
  sink(a + b);
}

// Rust 2021 (RFC 2229): a closure borrows the fields that it names, not the whole variable.
// case: good closures_that_write_different_fields
void good_closures_that_write_different_fields() {
  b2::two_vecs p;
  b2::run_both([&p] { p.a.push(1); }, [&p] { return p.b.size(); });
  b2::run_both([&p] { p.a.push(1); },
               [&p] {
                 p.b.push(2);
                 return 0;
               });
  b2::run_both_by_value([&p] { sink(static_cast<long>(p.b.size())); },
                        [&p] {
                          p.a.push(1);
                          return 0;
                        });
}

// case: good named_closures_that_write_different_fields
void good_named_closures_that_write_different_fields() {
  b2::two_vecs p;
  auto one = [&p] { p.a.push(1); };
  auto other = [&p] {
    p.b.push(2);
    return 0;
  };
  b2::run_both(one, other);
}

// case: bad closures_that_write_one_field
void bad_closures_that_write_one_field() {
  b2::two_vecs p;
  b2::run_both([&p] { p.a.push(1); }, // expect: reloco-borrow
               [&p] {
                 p.b.push(1);
                 p.a.push(2);
                 return 0;
               });
}

// case: bad closure_that_writes_a_field_of_what_another_one_reads
void bad_closure_that_writes_a_field_of_what_another_one_reads() {
  b2::two_vecs p;
  b2::run_both([&p] { p.a.push(1); }, [&p] { return b2::sizes(p); }); // expect: reloco-borrow
}

// case: bad closure_that_writes_a_field_while_it_is_borrowed
void bad_closure_that_writes_a_field_while_it_is_borrowed() {
  b2::two_vecs p;
  p.a.push(1);
  const int &first = p.a[0];
  auto grow = [&p] { p.a.push(2); }; // expect: reloco-borrow
  grow();                            // expect: reloco-borrow
  sink(first);
}

// case: good closures_that_write_different_members
struct good_closures_that_write_different_members {
  toy::vec<int> a;
  toy::vec<int> b;
  void run() {
    b2::run_both([this] { a.push(1); },
                 [this] {
                   b.push(2);
                   return 0;
                 });
  }
};

// case: bad closures_that_write_one_member
struct bad_closures_that_write_one_member {
  toy::vec<int> a;
  void run() {
    b2::run_both([this] { a.push(1); }, // expect: reloco-borrow
                 [this] {
                   a.push(2);
                   return 0;
                 });
  }
};

// case: good closures_that_only_read
void good_closures_that_only_read() {
  toy::vec<int> v;
  b2::run_both([&v] { sink(static_cast<long>(v.size())); }, [&v] { return v.size(); });
}

// case: good closures_of_different_variables
void good_closures_of_different_variables() {
  toy::vec<int> v;
  toy::vec<int> w;
  b2::run_both([&v] { v.push(1); }, [&w] { return w.size(); });
}

// case: good closure_that_reads_a_copy
void good_closure_that_reads_a_copy() {
  toy::vec<int> v;
  const auto size = v.size();
  b2::run_both([&v] { v.push(1); }, [size] { return size; });
}
