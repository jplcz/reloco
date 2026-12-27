// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include "test_cell.hpp"

#include "reloco/intrusive_c_list.hpp"
#include <gtest/gtest.h>
#include <vector>

namespace {

// Define a native-C-style struct to act as our node.
// We use an anonymous struct for the link to mimic FreeBSD's LIST_ENTRY.
struct test_node {
  int value;
  struct {
    test_node *next = nullptr;
    test_node **prev = nullptr;
  } link;

  explicit test_node(int v) : value(v) {}
};

// Define the reloco c_list view over it.
using test_list = reloco::c_list<test_node, &test_node::link>;

TEST(CListTest, DefaultConstructedIsEmpty) {
  test_list list;
  EXPECT_TRUE(list.empty());
  EXPECT_EQ(list.front(), nullptr);
  EXPECT_EQ(list.begin(), list.end());
}

TEST(CListTest, PushFrontAndPopFront) {
  RELOCO_UNSAFE("test code: pointer fields are set to live objects the test made; pointers point at live objects the "
                "test made; unsafe APIs are called under their documented contracts, on objects the test owns") {
    test_list list;
    test_node n1(10);
    test_node n2(20);

    // Push n1
    list.push_front(n1);
    EXPECT_FALSE(list.empty());
    EXPECT_EQ(list.front(), &n1);
    EXPECT_EQ(n1.link.next, nullptr);
    EXPECT_EQ(*n1.link.prev, &n1); // Should point back to list.first_

    // Push n2 (List is now: n2 -> n1)
    list.push_front(n2);
    EXPECT_EQ(list.front(), &n2);
    EXPECT_EQ(n2.link.next, &n1);
    EXPECT_EQ(*n2.link.prev, &n2);
    EXPECT_EQ(n1.link.prev, &n2.link.next); // n1's prev points to n2's next

    // Pop n2
    test_node *popped = list.pop_front();
    EXPECT_EQ(popped, &n2);
    EXPECT_EQ(popped->link.next, nullptr); // Hook zeroed
    EXPECT_EQ(popped->link.prev, nullptr); // Hook zeroed
    EXPECT_EQ(list.front(), &n1);
    EXPECT_EQ(*n1.link.prev, &n1);

    // Pop n1
    popped = list.pop_front();
    EXPECT_EQ(popped, &n1);
    EXPECT_TRUE(list.empty());

    // Pop empty
    EXPECT_EQ(list.pop_front(), nullptr);
  }
}

TEST(CListTest, InsertAfter) {
  RELOCO_UNSAFE("test code: pointer fields are set to live objects the test made; unsafe APIs are called under their "
                "documented contracts, on objects the test owns") {
    test_list list;
    const test_cell<test_node> n1(1);
    test_node n2(2);
    test_node n3(3);

    list.push_front(*n1); // List: n1

    list.insert_after(*n1, n3); // List: n1 -> n3
    EXPECT_EQ(n1->link.next, &n3);
    EXPECT_EQ(n3.link.next, nullptr);
    EXPECT_EQ(n3.link.prev, &n1->link.next);

    list.insert_after(*n1, n2); // List: n1 -> n2 -> n3
    EXPECT_EQ(n1->link.next, &n2);
    EXPECT_EQ(n2.link.prev, &n1->link.next);
    EXPECT_EQ(n2.link.next, &n3);
    EXPECT_EQ(n3.link.prev, &n2.link.next);
  }
}

TEST(CListTest, InsertBefore) {
  RELOCO_UNSAFE("test code: pointer fields are set to live objects the test made; pointers point at live objects the "
                "test made; unsafe APIs are called under their documented contracts, on objects the test owns") {
    test_list list;
    test_node n1(1);
    test_node n2(2);
    const test_cell<test_node> n3(3);

    list.push_front(*n3); // List: n3

    // Insert before head
    list.insert_before(*n3, n1);  // List: n1 -> n3
    EXPECT_EQ(list.front(), &n1); // n1 should now be the head
    EXPECT_EQ(*n1.link.prev, &n1);
    EXPECT_EQ(n1.link.next, &*n3);
    EXPECT_EQ(n3->link.prev, &n1.link.next);

    // Insert in middle
    list.insert_before(*n3, n2); // List: n1 -> n2 -> n3
    EXPECT_EQ(n1.link.next, &n2);
    EXPECT_EQ(n2.link.prev, &n1.link.next);
    EXPECT_EQ(n2.link.next, &*n3);
    EXPECT_EQ(n3->link.prev, &n2.link.next);
  }
}

TEST(CListTest, RemoveArbitraryNode) {
  RELOCO_UNSAFE("test code: pointer fields are set to live objects the test made; pointers point at live objects the "
                "test made; unsafe APIs are called under their documented contracts, on objects the test owns") {
    test_list list;
    const test_cell<test_node> n1(1);
    const test_cell<test_node> n2(2);
    const test_cell<test_node> n3(3);
    const test_cell<test_node> n4(4);

    list.push_front(*n4);
    list.push_front(*n3);
    list.push_front(*n2);
    list.push_front(*n1);
    // List: n1 -> n2 -> n3 -> n4

    // Remove middle (n3)
    list.remove(*n3);
    EXPECT_EQ(n3->link.next, nullptr);
    EXPECT_EQ(n3->link.prev, nullptr);
    EXPECT_EQ(n2->link.next, &*n4);
    EXPECT_EQ(n4->link.prev, &n2->link.next);

    // Remove head (n1)
    list.remove(*n1);
    EXPECT_EQ(n1->link.next, nullptr);
    EXPECT_EQ(list.front(), &*n2);
    EXPECT_EQ(*n2->link.prev, &*n2); // n2's prev must now point to list.first_

    // Remove tail (n4)
    list.remove(*n4);
    EXPECT_EQ(n2->link.next, nullptr);

    // Remove last item (n2)
    list.remove(*n2);
    EXPECT_TRUE(list.empty());
  }
}

TEST(CListTest, Clear) {
  RELOCO_UNSAFE("test code: unsafe APIs are called under their documented contracts, on objects the test owns") {
    test_list list;
    test_node n1(1);
    test_node n2(2);

    list.push_front(n2);
    list.push_front(n1);

    list.clear();
    EXPECT_TRUE(list.empty());

    // Verify hooks are reset
    EXPECT_EQ(n1.link.next, nullptr);
    EXPECT_EQ(n1.link.prev, nullptr);
    EXPECT_EQ(n2.link.next, nullptr);
    EXPECT_EQ(n2.link.prev, nullptr);
  }
}

TEST(CListTest, ForwardIteration) {
  RELOCO_UNSAFE("test code: indexes stay within the sizes the test set up; unsafe APIs are called under their "
                "documented contracts, on objects the test owns") {
    test_list list;
    test_node n1(1);
    test_node n2(2);
    test_node n3(3);

    list.push_front(n3);
    list.push_front(n2);
    list.push_front(n1);

    std::vector<int> values;
    for (test_node &node : list) {
      values.push_back(node.value);
    }

    ASSERT_EQ(values.size(), 3u);
    EXPECT_EQ(values[0], 1);
    EXPECT_EQ(values[1], 2);
    EXPECT_EQ(values[2], 3);
  }
}

TEST(CListTest, ConstIteration) {
  RELOCO_UNSAFE("test code: unsafe APIs are called under their documented contracts, on objects the test owns") {
    test_list list;
    test_node n1(42);
    list.push_front(n1);

    const test_list &clist = list;
    auto it = clist.begin();
    ASSERT_NE(it, clist.end());
    EXPECT_EQ(it->value, 42);

    test_list::const_iterator cit = list.begin();
    EXPECT_EQ(cit, it);
  }
}

TEST(CListTest, MoveConstructFixesHeadPointer) {
  RELOCO_UNSAFE("test code: pointers point at live objects the test made; unsafe APIs are called under their "
                "documented contracts, on objects the test owns") {
    test_list list1;
    const test_cell<test_node> n1(1);
    test_node n2(2);
    list1.push_front(n2);
    list1.push_front(*n1);

    // When we move list1 into list2, the memory address of `first_` changes.
    // The first element's `prev` pointer must be automatically updated to point
    // to list2's `first_` member.
    test_list list2(std::move(list1));

    EXPECT_TRUE(list1.empty()); // NOLINT
    EXPECT_EQ(list2.front(), &*n1);
    EXPECT_EQ(*n1->link.prev, &*n1); // This verifies list2.first_ == &n1 through the double pointer

    // Removing from list2 should work perfectly and not touch list1's ghost state
    list2.remove(*n1);
    EXPECT_EQ(list2.front(), &n2);
    EXPECT_EQ(*n2.link.prev, &n2);
  }
}

TEST(CListTest, MoveAssignFixesHeadPointer) {
  RELOCO_UNSAFE("test code: pointers point at live objects the test made; unsafe APIs are called under their "
                "documented contracts, on objects the test owns") {
    test_list list1;
    test_node n1(1);
    list1.push_front(n1);

    test_list list2;
    test_node n2(2);
    list2.push_front(n2);

    // Move assign
    list2 = std::move(list1);

    EXPECT_TRUE(list1.empty()); // NOLINT
    EXPECT_EQ(list2.front(), &n1);
    EXPECT_EQ(*n1.link.prev, &n1); // Ensures pointer indirection was fixed up
  }
}

std::vector<int> splice_values(const test_list &list) {
  std::vector<int> out;
  for (const auto &n : list) {
    out.push_back(n.value);
  }
  return out;
}

TEST(CListTest, SpliceRanges) {
  RELOCO_UNSAFE("test code: pointers point at live objects the test made; unsafe APIs are called under their "
                "documented contracts, on objects the test owns") {
    using values = std::vector<int>;
    const test_cell<test_list> dst{};
    test_list src;
    const test_cell<test_node> d1(1), d2(2), s1(10), s2(20), s3(30), s4(40);
    dst->push_front(*d2);
    dst->push_front(*d1);
    for (test_node *n : {&*s4, &*s3, &*s2, &*s1}) {
      src.push_front(*n);
    }

    dst->splice_after(*d1, src, *s2, *s3);
    EXPECT_EQ(splice_values(*dst), (values{1, 20, 30, 2}));
    EXPECT_EQ(splice_values(src), (values{10, 40}));

    dst->splice_before(*d1, src, *s4, *s4);
    EXPECT_EQ(splice_values(*dst), (values{40, 1, 20, 30, 2}));

    dst->splice_front(src, *s1, *s1);
    EXPECT_TRUE(src.empty());
    EXPECT_EQ(splice_values(*dst), (values{10, 40, 1, 20, 30, 2}));

    // Move a range within the same list; back-links must stay valid for remove().
    dst->splice_after(*d2, *dst, *s1, *s4);
    EXPECT_EQ(splice_values(*dst), (values{1, 20, 30, 2, 10, 40}));
    dst->remove(*s1);
    dst->remove(*d1);
    EXPECT_EQ(splice_values(*dst), (values{20, 30, 2, 40}));
  }
}

TEST(CListTest, SlowSpliceWholeLists) {
  RELOCO_UNSAFE("test code: unsafe APIs are called under their documented contracts, on objects the test owns") {
    using values = std::vector<int>;
    test_list dst;
    test_list src;
    const test_cell<test_node> d1(1), d2(2), s1(10), s2(20), s3(30);
    dst.push_front(*d2);
    dst.push_front(*d1);
    src.push_front(*s2);
    src.push_front(*s1);

    dst.slow_splice_back(src);
    EXPECT_TRUE(src.empty());
    EXPECT_EQ(splice_values(dst), (values{1, 2, 10, 20}));

    src.push_front(*s3);
    dst.slow_splice_front(src);
    EXPECT_EQ(splice_values(dst), (values{30, 1, 2, 10, 20}));

    test_node o1(100);
    src.push_front(o1);
    dst.slow_splice_before(*d2, src);
    EXPECT_EQ(splice_values(dst), (values{30, 1, 100, 2, 10, 20}));
    const test_cell<test_node> o2(200);
    src.push_front(*o2);
    dst.slow_splice_after(*d1, src);
    EXPECT_EQ(splice_values(dst), (values{30, 1, 200, 100, 2, 10, 20}));
    dst.slow_splice_back(src); // empty source is a no-op
    dst.remove(*o2);
    dst.remove(*d1);
    EXPECT_EQ(splice_values(dst), (values{30, 100, 2, 10, 20}));
  }
}

} // namespace