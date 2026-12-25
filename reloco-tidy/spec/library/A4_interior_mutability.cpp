// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule A4: a class may change through a shared borrow (a const member) only through state that cannot invalidate a
// borrow anyone holds: atomics, locks, and cells that hand out no references (reloco::cell). A non-const member
// borrows the object exclusively, so calling it conflicts with every other borrow of the object. A plain `mutable`
// member is unsafe code (rule C19): what its const members then do to it is the unsafe code's promise.
//
// Rust:      &self methods may mutate only through UnsafeCell (Cell, RefCell, Mutex, atomics); everything else needs
//            &mut self.
// Prevents:  a reference into the object dangling after a member the analyzer treated as harmless changed the
//            storage it refers into.
// Derived:   constness says it, as `&self` and `&mut self` do: there is no claim to make. A `mutable` member is
//            Rust's UnsafeCell: unsafe unless it is a cell, an atomic or a lock.

#include "rules.hpp"

#include <reloco/cell.hpp>
#include <reloco/guarded_mutex.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/mutex.hpp>
#include <reloco/optional_ref.hpp>
#include <reloco/spin_lock.hpp>
#include <reloco/string_view.hpp>
#include <reloco/typed_arena.hpp>
#include <reloco/unique_lock.hpp>
#include <reloco/unsafe_cell.hpp>

#include <atomic>
#include <string>
#include <vector>

using rules::sink;

// case: bad unproven_claim run
namespace a4_claim {
// add() reallocates storage that item() hands out references into: it takes the object exclusively.
class bag {
public:
  void add(int v) { items_.push_back(v); }
  const int &item(std::size_t i) const RELOCO_LIFETIMEBOUND { return items_.at(i); }

private:
  std::vector<int> items_;
};
} // namespace a4_claim
void bad_unproven_claim() {
  a4_claim::bag b;
  b.add(1);
  const int &first = b.item(0);
  for (int i = 0; i < 64; ++i)
    b.add(i); // expect: reloco-borrow
  sink(first);
}

// case: good atomic_counter run
namespace a4_atomic {
class counter {
public:
  // An atomic changes through a shared borrow: `&self`.
  void bump() const noexcept { n_.fetch_add(1, std::memory_order_relaxed); }
  long get() const noexcept { return n_.load(std::memory_order_relaxed); }

private:
  mutable std::atomic<long> n_{0}; // an atomic is a cell: `mutable` on it is safe
};
} // namespace a4_atomic
void good_atomic_counter() {
  a4_atomic::counter c;
  const a4_atomic::counter &view = c;
  c.bump();
  sink(view.get());
}

// case: good guarded_by_lock run
namespace a4_lock {
// The state the lock guards is reached only through the lock's guard (Rust's `Mutex<T>`): `add` changes it from
// `&self`, and nothing hands out a reference into it past the guard.
class concrete {
public:
  void add() const noexcept {
    auto g = state_.lock();
    helper(*g);
  }
  long total() const noexcept { return *state_.lock(); }

private:
  static void helper(long &n) noexcept { ++n; }
  reloco::guarded_mutex<long> state_;
};
} // namespace a4_lock
void good_guarded_by_lock() {
  a4_lock::concrete c;
  c.add();
  sink(c.total());
}

// case: bad lock_field_then_mut_self
namespace a4_lock_field {
// A lock beside the state it guards: holding its guard borrows the object, so a `&mut self` member called under
// it conflicts (Rust: E0502, `let g = self.lock.lock(); self.helper();`). The guarded state belongs in the lock.
class concrete {
public:
  void add() noexcept {
    reloco::unique_lock<reloco::mutex> g(lock_); // expect: reloco-borrow @a
    helper();                                    // expect: reloco-borrow @a
    g.unlock();
  }
  long total() const noexcept { return n_; }

private:
  void helper() noexcept { ++n_; }
  reloco::mutex lock_;
  long n_ = 0;
};
} // namespace a4_lock_field
void bad_lock_field_then_mut_self() {
  a4_lock_field::concrete c;
  c.add();
  sink(c.total());
}

// case: good mutable_cache run
namespace a4_mutable {
class word {
public:
  explicit word(std::string s) : text_(std::move(s)) {}
  std::size_t length() const noexcept {
    if (cached_.get() == 0)
      cached_.set(text_.size()); // a cell moves the value in and out: nothing can be borrowed from it
    return cached_.get();
  }

private:
  std::string text_;
  reloco::cell<std::size_t> cached_{0};
};
} // namespace a4_mutable
void good_mutable_cache() {
  const a4_mutable::word w(std::string(40, 'x'));
  sink(static_cast<long>(w.length()));
}

// case: bad mutable_container_lent run
namespace a4_lent {
// A `mutable` container whose elements are handed out is not interior mutability: grow() invalidates them. The
// `mutable` member is the unsafe promise (UnsafeCell) that is false here, and where it is rejected.
class names {
public:
  const std::string &first() const RELOCO_LIFETIMEBOUND { return items_.at(0); }
  void grow() const {
    for (int i = 0; i < 64; ++i)
      items_.emplace_back(40, 'y');
  }

private:
  mutable std::vector<std::string> items_{std::string(40, 'x')}; // expect: reloco-unsafe
};
} // namespace a4_lent
void bad_mutable_container_lent() {
  const a4_lent::names n;
  const std::string &f = n.first();
  n.grow(); // a shared borrow, as `&self`: the false promise is the `mutable` member's
  sink(f.at(0));
}

// case: good arena_alloc_is_shared run
namespace a4_arena {
// An arena hands out its objects through shared access (Rust's `Arena::alloc(&self) -> &mut T`): the objects made
// borrow the arena, not each other, so a builder keeps making them while it holds the ones it made.
struct node {
  explicit node(int v) noexcept : value(v) {}
  int value;
  reloco::optional<node &> next{};
};
} // namespace a4_arena
void good_arena_alloc_is_shared() {
  const reloco::typed_arena<a4_arena::node> nodes;
  a4_arena::node &a = nodes.try_alloc(1).value();
  a4_arena::node &b = nodes.try_alloc(2).value();
  b.value += a.value; // both live at once
  a.next = b;         // b goes into a, as `a.next = Some(b)`
  sink(a.next->value);
}

// case: bad arena_cleared_while_borrowed run
void bad_arena_cleared_while_borrowed() {
  reloco::typed_arena<a4_arena::node> nodes;
  const a4_arena::node &a = nodes.try_alloc(1).value();
  nodes.clear(); // expect: reloco-borrow
  sink(a.value);
}

// case: bad write_through_local_alias run
namespace a4_alias {
// A non-const member that changes the object through a local reference to a part of it (Rust's
// `let v = &mut self.items;`) changes the object as if it wrote the part directly.
class names {
public:
  const std::string &first() const RELOCO_LIFETIMEBOUND { return items_.at(0); }
  void grow() {
    std::vector<std::string> &items = items_;
    for (int i = 0; i < 64; ++i)
      items.emplace_back(40, 'y');
  }

private:
  std::vector<std::string> items_{std::string(40, 'x')};
};
} // namespace a4_alias
void bad_write_through_local_alias() {
  a4_alias::names n;
  const std::string &f = n.first();
  n.grow(); // expect: reloco-borrow
  sink(f.at(0));
}

// case: good builder_keeps_making_from_arena run
namespace a4_builder {
// A builder borrows the arena shared and its own bookkeeping exclusively (Rust's `Builder<'s, 'm>`): what it makes
// carries only the arena's borrow, so the builder goes on making while it holds what it made. Destroying what it
// owns (`names_`) ends no lease: only a destructor of its own (a guard's) would.
class builder {
public:
  builder(const reloco::typed_arena<a4_arena::node> &arena RELOCO_LIFETIMEBOUND,
          std::vector<int> &made RELOCO_LIFETIMEBOUND) noexcept
      : arena_(arena), made_(made) {}
  reloco::result<a4_arena::node &> make(int v) noexcept {
    made_.push_back(v);
    names_.emplace_back(40, 'n');
    reloco::result<a4_arena::node &> made = arena_.try_alloc(v);
    if (!made)
      return reloco::unexpected(made.error());
    return made;
  }

private:
  const reloco::typed_arena<a4_arena::node> &arena_;
  std::vector<int> &made_;
  std::vector<std::string> names_;
};
} // namespace a4_builder
void good_builder_keeps_making_from_arena() {
  const reloco::typed_arena<a4_arena::node> arena;
  std::vector<int> made;
  a4_builder::builder b(arena, made);
  a4_arena::node &x = b.make(1).value();
  a4_arena::node &y = b.make(2).value();
  x.next = y;
  sink(x.next->value + static_cast<int>(made.size()));
}

// case: bad builder_result_outlives_arena_clear run
void bad_builder_result_outlives_arena_clear() {
  reloco::typed_arena<a4_arena::node> arena;
  std::vector<int> made;
  a4_builder::builder b(arena, made);
  const a4_arena::node &x = b.make(1).value();
  arena.clear(); // expect: reloco-borrow
  sink(x.value);
}

// case: good shared_use_while_cell_contents_are_lent run
// A mutable borrow of a `mutable` member's contents, taken through `&self`, does not conflict with shared use of the
// object around it (Rust: `&mut` into an `UnsafeCell`, while `&self` methods run), as a lock guard's mutex is lent
// while the object's const members run.
namespace a4_cell_lend {
class scratchpad {
public:
  int step() const {
    int &s = scratch_;
    s = base(); // a `&self` call while s lends the cell's contents
    return s;
  }
  void reset() { scratch_ = 0; }
  int base() const { return base_; }

private:
  RELOCO_UNSAFE("only step() writes it, and nothing borrows it past the call") mutable int scratch_ = 0;
  int base_ = 3;
};
} // namespace a4_cell_lend
void good_shared_use_while_cell_contents_are_lent() {
  const a4_cell_lend::scratchpad p;
  sink(p.step());
}

// case: bad mutable_use_while_cell_contents_are_lent
// `&mut self` reaches the cell's contents too: it conflicts.
namespace a4_cell_lend {
class counter {
public:
  int bump() {
    int &s = scratch_;
    reset(); // expect: reloco-borrow
    return s;
  }
  void reset() { scratch_ = 0; }

private:
  RELOCO_UNSAFE("only bump() and reset() write it") mutable int scratch_ = 0;
};
} // namespace a4_cell_lend
void bad_mutable_use_while_cell_contents_are_lent() {
  a4_cell_lend::counter c;
  sink(c.bump());
}

// case: good mapped_borrow_read_while_held run
// `Ref::map(r, |s| s.as_str())`: a view of the cell's text, read while the mapped borrow holds the cell.
namespace a4_mapped {
struct text_holder {
  reloco::ref_cell<reloco::string_view> text_{reloco::string_view("hello")};
  [[nodiscard]] reloco::cell_ref<reloco::string_view> head() const noexcept {
    return text_.borrow().map([](const reloco::string_view &t) noexcept { return t.substr(0, 2); });
  }
};
} // namespace a4_mapped
void good_mapped_borrow_read_while_held() {
  const a4_mapped::text_holder h;
  sink(static_cast<int>((*h.head()).size()));
  const auto head = h.head();
  const reloco::string_view v = *head;
  sink(static_cast<int>(v.size()));
}

// case: bad mapped_view_outlives_its_borrow
// The `&str` a `Ref<str>` derefs to borrows the `Ref` (E0515): a guard is Drop, so its view is no copy of the cell's
// borrow, unlike a method of `&'a str` returning `'a`.
namespace a4_mapped {
inline reloco::string_view escaped_head(const text_holder &h) noexcept {
  const auto head = h.head();
  return *head; // expect: reloco-borrow
}
} // namespace a4_mapped
void bad_mapped_view_outlives_its_borrow() {
  const a4_mapped::text_holder h;
  sink(static_cast<int>(a4_mapped::escaped_head(h).size()));
}

// case: bad view_of_a_temporary_guard_escapes
// `h.head().deref()` returned: the temporary `Ref` is dropped at the end of the return while the `&str` still refers
// to it (E0716/E0515), whether the view is the deref itself or a part of it.
namespace a4_mapped {
inline reloco::string_view temporary_head(const text_holder &h) noexcept {
  return *h.head(); // expect: reloco-borrow
}
inline reloco::string_view temporary_part(const text_holder &h) noexcept {
  return (*h.head()).substr(1, 1); // expect: reloco-borrow
}
} // namespace a4_mapped
void bad_view_of_a_temporary_guard_escapes() {
  const a4_mapped::text_holder h;
  sink(static_cast<int>(a4_mapped::temporary_head(h).size() + a4_mapped::temporary_part(h).size()));
}

// case: bad view_through_a_guards_arrow_escapes
// `head.deref().get(1..2)` through `->`: `Deref::deref(&head)` borrows the guard, as `*head` does (E0515).
namespace a4_mapped {
inline reloco::string_view arrow_part(const text_holder &h) noexcept {
  const auto head = h.head();
  return head->substr(1, 1); // expect: reloco-borrow
}
} // namespace a4_mapped
void bad_view_through_a_guards_arrow_escapes() {
  const a4_mapped::text_holder h;
  sink(static_cast<int>(a4_mapped::arrow_part(h).size()));
}

// case: good mapped_borrow_narrowed_again run
// `Ref::map(Ref::map(r, |h| &h.part), |p| &p.text)`: map consumes the borrow and passes on the cell's, so the
// narrower borrow may be returned, from a named borrow or a temporary one.
namespace a4_mapped {
struct entry {
  reloco::string_view text;
};
struct entry_holder {
  reloco::ref_cell<entry> entry_{entry{reloco::string_view("hello")}};
  [[nodiscard]] reloco::cell_ref<entry> get() const noexcept RELOCO_LIFETIMEBOUND {
    return entry_.borrow().map([](const entry &e) noexcept { return e; });
  }
  [[nodiscard]] reloco::cell_ref<reloco::string_view> text() const noexcept RELOCO_LIFETIMEBOUND {
    auto whole = get();
    return std::move(whole).map([](const entry &e) noexcept { return e.text; });
  }
  [[nodiscard]] reloco::cell_ref<reloco::string_view> text_of_temporary() const noexcept RELOCO_LIFETIMEBOUND {
    return get().map([](const entry &e) noexcept { return e.text; });
  }
};
} // namespace a4_mapped
void good_mapped_borrow_narrowed_again() {
  const a4_mapped::entry_holder h;
  sink(static_cast<int>((*h.text()).size() + (*h.text_of_temporary()).size()));
}

// case: bad field_through_a_guards_arrow_escapes
// `&g.text` through `Deref` lives in the guard: a copy of the field returned past the guard (E0515/E0716).
namespace a4_mapped {
inline reloco::string_view leaked_text(const entry_holder &h) noexcept {
  return h.get()->text; // expect: reloco-borrow
}
} // namespace a4_mapped
void bad_field_through_a_guards_arrow_escapes() {
  const a4_mapped::entry_holder h;
  sink(static_cast<int>(a4_mapped::leaked_text(h).size()));
}

// case: good view_through_a_guards_arrow_while_held run
// A part of the guarded view, used while the guard holds the cell.
void good_view_through_a_guards_arrow_while_held() {
  const a4_mapped::text_holder h;
  const auto head = h.head();
  const reloco::string_view part = head->substr(1, 1);
  sink(static_cast<int>(part.size()));
}

// case: bad guard_moved_while_a_value_borrows_it
// `let v = &g.first[..]; Ref::map(g, |_| v)`: `v` borrows through `g`, which is moved while it does (E0505).
namespace a4_try_map {
struct rows {
  std::string first{"hello"};
};
struct model {
  reloco::ref_cell<rows> rows_{};
  [[nodiscard]] reloco::cell_ref<reloco::string_view> read() const noexcept RELOCO_LIFETIMEBOUND {
    auto g = rows_.borrow();
    const reloco::string_view v(g->first); // expect: reloco-borrow
    return std::move(g).map([&v](const rows &) noexcept { return v; }); // expect: reloco-borrow
  }
  // case: good value_built_inside_a_fallible_projection run
  // `Ref::filter_map(g, |r| Some(&r.first[..2]))`: built from the borrowed rows, it keeps their borrow.
  [[nodiscard]] reloco::result<reloco::cell_ref<reloco::string_view>> head() const noexcept RELOCO_LIFETIMEBOUND {
    return rows_.borrow().try_map([](const rows &r) noexcept -> reloco::result<reloco::string_view> {
      return reloco::string_view(r.first).substr(0, 2);
    });
  }
};
} // namespace a4_try_map
void bad_guard_moved_while_a_value_borrows_it() {
  const a4_try_map::model m;
  sink(static_cast<int>((*m.read()).size()));
}
void good_value_built_inside_a_fallible_projection() {
  const a4_try_map::model m;
  auto h = m.head();
  sink(h ? static_cast<int>((**h).size()) : 0);
}

// case: good projection_reads_captures_it_does_not_return run
// `Ref::filter_map(g, |r| if role == 0 { self.make(&r.first) } else { None })`: the closure borrows `role` and
// `self`, but its result borrows only the rows (and `self`): `role` may die with the function.
namespace a4_try_map {
struct reader {
  reloco::ref_cell<rows> rows_{};
  [[nodiscard]] reloco::string_view make(reloco::string_view t RELOCO_LIFETIMEBOUND) const noexcept { return t; }
  [[nodiscard]] reloco::result<reloco::cell_ref<reloco::string_view>> read(int role) const noexcept
      RELOCO_LIFETIMEBOUND {
    return rows_.borrow().try_map([&](const rows &r) noexcept -> reloco::result<reloco::string_view> {
      if (role == 0) {
        return make(reloco::string_view(r.first));
      }
      return reloco::string_view{};
    });
  }
  // case: bad projection_returns_a_captured_local
  // The closure returns the captured `role` itself: the result outlives it (E0515).
  [[nodiscard]] reloco::result<reloco::cell_ref<const int &>> leak(int role) const noexcept RELOCO_LIFETIMEBOUND {
    return rows_.borrow().try_map(
        [&](const rows &) noexcept -> reloco::result<const int &> { return role; }); // expect: reloco-borrow
  }
};
} // namespace a4_try_map
void good_projection_reads_captures_it_does_not_return() {
  const a4_try_map::reader m;
  auto h = m.read(0);
  sink(h ? static_cast<int>((**h).size()) : 0);
}
void bad_projection_returns_a_captured_local() {
  const a4_try_map::reader m;
  auto h = m.leak(1);
  sink(h ? **h : 0);
}

// case: bad closure_with_this_returns_a_captured_local
// `let c = || { self.touch(); &x }; c()` returned: the result borrows the local `x`, not only `self`.
namespace a4_try_map {
struct toucher {
  int n = 0;
  [[nodiscard]] int touch() const noexcept { return n; }
  [[nodiscard]] const int &pick() const noexcept {
    const int x = 4;
    const auto c = [this, &x]() noexcept -> const int & {
      (void)touch();
      return x;
    };
    return c(); // expect: reloco-borrow
  }
};
} // namespace a4_try_map
void bad_closure_with_this_returns_a_captured_local() {
  const a4_try_map::toucher t;
  sink(t.pick());
}

// case: good temporary_guards_deref_within_the_statement run
// `*c.borrow()`, `c.borrow_mut().push(..)`, `m.lock().unwrap().len()`: a guard made for one statement derefs there,
// and is dropped at its end (Rust 2024 drops a tail expression's temporaries before the block's locals).
void good_temporary_guards_deref_within_the_statement() {
  const reloco::ref_cell<std::vector<int>> c{std::vector<int>{1, 2}};
  c.borrow_mut()->push_back(3);
  (*c.borrow_mut()).push_back(4);
  sink(static_cast<int>(c.borrow()->size()));
  sink((*c.borrow()).at(3));
  const reloco::guarded_mutex<std::vector<int>> m{std::vector<int>{5}};
  m.lock()->push_back(6);
  sink(static_cast<int>(m.lock()->size())); // one guard per statement: two in one would deadlock, as in Rust
  sink((*m.lock()).at(0));
}

// case: bad reference_into_a_temporary_guard_outlives_it
// `let r = &*c.borrow();` used later: the temporary `Ref` is dropped at the end of the statement while `r` still
// refers through it (E0716), so a `borrow_mut` could change the vector under `r`.
void bad_reference_into_a_temporary_guard_outlives_it() {
  const reloco::ref_cell<std::vector<int>> c{std::vector<int>{1, 2}};
  const std::vector<int> &r = *c.borrow(); // expect: reloco-borrow
  c.borrow_mut()->clear();
  sink(r.at(0));
}

// case: bad reference_into_a_temporary_lock_guard_outlives_it
// `let r = &*m.lock().unwrap();` used later: the lock is released at the end of the statement (E0716).
void bad_reference_into_a_temporary_lock_guard_outlives_it() {
  const reloco::guarded_mutex<std::vector<int>> m{std::vector<int>{5}};
  const std::vector<int> &r = *m.lock(); // expect: reloco-borrow
  sink(r.at(0));
}

// case: good global_lock_is_sync run
// `static L: Mutex<()>`, `static S: SpinLock`: a lock synchronizes itself, so a global one is a Rust `static`, used
// from safe code (a mutable atomic inside it is Rust's `AtomicBool` field).
namespace a4_locks {
inline reloco::spin_lock spin{};
inline reloco::mutex blocking;
} // namespace a4_locks
void good_global_lock_is_sync() {
  a4_locks::spin.lock();
  RULES_UNSAFE("this thread locked spin above") { a4_locks::spin.unlock(); }
  a4_locks::blocking.lock();
  RULES_UNSAFE("this thread locked blocking above") { a4_locks::blocking.unlock(); }
}

// A write through an unsafe_cell's get() changes the cell's interior under shared access (Rust's
// `*self.slot.get() = v` in `&self`): a shared borrow of the owner held meanwhile does not conflict with it. A
// write through a safe accessor that hands out the owner's element mutably still does (Rust's IndexMut).
namespace a4_cell {
class RELOCO_POINTER reader {
public:
  explicit reader(const class holder &h RELOCO_LIFETIMEBOUND) noexcept : h_(h) {}
  [[nodiscard]] const class holder &held() const noexcept RELOCO_LIFETIMEBOUND { return h_; }

private:
  const class holder &h_;
};
class holder {
public:
  void set(int v) const noexcept {
    const reader r(*this);
    RULES_UNSAFE("only this thread reaches the slot, and no reference to it is live") { slot_.get() = v; }
    (void)r.held();
  }
  [[nodiscard]] int value() const noexcept {
    RULES_UNSAFE("only this thread reaches the slot, and nothing changes it meanwhile") { return slot_.get(); }
  }
  int &element() & noexcept RELOCO_LIFETIMEBOUND { return plain_; }

private:
  reloco::unsafe_cell<int> slot_{};
  int plain_ = 0;
};
} // namespace a4_cell

// case: good unsafe_cell_write_under_a_shared_borrow run
void good_unsafe_cell_write_under_a_shared_borrow() {
  const a4_cell::holder h;
  h.set(2);
  sink(h.value());
}

// case: bad accessor_write_under_a_shared_borrow
void bad_accessor_write_under_a_shared_borrow() {
  a4_cell::holder h;
  const a4_cell::reader r(h);
  h.element() = 1; // expect: reloco-borrow
  (void)r.held();
}
