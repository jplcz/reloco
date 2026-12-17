// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/allocator.hpp>
#include <reloco/default_allocator.hpp>
#include <reloco/rc.hpp>

#include <utility>

namespace {

struct widget {
  int value;
  static int live_count;

  explicit widget(int v) noexcept : value(v) { ++live_count; }
  ~widget() { --live_count; }
};

int widget::live_count = 0;

struct self_aware_widget : reloco::enable_rc_from_this<self_aware_widget> {
  int value;
  explicit self_aware_widget(int v) noexcept : value(v) {}
};

// Every allocation request fails, exercising the box-allocation-failure
// path of both try_allocate_rc and try_allocate_combined_rc.
struct exhausted_allocator_tag {};

// Succeeds `budget` times, then fails; forwards to the default allocator.
struct budget_allocator_tag {
  static inline int budget = 0;
};

} // namespace

template <> struct reloco::allocator_traits<budget_allocator_tag> {
  using context_type = void;

  static reloco::result<reloco::mem_block> allocate(std::size_t bytes, std::size_t align) noexcept {
    if (budget_allocator_tag::budget == 0)
      return reloco::unexpected(reloco::error::allocation_failed);
    --budget_allocator_tag::budget;
    RELOCO_UNSAFE("@@REASON@@") { return reloco::default_allocator().allocate(bytes, align); }
  }

  static void deallocate(void *p, std::size_t bytes) noexcept {
    RELOCO_UNSAFE("@@REASON@@") { reloco::default_allocator().deallocate(p, bytes); }
  }
};

template <> struct reloco::allocator_traits<exhausted_allocator_tag> {
  using context_type = void;

  static reloco::result<reloco::mem_block> allocate(std::size_t, std::size_t) noexcept {
    return reloco::unexpected(reloco::error::allocation_failed);
  }

  static void deallocate(void *, std::size_t) noexcept {}
};

TEST(RcTest, TryCreateRcUsesDefaultAllocator) {
  widget::live_count = 0;
  auto r = reloco::try_create_rc<widget>(42);
  ASSERT_TRUE(r.has_value());
  EXPECT_EQ(r->get()->value, 42);
}

TEST(RcTest, TryCreateCombinedRcUsesDefaultAllocator) {
  widget::live_count = 0;
  auto r = reloco::try_create_combined_rc<widget>(7);
  ASSERT_TRUE(r.has_value());
  EXPECT_EQ(r->get()->value, 7);
}

TEST(RcTest, TryAllocateRcReportsBoxAllocationFailure) {
  reloco::allocator<exhausted_allocator_tag> alloc;
  auto r = reloco::try_allocate_rc<widget>(alloc.ref(), 1);
  ASSERT_FALSE(r.has_value());
  EXPECT_EQ(r.error(), reloco::error::allocation_failed);
}

TEST(RcTest, TryAllocateCombinedRcReportsBoxAllocationFailure) {
  reloco::allocator<exhausted_allocator_tag> alloc;
  auto r = reloco::try_allocate_combined_rc<widget>(alloc.ref(), 1);
  ASSERT_FALSE(r.has_value());
  EXPECT_EQ(r.error(), reloco::error::allocation_failed);
}

TEST(RcTest, DefaultConstructedIsNull) {
  reloco::rc<widget> p;
  EXPECT_FALSE(p);
  EXPECT_EQ(p.get(), nullptr);
  EXPECT_EQ(p.use_count(), 0u);
}

TEST(RcTest, CopyIncrementsUseCount) {
  widget::live_count = 0;
  auto r = reloco::try_create_combined_rc<widget>(1);
  reloco::rc<widget> a = std::move(r.value());
  reloco::rc<widget> b = a;
  EXPECT_EQ(a.use_count(), 2u);
  EXPECT_EQ(b.use_count(), 2u);
  EXPECT_EQ(widget::live_count, 1);
}

TEST(RcTest, LastOwnerReleasingDestroysTheObject) {
  widget::live_count = 0;
  auto r = reloco::try_create_combined_rc<widget>(1);
  reloco::rc<widget> a = std::move(r.value());
  {
    reloco::rc<widget> b = a;
    EXPECT_EQ(widget::live_count, 1);
  }
  EXPECT_EQ(a.use_count(), 1u);
  EXPECT_EQ(widget::live_count, 1);
  a.reset();
  EXPECT_EQ(widget::live_count, 0);
}

TEST(RcTest, MoveConstructionTransfersOwnershipAndNullsSource) {
  RELOCO_UNSAFE("Inspects the moved-from object on purpose: reloco defines its state after a move (empty, null), which "
                "safe code never reads.") {
    auto r = reloco::try_create_rc<widget>(9);
    reloco::rc<widget> a = std::move(r.value());
    reloco::rc<widget> b = std::move(a);
    EXPECT_FALSE(a);
    EXPECT_TRUE(b);
    EXPECT_EQ(b->value, 9);
  }
}

TEST(RcTest, WeakRcLockSucceedsWhileObjectAlive) {
  auto r = reloco::try_create_combined_rc<widget>(3);
  reloco::rc<widget> a = std::move(r.value());
  reloco::weak_rc<widget> w = a;
  EXPECT_FALSE(w.expired());

  auto locked = w.lock();
  ASSERT_TRUE(locked.has_value());
  EXPECT_EQ(locked->get()->value, 3);
  EXPECT_EQ(a.use_count(), 2u);
}

TEST(RcTest, WeakRcLockFailsAfterObjectDestroyed) {
  reloco::weak_rc<widget> w;
  {
    auto r = reloco::try_create_combined_rc<widget>(4);
    reloco::rc<widget> a = std::move(r.value());
    w = a;
  }
  EXPECT_TRUE(w.expired());
  auto locked = w.lock();
  ASSERT_FALSE(locked.has_value());
  EXPECT_EQ(locked.error(), reloco::error::pointer_expired);
}

TEST(RcTest, WeakRcLockFailsOnDefaultConstructed) {
  reloco::weak_rc<widget> w;
  auto locked = w.lock();
  ASSERT_FALSE(locked.has_value());
  EXPECT_EQ(locked.error(), reloco::error::empty_pointer);
}

TEST(RcTest, RcFromThisReturnsASharedOwner) {
  auto r = reloco::try_create_combined_rc<self_aware_widget>(11);
  reloco::rc<self_aware_widget> a = std::move(r.value());

  auto self = a->rc_from_this();
  ASSERT_TRUE(self.has_value());
  EXPECT_EQ(self->get(), a.get());
  EXPECT_EQ(a.use_count(), 2u);
}

TEST(RcTest, RcFromThisFailsBeforeOwnedByAnyRc) {
  self_aware_widget w(5);
  auto self = w.rc_from_this();
  EXPECT_FALSE(self.has_value());
}

TEST(RcTest, EqualityComparesUnderlyingPointer) {
  auto r1 = reloco::try_create_rc<widget>(1);
  auto r2 = reloco::try_create_rc<widget>(1);
  reloco::rc<widget> a = std::move(r1.value());
  reloco::rc<widget> b = std::move(r2.value());
  reloco::rc<widget> c = a;

  EXPECT_TRUE(a == c);
  EXPECT_FALSE(a == b);
  EXPECT_TRUE(a != b);
  EXPECT_TRUE(a != nullptr);

  reloco::rc<widget> empty;
  EXPECT_TRUE(empty == nullptr);
}

TEST(RcTest, IsTriviallyRelocatable) {
  static_assert(reloco::is_trivially_relocatable<reloco::rc<widget>>::value, "rc<T> should be trivially relocatable");
  static_assert(reloco::is_trivially_relocatable<reloco::weak_rc<widget>>::value,
                "weak_rc<T> should be trivially relocatable");
}

namespace {

struct copyable_counter {
  int value;
  explicit copyable_counter(int v) noexcept : value(v) {}
};

struct tree_node {
  reloco::weak_rc<tree_node> parent;
  int id;
  tree_node(reloco::weak_rc<tree_node> p, int i) noexcept : parent(std::move(p)), id(i) {}
};

} // namespace

TEST(RcExtrasTest, CountsAndPtrEq) {
  auto a = reloco::try_create_combined_rc<widget>(1).value();
  EXPECT_EQ(a.strong_count(), 1u);
  EXPECT_EQ(a.weak_count(), 0u);
  EXPECT_TRUE(a.is_unique());

  auto w = reloco::downgrade(a);
  auto b = a;
  EXPECT_EQ(a.strong_count(), 2u);
  EXPECT_EQ(a.weak_count(), 1u);
  EXPECT_EQ(w.weak_count(), 1u);
  EXPECT_EQ(w.strong_count(), 2u);
  EXPECT_TRUE(reloco::ptr_eq(a, b));
  EXPECT_TRUE(w.ptr_eq(w));
  EXPECT_TRUE(w.upgrade().has_value());

  auto other = reloco::try_create_combined_rc<widget>(1).value();
  EXPECT_FALSE(reloco::ptr_eq(a, other));
}

TEST(RcExtrasTest, EnableRcFromThisObserverIsNotCounted) {
  auto r = reloco::try_create_combined_rc<self_aware_widget>(3).value();
  EXPECT_EQ(r.weak_count(), 0u);
  EXPECT_TRUE(r.is_unique());
  EXPECT_TRUE(r.try_get_mut().has_value());
}

TEST(RcExtrasTest, TryGetMutOnlyWhenUnique) {
  auto a = reloco::try_create_combined_rc<widget>(1).value();
  ASSERT_TRUE(a.try_get_mut());
  a.try_get_mut().value()->value = 9;
  EXPECT_EQ(a->value, 9);

  auto w = reloco::downgrade(a);
  EXPECT_EQ(a.try_get_mut().error(), reloco::error::invalid_state);
  w.reset();
  auto b = a;
  EXPECT_EQ(a.try_get_mut().error(), reloco::error::invalid_state);
  reloco::rc<widget> empty;
  EXPECT_EQ(empty.try_get_mut().error(), reloco::error::empty_pointer);
}

TEST(RcExtrasTest, MakeMutClonesWhenSharedAndKeepsOthersIntact) {
  auto a = reloco::try_create_combined_rc<copyable_counter>(10).value();
  auto b = a;
  auto p = a.try_make_mut();
  ASSERT_TRUE(p);
  p.value()->value = 20;
  EXPECT_EQ(a->value, 20);
  EXPECT_EQ(b->value, 10);
  EXPECT_FALSE(reloco::ptr_eq(a, b));
  EXPECT_TRUE(a.is_unique());
  EXPECT_TRUE(b.is_unique());
}

TEST(RcExtrasTest, MakeMutUniqueIsInPlaceAndWeakOnlyDetaches) {
  RELOCO_UNSAFE("`before` is only compared as an address after `try_make_mut` (Rust: `Rc::as_ptr`, a raw pointer that "
                "borrows nothing); it is never dereferenced once the value may have moved.") {
    auto a = reloco::try_create_combined_rc<copyable_counter>(1).value();
    auto *before = a.get();
    EXPECT_EQ(a.try_make_mut().value(), before);

    auto w = reloco::downgrade(a);
    ASSERT_TRUE(a.try_make_mut());
    EXPECT_NE(a.get(), before);
    EXPECT_TRUE(w.expired());
    EXPECT_EQ(a->value, 1);
  }
}

TEST(RcExtrasTest, MakeMutAllocationFailureLeavesRcUnchanged) {
  reloco::allocator<budget_allocator_tag> alloc;
  budget_allocator_tag::budget = 1;
  auto a = reloco::try_allocate_combined_rc<copyable_counter>(alloc.ref(), 5).value();
  auto b = a;
  // The budget is spent, so the clone-on-write copy cannot be allocated.
  auto m = a.try_make_mut();
  ASSERT_FALSE(m);
  EXPECT_EQ(m.error(), reloco::error::allocation_failed);
  EXPECT_EQ(a->value, 5);
  EXPECT_TRUE(reloco::ptr_eq(a, b));
  EXPECT_EQ(a.strong_count(), 2u);

  budget_allocator_tag::budget = 1;
  ASSERT_TRUE(a.try_make_mut());
  EXPECT_FALSE(reloco::ptr_eq(a, b));
}

TEST(RcExtrasTest, TryUnwrapAndUnwrapOrClone) {
  widget::live_count = 0;
  auto a = reloco::try_create_combined_rc<copyable_counter>(7).value();
  auto b = a;
  EXPECT_EQ(a.try_unwrap().error(), reloco::error::invalid_state);
  EXPECT_EQ(a.strong_count(), 2u);
  b.reset();
  auto v = a.try_unwrap();
  ASSERT_TRUE(v);
  EXPECT_EQ(v.value().value, 7);
  EXPECT_FALSE(a);

  auto c = reloco::try_create_combined_rc<copyable_counter>(8).value();
  auto d = c;
  auto cloned = std::move(d).unwrap_or_clone();
  ASSERT_TRUE(cloned);
  EXPECT_EQ(cloned.value().value, 8);
  EXPECT_EQ(c.strong_count(), 1u);
  auto moved = std::move(c).unwrap_or_clone();
  EXPECT_EQ(moved.value().value, 8);
}

TEST(RcExtrasTest, CyclicConstructionGivesBackPointer) {
  bool upgrade_failed_during_make = false;
  auto root = reloco::try_create_cyclic_rc<tree_node>([&](const reloco::weak_rc<tree_node> &self) {
    upgrade_failed_during_make = !self.lock().has_value();
    return tree_node(reloco::weak_rc<tree_node>(), 0);
  });
  ASSERT_TRUE(root);
  EXPECT_TRUE(upgrade_failed_during_make);

  auto self_ref = reloco::try_create_cyclic_rc<tree_node>(
      [](const reloco::weak_rc<tree_node> &self) { return tree_node(self, 1); });
  ASSERT_TRUE(self_ref);
  auto locked = self_ref.value()->parent.lock();
  ASSERT_TRUE(locked);
  EXPECT_TRUE(reloco::ptr_eq(locked.value(), self_ref.value()));
  EXPECT_EQ(self_ref.value().weak_count(), 1u);
}

TEST(RcExtrasTest, CyclicAllocationFailure) {
  auto r = reloco::try_allocate_cyclic_rc<tree_node>(
      reloco::allocator_ref(exhausted_allocator_tag{}),
      [](const reloco::weak_rc<tree_node> &) { return tree_node(reloco::weak_rc<tree_node>(), 0); });
  EXPECT_FALSE(r);
}
