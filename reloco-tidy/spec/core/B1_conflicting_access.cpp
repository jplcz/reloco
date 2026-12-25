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

#include <optional>
#include <utility>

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

// case: bad overlapping_arguments_callee_only_reads
// Rust judges by the signature: `fn size_plus(of: &mut Vec<i32>, x: &i32)` called as `size_plus(&mut v, &v[1])`
// is E0502, though the body never writes through `of`.
void bad_overlapping_arguments_callee_only_reads() {
  toy::vec<int> v = b1::numbers(2);
  sink(b1::size_plus(v, v[1])); // expect: reloco-borrow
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

// case: bad accessor_passing_member_by_reference_is_not_a_write
// Rust judges by the signature: `get(&mut self)` lends `h` mutably while `first` borrows `h.items` (E0499), though
// the body writes nothing.
void bad_accessor_passing_member_by_reference_is_not_a_write() {
  b1::holder h;
  int &first = h.items[0];         // expect: reloco-borrow @a
  const b1::handle k = h.get();    // expect: reloco-borrow @a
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

// case: bad conflict_in_template_instantiation
// A template is checked in its instantiations.
namespace b1 {
template <typename T> void push_while_viewing(toy::vec<T> &v, T x) {
  toy::span<T> s(v);
  v.push(x); // expect: reloco-borrow
  sink(s[0]);
}
} // namespace b1
void bad_conflict_in_template_instantiation() {
  toy::vec<int> v = b1::numbers(1);
  b1::push_while_viewing(v, 2);
}

// case: good sentinel_linked_to_itself
// A raw pointer member holds no borrow (Rust's `*mut T`): a list head whose sentinel points at itself does not lock
// itself, and writing through a raw pointer member is not a write to the object holding it.
namespace b1 {
struct raw_link {
  raw_link *next = nullptr;
  int value = 0;
};
class ring {
public:
  ring() {
    RULES_UNSAFE("the sentinel links to itself while the ring is empty") { root_.next = &root_; }
  }
  void bump() {
    root_.value += 1;
    RULES_UNSAFE("next points at root_ or a live linked node") { root_.next->value += 1; }
  }
  int value() const { return root_.value; }

private:
  raw_link root_;
};
} // namespace b1
void good_sentinel_linked_to_itself() {
  b1::ring r;
  r.bump();
  sink(r.value());
}

// case: good swap_through_raw_pointer
// Rust's ptr::swap: two elements reached through one raw pointer hold no borrows.
void good_swap_through_raw_pointer() {
  toy::vec<int> items = b1::numbers(2);
  RULES_UNSAFE("p points at the two live ints of items") {
    int *p = &items[0];
    using std::swap;
    swap(p[0], p[1]);
  }
  sink(items[0]);
}

// case: good raw_cursor_into_tree
// A raw pointer set in unsafe code keeps no borrow that conflicts (Rust's `&mut root as *mut T`): a cursor walking a
// tree it points into does not lock the tree's root.
namespace b1 {
struct tree {
  int value = 0;
  toy::vec<int> kids;
};
} // namespace b1
void good_raw_cursor_into_tree() {
  b1::tree root;
  RULES_UNSAFE("cur points at root, which lives through the loop") {
    b1::tree *cur = &root;
    root.value = 1;
    cur->value += 1;
    sink(root.value);
  }
}

// case: bad raw_pointer_outlives_local run
// It must still not outlive what it points to.
void bad_raw_pointer_outlives_local() {
  RULES_UNSAFE("deliberately wrong: p outlives x") {
    int *p = nullptr;
    {
      int x = 1;
      p = &x; // expect: reloco-borrow
    }
    sink(*p);
  }
}

// case: good node_through_raw_pointer_after_linking
// A borrow of what a raw pointer points to has no lifetime Rust checks (`&*p` is unbounded): a node linked into an
// intrusive table that keeps it can still be read through the pointer the code holds.
namespace b1 {
struct link_node {
  int value = 0;
  link_node *next = nullptr;
};
struct node_table {
  link_node *first = nullptr;
  void link(link_node &n [[clang::lifetime_capture_by(this)]]) {
    RULES_UNSAFE("n outlives the table: the caller keeps it alive") {
      n.next = first;
      first = &n;
    }
  }
};
} // namespace b1
void good_node_through_raw_pointer_after_linking() {
  b1::link_node storage;
  b1::node_table t;
  RULES_UNSAFE("n points at storage, which outlives t") {
    b1::link_node *n = &storage;
    t.link(*n);
    int &v = n->value;
    v = 2;
    sink(v);
  }
}

// case: good append_through_reference_to_tail_pointer
// `tail->next` for `link_node *&tail` goes through the pointer tail refers to: moving tail on does not overlap it.
namespace b1 {
inline void append(link_node *&tail, link_node &n) {
  RULES_UNSAFE("tail points at the list's last node") {
    link_node *&slot = tail->next;
    slot = &n;
    tail = slot;
  }
}
} // namespace b1
void good_append_through_reference_to_tail_pointer() {
  b1::link_node a;
  b1::link_node b;
  b1::link_node *tail = &a;
  append(tail, b);
  sink(tail == &b);
}

// case: good raw_pointer_argument_from_the_receiver
// A raw pointer argument in unsafe code holds no borrow (Rust's `list.splice(list.tail_ptr(), ..)`).
namespace b1 {
struct chain {
  link_node head;
  link_node *last() { return &head; }
  void insert_after(link_node *at, link_node &n) {
    RULES_UNSAFE("at is a node of this chain") {
      n.next = at->next;
      at->next = &n;
    }
    head.value += 1;
  }
};
} // namespace b1
void good_raw_pointer_argument_from_the_receiver() {
  b1::chain c;
  b1::link_node n;
  // `last` is `&mut self`: take the raw pointer first (Rust: two-phase borrows allow no `&mut` inside the call).
  RULES_UNSAFE("the chain's last node is live") {
    b1::link_node *const at = c.last();
    c.insert_after(at, n);
  }
  sink(c.head.value);
}

// case: good raw_pointer_elements_of_an_array
// Raw pointers stored as array elements hold no borrow (Rust's `[*const T; N]`): the values they point at can still
// be written while the table lives (a type-erased argument list).
void good_raw_pointer_elements_of_an_array() {
  toy::vec<int> values = b1::numbers(2);
  toy::vec<const int *> pointers;
  pointers.push(nullptr);
  pointers.push(nullptr);
  RULES_UNSAFE("the pointers are read only while values lives and keeps its size") {
    for (int i = 0; i < 2; ++i) {
      values[i] = i * 10;
      pointers[i] = &values[i];
    }
    sink(*pointers[1]);
  }
}

// case: good nested_index_reads_while_row_borrowed run
// `grid[i][0]` only read is Rust's `Index` all the way down: the shared borrow `row` stays valid beside it.
namespace b1 {
struct grid {
  toy::vec<toy::vec<int>> rows;
  int first_of(std::size_t i) {
    const toy::vec<int> &row = rows[i];
    const int head = rows[i][0];
    return head + row[0];
  }
};
} // namespace b1
void good_nested_index_reads_while_row_borrowed() {
  b1::grid g;
  g.rows.push(b1::numbers(2));
  sink(g.first_of(0));
}

// case: bad nested_index_write_while_row_borrowed
// `grid[i][0] = v` is `IndexMut` twice: it writes the grid while `row` still borrows it.
namespace b1 {
struct grid_writer {
  toy::vec<toy::vec<int>> rows;
  int reset(std::size_t i) {
    const toy::vec<int> &row = rows[i];
    rows[i][0] = 0; // expect: reloco-borrow
    return row[0];
  }
};
} // namespace b1

// case: good as_const_lends_shared run
// `std::as_const(x)` takes `T &` only to hand back `const T &`: Rust's `&x`, so reading `x` beside it is fine.
namespace b1 {
struct settings {
  int width = 4;
};
class [[gsl::Pointer]] settings_view {
public:
  explicit settings_view(const settings &s [[clang::lifetimebound]]) : s_(s) {}
  int width() const { return s_.width; }

private:
  const settings &s_;
};
} // namespace b1
void good_as_const_lends_shared() {
  b1::settings s;
  const b1::settings_view v(std::as_const(s));
  const int w = s.width;
  sink(w + v.width());
}

// case: bad write_while_lent_through_as_const
// A shared borrow still forbids writes, as Rust's `&x` does.
void bad_write_while_lent_through_as_const() {
  b1::settings s;
  const b1::settings_view v(std::as_const(s));
  s.width = 8; // expect: reloco-borrow
  sink(v.width());
}

// case: good iter_mut_elements_kept_apart run
// `for (T &x : v)` is Rust's `for x in v.iter_mut()`: each element is a fresh `&'a mut T` from the loop's one loan,
// so keeping one element and then writing through the next does not conflict.
namespace b1 {
class [[gsl::Pointer]] counter_ref {
public:
  explicit counter_ref(int &c [[clang::lifetimebound]]) : c_(c) {}
  void bump() { ++c_; }

private:
  int &c_;
};
struct counters {
  std::optional<counter_ref> first;
  std::optional<counter_ref> last;
  void keep_all(toy::vec<int> &values [[clang::lifetime_capture_by(this)]]) {
    for (int &v : values) {
      v += 1;
      if (!first)
        first.emplace(v);
      else
        last.emplace(v);
    }
  }
};
} // namespace b1
void good_iter_mut_elements_kept_apart() {
  toy::vec<int> values = b1::numbers(3);
  b1::counters c;
  c.keep_all(values);
  c.first.value().bump();
  c.last.value().bump();
  sink(values[0]);
}

// case: bad write_range_while_element_kept
// The elements kept still borrow the range: growing it while one is held is Rust's E0499.
namespace b1 {
struct counters_grow {
  std::optional<counter_ref> kept;
  void keep_then_grow(toy::vec<int> &values [[clang::lifetime_capture_by(this)]]) {
    for (int &v : values)
      kept.emplace(v);
    values.push(0); // expect: reloco-borrow
    kept.value().bump();
  }
};
} // namespace b1

// case: bad element_write_while_indexed_ref_lives
// A reference taken by indexing is a borrow of its own, not one of the loop's elements: the loop's mutable borrow
// conflicts with it (Rust: E0502 at `values.iter_mut()`).
void bad_element_write_while_indexed_ref_lives() {
  toy::vec<int> values = b1::numbers(3);
  const int &first = values[0];
  for (int &v : values) // expect: reloco-borrow
    v = 0;              // expect: reloco-borrow
  sink(first);
}

namespace b1 {
// Holds a mutable borrow of a vector and writes through it (Rust: `struct Appender<'a> { v: &'a mut Vec<i32> }`).
struct appender {
  toy::vec<int> &values;
  void put(int x) {
    for (int i = 0; i < 64; ++i)
      values.push(x);
  }
  void put_twice(int x) {
    put(x);
    put(x);
  }
  [[nodiscard]] int count() const { return static_cast<int>(values.size()); }
};
// Holds a non-const reference it only reads through: the borrow is shared, as Rust would type it.
struct peeker {
  toy::vec<int> &values;
  [[nodiscard]] int first() { return values[0]; }
};
} // namespace b1

// case: bad object_writing_through_its_borrow_while_vector_is_borrowed run
// The appender's member writes through the vector it borrows: its borrow is mutable from its creation (Rust: E0502
// at `&v[0]`), and the push reallocates what `first` refers to.
void bad_object_writing_through_its_borrow_while_vector_is_borrowed() {
  toy::vec<int> v = b1::numbers(1);
  b1::appender a{v};
  int &first = v[0]; // expect: reloco-borrow
  a.put(1);          // expect: reloco-borrow
  sink(first);
}

// case: bad object_writing_through_another_member run
// The write is in a member the called one calls on the same object.
void bad_object_writing_through_another_member() {
  toy::vec<int> v = b1::numbers(1);
  b1::appender a{v};
  int &first = v[0]; // expect: reloco-borrow
  a.put_twice(1);    // expect: reloco-borrow
  sink(first);
}

// case: good object_writing_through_its_borrow_before_vector_is_borrowed run
void good_object_writing_through_its_borrow_before_vector_is_borrowed() {
  toy::vec<int> v = b1::numbers(1);
  b1::appender a{v};
  a.put(1);
  const int count = a.count(); // the appender's last use: its borrow ends here
  int &first = v[0];
  sink(first + count);
}

// case: good object_only_reading_through_its_borrow run
// A member that only reads through the borrow, though not const, keeps it shared.
void good_object_only_reading_through_its_borrow() {
  toy::vec<int> v = b1::numbers(1);
  b1::peeker p{v};
  const int &first = v[0];
  sink(first + p.first());
}

// case: good sibling_reborrows_of_apart_parts run
// Two reborrows of parts of `*e` are apart, as with `e` a parameter (Rust: `let e = &mut self.many[i]; let x =
// e.at.get(); let st = &mut e.state; *st = 1;` compiles).
namespace b1 {
struct part_cursor {
  int v = 0;
  int &get() & [[clang::lifetimebound]] { return v; }
};
struct part_entry {
  part_cursor at;
  int state = 0;
};
struct part_holder {
  part_entry one;
  toy::vec<part_entry> many;

  int sibling_parts(std::size_t i) {
    part_entry &e = many[i];
    int &x = e.at.get();
    int &st = e.state;
    st = 1;
    return x + st;
  }
  int sibling_parts_of_a_field() {
    part_entry &e = one;
    int &x = e.at.get();
    int &st = e.state;
    st = 1;
    return x + st;
  }
};
} // namespace b1

void good_sibling_reborrows_of_apart_parts() {
  b1::part_holder h;
  h.many.push(b1::part_entry{});
  sink(h.sibling_parts(0) + h.sibling_parts_of_a_field());
}

// case: bad sibling_reborrows_of_one_part
// Two reborrows of the same part conflict.
namespace b1 {
int sibling_same_part(part_holder &h) {
  part_entry &e = h.one;
  int &x = e.at.get();
  part_cursor &c = e.at; // expect: reloco-borrow @same
  c.v = 2; // expect: reloco-borrow @same
  return x;
}
} // namespace b1

void bad_sibling_reborrows_of_one_part() {
  b1::part_holder h;
  sink(b1::sibling_same_part(h));
}

// case: bad copy_of_the_whole_reference_reaches_the_borrowed_part
// A copy of the whole reference reaches every part.
namespace b1 {
int copy_of_the_whole(part_holder &h) {
  part_entry &e = h.one;
  int &x = e.at.get();
  part_entry &all = e; // expect: reloco-borrow @whole
  all.at.v = 2; // expect: reloco-borrow @whole
  return x;
}
} // namespace b1

void bad_copy_of_the_whole_reference_reaches_the_borrowed_part() {
  b1::part_holder h;
  sink(b1::copy_of_the_whole(h));
}
