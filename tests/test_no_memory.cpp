// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Containers that promise to be as before when there is no memory: each step is tried with too little of it first.

#include "given_allocator.hpp"

#include <gtest/gtest.h>

#include <reloco/bit_matrix.hpp>
#include <reloco/code_buffer.hpp>
#include <reloco/interner.hpp>
#include <reloco/list_pool.hpp>
#include <reloco/scoped_map.hpp>
#include <reloco/soa_vector.hpp>
#include <reloco/typed_index.hpp>
#include <reloco/undo_log.hpp>
#include <reloco/worklist.hpp>

#include <cstddef>
#include <cstdint>
#include <utility>

namespace {

constexpr int mine = 77;
using value_id = reloco::typed_index<struct value_tag>;

// Runs `step(object)` with memory for 0, 1, 2... blocks until it succeeds; after each failure `same(object)` has to
// hold.
template <typename T, typename Step, typename Same> void until_it_works(T &object, Step step, Same same) {
  for (int blocks = 0; blocks < 10; ++blocks) {
    blocks_left<mine> = blocks;
    const bool done = step(object);
    blocks_left<mine> = -1;
    if (done) {
      return;
    }
    ASSERT_TRUE(same(std::as_const(object))) << "after a failure with " << blocks << " blocks";
  }
  FAIL() << "it never worked";
}

TEST(NoMemory, Worklist) {
  reloco::worklist todo(given_allocator<mine>());
  ASSERT_TRUE(todo.try_resize(4));
  for (const std::uint32_t i : {0U, 1U, 2U}) {
    todo.push(i);
  }
  EXPECT_EQ(todo.pop(), 0U);
  EXPECT_EQ(todo.pop(), 1U);
  todo.push(3);
  todo.push(1); // the ring goes around its end
  for (int blocks = 0; blocks < 2; ++blocks) {
    blocks_left<mine> = blocks;
    EXPECT_FALSE(todo.try_resize(1000).has_value());
  }
  blocks_left<mine> = -1;
  EXPECT_EQ(todo.pop(), 2U);
  EXPECT_EQ(todo.pop(), 3U);
  EXPECT_EQ(todo.pop(), 1U);
  EXPECT_TRUE(todo.empty());
}
TEST(NoMemory, ListPool) {
  struct pool_and_list {
    reloco::list_pool<value_id> pool;
    reloco::pooled_list<value_id> list;
  };
  pool_and_list both{reloco::list_pool<value_id>(given_allocator<mine>()), {}};
  for (std::uint32_t i = 0; i < 200; ++i) {
    until_it_works(
        both, [i](pool_and_list &x) { return x.pool.try_push_back(x.list, value_id(i)).has_value(); },
        [i](const pool_and_list &x) { return x.pool.size(x.list) == i; });
  }
  for (std::uint32_t i = 0; i < 200; ++i) {
    ASSERT_EQ(both.pool.view(both.list)[i], value_id(i));
  }
}
TEST(NoMemory, Interner) {
  reloco::interner<int, value_id> all(given_allocator<mine>());
  for (int i = 0; i < 200; ++i) {
    until_it_works(
        all, [&](auto &x) { return x.try_intern(i).has_value(); },
        [&](const auto &x) {
          return x.size() == static_cast<std::size_t>(i) && !x.find(i).has_value() &&
                 (i == 0 || x.find(i - 1).has_value());
        });
  }
}
TEST(NoMemory, ScopedMap) {
  reloco::scoped_map<int, int> names(given_allocator<mine>());
  until_it_works(
      names, [&](auto &x) { return x.push_scope().has_value(); }, [&](const auto &x) { return x.depth() == 0; });
  for (int i = 0; i < 200; ++i) {
    until_it_works(
        names, [&](auto &x) { return x.try_insert(i, i).has_value(); },
        [&](const auto &x) {
          return x.size() == static_cast<std::size_t>(i) && !x.contains(i) && (i == 0 || x.contains(i - 1));
        });
  }
  names.pop_scope();
  EXPECT_FALSE(names.contains(5));
}
TEST(NoMemory, UndoVector) {
  reloco::undo_vector<int> v(given_allocator<mine>());
  const auto before = v.snapshot();
  for (int i = 0; i < 100; ++i) {
    const auto at = static_cast<std::size_t>(i);
    until_it_works(
        v, [&](auto &x) { return x.try_push_back(i).has_value(); }, [&](const auto &x) { return x.size() == at; });
    until_it_works(
        v, [&](auto &x) { return x.try_set(at, -i).has_value(); }, [&](const auto &x) { return x[at] == i; });
  }
  v.roll_back(before);
  EXPECT_TRUE(v.empty());
}
TEST(NoMemory, SoaVector) {
  using table = reloco::soa_vector<char, std::uint64_t, int>;
  table v(given_allocator<mine>());
  for (int i = 0; i < 100; ++i) {
    const auto size = static_cast<std::size_t>(i);
    until_it_works(
        v, [&](table &x) { return x.try_push_back('a', size, i).has_value(); },
        [&](const table &x) {
          return x.size() == size && x.column<0>().size() == size && x.column<2>().size() == size;
        });
  }
  EXPECT_EQ(v.get<2>(99), 99);
}
TEST(NoMemory, CodeBuffer) {
  constexpr auto rel32 = reloco::code_patch::relative<std::int32_t>(4);
  reloco::code_buffer code(given_allocator<mine>());
  const auto end = code.try_label();
  ASSERT_TRUE(end);
  for (std::size_t i = 0; i < 100; ++i) {
    until_it_works(
        code, [&](auto &x) { return x.try_put_reference(*end, rel32, std::uint32_t{0}).has_value(); },
        [&](const auto &x) { return x.size() == i * 4 && x.unresolved() == i; });
  }
  ASSERT_TRUE(code.try_bind(*end));
  EXPECT_EQ(code.unresolved(), 0U);
}
TEST(NoMemory, BitMatrix) {
  reloco::bit_matrix m(given_allocator<mine>());
  ASSERT_TRUE(m.try_resize(2, 2));
  m.set(1, 1);
  until_it_works(
      m, [&](auto &x) { return x.try_resize(500, 500).has_value(); },
      [&](const auto &x) { return x.rows() == 2 && x.test(1, 1); });
  EXPECT_FALSE(m.test(1, 1));
}

} // namespace
