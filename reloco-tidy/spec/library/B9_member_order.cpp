// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule B9: within one object, a member that borrows another member must be declared after it (members are
// destroyed in reverse order, so it is destroyed first), and an object whose member borrows another of its members
// may not be moved or copied: the copy would still borrow the original's member.
//
// Rust:      self-referential structs cannot be built without Pin; field drop order follows declaration order.
// Prevents:  a member's destructor freeing into an allocator member destroyed before it; a moved object reaching
//            into the moved-from (or freed) original.
// Derived:   which member initialisers and member bodies make one member borrow another (A2, B6); whether the
//            class is movable or copyable.

#include "rules.hpp"

#include <reloco/arena_allocator.hpp>
#include <reloco/cell.hpp>
#include <reloco/inplace_function.hpp>
#include <reloco/malloc_allocator.hpp>
#include <reloco/vector.hpp>

#include <memory>
#include <optional>
#include <utility>

using rules::sink;

// case: bad allocator_member_declared_after run
namespace b9_order {
struct cache {
  cache() = default;
  cache(cache &&) = delete;
  cache &operator=(cache &&) = delete;
  std::optional<reloco::vector<int>> v_;
  reloco::malloc_allocator<> heap_{reloco::default_allocator(), 64 * 1024};
  void init() noexcept {
    RULES_UNSAFE("the cache and the vector built from its allocator stay on this thread") { v_.emplace(heap_.ref()); } // expect: reloco-borrow
    for (int i = 0; i < 8; ++i)
      (void)v_.value().try_push_back(i);
  }
};
} // namespace b9_order
void bad_allocator_member_declared_after() {
  auto c = std::make_unique<b9_order::cache>();
  RULES_UNSAFE("c was made just above: it is not null") {
    c->init();
    sink(c->v_.value()[0]);
  }
}

// case: good allocator_member_declared_first run
namespace b9_order_ok {
struct cache {
  cache() = default;
  cache(cache &&) = delete;
  cache &operator=(cache &&) = delete;
  reloco::malloc_allocator<> heap_{reloco::default_allocator(), 64 * 1024};
  std::optional<reloco::vector<int>> v_;
  void init() noexcept {
    RULES_UNSAFE("the cache and the vector built from its allocator stay on this thread") { v_.emplace(heap_.ref()); }
    for (int i = 0; i < 8; ++i)
      (void)v_.value().try_push_back(i);
  }
};
} // namespace b9_order_ok
void good_allocator_member_declared_first() {
  auto c = std::make_unique<b9_order_ok::cache>();
  RULES_UNSAFE("c was made just above: it is not null") {
    c->init();
    sink(c->v_.value()[0]);
  }
}

// case: bad movable_self_reference run
namespace b9_move {
struct pooled {
  reloco::arena_allocator arena_{reloco::arena_allocator_context(1024)};
  RULES_UNSAFE("the arena and the vector built from it stay on this thread")
  reloco::vector<int> v_{arena_.ref()}; // expect: reloco-borrow
};
} // namespace b9_move
void bad_movable_self_reference() {
  auto a = std::make_unique<b9_move::pooled>();
  b9_move::pooled b;
  RULES_UNSAFE("a was made just above: it is not null") {
    (void)a->v_.try_push_back(1);
    b = std::move(*a);
  }
  a.reset();
  for (int i = 0; i < 64; ++i)
    (void)b.v_.try_push_back(i);
  sink(b.v_[0]);
}

// case: good pinned_self_reference run
namespace b9_pinned {
struct pooled {
  pooled() = default;
  pooled(pooled &&) = delete;
  pooled &operator=(pooled &&) = delete;
  reloco::arena_allocator arena_{reloco::arena_allocator_context(1024)};
  RULES_UNSAFE("the arena and the vector built from it stay on this thread")
  reloco::vector<int> v_{arena_.ref()};
};
} // namespace b9_pinned
void good_pinned_self_reference() {
  auto a = std::make_unique<b9_pinned::pooled>();
  RULES_UNSAFE("a was made just above: it is not null") {
    for (int i = 0; i < 64; ++i)
      (void)a->v_.try_push_back(i);
    sink(a->v_[0]);
  }
}

// case: bad movable_object_keeps_a_closure_over_itself run
// A `[this]` closure kept in a member borrows the whole object (Rust: a self-referential struct needs Pin): a moved
// object's closure still reaches the original, here gone.
namespace b9_this {
struct counter {
  reloco::cell<int> n{0};
  reloco::inplace_function<void(), 32> on_{};
  counter() noexcept {
    on_ = [this]() noexcept { n.set(n.get() + 1); }; // expect: reloco-borrow
  }
  counter(counter &&) noexcept = default;
  counter &operator=(counter &&) noexcept = default;
};
} // namespace b9_this
void bad_movable_object_keeps_a_closure_over_itself() {
  auto a = std::make_unique<b9_this::counter>();
  RULES_UNSAFE("a was made just above: it is not null") {
    b9_this::counter b(std::move(*a));
    a.reset();
    b.on_();
    sink(b.n.get());
  }
}

// case: bad movable_object_keeps_a_closure_over_itself_through_a_guard
// The same, stored through the guard of a cell member from a method on a shared object.
namespace b9_this_guard {
struct counter {
  reloco::cell<int> n{0};
  reloco::ref_cell<reloco::inplace_function<void(), 32>> on_{};
  void arm() const noexcept {
    *on_.borrow_mut() = [this]() noexcept { n.set(n.get() + 1); }; // expect: reloco-borrow
  }
};
} // namespace b9_this_guard
void bad_movable_object_keeps_a_closure_over_itself_through_a_guard() {
  const b9_this_guard::counter c;
  c.arm();
  sink(c.n.get());
}

// case: bad movable_object_keeps_itself_through_its_own_method
// A method of the object that stores its argument in it (`keep`), given a closure over the object.
namespace b9_this_keep {
struct counter {
  reloco::cell<int> n{0};
  reloco::ref_cell<reloco::inplace_function<void(), 32>> on_{};
  template <typename F> void keep(F &&f) const noexcept {
    *on_.borrow_mut() = reloco::inplace_function<void(), 32>(std::forward<F>(f));
  }
  void arm() const noexcept {
    keep([this]() noexcept { n.set(1); }); // expect: reloco-borrow
  }
};
} // namespace b9_this_keep
void bad_movable_object_keeps_itself_through_its_own_method() {
  const b9_this_keep::counter c;
  c.arm();
  sink(c.n.get());
}

// case: good pinned_object_keeps_a_closure_over_itself run
// Pinned (no copy or move), the object may keep a closure over itself: it never runs on another object.
namespace b9_this_pinned {
struct counter {
  reloco::cell<int> n{0};
  reloco::ref_cell<reloco::inplace_function<void(), 32>> on_{};
  counter() noexcept {
    *on_.borrow_mut() = [this]() noexcept { n.set(n.get() + 1); };
  }
  counter(const counter &) = delete;
  counter &operator=(const counter &) = delete;
  void fire() const noexcept { (*on_.borrow_mut())(); }
};
} // namespace b9_this_pinned
void good_pinned_object_keeps_a_closure_over_itself() {
  const b9_this_pinned::counter c;
  c.fire();
  sink(c.n.get());
}

// case: good closure_copying_a_member_borrows_nothing run
// A closure given a copy of a member's value (`[k = n]`) borrows nothing of the object, so the object may move.
namespace b9_this_copy {
struct counter {
  int n = 4;
  reloco::inplace_function<int(), 32> on_{};
  counter() noexcept {
    on_ = [k = n]() noexcept { return k; };
  }
};
} // namespace b9_this_copy
void good_closure_copying_a_member_borrows_nothing() {
  b9_this_copy::counter a;
  const b9_this_copy::counter b = std::move(a);
  sink(b.n);
}
