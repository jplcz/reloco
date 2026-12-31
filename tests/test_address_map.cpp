// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// address_map.hpp: which range an address is in, while others change them.

#include <gtest/gtest.h>

#include <reloco/address_map.hpp>
#include <reloco/epoch_reclaim.hpp>
#include <reloco/error.hpp>
#include <reloco/random.hpp>
#include <reloco/scope.hpp>
#include <reloco/sync_atomic.hpp>
#include <reloco/vector.hpp>

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <map>
#include <utility>
#include <vector>

namespace {

using reloco::error;
using map_type = reloco::address_map<int>;

TEST(AddressMap, FindsTheRange) {
  const reloco::epoch_collector collector;
  const map_type m(collector);
  auto thread = collector.try_register();
  ASSERT_TRUE(thread);
  const auto pin = thread->pin();
  EXPECT_FALSE(m.find(pin, 5).has_value());
  EXPECT_EQ(m.try_remove(pin, 5).error(), error::not_found);
  ASSERT_TRUE(m.try_insert(pin, 100, 10, 1));
  ASSERT_TRUE(m.try_insert(pin, 110, 1, 2));
  ASSERT_TRUE(m.try_insert(pin, 0, 1, 3));
  ASSERT_TRUE(m.try_insert(pin, UINT64_MAX, 1, 4));
  EXPECT_FALSE(m.find(pin, 99).has_value());
  const auto f = m.find(pin, 109);
  ASSERT_TRUE(f.has_value());
  EXPECT_EQ(f->value, 1);
  EXPECT_EQ(f->first, 100U);
  EXPECT_EQ(m.find(pin, 110)->value, 2);
  EXPECT_FALSE(m.find(pin, 111).has_value());
  EXPECT_EQ(m.find(pin, UINT64_MAX)->value, 4);
  EXPECT_EQ(m.try_insert(pin, 95, 6, 9).error(), error::already_exists);
  EXPECT_EQ(m.try_insert(pin, 103, 2, 9).error(), error::already_exists);
  EXPECT_EQ(m.try_insert(pin, 1, 0, 9).error(), error::invalid_argument);
  EXPECT_EQ(m.try_insert(pin, UINT64_MAX, 2, 9).error(), error::invalid_argument);
  EXPECT_EQ(m.try_remove(pin, 101).error(), error::not_found);
  ASSERT_TRUE(m.try_remove(pin, 100));
  EXPECT_FALSE(m.find(pin, 105).has_value());
  EXPECT_EQ(f->value, 1); // still there for this pin
  EXPECT_EQ(m.all(pin).size(), 3U);
}
reloco::vector<map_type::range> ranges(std::initializer_list<map_type::range> all) {
  reloco::vector<map_type::range> out;
  for (const map_type::range &r : all) {
    EXPECT_TRUE(out.try_push_back(map_type::range(r)));
  }
  return out;
}
TEST(AddressMap, SeveralAtOnce) {
  const reloco::epoch_collector collector;
  const map_type m(collector);
  auto thread = collector.try_register();
  ASSERT_TRUE(thread);
  const auto pin = thread->pin();
  auto odd = ranges({{10, 19, 1}, {30, 39, 3}});
  auto even = ranges({{0, 9, 0}, {20, 29, 2}, {40, 49, 4}});
  auto wrong = ranges({{60, 69, 0}, {69, 70, 0}});
  auto taken = ranges({{60, 69, 0}, {100, 200, 0}});
  ASSERT_TRUE(m.try_insert_all(pin, std::move(odd)));
  ASSERT_TRUE(m.try_insert_all(pin, std::move(even)));
  for (std::uint64_t a = 0; a < 50; ++a) {
    ASSERT_EQ(m.find(pin, a)->value, static_cast<int>(a / 10));
  }
  EXPECT_EQ(m.try_insert_all(pin, std::move(wrong)).error(), error::invalid_argument);
  ASSERT_TRUE(m.try_insert(pin, 150, 1, 5));
  EXPECT_EQ(m.try_insert_all(pin, std::move(taken)).error(), error::already_exists);
  EXPECT_FALSE(m.find(pin, 60).has_value());
}
TEST(AddressMap, LikeAMap) {
  reloco::xoshiro256ss random(7);
  const reloco::epoch_collector collector;
  const map_type m(collector);
  auto thread = collector.try_register();
  ASSERT_TRUE(thread);
  std::map<std::uint64_t, int> model; // of single addresses, in blocks of 8
  for (int round = 0; round < 20000; ++round) {
    const auto pin = thread->pin();
    const std::uint64_t block = reloco::uniform_below(random, 64);
    if (reloco::uniform_below(random, 2) == 0) {
      ASSERT_EQ(m.try_insert(pin, block * 8, 5, round).has_value(), model.emplace(block, round).second);
    } else {
      ASSERT_EQ(m.try_remove(pin, block * 8).has_value(), model.erase(block) != 0);
    }
    const std::uint64_t address = reloco::uniform_below(random, 512);
    const auto found = m.find(pin, address);
    ASSERT_EQ(found.has_value(), address % 8 < 5 && model.count(address / 8) != 0);
    if (found.has_value()) {
      ASSERT_EQ(found->value, model.at(address / 8));
    }
  }
}
TEST(AddressMap, ReadWhileItChanges) {
  const reloco::epoch_collector collector;
  const map_type m(collector);
  reloco::sync_atomic<bool> done{false};
  reloco::sync_atomic<int> wrong{0};
  const auto ran = reloco::scope([&](reloco::thread_scope &threads) noexcept {
    std::vector<reloco::scoped_join_handle<void>> handles;
    for (int t = 0; t < 3; ++t) {
      auto reader = threads.spawn([&collector, &m, &done, &wrong]() noexcept {
        const auto thread = collector.try_register();
        std::uint64_t a = 0;
        while (thread && !done.load(std::memory_order_acquire)) {
          const auto pin = thread->pin();
          a = (a + 7) % 640;
          const auto f = m.find(pin, a);
          if (f.has_value() && (f->value != static_cast<int>(a / 10) || a < f->first || a > f->last)) {
            wrong.fetch_add(1, std::memory_order_relaxed);
          }
        }
      });
      EXPECT_TRUE(reader);
      if (reader) {
        handles.push_back(std::move(*reader));
      }
    }
    for (std::uint64_t t = 0; t < 2; ++t) {
      auto writer =
          threads.spawn([&collector, &m, &done, &wrong, t]() noexcept { // both change the same map, each its own ranges
            const auto thread = collector.try_register();
            for (std::uint64_t i = 0; thread && i < 4000; ++i) {
              const std::uint64_t block = i % 32 * 2 + t;
              const auto pin = thread->pin();
              const bool ok = i / 32 % 2 == 0 ? m.try_insert(pin, block * 10, 10, static_cast<int>(block)).has_value()
                                              : m.try_remove(pin, block * 10).has_value();
              if (!ok) {
                wrong.fetch_add(1, std::memory_order_relaxed);
              }
            }
            if (t == 0) {
              done.store(true, std::memory_order_release);
            }
          });
      EXPECT_TRUE(writer);
      if (writer) {
        handles.push_back(std::move(*writer));
      }
    }
  });
  EXPECT_TRUE(ran);
  EXPECT_EQ(wrong.load(std::memory_order_relaxed), 0);
}

} // namespace
