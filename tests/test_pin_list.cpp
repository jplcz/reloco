// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>

#include <reloco/pin_list.hpp>

#include <memory>
#include <vector>

namespace {

struct item {
  explicit item(int v) noexcept : value(v) {}
  reloco::pin_list_hook hook;
  int value;
};

using item_list = reloco::pin_list<item, &item::hook>;

std::vector<int> forward(item_list &l) {
  std::vector<int> out;
  l.for_each([&out](item &i) noexcept { out.push_back(i.value); });
  return out;
}

std::vector<int> backward(item_list &l) {
  std::vector<int> out;
  l.for_each_reverse([&out](item &i) noexcept { out.push_back(i.value); });
  return out;
}

} // namespace

TEST(PinList, PushesAtBothEndsAndWalksBothWays) {
  item_list l;
  item a(1);
  item b(2);
  item c(3);
  EXPECT_TRUE(l.empty());
  l.push_back(b);
  l.push_front(a);
  l.push_back(c);
  EXPECT_EQ(forward(l), (std::vector<int>{1, 2, 3}));
  EXPECT_EQ(backward(l), (std::vector<int>{3, 2, 1}));
  EXPECT_EQ(l.front()->value, 1);
  EXPECT_EQ(l.back()->value, 3);
  EXPECT_EQ(l.next(a)->value, 2);
  EXPECT_EQ(l.prev(c)->value, 2);
  EXPECT_FALSE(l.next(c).has_value());
  EXPECT_FALSE(l.prev(a).has_value());
}

TEST(PinList, NodesStayUsableWhileLinked) {
  item_list l;
  item a(1);
  l.push_back(a);
  a.value = 7; // linking kept no borrow of a
  EXPECT_EQ(l.front()->value, 7);
}

TEST(PinList, InsertsAroundAPositionAndMovesALinkedNode) {
  item_list l;
  item a(1);
  item b(2);
  item c(3);
  l.push_back(a);
  l.push_back(c);
  l.insert_before(c, b);
  EXPECT_EQ(forward(l), (std::vector<int>{1, 2, 3}));
  l.insert_after(c, a); // already linked: moves
  EXPECT_EQ(forward(l), (std::vector<int>{2, 3, 1}));
  l.push_front(a);
  EXPECT_EQ(forward(l), (std::vector<int>{1, 2, 3}));
}

TEST(PinList, ANodeLeavesItsListAsItGoes) {
  item_list l;
  item a(1);
  {
    item b(2);
    l.push_back(a);
    l.push_back(b);
    EXPECT_TRUE(l.contains(b));
  }
  EXPECT_EQ(forward(l), (std::vector<int>{1}));
}

TEST(PinList, AListLeavesItsNodesUnlinkedAsItGoes) {
  item a(1);
  {
    item_list l;
    l.push_back(a);
    EXPECT_TRUE(a.hook.linked());
  }
  EXPECT_FALSE(a.hook.linked());
}

TEST(PinList, MovesANodeBetweenLists) {
  item_list l1;
  item_list l2;
  item a(1);
  l1.push_back(a);
  l2.push_back(a);
  EXPECT_TRUE(l1.empty());
  EXPECT_TRUE(l2.contains(a));
  EXPECT_FALSE(l1.contains(a));
}

TEST(PinList, AWalkSurvivesUnlinkingAndDestroyingNodes) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    item_list l;
    item a(1);
    auto b = std::make_unique<item>(2);
    item c(3);
    item d(4);
    l.push_back(a);
    l.push_back(*b);
    l.push_back(c);
    l.push_back(d);
    std::vector<int> seen;
    l.for_each([&](item &i) noexcept {
      seen.push_back(i.value);
      if (i.value == 1) {
        b.reset(); // the next node goes
      }
      if (i.value == 3) {
        l.remove(c); // the node being visited leaves
      }
    });
    EXPECT_EQ(seen, (std::vector<int>{1, 3, 4}));
    EXPECT_EQ(forward(l), (std::vector<int>{1, 4}));
  }
}

TEST(PinList, AReverseWalkSurvivesUnlinkingTheNodeBefore) {
  item_list l;
  item a(1);
  item b(2);
  item c(3);
  l.push_back(a);
  l.push_back(b);
  l.push_back(c);
  std::vector<int> seen;
  l.for_each_reverse([&](item &i) noexcept {
    seen.push_back(i.value);
    if (i.value == 3) {
      l.remove(b);
    }
  });
  EXPECT_EQ(seen, (std::vector<int>{3, 1}));
}

TEST(PinList, NestedWalksSkipEachOthersMarkers) {
  item_list l;
  item a(1);
  item b(2);
  l.push_back(a);
  l.push_back(b);
  int pairs = 0;
  l.for_each([&](item &) noexcept { l.for_each([&](item &) noexcept { ++pairs; }); });
  EXPECT_EQ(pairs, 4);
  EXPECT_EQ(l.next(a)->value, 2); // no marker left behind
}

TEST(PinList, ClearUnlinksEveryNode) {
  item_list l;
  item a(1);
  item b(2);
  l.push_back(a);
  l.push_back(b);
  l.clear();
  EXPECT_TRUE(l.empty());
  EXPECT_FALSE(a.hook.linked());
  EXPECT_FALSE(b.hook.linked());
}
