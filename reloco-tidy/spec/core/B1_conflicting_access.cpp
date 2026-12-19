// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule B1: while a borrow of an object is alive (a reference, pointer or view into it, or a value that carries
// one), the object may not be mutated, moved from or destroyed through any other path. A borrow lives from where it
// is created to its last use.
//
// Mutable borrows (Rust's exclusivity, kept where breaking it is a memory error):
//  * A write through a reference or pointer is a write to everything it borrows: it conflicts with every other
//    live borrow of that object, except the borrows it was itself derived from.
//  * A call that writes through one argument may not get another argument that borrows the same object (the
//    vector self-insert): the callee cannot know the two alias.
//  * A mutable borrow is exclusive, as Rust's `&mut`: a borrow that is written through anywhere (directly, through a
//    borrow derived from it, or by a function it is passed to) is mutable from its creation to its last use, and
//    reading the object or borrowing it again in that span conflicts. A borrow only read through is shared, as Rust
//    would type it, so a non-const reference that is never written does not lock the object.
//  * A borrow lent through `&self` (a const member function whose result borrows the object, as Rust's
//    `fn alloc(&self) -> &mut T`) is shared, with what the object borrows: writing through the result does not
//    write them, so a bump allocator's allocations live together. Writing the object itself still conflicts.
//  * Any write conflicts with live borrows of the place it writes, as in Rust, even one that frees nothing.
//    A range-for's hidden begin and end iterators are one borrow, as Rust's iter_mut is: element writes in the
//    loop body do not conflict with the end iterator.
//
// Rust:      "cannot borrow `v` as mutable because it is also borrowed as immutable".
// Prevents:  use after free and stale reads when a mutation reallocates, destroys or replaces what a borrow
//            refers to.
// Derived:   which calls mutate from constness; what a result borrows from the callee (Rust's elision until
//            summaries exist: a member function's result borrows its object).

#include "rules.hpp"
#include "toy.hpp"

using rules::sink;

namespace b1 {
inline toy::vec<int> numbers(int n) {
  toy::vec<int> v;
  for (int i = 0; i < n; ++i)
    v.push(i);
  return v;
}
} // namespace b1

// case: bad ref_then_push run
void bad_ref_then_push() {
  toy::vec<int> v = b1::numbers(1);
  int &r = v[0];
  for (int i = 0; i < 64; ++i)
    v.push(i); // expect: reloco-borrow
  sink(r);
}

// case: good push_then_ref run
void good_push_then_ref() {
  toy::vec<int> v = b1::numbers(1);
  for (int i = 0; i < 64; ++i)
    v.push(i);
  int &r = v[0];
  sink(r);
}

// case: good ref_dead_before_push run
void good_ref_dead_before_push() {
  toy::vec<int> v = b1::numbers(1);
  int &r = v[0];
  sink(r); // last use: the borrow ends here
  for (int i = 0; i < 64; ++i)
    v.push(i);
}

// case: bad pointer_then_clear run
void bad_pointer_then_clear() {
  toy::vec<int> v = b1::numbers(4);
  const int *p = &v[1];
  v.clear(); // expect: reloco-borrow
  RULES_UNSAFE("assumes the pointer is still valid: the borrow check shows it is not") { sink(*p); }
}

// case: bad iterator_loop_push run
void bad_iterator_loop_push() {
  toy::vec<int> v = b1::numbers(4);
  for (auto it = v.begin(); it != v.end(); ++it)
    if (*it == 3)
      v.push(9); // expect: reloco-borrow
}

// case: bad view_then_push run
void bad_view_then_push() {
  toy::vec<int> v = b1::numbers(1);
  toy::span<int> s(v);
  for (int i = 0; i < 64; ++i)
    v.push(i); // expect: reloco-borrow
  sink(s[0]);
}

// case: bad read_owner_while_mutable_ref
void bad_read_owner_while_mutable_ref() {
  toy::vec<int> v = b1::numbers(4);
  int &r = v[0];
  sink(static_cast<long>(v.size())); // expect: reloco-borrow
  r = 1;
}

// case: good read_owner_after_mutable_ref run
void good_read_owner_after_mutable_ref() {
  toy::vec<int> v = b1::numbers(4);
  int &r = v[0];
  r = 1;
  sink(static_cast<long>(v.size())); // `r` is no longer used
}

// case: good shared_refs_then_read run
void good_shared_refs_then_read() {
  toy::vec<int> v = b1::numbers(4);
  const toy::vec<int> &cv = v;
  const int &a = cv[0];
  const int &b = cv[1];
  sink(a + b + static_cast<long>(cv.size()));
}

// case: bad owner_reset_under_pointer run
void bad_owner_reset_under_pointer() {
  toy::box<toy::str> b = toy::box<toy::str>::make(40);
  toy::str *raw = b.get();
  b.reset(); // expect: reloco-borrow
  RULES_UNSAFE("assumes the pointer is still valid: the borrow check shows it is not") {
    sink(static_cast<long>(raw->size()));
  }
}

// case: good owner_reset_after_use run
void good_owner_reset_after_use() {
  toy::box<toy::str> b = toy::box<toy::str>::make(40);
  toy::str *raw = b.get();
  RULES_UNSAFE("raw points into b, which still owns the str") { sink(static_cast<long>(raw->size())); }
  b.reset();
}

// case: bad c_str_then_reassign run
void bad_c_str_then_reassign() {
  toy::str s(40);
  const char *p = s.c_str();
  s = toy::str(80, 'y'); // expect: reloco-borrow
  RULES_UNSAFE("assumes the pointer is still valid: the borrow check shows it is not") { sink(*p); }
}

// case: good borrow_reassigned_to_new_target run
void good_borrow_reassigned_to_new_target() {
  toy::vec<int> a = b1::numbers(1);
  toy::vec<int> b = b1::numbers(1);
  int *p = &a[0];
  RULES_UNSAFE("p points into a, unchanged since") { sink(*p); }
  p = &b[0]; // the old borrow of `a` is gone
  for (int i = 0; i < 64; ++i)
    a.push(i);
  RULES_UNSAFE("p points into b, unchanged since") { sink(*p); }
}

// case: bad borrow_on_one_branch run
void bad_borrow_on_one_branch() {
  toy::vec<int> a = b1::numbers(1);
  toy::vec<int> b = b1::numbers(1);
  int *p = &b[0];
  if (rules::zero_int() == 0)
    p = &a[0];
  for (int i = 0; i < 64; ++i)
    a.push(i); // expect: reloco-borrow
  RULES_UNSAFE("assumes the pointer is still valid: the borrow check shows it is not") { sink(*p); }
}

// case: bad write_through_alias_while_borrowed run
void bad_write_through_alias_while_borrowed() {
  toy::vec<int> v = b1::numbers(1);
  toy::vec<int> &m = v;
  int &e = v[0]; // expect: reloco-borrow @a
  for (int i = 0; i < 64; ++i)
    m.push(i); // expect: reloco-borrow @a
  sink(e);
}

// case: bad write_through_iterator_of_alias
// `m.end()` reads the vector while `it`, which writes it, is alive: Rust's `iter_mut` holds it exclusively. A
// range-for is one borrow (good range_for_element_writes).
void bad_write_through_iterator_of_alias() {
  toy::vec<int> v = b1::numbers(4);
  toy::vec<int> &m = v;
  for (auto it = m.begin(); it != m.end(); ++it) // expect: reloco-borrow
    *it += 1;
  sink(static_cast<long>(m.size()));
}

// case: bad iterator_loop_writes
void bad_iterator_loop_writes() {
  toy::vec<int> v = b1::numbers(4);
  for (auto it = v.begin(); it != v.end(); ++it) // expect: reloco-borrow @a
    *it = static_cast<int>(v.size());            // expect: reloco-borrow @a
  sink(v[0]);
}

// case: good element_loop_reads_size_first run
void good_element_loop_reads_size_first() {
  toy::vec<int> v = b1::numbers(4);
  const int n = static_cast<int>(v.size());
  for (int &e : v)
    e = n;
  sink(v[0]);
}

namespace b1 {
inline void push_copies(toy::vec<int> &into, const int &x) {
  for (int i = 0; i < 64; ++i)
    into.push(x);
}
inline long size_plus(toy::vec<int> &of, const int &x) { return static_cast<long>(of.size()) + x; }
} // namespace b1

// case: bad mutable_argument_overlaps_borrowed_argument run
void bad_mutable_argument_overlaps_borrowed_argument() {
  toy::vec<int> v = b1::numbers(1);
  b1::push_copies(v, v[0]); // expect: reloco-borrow
  sink(v[1]);
}

// case: good mutable_argument_with_unrelated_borrow run
void good_mutable_argument_with_unrelated_borrow() {
  toy::vec<int> v = b1::numbers(1);
  toy::vec<int> w = b1::numbers(1);
  b1::push_copies(v, w[0]);
  sink(v[1]);
}

// case: good overlapping_arguments_callee_only_reads run
void good_overlapping_arguments_callee_only_reads() {
  toy::vec<int> v = b1::numbers(2);
  sink(b1::size_plus(v, v[1])); // `of` is a non-const reference, but `size_plus` never writes through it
}

// case: bad scalar_write_while_borrowed
// Not a memory error (the int stays alive), but Rust rejects it: `let r = &x; x = 5; r`.
void bad_scalar_write_while_borrowed() {
  int x = 1;
  const int &r = x;
  x = 5; // expect: reloco-borrow
  sink(r);
}

// case: good range_for_element_writes run
namespace b1 {
struct table {
  toy::vec<int> data = numbers(4);
  void fill(int seed) {
    for (int &x : data)
      x = seed++; // the loop's begin and end iterators are one borrow, as Rust's iter_mut
  }
};
} // namespace b1
void good_range_for_element_writes() {
  b1::table t;
  t.fill(3);
  sink(t.data[0]);
}

// case: bad separate_end_iterator_while_writing
// Two separate borrows of `data`, one written through while the other is alive: Rust has no way to write it.
// A range-for, or recomputing `end()`, expresses the same loop with one borrow.
namespace b1 {
struct explicit_table {
  toy::vec<int> data = numbers(4);
  void fill(int seed) {
    auto end = data.end();
    for (auto it = data.begin(); it != end; ++it) // expect: reloco-borrow @a
      *it = seed++;                               // expect: reloco-borrow @a
  }
};
} // namespace b1
void bad_separate_end_iterator_while_writing() {
  b1::explicit_table t;
  t.fill(3);
  sink(t.data[0]);
}

// case: bad owner_write_through_element_reference run
void bad_owner_write_through_element_reference() {
  toy::vec<toy::box<int>> v;
  v.push(toy::box<int>::make(7));
  toy::box<int> &e = v[0];
  const int *c = e.get();
  e = toy::box<int>::make(8); // expect: reloco-borrow
  RULES_UNSAFE("assumes the pointer is still valid: the borrow check shows it is not") {
    sink(*c);
  } // the int `c` points to was freed with the old box
}

// case: bad ref_then_push_released_through_interface run
void bad_ref_then_push_released_through_interface() {
  toy::new_pool heap;
  toy::pooled_vec<int> v(heap);
  v.push(1);
  int &r = v[0];
  for (int i = 0; i < 64; ++i)
    v.push(i); // expect: reloco-borrow
  sink(r);
}

namespace b1 {
// A handle to a vector, built from a non-const reference it only keeps.
struct handle {
  toy::vec<int> *to;
  explicit handle(toy::vec<int> &v) : to(&v) {}
};
struct holder {
  toy::vec<int> items = numbers(2);
  handle get() { return handle(items); } // passes a member by non-const reference, writes nothing
};
} // namespace b1

// case: good accessor_passing_member_by_reference_is_not_a_write run
void good_accessor_passing_member_by_reference_is_not_a_write() {
  b1::holder h;
  int &first = h.items[0];
  const b1::handle k = h.get();
  RULES_UNSAFE("k.to points to h.items, which is alive") { sink(first + static_cast<long>(k.to->size())); }
}

// case: bad write_while_whole_object_borrowed
// Rust: `let m = &v; v.push(1); m.len()` is rejected. The object itself survives the write, so this is not a
// memory error here, but the rules follow Rust: a type that wants writes while borrowed provides them through
// interior mutability (const member functions changing `mutable` or atomic state), as Rust's `&self` methods do.
void bad_write_while_whole_object_borrowed() {
  toy::vec<int> v = b1::numbers(1);
  const toy::vec<int> &m = v;
  v.push(2); // expect: reloco-borrow
  sink(static_cast<long>(m.size()));
}

// A member that replaces its object wholesale (`*this = std::move(fresh)`) changes it, like any assignment.
namespace b1 {
class renewable {
public:
  renewable() = default;
  renewable(const renewable &) = delete;
  renewable &operator=(const renewable &) = delete;
  renewable(renewable &&o) noexcept : v_(std::move(o.v_)) {}
  renewable &operator=(renewable &&o) noexcept {
    v_ = std::move(o.v_);
    return *this;
  }
  const int *first() const [[clang::lifetimebound]] { return &v_[0]; }
  void renew() {
    renewable fresh;
    fresh.v_.push(7);
    *this = std::move(fresh);
  }
  void push(int x) { v_.push(x); }

private:
  toy::vec<int> v_;
};
} // namespace b1

// case: bad pointer_across_self_replacement run
void bad_pointer_across_self_replacement() {
  b1::renewable r;
  r.push(1);
  const int *p = r.first();
  r.renew(); // expect: reloco-borrow
  RULES_UNSAFE("assumes the pointer is still valid: the borrow check shows it is not") { sink(*p); }
}

// case: bad iterator_of_parameter_across_push run
// The referent of a reference parameter is a place like any other (Rust: `*data` behind `data: &mut Vec<i32>`).
void bad_iterator_of_parameter_across_push_impl(toy::vec<int> &data) {
  auto it = data.begin();
  data.push(3); // expect: reloco-borrow
  *it = 1;
}
void bad_iterator_of_parameter_across_push() {
  toy::vec<int> v = b1::numbers(1);
  bad_iterator_of_parameter_across_push_impl(v);
}

// case: good parameter_iterator_ends_before_push run
void good_parameter_iterator_ends_before_push_impl(toy::vec<int> &data) {
  auto it = data.begin();
  *it = 1;
  data.push(3);
}
void good_parameter_iterator_ends_before_push() {
  toy::vec<int> v = b1::numbers(1);
  good_parameter_iterator_ends_before_push_impl(v);
  sink(v[0]);
}

namespace b1_bump {
// A bump allocator over a caller's buffer, as Rust's bumpalo: `take(&self) -> &mut [T]` hands out disjoint parts.
struct view {
  RULES_UNSAFE("points at n ints of a buffer the view borrows") int *p = nullptr;
  std::size_t n = 0;
  int &operator[](std::size_t i) const {
    if (i >= n)
      __builtin_trap();
    RULES_UNSAFE("i < n") { return p[i]; }
  }
};
struct buffer {
  RULES_UNSAFE("indexed only through all(), which keeps its 8") int items[8] = {};
  view all() [[clang::lifetimebound]] {
    RULES_UNSAFE("the view covers the 8 items") { return view{items, 8}; }
  }
};
class bump {
public:
  explicit bump(view b [[clang::lifetimebound]]) : buf_(b) {}
  view take(std::size_t n) const [[clang::lifetimebound]] {
    RULES_UNSAFE("pos_ only grows until reset, which takes the allocator exclusively: parts never overlap") {
      if (n > buf_.n - pos_)
        return view{};
      const view part{buf_.p + pos_, n};
      pos_ += n;
      return part;
    }
  }
  void reset() {
    RULES_UNSAFE("a write through the exclusive object: no part is alive") { pos_ = 0; }
  }

private:
  view buf_;
  RULES_UNSAFE("a Cell: only take and reset touch it, neither while the other runs") mutable std::size_t pos_ = 0;
};
} // namespace b1_bump

// case: good bump_allocations_live_together run
void good_bump_allocations_live_together() {
  b1_bump::buffer b;
  const b1_bump::bump a{b.all()};
  const b1_bump::view x = a.take(2);
  const b1_bump::view y = a.take(2);
  x[0] = 1;
  y[0] = 2;
  x[1] = 3;
  sink(x[0] + y[0]);
}

// case: bad bump_reset_while_allocated
void bad_bump_reset_while_allocated() {
  b1_bump::buffer b;
  b1_bump::bump a{b.all()};
  const b1_bump::view x = a.take(2);
  a.reset(); // expect: reloco-borrow
  const b1_bump::view y = a.take(2);
  x[0] = 1;
  sink(y[0]);
}

// case: bad bump_write_buffer_while_allocated
void bad_bump_write_buffer_while_allocated() {
  b1_bump::buffer b;
  const b1_bump::bump a{b.all()};
  const b1_bump::view x = a.take(2);
  b = b1_bump::buffer{}; // expect: reloco-borrow
  sink(x[0]);
}

// case: bad bump_allocation_outlives_buffer run
void bad_bump_allocation_outlives_buffer() {
  b1_bump::view x;
  {
    b1_bump::buffer b;
    const b1_bump::bump a{b.all()}; // expect: reloco-borrow
    x = a.take(2);                  // expect: reloco-borrow
  }
  sink(x[0]);
}
