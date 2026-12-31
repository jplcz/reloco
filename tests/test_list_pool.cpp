// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// list_pool.hpp: many short lists in one piece of memory.

#include <gtest/gtest.h>

#include <reloco/list_pool.hpp>
#include <reloco/random.hpp>
#include <reloco/typed_index.hpp>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace {

using value_id = reloco::typed_index<struct value_tag>;
static_assert(sizeof(reloco::pooled_list<value_id>) == 4);

std::vector<std::uint32_t> all(const reloco::list_pool<value_id> &pool, reloco::pooled_list<value_id> l) {
  std::vector<std::uint32_t> out;
  for (const value_id v : pool.view(l)) {
    out.push_back(v.value());
  }
  return out;
}
using numbers = std::vector<std::uint32_t>;

TEST(ListPool, Changes) {
  reloco::list_pool<value_id> pool;
  reloco::pooled_list<value_id> l;
  EXPECT_TRUE(l.empty());
  EXPECT_EQ(all(pool, l), numbers{});
  for (std::uint32_t i = 0; i < 5; ++i) {
    ASSERT_TRUE(pool.try_push_back(l, value_id(i)));
  }
  ASSERT_TRUE(pool.try_insert(l, 1, value_id(9)));
  EXPECT_EQ(all(pool, l), (numbers{0, 9, 1, 2, 3, 4}));
  pool.remove(l, 0);
  EXPECT_EQ(all(pool, l), (numbers{9, 1, 2, 3, 4}));
  pool.swap_remove(l, 1);
  EXPECT_EQ(all(pool, l), (numbers{9, 4, 2, 3}));
  auto copy = pool.try_copy(l);
  ASSERT_TRUE(copy);
  pool.edit(l)[0] = value_id(5);
  pool.truncate(l, 1);
  EXPECT_EQ(all(pool, l), numbers{5});
  EXPECT_EQ(all(pool, *copy), (numbers{9, 4, 2, 3}));
  pool.truncate(l, 0);
  EXPECT_TRUE(l.empty());
}
TEST(ListPool, ManyListsDoNotTouchEachOther) {
  reloco::xoshiro256ss random(1);
  reloco::list_pool<value_id> pool;
  std::vector<reloco::pooled_list<value_id>> lists(40);
  std::vector<numbers> expected(40);
  for (int round = 0; round < 40000; ++round) {
    const auto which = static_cast<std::size_t>(reloco::uniform_below(random, lists.size()));
    auto &l = lists.at(which);
    numbers &e = expected.at(which);
    const auto v = static_cast<std::uint32_t>(round);
    switch (reloco::uniform_below(random, 8)) {
    case 0: {
      numbers more;
      std::vector<value_id> ids;
      for (std::uint64_t n = reloco::uniform_below(random, 20); n != 0; --n) {
        more.push_back(v);
        ids.push_back(value_id(v));
      }
      ASSERT_TRUE(pool.try_append(l, ids));
      for (const std::uint32_t one : more) {
        e.push_back(one);
      }
      break;
    }
    case 1: {
      const auto keep = static_cast<std::size_t>(reloco::uniform_below(random, e.size() + 1));
      pool.truncate(l, keep);
      e.resize(keep);
      break;
    }
    case 2:
      if (reloco::uniform_below(random, 10) == 0) {
        pool.release(l);
        e.clear();
      }
      break;
    default:
      ASSERT_TRUE(pool.try_push_back(l, value_id(v)));
      e.push_back(v);
    }
    ASSERT_EQ(all(pool, l), e);
    if (round % 1000 == 0) {
      for (std::size_t i = 0; i < lists.size(); ++i) {
        ASSERT_EQ(all(pool, lists.at(i)), expected.at(i));
      }
    }
  }
}

} // namespace
