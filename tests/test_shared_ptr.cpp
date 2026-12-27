// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include "test_cell.hpp"

#include <gtest/gtest.h>
#include <reloco/allocator.hpp>
#include <reloco/default_allocator.hpp>
#include <reloco/heap_allocator.hpp>
#include <reloco/shared_ptr.hpp>

#include <memory>
#include <utility>
#include <vector>

namespace {

struct widget {
  int value;
  static int live_count;

  explicit widget(int v) noexcept : value(v) {
    RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
      ++live_count;
    }
  }
  widget(const widget &other) noexcept : value(other.value) {
    RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
      ++live_count;
    }
  }
  ~widget() {
    RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
      --live_count;
    }
  }
};

int widget::live_count = 0;

struct base_widget {
  virtual ~base_widget() = default;
  virtual int tag() const noexcept = 0;
};

struct derived_widget : base_widget {
  int value;
  explicit derived_widget(int v) noexcept : value(v) {}
  int tag() const noexcept override { return value; }
};

struct creatable_widget {
  int value;
  static reloco::result<creatable_widget> try_create(int v) noexcept {
    if (v < 0)
      return reloco::unexpected(reloco::error::invalid_argument);
    return creatable_widget{v};
  }
};

struct self_aware_widget : reloco::enable_shared_from_this<self_aware_widget> {
  int value;
  explicit self_aware_widget(int v) noexcept : value(v) {}
};

// Every allocation request fails, exercising the box-allocation-failure
// path of both try_allocate_shared and try_allocate_combined_shared.
struct exhausted_allocator_tag {};

} // namespace

template <> struct reloco::allocator_traits<exhausted_allocator_tag> {
  using context_type = void;

  static reloco::result<reloco::mem_block> allocate(std::size_t, std::size_t) noexcept {
    return reloco::unexpected(reloco::error::allocation_failed);
  }

  static void deallocate(void *, std::size_t) noexcept {}
};

TEST(SharedPtrTest, TryCreateSharedUsesDefaultAllocator) {
  auto ptr = reloco::try_create_shared<widget>(7);
  ASSERT_TRUE(ptr);
  EXPECT_TRUE(*ptr);
  EXPECT_EQ((*ptr)->value, 7);
  EXPECT_EQ(ptr->use_count(), 1u);
}

TEST(SharedPtrTest, TryCreateCombinedSharedUsesDefaultAllocator) {
  auto ptr = reloco::try_create_combined_shared<widget>(8);
  ASSERT_TRUE(ptr);
  EXPECT_EQ((*ptr)->value, 8);
}

TEST(SharedPtrTest, TryAllocateSharedUsesExplicitAllocator) {
  reloco::allocator_ref heap = reloco::allocator<reloco::heap_allocator_tag>::ref();
  auto ptr = reloco::try_allocate_shared<widget>(heap, 9);
  ASSERT_TRUE(ptr);
  EXPECT_EQ((*ptr)->value, 9);
}

TEST(SharedPtrTest, TryAllocateCombinedSharedUsesExplicitAllocator) {
  reloco::allocator_ref heap = reloco::allocator<reloco::heap_allocator_tag>::ref();
  auto ptr = reloco::try_allocate_combined_shared<widget>(heap, 10);
  ASSERT_TRUE(ptr);
  EXPECT_EQ((*ptr)->value, 10);
}

TEST(SharedPtrTest, TryCreateSharedUsesTryCreateTierAndForwardsFailure) {
  auto ok = reloco::try_create_shared<creatable_widget>(11);
  ASSERT_TRUE(ok);
  EXPECT_EQ((*ok)->value, 11);

  auto failed = reloco::try_create_shared<creatable_widget>(-1);
  ASSERT_FALSE(failed);
  EXPECT_EQ(failed.error(), reloco::error::invalid_argument);
}

TEST(SharedPtrTest, TryAllocateSharedReportsBoxAllocationFailure) {
  reloco::allocator_ref exhausted = reloco::allocator<exhausted_allocator_tag>::ref();
  auto failed = reloco::try_allocate_shared<widget>(exhausted, 1);
  ASSERT_FALSE(failed);
  EXPECT_EQ(failed.error(), reloco::error::allocation_failed);
}

TEST(SharedPtrTest, TryAllocateCombinedSharedReportsBoxAllocationFailure) {
  reloco::allocator_ref exhausted = reloco::allocator<exhausted_allocator_tag>::ref();
  auto failed = reloco::try_allocate_combined_shared<widget>(exhausted, 1);
  ASSERT_FALSE(failed);
  EXPECT_EQ(failed.error(), reloco::error::allocation_failed);
}

TEST(SharedPtrTest, DefaultConstructedIsNull) {
  reloco::shared_ptr<widget> ptr;
  EXPECT_FALSE(ptr);
  EXPECT_EQ(ptr.get(), nullptr);
  EXPECT_EQ(ptr.use_count(), 0u);
}

TEST(SharedPtrTest, NullptrConstructedIsNull) {
  reloco::shared_ptr<widget> ptr(nullptr);
  EXPECT_FALSE(ptr);
}

TEST(SharedPtrTest, CopyIncrementsUseCount) {
  auto ptr = reloco::try_create_shared<widget>(1);
  ASSERT_TRUE(ptr);
  reloco::shared_ptr<widget> copy = *ptr;
  EXPECT_EQ(ptr->use_count(), 2u);
  EXPECT_EQ(copy.use_count(), 2u);
  EXPECT_EQ(copy->value, 1);
}

TEST(SharedPtrTest, DestroyingACopyDecrementsUseCountButKeepsObjectAlive) {
  auto ptr = reloco::try_create_shared<widget>(2);
  ASSERT_TRUE(ptr);
  {
    reloco::shared_ptr<widget> copy = *ptr;
    EXPECT_EQ(ptr->use_count(), 2u);
  }
  EXPECT_EQ(ptr->use_count(), 1u);
  EXPECT_EQ((*ptr)->value, 2);
}

TEST(SharedPtrTest, LastOwnerReleasingDestroysTheObject) {
  RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
    widget::live_count = 0;
    {
      auto ptr = reloco::try_create_shared<widget>(3);
      ASSERT_TRUE(ptr);
      EXPECT_EQ(widget::live_count, 1);
    }
    EXPECT_EQ(widget::live_count, 0);
  }
}

TEST(SharedPtrTest, MoveConstructionTransfersOwnershipAndNullsSource) {
  auto ptr = reloco::try_create_shared<widget>(4);
  ASSERT_TRUE(ptr);
  reloco::shared_ptr<widget> moved(test_moved(ptr));
  EXPECT_TRUE(moved);
  EXPECT_EQ(moved->value, 4);
  EXPECT_FALSE(*ptr);
  EXPECT_EQ(moved.use_count(), 1u);
}

TEST(SharedPtrTest, MoveAssignmentResetsPreviousOwnerAndTransfersOwnership) {
  auto first = reloco::try_create_shared<widget>(1);
  auto second = reloco::try_create_shared<widget>(2);
  ASSERT_TRUE(first);
  ASSERT_TRUE(second);
  *first = test_moved(second);
  EXPECT_EQ((*first)->value, 2);
  EXPECT_FALSE(*second);
}

TEST(SharedPtrTest, CopyAssignmentSharesOwnershipAndReleasesPrevious) {
  auto first = reloco::try_create_shared<widget>(1);
  auto second = reloco::try_create_shared<widget>(2);
  ASSERT_TRUE(first);
  ASSERT_TRUE(second);
  *first = *second;
  EXPECT_EQ((*first)->value, 2);
  EXPECT_EQ(first->use_count(), 2u);
  EXPECT_EQ(second->use_count(), 2u);
}

TEST(SharedPtrTest, ResetReleasesOwnershipAndNulls) {
  auto ptr = reloco::try_create_shared<widget>(5);
  ASSERT_TRUE(ptr);
  ptr->reset();
  EXPECT_FALSE(*ptr);
}

TEST(SharedPtrTest, DereferenceOperatorsBorrowTheOwnedValue) {
  auto ptr = reloco::try_create_shared<widget>(6);
  ASSERT_TRUE(ptr);
  EXPECT_EQ((**ptr).value, 6);
  EXPECT_EQ((*ptr)->value, 6);
}

TEST(SharedPtrTest, UnsafeGetSkipsTheNullCheck) {
  auto ptr = reloco::try_create_shared<widget>(7);
  ASSERT_TRUE(ptr);

  RELOCO_UNSAFE("ptr holds a live widget (made above) for the whole statement") {
    EXPECT_EQ(ptr->unsafe_get()->value, 7);
  }
}

TEST(SharedPtrTest, TryGetFailsOnEmptyPointer) {
  reloco::shared_ptr<widget> ptr;
  auto got = ptr.try_get();
  ASSERT_FALSE(got);
  EXPECT_EQ(got.error(), reloco::error::empty_pointer);
}

TEST(SharedPtrTest, WeakPtrLockSucceedsWhileObjectAlive) {
  auto ptr = reloco::try_create_shared<widget>(9);
  ASSERT_TRUE(ptr);
  reloco::weak_ptr<widget> weak = *ptr;
  EXPECT_FALSE(weak.expired());
  auto locked = weak.lock();
  ASSERT_TRUE(locked);
  EXPECT_EQ((*locked)->value, 9);
  EXPECT_EQ(ptr->use_count(), 2u);
}

TEST(SharedPtrTest, WeakPtrLockFailsAfterObjectDestroyed) {
  reloco::weak_ptr<widget> weak;
  {
    auto ptr = reloco::try_create_shared<widget>(10);
    ASSERT_TRUE(ptr);
    weak = *ptr;
  }
  EXPECT_TRUE(weak.expired());
  auto locked = weak.lock();
  ASSERT_FALSE(locked);
  EXPECT_EQ(locked.error(), reloco::error::pointer_expired);
}

TEST(SharedPtrTest, WeakPtrLockFailsOnDefaultConstructed) {
  reloco::weak_ptr<widget> weak;
  auto locked = weak.lock();
  ASSERT_FALSE(locked);
  EXPECT_EQ(locked.error(), reloco::error::empty_pointer);
}

TEST(SharedPtrTest, SeparateControlBlockReleasesObjectBeforeWeakExpires) {
  RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
    widget::live_count = 0;
    reloco::weak_ptr<widget> weak;
    {
      auto ptr = reloco::try_create_shared<widget>(11);
      ASSERT_TRUE(ptr);
      weak = *ptr;
      EXPECT_EQ(widget::live_count, 1);
    }
    // The shared_ptr released the object; the weak_ptr alone keeps only the
    // (small, separate) control block alive.
    EXPECT_EQ(widget::live_count, 0);
    EXPECT_TRUE(weak.expired());
  }
}

TEST(SharedPtrTest, StaticPointerCastSharesOwnership) {
  RELOCO_UNSAFE("test code: unsafe APIs are called under their documented contracts, on objects the test owns") {
    auto derived = reloco::try_create_shared<derived_widget>(42);
    ASSERT_TRUE(derived);
    reloco::shared_ptr<base_widget> base = reloco::static_pointer_cast<base_widget>(*derived);
    EXPECT_EQ(base->tag(), 42);
    EXPECT_EQ(derived->use_count(), 2u);
  }
}

TEST(SharedPtrTest, DynamicPointerCastSucceedsForMatchingType) {
  RELOCO_UNSAFE("test code: unsafe APIs are called under their documented contracts, on objects the test owns") {
    auto derived = reloco::try_create_shared<derived_widget>(43);
    ASSERT_TRUE(derived);
    reloco::shared_ptr<base_widget> base = reloco::static_pointer_cast<base_widget>(*derived);
    reloco::shared_ptr<derived_widget> back = reloco::dynamic_pointer_cast<derived_widget>(base);
    ASSERT_TRUE(back);
    EXPECT_EQ(back->value, 43);
  }
}

TEST(SharedPtrTest, ShareFromThisReturnsASharedOwner) {
  auto self_aware = reloco::try_create_shared<self_aware_widget>(21);
  ASSERT_TRUE(self_aware);
  auto shared_again = (*self_aware)->shared_from_this();
  ASSERT_TRUE(shared_again);
  EXPECT_EQ((*shared_again)->value, 21);
  EXPECT_EQ(self_aware->use_count(), 2u);
}

TEST(SharedPtrTest, ShareFromThisFailsBeforeOwnedByAnySharedPtr) {
  self_aware_widget standalone(1);
  auto result = standalone.shared_from_this();
  ASSERT_FALSE(result);
  EXPECT_EQ(result.error(), reloco::error::empty_pointer);
}

TEST(SharedPtrTest, EqualityAndOrderingCompareUnderlyingPointer) {
  auto a = reloco::try_create_shared<widget>(1);
  auto b = reloco::try_create_shared<widget>(1);
  ASSERT_TRUE(a);
  ASSERT_TRUE(b);
  EXPECT_TRUE(*a == *a);
  EXPECT_FALSE(*a == *b);
  EXPECT_TRUE(*a != *b);
  reloco::shared_ptr<widget> null_ptr;
  EXPECT_TRUE(null_ptr == nullptr);
  EXPECT_FALSE(*a == nullptr);
}

TEST(SharedPtrTest, VectorOfSharedPtrsIsRelocatableFriendly) {
  RELOCO_UNSAFE("test code: indexes stay within the sizes the test set up") {
    static_assert(reloco::is_trivially_relocatable_v<reloco::shared_ptr<widget>>);
    static_assert(reloco::is_trivially_relocatable_v<reloco::weak_ptr<widget>>);

    std::vector<reloco::shared_ptr<widget>> ptrs;
    for (int i = 0; i < 4; ++i) {
      auto ptr = reloco::try_create_shared<widget>(i);
      ASSERT_TRUE(ptr);
      ptrs.push_back(std::move(*ptr));
    }
    for (int i = 0; i < 4; ++i) {
      EXPECT_EQ(ptrs[static_cast<std::size_t>(i)]->value, i);
    }
  }
}

TEST(SharedPtrTest, AdoptRunsTheDeleterOnceOnLastRelease) {
  const test_cell<int> calls{0};
  RELOCO_UNSAFE("raw is a fresh new'd widget whose ownership the pointer takes; the deleter frees it once") {
    auto *raw = new widget(5);
    {
      auto ptr = reloco::try_adopt_shared(raw, [&calls](widget *w) noexcept {
        ++*calls;
        delete w;
      });
      ASSERT_TRUE(ptr);
      auto copy = *ptr;
      ptr->reset();
      EXPECT_EQ(*calls, 0);
      EXPECT_EQ(copy->value, 5);
    }
    EXPECT_EQ(*calls, 1);
    EXPECT_EQ(widget::live_count, 0);
  }
}

TEST(SharedPtrTest, AdoptRunsTheDeleterBeforeWeakPtrsExpire) {
  const test_cell<int> calls{0};
  reloco::weak_ptr<widget> weak;
  {
    RELOCO_UNSAFE("the new'd widget's ownership passes to the pointer; the deleter frees it once") {
      auto ptr = reloco::try_adopt_shared(new widget(1), [&calls](widget *w) noexcept {
        ++*calls;
        delete w;
      });
      ASSERT_TRUE(ptr);
      weak = *ptr;
    }
  }
  EXPECT_EQ(*calls, 1);
  EXPECT_FALSE(weak.lock());
}

TEST(SharedPtrTest, AdoptWithAllocationFailureLeavesOwnershipWithCaller) {
  reloco::allocator_ref exhausted = reloco::allocator<exhausted_allocator_tag>::ref();
  int calls = 0;
  RELOCO_UNSAFE("raw is a fresh new'd widget whose ownership the pointer takes; the deleter frees it once") {
    auto *raw = new widget(2);
    auto failed = reloco::try_adopt_shared(exhausted, raw, [&calls](widget *) noexcept { ++calls; });
    ASSERT_FALSE(failed);
    EXPECT_EQ(failed.error(), reloco::error::allocation_failed);
    EXPECT_EQ(calls, 0);
    delete raw;
  }
}

TEST(SharedPtrTest, AdoptRejectsNull) {
  auto failed = reloco::try_adopt_shared<widget>(nullptr, [](widget *) noexcept {});
  ASSERT_FALSE(failed);
  EXPECT_EQ(failed.error(), reloco::error::invalid_argument);
}

TEST(SharedPtrTest, AdoptAcceptsFunctionPointerAndMoveOnlyCapture) {
  static int freed = 0;
  RELOCO_UNSAFE("the new'd widget's ownership passes to the pointer; the deleter frees it once") {
    auto ptr = reloco::try_adopt_shared(
        new widget(3), +[](widget *w) noexcept {
          ++freed;
          delete w;
        });
    ASSERT_TRUE(ptr);
    ptr->reset();
    EXPECT_EQ(freed, 1);

    int calls = 0;
    auto nine = std::make_unique<int>(9);
    auto owned = reloco::try_adopt_shared(new widget(4), [&calls, token = std::move(nine)](widget *w) noexcept {
      calls += *token;
      delete w;
    });
    ASSERT_TRUE(owned);
    owned->reset();
    EXPECT_EQ(calls, 9);
  }
}

TEST(SharedPtrTest, AdoptedAliasAndCastKeepTheDeleterAlive) {
  const test_cell<int> calls{0};
  reloco::shared_ptr<base_widget> base;
  {
    RELOCO_UNSAFE("the new'd widget's ownership passes to the pointer; the deleter frees it once") {
      auto derived = reloco::try_adopt_shared(new derived_widget(6), [&calls](derived_widget *w) noexcept {
        ++*calls;
        delete w;
      });
      ASSERT_TRUE(derived);
      base = *derived;
    }
  }
  EXPECT_EQ(*calls, 0);
  EXPECT_EQ(base->tag(), 6);
  base.reset();
  EXPECT_EQ(*calls, 1);
}

TEST(SharedPtrTest, AdoptedObjectSupportsSharedFromThis) {
  RELOCO_UNSAFE("the new'd widget's ownership passes to the pointer; the deleter frees it once") {
    auto ptr = reloco::try_adopt_shared(new self_aware_widget(8), [](self_aware_widget *w) noexcept { delete w; });
    ASSERT_TRUE(ptr);
    auto again = (*ptr)->shared_from_this();
    ASSERT_TRUE(again);
    EXPECT_EQ(again->get(), ptr->get());
  }
}

TEST(SharedPtrTest, UnsafeReleaseAdoptRoundTripKeepsReference) {
  RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
    widget::live_count = 0;
    auto created = reloco::try_create_shared<widget>(5);
    ASSERT_TRUE(created.has_value());
    reloco::shared_ptr<widget> sp = std::move(*created);
    auto extra = sp;
    ASSERT_EQ(sp.use_count(), 2u);

    reloco_shared_ref slot = RELOCO_SHARED_REF_INIT;
    RELOCO_UNSAFE("slot keeps the released reference until it is adopted back below, exactly once") {
      slot = sp.unsafe_release();
    }
    EXPECT_FALSE(sp);
    EXPECT_EQ(slot.ptr, extra.get());
    EXPECT_EQ(extra.use_count(), 2u);

    RELOCO_UNSAFE("slot holds a reference released from a shared_ptr above, adopted back once") {
      auto back = reloco::shared_ptr<widget>::unsafe_adopt(slot);
      EXPECT_EQ(back.get(), extra.get());
      EXPECT_EQ(back.use_count(), 2u);
      back.reset();
      extra.reset();
      EXPECT_EQ(widget::live_count, 0);
    }
  }
}

TEST(SharedPtrTest, UnsafeReleaseKeepsObjectAliveAndEmptyRoundTrips) {
  RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
    widget::live_count = 0;
    reloco_shared_ref slot = RELOCO_SHARED_REF_INIT;
    {
      auto created = reloco::try_create_shared<widget>(9);
      ASSERT_TRUE(created.has_value());
      RELOCO_UNSAFE("slot keeps the released reference until it is adopted back below, exactly once") {
        slot = created->unsafe_release();
      }
    }
    EXPECT_EQ(widget::live_count, 1);
    RELOCO_UNSAFE("slot holds a reference released from a shared_ptr above, adopted back once") {
      auto back = reloco::shared_ptr<widget>::unsafe_adopt(slot);
      EXPECT_EQ(back->value, 9);
      back.reset();
      EXPECT_EQ(widget::live_count, 0);

      reloco::shared_ptr<widget> empty;
      auto empty_slot = empty.unsafe_release();
      EXPECT_EQ(empty_slot.block, nullptr);
      EXPECT_FALSE(reloco::shared_ptr<widget>::unsafe_adopt(empty_slot));
    }
  }
}

TEST(SharedPtrTest, WithDeleterRunsFinalizerThenDestroysAndFrees) {
  RELOCO_UNSAFE("test code: pointers point at live objects the test made; the test runs on one thread, and its "
                "file-level state is touched only by it") {
    reloco::allocator_ref heap = reloco::allocator<reloco::heap_allocator_tag>::ref();
    int seen = 0;
    {
      auto ptr =
          reloco::try_allocate_shared_with_deleter<widget>(heap, [&seen](widget *w) noexcept { seen = w->value; }, 12);
      ASSERT_TRUE(ptr);
      EXPECT_EQ(widget::live_count, 1);
      EXPECT_EQ(seen, 0);
    }
    EXPECT_EQ(seen, 12);
    EXPECT_EQ(widget::live_count, 0);
  }
}

TEST(SharedPtrTest, WithDeleterReportsAllocationAndConstructionFailure) {
  reloco::allocator_ref exhausted = reloco::allocator<exhausted_allocator_tag>::ref();
  const test_cell<int> calls{0};
  auto count = [&calls](creatable_widget *) noexcept { ++*calls; };
  auto no_memory =
      reloco::try_allocate_shared_with_deleter<widget>(exhausted, [&calls](widget *) noexcept { ++*calls; }, 1);
  ASSERT_FALSE(no_memory);
  EXPECT_EQ(no_memory.error(), reloco::error::allocation_failed);

  reloco::allocator_ref heap = reloco::allocator<reloco::heap_allocator_tag>::ref();
  auto bad = reloco::try_allocate_shared_with_deleter<creatable_widget>(heap, count, -1);
  ASSERT_FALSE(bad);
  EXPECT_EQ(bad.error(), reloco::error::invalid_argument);
  EXPECT_EQ(*calls, 0);
}

TEST(SharedPtrExtrasTest, CountsDowngradeAndPtrEq) {
  auto a = reloco::try_create_shared<widget>(1).value();
  EXPECT_EQ(a.strong_count(), 1u);
  EXPECT_EQ(a.weak_count(), 0u);
  EXPECT_TRUE(a.is_unique());

  auto w = reloco::downgrade(a);
  auto b = a;
  EXPECT_EQ(a.strong_count(), 2u);
  EXPECT_EQ(a.weak_count(), 1u);
  EXPECT_EQ(w.weak_count(), 1u);
  EXPECT_EQ(w.strong_count(), 2u);
  EXPECT_FALSE(a.is_unique());
  EXPECT_TRUE(reloco::ptr_eq(a, b));
  EXPECT_TRUE(w.ptr_eq(reloco::downgrade(b)));
  EXPECT_TRUE(w.upgrade().has_value());

  auto other = reloco::try_create_shared<widget>(1).value();
  EXPECT_FALSE(reloco::ptr_eq(a, other));

  a.reset();
  b.reset();
  EXPECT_TRUE(w.expired());
  EXPECT_EQ(w.weak_count(), 0u);
  EXPECT_EQ(w.upgrade().error(), reloco::error::pointer_expired);
}

TEST(SharedPtrExtrasTest, SharedFromThisObserverIsNotCounted) {
  auto r = reloco::try_create_shared<self_aware_widget>(3).value();
  EXPECT_EQ(r.weak_count(), 0u);
  EXPECT_TRUE(r.is_unique());
}

TEST(SharedPtrArcTest, DerefIsSharedOnly) {
  static_assert(std::is_same_v<decltype(*std::declval<const reloco::shared_ptr<int> &>()), const int &>);
  static_assert(std::is_same_v<decltype(std::declval<const reloco::shared_ptr<int> &>().try_get()),
                               reloco::result<const int &>>);
}

TEST(SharedPtrArcTest, GetMutOnlyWhileUnique) {
  auto a = reloco::try_create_combined_shared<int>(1).value();
  ASSERT_TRUE(a.try_get_mut());
  a.try_get_mut().value() = 2;
  EXPECT_EQ(*a, 2);
  auto w = reloco::downgrade(a);
  EXPECT_EQ(a.try_get_mut().error(), reloco::error::invalid_state);
  w.reset();
  auto b = a;
  EXPECT_EQ(a.try_get_mut().error(), reloco::error::invalid_state);
  reloco::shared_ptr<int> empty;
  EXPECT_EQ(empty.try_get_mut().error(), reloco::error::empty_pointer);
}

TEST(SharedPtrArcTest, MakeMutCopiesWhenSharedAndDetachesWeak) {
  auto a = reloco::try_create_combined_shared<int>(10).value();
  auto b = a;
  {
    auto m = a.try_make_mut();
    ASSERT_TRUE(m);
    m.value() = 20;
  }
  EXPECT_EQ(*a, 20);
  EXPECT_EQ(*b, 10);
  EXPECT_TRUE(a.is_unique());
  auto w = reloco::downgrade(a);
  {
    auto m = a.try_make_mut();
    ASSERT_TRUE(m);
    m.value() = 30;
  }
  EXPECT_TRUE(w.expired());
  EXPECT_EQ(*a, 30);
}

TEST(SharedPtrArcTest, UnwrapIntoInnerAndUnwrapOrClone) {
  auto a = reloco::try_create_combined_shared<int>(5).value();
  auto b = a;
  EXPECT_EQ(a.try_unwrap().error(), reloco::error::invalid_state);
  const auto first = std::move(a).into_inner();
  EXPECT_EQ(first.error(), reloco::error::invalid_state);
  const auto last = std::move(b).into_inner();
  ASSERT_TRUE(last);
  EXPECT_EQ(*last, 5);

  auto c = reloco::try_create_combined_shared<int>(7).value();
  auto d = c;
  const auto cloned = std::move(c).unwrap_or_clone();
  ASSERT_TRUE(cloned);
  EXPECT_EQ(*cloned, 7);
  EXPECT_TRUE(d.is_unique());
  const auto moved = d.try_unwrap();
  ASSERT_TRUE(moved);
  EXPECT_EQ(*moved, 7);
  EXPECT_FALSE(d);
}

namespace {
struct self_linked {
  reloco::weak_ptr<self_linked> self;
  int value;
};
} // namespace

TEST(SharedPtrArcTest, CyclicHoldsAWeakToItself) {
  bool upgraded_while_building = true;
  auto made = reloco::try_create_cyclic_shared<self_linked>(
      [&upgraded_while_building](const reloco::weak_ptr<self_linked> &self) noexcept {
        upgraded_while_building = self.lock().has_value();
        return self_linked{self, 3};
      });
  ASSERT_TRUE(made);
  EXPECT_FALSE(upgraded_while_building);
  auto again = (*made)->self.lock();
  ASSERT_TRUE(again);
  EXPECT_EQ((*again)->value, 3);
}
