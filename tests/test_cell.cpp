// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/cell.hpp>

#include <memory>
#include <string>
#include <string_view>
#include <utility>

TEST(CellTest, GetReturnsTheStoredValue) {
  const reloco::cell<int> c(42);
  EXPECT_EQ(c.get(), 42);
}

TEST(CellTest, DefaultConstructsToADefaultValue) {
  const reloco::cell<int> c;
  EXPECT_EQ(c.get(), 0);
}

TEST(CellTest, SetOverwritesTheValue) {
  reloco::cell<int> c(1);
  c.set(2);
  EXPECT_EQ(c.get(), 2);
}

TEST(CellTest, SetWorksThroughAConstReference) {
  const reloco::cell<int> c(1);
  c.set(2); // interior mutability: mutates despite the `const` binding
  EXPECT_EQ(c.get(), 2);
}

TEST(CellTest, ReplaceReturnsThePreviousValue) {
  reloco::cell<int> c(1);
  const int old = c.replace(2);
  EXPECT_EQ(old, 1);
  EXPECT_EQ(c.get(), 2);
}

TEST(CellTest, TakeResetsToADefaultValueAndReturnsThePrevious) {
  reloco::cell<int> c(7);
  const int taken = c.take();
  EXPECT_EQ(taken, 7);
  EXPECT_EQ(c.get(), 0);
}

TEST(CellTest, SetReplaceAndTakeWorkForANonTriviallyCopyableMovableType) {
  // std::string is not trivially copyable, so cell<std::string>::get() is
  // unavailable, but set()/replace()/take() only ever move, so they work
  // for any movable T -- matching Rust's Cell::set()/Cell::replace(),
  // which place no Copy bound on T.
  reloco::cell<std::string> c(std::string("hello"));

  const std::string old = c.replace(std::string("world"));
  EXPECT_EQ(old, "hello");

  c.set(std::string("moved-in"));

  const std::string taken = c.take();
  EXPECT_EQ(taken, "moved-in");
}

TEST(RefCellTest, TryBorrowAllowsMultipleConcurrentSharedBorrows) {
  reloco::ref_cell<std::string> rc(std::string("hello"));

  auto b1 = rc.try_borrow();
  ASSERT_TRUE(b1.has_value());
  EXPECT_EQ(**b1, "hello");

  auto b2 = rc.try_borrow();
  ASSERT_TRUE(b2.has_value());
  EXPECT_EQ(**b2, "hello");
  EXPECT_EQ((*b2)->size(), 5u); // operator-> forwards to std::string::size()
}

TEST(RefCellTest, TryBorrowMutFailsWhileASharedBorrowIsOutstanding) {
  reloco::ref_cell<std::string> rc(std::string("hello"));

  auto shared = rc.try_borrow();
  ASSERT_TRUE(shared.has_value());

  auto exclusive = rc.try_borrow_mut();
  ASSERT_FALSE(exclusive.has_value());
  EXPECT_EQ(exclusive.error(), reloco::error::busy);
}

TEST(RefCellTest, TryBorrowFailsWhileAnExclusiveBorrowIsOutstanding) {
  reloco::ref_cell<std::string> rc(std::string("hello"));

  auto exclusive = rc.try_borrow_mut();
  ASSERT_TRUE(exclusive.has_value());

  auto shared = rc.try_borrow();
  ASSERT_FALSE(shared.has_value());
  EXPECT_EQ(shared.error(), reloco::error::busy);
}

TEST(RefCellTest, TryBorrowMutFailsWhileAnotherExclusiveBorrowIsOutstanding) {
  reloco::ref_cell<std::string> rc(std::string("hello"));

  auto first = rc.try_borrow_mut();
  ASSERT_TRUE(first.has_value());

  auto second = rc.try_borrow_mut();
  ASSERT_FALSE(second.has_value());
  EXPECT_EQ(second.error(), reloco::error::busy);
}

TEST(RefCellTest, MutGuardMutatesTheWrappedValue) {
  reloco::ref_cell<std::string> rc(std::string("hello"));

  {
    auto guard = rc.try_borrow_mut();
    ASSERT_TRUE(guard.has_value());
    **guard = "world";
  }

  auto reader = rc.try_borrow();
  ASSERT_TRUE(reader.has_value());
  EXPECT_EQ(**reader, "world");
}

TEST(RefCellTest, ReleasingAGuardAllowsANewBorrow) {
  reloco::ref_cell<int> rc(1);

  {
    auto exclusive = rc.try_borrow_mut();
    ASSERT_TRUE(exclusive.has_value());
    // `exclusive` releases its borrow here, at the end of the block.
  }

  auto next = rc.try_borrow_mut();
  EXPECT_TRUE(next.has_value());
}

TEST(RefCellTest, MoveConstructingAGuardTransfersTheBorrowWithoutReleasingIt) {
  reloco::ref_cell<int> rc(1);

  auto original = rc.try_borrow_mut();
  ASSERT_TRUE(original.has_value());

  auto moved = std::move(original).value();
  // The borrow is still outstanding after the move: a new exclusive
  // borrow must still fail.
  auto conflict = rc.try_borrow_mut();
  EXPECT_FALSE(conflict.has_value());

  EXPECT_EQ(*moved, 1);
}

TEST(RefCellTest, BorrowTrapsOnlyOnConflictAndSucceedsOtherwise) {
  reloco::ref_cell<int> rc(5);

  auto guard = rc.borrow();
  EXPECT_EQ(*guard, 5);
}

TEST(RefCellTest, BorrowMutTrapsOnlyOnConflictAndSucceedsOtherwise) {
  reloco::ref_cell<int> rc(5);

  auto guard = rc.borrow_mut();
  *guard = 6;
  EXPECT_EQ(*guard, 6);
}

TEST(RefCellTest, GetMutBypassesBorrowTrackingForAnExclusiveReference) {
  reloco::ref_cell<int> rc(1);
  rc.get_mut() = 42;
  EXPECT_EQ(rc.get_mut(), 42);

  // get_mut() does not affect the runtime borrow counter, so an ordinary
  // borrow is still available afterwards.
  auto borrowed = rc.try_borrow();
  EXPECT_TRUE(borrowed.has_value());
}

TEST(CellsOf, ViewsElementsAsCellsThatSetInPlace) {
  reloco::array<int, 3> values{1, 2, 3};
  const auto cells = reloco::cells_of(reloco::span<int>(values));
  const auto again = cells; // a shared view: both copies set the same elements
  ASSERT_EQ(cells.size(), 3u);
  cells[1].set(20);
  again[2].set(cells[0].get() + 29);
  EXPECT_EQ(values[0], 1);
  EXPECT_EQ(values[1], 20);
  EXPECT_EQ(values[2], 30);
}

namespace {
struct named_pair {
  std::string name;
  int count = 0;
};
} // namespace

TEST(RefCellTest, MapNarrowsASharedBorrowToAField) {
  const reloco::ref_cell<named_pair> rc(named_pair{"left", 2});
  {
    auto name = rc.borrow().map([](const named_pair &p) noexcept -> const std::string & { return p.name; });
    EXPECT_EQ(*name, "left");
    EXPECT_EQ(name->size(), 4u);
    EXPECT_TRUE(rc.try_borrow().has_value()); // shared borrows still overlap
    EXPECT_FALSE(rc.try_borrow_mut().has_value());
  }
  EXPECT_TRUE(rc.try_borrow_mut().has_value()); // the mapped borrow ended with it
}

TEST(RefCellTest, MapKeepsAViewOfTheValueByValue) {
  const reloco::ref_cell<std::string> rc(std::string("hello"));
  {
    auto view = rc.borrow().map([](const std::string &s) noexcept { return std::string_view(s).substr(1, 3); });
    EXPECT_EQ(*view, "ell");
    EXPECT_EQ(view->size(), 3u);
    EXPECT_FALSE(rc.try_borrow_mut().has_value());
  }
  EXPECT_TRUE(rc.try_borrow_mut().has_value());
}

TEST(RefCellTest, MapOfAnExclusiveBorrowWritesThePartAndStaysExclusive) {
  const reloco::ref_cell<named_pair> rc(named_pair{"left", 2});
  {
    auto count = rc.borrow_mut().map([](named_pair &p) noexcept -> int & { return p.count; });
    *count += 5;
    EXPECT_FALSE(rc.try_borrow().has_value());
    auto moved = std::move(count); // the borrow moves with it, and ends once
    EXPECT_EQ(*moved, 7);
  }
  {
    const auto after = rc.borrow();
    EXPECT_EQ(after->count, 7);
  }
  EXPECT_TRUE(rc.try_borrow_mut().has_value());
}

TEST(RefCellTest, UnborrowedLendsAValueWithoutABorrow) {
  const reloco::cell_ref<std::string_view> none = reloco::cell_ref<std::string_view>::unborrowed("static");
  EXPECT_EQ(*none, "static");
  const reloco::ref_cell<int> rc(1);
  EXPECT_TRUE(rc.try_borrow_mut().has_value()); // it holds no cell
}

namespace {
struct pinned_count {
  explicit pinned_count(int start) noexcept : n(start) {}
  pinned_count(pinned_count &&) = delete;
  pinned_count &operator=(pinned_count &&) = delete;
  int n;
};
} // namespace

TEST(RefCellTest, InPlaceBuildsAValueThatCannotMove) {
  const reloco::ref_cell<pinned_count> rc(std::in_place, 4);
  {
    const auto g = rc.borrow_mut();
    g->n += 1;
  }
  const auto g = rc.borrow();
  EXPECT_EQ(g->n, 5);
}

TEST(RefCellTest, MapOfAMoveOnlyValueDerefsToAReference) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    const reloco::ref_cell<int> rc(3);
    auto lent = rc.borrow().map([](const int &v) noexcept { return std::unique_ptr<int>(new int(v)); });
    const std::unique_ptr<int> &held = *lent;
    EXPECT_EQ(*held, 3);
  }
}

TEST(RefCellTest, TryMapKeepsTheBorrowOnSuccessAndEndsItOnFailure) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    const reloco::ref_cell<std::string> rc(std::string("hello"));
    {
      auto head = rc.borrow().try_map([](const std::string &s) noexcept -> reloco::result<std::string_view> {
        return std::string_view(s).substr(0, 2);
      });
      ASSERT_TRUE(head.has_value());
      EXPECT_EQ(**head, "he");
      EXPECT_FALSE(rc.try_borrow_mut().has_value());
    }
    EXPECT_TRUE(rc.try_borrow_mut().has_value());
    auto failed = rc.borrow().try_map([](const std::string &) noexcept -> reloco::result<std::string_view> {
      return reloco::unexpected(reloco::error::allocation_failed);
    });
    ASSERT_FALSE(failed.has_value());
    EXPECT_EQ(failed.error(), reloco::error::allocation_failed);
    EXPECT_TRUE(rc.try_borrow_mut().has_value());
    {
      auto first = rc.borrow_mut().try_map([](std::string &s) noexcept -> reloco::result<char &> { return s[0]; });
      ASSERT_TRUE(first.has_value());
      **first = 'j';
      EXPECT_FALSE(rc.try_borrow().has_value());
    }
    EXPECT_EQ(*rc.borrow().map([](const std::string &s) noexcept { return std::string_view(s); }), "jello");
  }
}

TEST(RefCellTest, MapOfAMappedBorrowKeepsTheBorrow) {
  const reloco::ref_cell<std::string> rc(std::string("hello"));
  {
    auto whole = rc.borrow().map([](const std::string &s) noexcept { return std::string_view(s); });
    auto tail = std::move(whole).map([](std::string_view v) noexcept { return v.substr(3); });
    EXPECT_EQ(*tail, "lo");
    EXPECT_FALSE(rc.try_borrow_mut().has_value());
  }
  EXPECT_TRUE(rc.try_borrow_mut().has_value());
}

TEST(CellTest, SwapUpdateGetMutIntoInner) {
  const reloco::cell<int> a(1);
  const reloco::cell<int> b(2);
  a.swap(b);
  EXPECT_EQ(a.get(), 2);
  EXPECT_EQ(b.get(), 1);
  a.swap(a);
  EXPECT_EQ(a.get(), 2);
  a.update([](int v) noexcept { return v * 10; });
  EXPECT_EQ(a.get(), 20);
  reloco::cell<int> owned(5);
  owned.get_mut() = 6;
  EXPECT_EQ(std::move(owned).into_inner(), 6);
}

TEST(CellTest, FromMutViewsAValueAsACell) {
  int value = 3;
  {
    const reloco::cell<int> &view = reloco::cell<int>::from_mut(value);
    view.set(4);
    EXPECT_EQ(view.get(), 4);
  }
  EXPECT_EQ(value, 4);
}

TEST(RefCellTest, CopyIsAFreshUnborrowedCell) {
  const reloco::ref_cell<std::string> rc(std::string("hello"));
  const auto held = rc.borrow();
  const reloco::ref_cell<std::string> copy(rc); // Rust's RefCell::clone: a shared borrow of the source
  EXPECT_TRUE(copy.try_borrow_mut().has_value());
  const auto seen = copy.borrow();
  EXPECT_EQ(*seen, "hello");
  static_assert(!std::is_copy_constructible_v<reloco::ref_cell<std::unique_ptr<int>>>);
  static_assert(std::is_move_constructible_v<reloco::ref_cell<std::unique_ptr<int>>>);
}

TEST(RefCellTest, ReplaceSwapTakeIntoInner) {
  const reloco::ref_cell<std::string> a(std::string("a"));
  const reloco::ref_cell<std::string> b(std::string("b"));
  EXPECT_EQ(a.replace("c"), "a");
  EXPECT_EQ(a.replace_with([](std::string &s) noexcept { return s + "d"; }), "c");
  EXPECT_EQ(a.replace("e"), "cd");
  a.swap(b);
  EXPECT_EQ(a.replace(""), "b");
  EXPECT_EQ(b.take(), "e");
  EXPECT_EQ(b.take(), "");
  reloco::ref_cell<std::string> owned(std::string("x"));
  EXPECT_EQ(std::move(owned).into_inner(), "x");
}

TEST(RefCellTest, CloneAndMapSplitCountTheBorrow) {
  const reloco::ref_cell<std::pair<int, int>> rc(std::pair<int, int>(1, 2));
  {
    auto first = rc.borrow();
    auto second = first.clone();
    EXPECT_FALSE(rc.try_borrow_mut().has_value());
    EXPECT_EQ(second->second, 2);
  }
  {
    auto parts = rc.borrow().map_split(
        [](const std::pair<int, int> &p) noexcept { return std::pair<const int &, const int &>(p.first, p.second); });
    auto again = parts.first.clone();
    EXPECT_EQ(*parts.first + *parts.second + *again, 4);
    EXPECT_FALSE(rc.try_borrow_mut().has_value());
  }
  {
    auto parts = rc.borrow_mut().map_split(
        [](std::pair<int, int> &p) noexcept { return std::pair<int &, int &>(p.first, p.second); });
    *parts.first = 10;
    *parts.second = 20;
    EXPECT_FALSE(rc.try_borrow().has_value());
  }
  EXPECT_TRUE(rc.try_borrow_mut().has_value());
  const auto sum = rc.borrow();
  EXPECT_EQ(sum->first + sum->second, 30);
}

TEST(RefCellTest, TryBorrowUnguardedFailsOnlyWhileMutablyBorrowed) {
  const reloco::ref_cell<int> rc(7);
  RELOCO_UNSAFE("no mutable borrow is taken while the reference is used") {
    auto seen = rc.try_borrow_unguarded();
    ASSERT_TRUE(seen.has_value());
    EXPECT_EQ(*seen, 7);
    const auto held = rc.borrow_mut();
    EXPECT_FALSE(rc.try_borrow_unguarded().has_value());
  }
}
