// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include "test_cell.hpp"

#include <cstddef>
#include <gtest/gtest.h>
#include <reloco/btree_map.hpp>
#include <reloco/btree_set.hpp>
#include <reloco/ptr.hpp>
#include <reloco/vector.hpp>

#include <cstdint>
#include <cstdlib>
#include <map>
#include <random>
#include <set>
#include <string>

using reloco::error;

namespace {

// Live-instance counting element: leaks and double destruction show up as a nonzero count.
struct counted {
  static inline long live = 0;
  int value;
  explicit counted(int v) noexcept : value(v) {
    RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") { ++live; }
  }
  counted(const counted &other) noexcept : value(other.value) {
    RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") { ++live; }
  }
  counted(counted &&other) noexcept : value(other.value) {
    RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") { ++live; }
  }
  counted &operator=(const counted &) = delete;
  counted &operator=(counted &&) = delete;
  ~counted() {
    RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") { --live; }
  }
};

// Allocations succeed until `budget` reaches zero (negative: unlimited).
struct budget_allocator_tag {};
long budget = -1;
long outstanding = 0;

} // namespace

template <> struct reloco::allocator_traits<budget_allocator_tag> {
  using context_type = void;
  static reloco::result<reloco::mem_block> allocate(std::size_t bytes, std::size_t alignment) noexcept {
    RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
      if (budget == 0) {
        return reloco::unexpected(reloco::error::allocation_failed);
      }
      if (budget > 0) {
        --budget;
      }
      // malloc, not aligned_alloc: macOS rejects alignments below sizeof(void *), and MSVC has none.
      RELOCO_UNSAFE("the counting allocator returns malloc blocks, freed by its deallocate") {
        void *p = alignment <= alignof(std::max_align_t) ? std::malloc(bytes == 0 ? 1 : bytes) : nullptr;
        if (p == nullptr) {
          return reloco::unexpected(reloco::error::allocation_failed);
        }
        ++outstanding;
        return reloco::mem_block{p, bytes};
      }
    }
  }
  static void deallocate(void *p, std::size_t) noexcept {
    RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
      --outstanding;
      RELOCO_UNSAFE("the tree passes back only blocks the counting allocator returned, each once") { std::free(p); }
    }
  }
};

namespace {

template <typename Map, typename Ref> void expect_same(const Map &map, const Ref &ref) {
  RELOCO_UNSAFE("test code: iterators stay within the containers the test built") {
    ASSERT_EQ(map.size(), ref.size());
    auto it = ref.begin();
    for (const auto &entry : map) {
      ASSERT_NE(it, ref.end());
      ASSERT_EQ(entry.first, it->first);
      ASSERT_EQ(entry.second.value, it->second);
      ++it;
    }
    // And backwards, from end().
    auto rit = ref.rbegin();
    auto bit = map.end();
    while (bit != map.begin()) {
      --bit;
      ASSERT_EQ(bit->first, rit->first);
      ++rit;
    }
  }
}

template <std::size_t B> void random_against_std_map(unsigned seed) {
  RELOCO_UNSAFE(
      "test code: iterators stay within the containers the test built; pointers and iterators passed come from the "
      "same live container; the test runs on one thread, and its file-level state is touched only by it") {
    using map_type = reloco::btree_map<int, counted, std::less<int>, B>;
    reloco::allocator<budget_allocator_tag> alloc;
    auto made = map_type::try_allocate(alloc.ref());
    ASSERT_TRUE(made);
    map_type &map = *made;
    std::map<int, int> ref;
    std::mt19937 rng(seed);
    for (int step = 0; step < 20000; ++step) {
      const int key = static_cast<int>(rng() % 2000);
      switch (rng() % 8) {
      case 0:
      case 1:
      case 2: {
        auto r = map.try_insert(key, counted(key * 3));
        const bool fresh = ref.emplace(key, key * 3).second;
        ASSERT_EQ(r.has_value(), fresh);
        if (!fresh) {
          ASSERT_EQ(r.error(), error::already_exists);
        }
        break;
      }
      case 3:
      case 4: {
        auto r = map.try_remove(key);
        ASSERT_EQ(r.has_value(), ref.erase(key) == 1);
        break;
      }
      case 5: {
        auto lb = map.lower_bound(key);
        auto rlb = ref.lower_bound(key);
        ASSERT_EQ(lb == map.end(), rlb == ref.end());
        if (rlb != ref.end()) {
          ASSERT_EQ(lb->first, rlb->first);
        }
        auto ub = map.upper_bound(key);
        auto rub = ref.upper_bound(key);
        ASSERT_EQ(ub == map.end(), rub == ref.end());
        if (rub != ref.end()) {
          ASSERT_EQ(ub->first, rub->first);
        }
        break;
      }
      case 6: {
        if (rng() % 2 == 0) {
          auto r = map.try_pop_first();
          ASSERT_EQ(r.has_value(), !ref.empty());
          if (r) {
            ASSERT_EQ(r->first, ref.begin()->first);
            ref.erase(ref.begin());
          }
        } else {
          auto r = map.try_pop_last();
          ASSERT_EQ(r.has_value(), !ref.empty());
          if (r) {
            ASSERT_EQ(r->first, ref.rbegin()->first);
            ref.erase(std::prev(ref.end()));
          }
        }
        break;
      }
      default: {
        // A failed insertion leaves the map exactly as it was.
        if (ref.count(key) == 0) {
          budget = static_cast<long>(rng() % 3);
          auto r = map.try_insert(key, counted(key * 3));
          budget = -1;
          if (r) {
            ref.emplace(key, key * 3);
          } else {
            ASSERT_EQ(r.error(), error::allocation_failed);
          }
        }
        break;
      }
      }
      if (step % 997 == 0) {
        expect_same(map, ref);
        ASSERT_EQ(counted::live, static_cast<long>(ref.size()));
      }
    }
    expect_same(map, ref);
  }
}

class BtreeTest : public ::testing::Test {
protected:
  void SetUp() override {
    RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
      counted::live = 0;
      budget = -1;
      outstanding = 0;
    }
  }
  void TearDown() override {
    RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
      EXPECT_EQ(counted::live, 0);
      EXPECT_EQ(outstanding, 0);
    }
  }
};

TEST_F(BtreeTest, MatchesStdMapAtMinimumDegree) { random_against_std_map<2>(1); }
TEST_F(BtreeTest, MatchesStdMapAtDegreeThree) { random_against_std_map<3>(2); }
TEST_F(BtreeTest, MatchesStdMapAtDegreeEight) { random_against_std_map<8>(3); }
TEST_F(BtreeTest, MatchesStdMapAtDefaultDegree) {
  random_against_std_map<reloco::detail::btree_default_degree<std::pair<int, counted>>()>(4);
}

TEST_F(BtreeTest, SequentialInsertStaysShallow) {
  auto set = reloco::btree_set<std::uint32_t, std::less<std::uint32_t>, 3>::try_create();
  ASSERT_TRUE(set);
  for (std::uint32_t i = 0; i < 100000; ++i) {
    ASSERT_TRUE(set->try_insert(i));
  }
  EXPECT_EQ(set->size(), 100000U);
  EXPECT_LE(set->height(), 12U); // log base 3 of 100000 is about 10.5
  std::uint32_t expected = 0;
  for (std::uint32_t v : *set) {
    ASSERT_EQ(v, expected++);
  }
  for (std::uint32_t i = 0; i < 100000; i += 2) {
    ASSERT_TRUE(set->try_remove(i));
  }
  EXPECT_EQ(set->size(), 50000U);
  EXPECT_EQ(set->try_first().value(), 1U);
  EXPECT_EQ(set->try_last().value(), 99999U);
}

TEST_F(BtreeTest, MapApiMirrorsTreeMap) {
  auto map = reloco::btree_map<int, counted>::try_create();
  ASSERT_TRUE(map);
  ASSERT_TRUE(map->try_insert(1, counted(10)));
  EXPECT_EQ(map->try_insert(1, counted(11)).error(), error::already_exists);
  ASSERT_TRUE(map->try_at(1));
  map->try_at(1).value().value = 12; // mapped values are mutable through try_at
  EXPECT_EQ(map->try_at(1).value().value, 12);
  EXPECT_EQ(map->try_at(2).error(), error::not_found);
  EXPECT_EQ(map->try_entry_or_insert(2, counted(20)).value().value, 20);
  EXPECT_EQ(map->try_entry_or_insert(2, counted(21)).value().value, 20);
  auto modified = map->try_entry_and_modify(2, [](counted &c) noexcept { c.value += 1; });
  ASSERT_TRUE(modified);
  EXPECT_EQ(modified->value, 21);
  EXPECT_TRUE(map->contains(2));
  EXPECT_EQ(map->try_first_key_value().value().first.get(), 1);
  EXPECT_EQ(map->try_last_key_value().value().first.get(), 2);
  for (auto [key, value] : map->range_mut(reloco::range_from<int>{2})) {
    EXPECT_EQ(key, 2);
    value.value = 99;
  }
  EXPECT_EQ(map->try_at(2).value().value, 99);
}

TEST_F(BtreeTest, RangesFollowBounds) {
  auto set = reloco::btree_set<int, std::less<int>, 2>::try_create();
  ASSERT_TRUE(set);
  for (int i = 0; i < 100; i += 2) {
    ASSERT_TRUE(set->try_insert(i));
  }
  auto collect = [](auto r) {
    std::vector<int> out;
    for (int v : r) {
      out.push_back(v);
    }
    return out;
  };
  EXPECT_EQ(collect(set->range(reloco::range<int>{10, 16})), (std::vector<int>{10, 12, 14}));
  EXPECT_EQ(collect(set->range(reloco::range_inclusive<int>{11, 16})), (std::vector<int>{12, 14, 16}));
  EXPECT_EQ(collect(set->range(reloco::range_to<int>{4})), (std::vector<int>{0, 2}));
  EXPECT_EQ(collect(set->range(reloco::range_from<int>{95})), (std::vector<int>{96, 98}));
  EXPECT_TRUE(set->range(reloco::range<int>{40, 20}).empty());
  EXPECT_TRUE(set->range(reloco::range_from<int>{1000}).empty());
}

TEST_F(BtreeTest, RetainKeepsMatchingEntries) {
  auto map = reloco::btree_map<int, counted, std::less<int>, 2>::try_create();
  ASSERT_TRUE(map);
  for (int i = 0; i < 500; ++i) {
    ASSERT_TRUE(map->try_insert(i, counted(i)));
  }
  map->retain([](const int &key, counted &value) noexcept {
    value.value += 1;
    return key % 3 == 0;
  });
  EXPECT_EQ(map->size(), 167U);
  int expected = 0;
  for (const auto &[key, value] : *map) {
    ASSERT_EQ(key, expected);
    ASSERT_EQ(value.value, expected + 1);
    expected += 3;
  }
}

TEST_F(BtreeTest, CloneIsDeepAndIndependent) {
  RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
    auto map = reloco::btree_map<int, counted, std::less<int>, 2>::try_create();
    ASSERT_TRUE(map);
    for (int i = 0; i < 300; ++i) {
      ASSERT_TRUE(map->try_insert(i * 7 % 300, counted(i)));
    }
    auto copy = map->try_clone();
    ASSERT_TRUE(copy);
    EXPECT_EQ(counted::live, 600);
    ASSERT_TRUE(map->try_remove(5));
    EXPECT_TRUE(copy->contains(5));
    EXPECT_EQ(copy->size(), 300U);
    EXPECT_EQ(copy->height(), map->height());
    auto a = map->begin();
    auto b = copy->begin();
    for (; b != copy->end(); ++b) {
      if (b->first == 5) {
        continue;
      }
      ASSERT_EQ(a->first, b->first);
      ASSERT_EQ(a->second.value, b->second.value);
      ++a;
    }
  }
}

TEST_F(BtreeTest, CloneFailureLeavesNothingBehind) {
  RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
    reloco::allocator<budget_allocator_tag> alloc;
    auto map = reloco::btree_map<int, counted, std::less<int>, 2>::try_allocate(alloc.ref());
    ASSERT_TRUE(map);
    for (int i = 0; i < 200; ++i) {
      ASSERT_TRUE(map->try_insert(i, counted(i)));
    }
    const long nodes = outstanding;
    for (long allowed = 0; allowed < nodes; allowed += 7) {
      budget = allowed;
      auto copy = map->try_clone(alloc.ref());
      budget = -1;
      ASSERT_FALSE(copy);
      EXPECT_EQ(outstanding, nodes);
      EXPECT_EQ(counted::live, 200);
    }
  }
}

TEST_F(BtreeTest, AppendMovesEverythingAndOverwritesCollisions) {
  auto a = reloco::btree_map<int, counted, std::less<int>, 2>::try_create();
  auto b = reloco::btree_map<int, counted, std::less<int>, 2>::try_create();
  ASSERT_TRUE(a);
  ASSERT_TRUE(b);
  for (int i = 0; i < 100; ++i) {
    ASSERT_TRUE(a->try_insert(i * 2, counted(1)));
    ASSERT_TRUE(b->try_insert(i * 3, counted(2)));
  }
  ASSERT_TRUE(a->try_append(*b));
  EXPECT_TRUE(b->empty());
  EXPECT_EQ(a->try_at(6).value().value, 2); // in both: b's value wins
  EXPECT_EQ(a->try_at(4).value().value, 1);
  EXPECT_EQ(a->try_at(9).value().value, 2);
  EXPECT_EQ(a->size(), 100U + 100U - 34U);
}

TEST_F(BtreeTest, AppendFailureKeepsBothValid) {
  RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
    reloco::allocator<budget_allocator_tag> alloc;
    using set_type = reloco::btree_set<int, std::less<int>, 2>;
    auto a = set_type::try_allocate(alloc.ref());
    auto b = set_type::try_allocate(alloc.ref());
    ASSERT_TRUE(a);
    ASSERT_TRUE(b);
    for (int i = 0; i < 100; ++i) {
      ASSERT_TRUE(b->try_insert(i));
    }
    budget = 5;
    auto r = a->try_append(*b);
    budget = -1;
    ASSERT_FALSE(r);
    EXPECT_EQ(a->size() + b->size(), 100U);
    ASSERT_TRUE(a->try_append(*b));
    EXPECT_EQ(a->size(), 100U);
    int expected = 0;
    for (int v : *a) {
      ASSERT_EQ(v, expected++);
    }
  }
}

TEST_F(BtreeTest, SetRelations) {
  auto a = reloco::btree_set<int>::try_create();
  auto b = reloco::btree_set<int>::try_create();
  auto c = reloco::btree_set<int>::try_create();
  for (int i = 0; i < 50; ++i) {
    ASSERT_TRUE(a->try_insert(i));
    if (i % 2 == 0) {
      ASSERT_TRUE(b->try_insert(i));
    }
    ASSERT_TRUE(c->try_insert(100 + i));
  }
  EXPECT_TRUE(b->is_subset(*a));
  EXPECT_TRUE(a->is_superset(*b));
  EXPECT_FALSE(a->is_subset(*b));
  EXPECT_TRUE(a->is_disjoint(*c));
  EXPECT_FALSE(a->is_disjoint(*b));
}

TEST_F(BtreeTest, IntoKeysAndValues) {
  auto map = reloco::btree_map<int, int, std::less<int>, 2>::try_create();
  ASSERT_TRUE(map);
  for (int i = 9; i >= 0; --i) {
    ASSERT_TRUE(map->try_insert(i, i * 10));
  }
  auto keys = test_moved(map).into_keys<reloco::vector<int>>();
  ASSERT_TRUE(keys);
  ASSERT_EQ(keys->size(), 10U);
  EXPECT_EQ((*keys)[3], 3);
  EXPECT_TRUE(map->empty());
}

TEST_F(BtreeTest, StringKeysWithHeterogeneousLookup) {
  auto map = reloco::btree_map<std::string, int, std::less<>>::try_create();
  ASSERT_TRUE(map);
  for (int i = 0; i < 200; ++i) {
    ASSERT_TRUE(map->try_insert("key" + std::to_string(i), i));
  }
  EXPECT_EQ(map->try_at("key42").value(), 42);
  EXPECT_TRUE(map->try_remove("key42"));
  EXPECT_FALSE(map->contains("key42"));
  // Removing by a key that lives inside the tree itself.
  const auto first = map->try_first_key_value();
  ASSERT_TRUE(first);
  const std::string *first_key = reloco::ptr::from_ref(first->first.get());
  RELOCO_UNSAFE("try_remove looks at the key only before it changes anything, as btree_base.hpp says") {
    EXPECT_TRUE(map->try_remove(*first_key));
  }
  EXPECT_EQ(map->size(), 198U);
}

} // namespace

TEST(BtreeMapRustTest, KeysValuesInOrder) {
  auto m = reloco::btree_map<int, int>::try_create().value();
  ASSERT_TRUE(m.try_insert(3, 30));
  ASSERT_TRUE(m.try_insert(1, 10));
  ASSERT_TRUE(m.try_insert(2, 20));
  int expect = 1;
  for (const int k : m.keys())
    EXPECT_EQ(k, expect++);
  expect = 10;
  for (const int v : m.values()) {
    EXPECT_EQ(v, expect);
    expect += 10;
  }
  EXPECT_TRUE(m.contains_key(3));
  EXPECT_FALSE(m.try_get_key_value(4));
  EXPECT_EQ(m.try_entry_or_default(4).value(), 0);
}
