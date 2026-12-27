// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include "test_cell.hpp"

#include <gtest/gtest.h>
#include <reloco/slot_map.hpp>
#include <reloco/unique_ptr.hpp>

#include <cstdint>
#include <set>
#include <utility>
#include <vector>

namespace {

// reloco's result/optional refuse `*` on a temporary: bind first.
template <typename Map, typename T> reloco::slot_key insert(Map &map, T value) {
  auto key = map.try_insert(std::move(value));
  EXPECT_TRUE(key.has_value());
  return key.has_value() ? *key : reloco::slot_key{};
}

template <typename Map> typename Map::value_type get(Map &map, reloco::slot_key key) {
  auto v = map.try_get(key);
  EXPECT_TRUE(v.has_value());
  return v.has_value() ? v.value() : typename Map::value_type{};
}

} // namespace

TEST(SlotMapTest, InsertGetAndKeysAreDistinct) {
  reloco::slot_map<int> map;
  EXPECT_TRUE(map.empty());
  const auto a = insert(map, 10);
  const auto b = insert(map, 20);
  const auto c = insert(map, 30);
  EXPECT_EQ(3u, map.size());
  EXPECT_NE(a, b);
  EXPECT_EQ(10, get(map, a));
  EXPECT_EQ(20, get(map, b));
  EXPECT_EQ(30, get(map, c));
  auto ref = map.try_get(b);
  ASSERT_TRUE(ref.has_value());
  ref.value() = 21;
  EXPECT_EQ(21, get(map, b));
}

TEST(SlotMapTest, NullKeyNeverMatches) {
  reloco::slot_map<int> map;
  (void)insert(map, 1);
  const reloco::slot_key null{};
  EXPECT_TRUE(null.is_null());
  EXPECT_FALSE(map.contains(null));
  EXPECT_FALSE(map.try_get(null).has_value());
  EXPECT_FALSE(map.erase(null));
}

TEST(SlotMapTest, RemovedKeyStaysStaleAfterSlotReuse) {
  reloco::slot_map<int> map;
  const auto a = insert(map, 1);
  auto removed = map.remove(a);
  ASSERT_TRUE(removed.has_value());
  EXPECT_EQ(1, *removed);
  EXPECT_FALSE(map.contains(a));
  EXPECT_FALSE(map.remove(a).has_value());

  const auto b = insert(map, 2); // reuses the slot
  EXPECT_EQ(a.index, b.index);
  EXPECT_NE(a.generation, b.generation);
  EXPECT_FALSE(map.contains(a));
  EXPECT_FALSE(map.try_get(a).has_value());
  EXPECT_EQ(2, get(map, b));
}

TEST(SlotMapTest, RemovalKeepsOtherKeysValidAndValuesDense) {
  RELOCO_UNSAFE("test code: indexes stay within the sizes the test set up") {
    const test_cell<reloco::slot_map<int>> map{};
    std::vector<reloco::slot_key> keys;
    for (int i = 0; i < 6; ++i)
      keys.push_back(insert(*map, i * 10));
    EXPECT_TRUE(map->erase(keys[1]));
    EXPECT_TRUE(map->erase(keys[4]));
    EXPECT_EQ(4u, map->size());
    for (int i : {0, 2, 3, 5})
      EXPECT_EQ(i * 10, get(*map, keys[static_cast<std::size_t>(i)]));

    std::multiset<int> seen;
    for (const int v : *map)
      seen.insert(v);
    EXPECT_EQ((std::multiset<int>{0, 20, 30, 50}), seen);

    // key_at maps every dense position back to a key that finds the same value.
    const auto values = map->values();
    for (std::size_t p = 0; p < map->size(); ++p)
      EXPECT_EQ(values[p], get(*map, map->key_at(p)));
  }
}

TEST(SlotMapTest, ClearInvalidatesEveryKeyAndSlotsAreReused) {
  reloco::slot_map<int> map;
  ASSERT_TRUE(map.try_reserve(8).has_value());
  const auto a = insert(map, 1);
  const auto b = insert(map, 2);
  map.clear();
  EXPECT_TRUE(map.empty());
  EXPECT_FALSE(map.contains(a));
  EXPECT_FALSE(map.contains(b));
  const auto c = insert(map, 3);
  EXPECT_TRUE(c.index == a.index || c.index == b.index);
  EXPECT_EQ(3, get(map, c));
}

TEST(SlotMapTest, HoldsMoveOnlyValuesAndMovesWhole) {
  reloco::slot_map<reloco::unique_ptr<int>> map;
  auto p = reloco::unique_ptr<int>::try_create(7);
  ASSERT_TRUE(p.has_value());
  const auto key = insert(map, std::move(*p));
  reloco::slot_map<reloco::unique_ptr<int>> moved(std::move(map));
  auto got = moved.try_get(key);
  ASSERT_TRUE(got.has_value());
  EXPECT_EQ(7, *got.value());
  auto out = moved.remove(key);
  ASSERT_TRUE(out.has_value());
  EXPECT_EQ(7, **out);
  EXPECT_TRUE(moved.empty());
}

TEST(SlotMapTest, ManyInsertsAndRemovesAgreeWithModel) {
  RELOCO_UNSAFE("test code: indexes stay within the sizes the test set up") {
    reloco::slot_map<std::uint32_t> map;
    std::vector<std::pair<reloco::slot_key, std::uint32_t>> live;
    std::vector<reloco::slot_key> dead;
    std::uint32_t next = 0;
    for (int round = 0; round < 2000; ++round) {
      if (live.empty() || round % 3 != 0) {
        live.emplace_back(insert(map, next), next);
        ++next;
      } else {
        const std::size_t victim = static_cast<std::size_t>(round) % live.size();
        EXPECT_TRUE(map.erase(live[victim].first));
        dead.push_back(live[victim].first);
        const auto last = live.back(); // swap-remove by index (Rust: Vec::swap_remove)
        live[victim] = last;
        live.pop_back();
      }
    }
    EXPECT_EQ(live.size(), map.size());
    for (const auto &[key, value] : live)
      EXPECT_EQ(value, get(map, key));
    for (const auto key : dead)
      EXPECT_FALSE(map.contains(key));
  }
}
