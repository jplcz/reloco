// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// s3_fifo_cache.hpp, against the queues of the paper with the ghosts as a list, and against lru_cache.

#include <gtest/gtest.h>

#include <reloco/lru_cache.hpp>
#include <reloco/random.hpp>
#include <reloco/s3_fifo_cache.hpp>
#include <reloco/string.hpp>

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <utility>

namespace {

using reloco::error;
using cache = reloco::s3_fifo_cache<std::uint32_t, std::uint64_t>;

struct model {
  struct entry {
    std::uint32_t key;
    int uses;
  };
  model(std::size_t n, reloco::detail::cache_ghosts g) : capacity(n), ghosts(std::move(g)) {}
  std::size_t capacity;
  reloco::detail::cache_ghosts ghosts; // the same as in the cache: which ones share a place is up to the hash
  std::deque<entry> small{};
  std::deque<entry> main{};
  std::map<std::uint32_t, std::uint64_t> values{};

  static std::uint64_t hash_of(std::uint32_t key) {
    return reloco::hash_one(std::uint64_t{std::hash<std::uint32_t>()(key)});
  }
  void put(std::uint32_t key, std::uint64_t value) {
    if (values.count(key) != 0) {
      use(key);
    } else {
      const bool returns = ghosts.take(hash_of(key));
      if (values.size() == capacity) {
        make_room();
      }
      (returns ? main : small).push_back({key, 0});
    }
    values[key] = value;
  }
  static void use_in(std::deque<entry> &q, std::uint32_t key) {
    for (entry &e : q) {
      e.uses = e.key == key && e.uses < 3 ? e.uses + 1 : e.uses;
    }
  }
  void use(std::uint32_t key) {
    use_in(small, key);
    use_in(main, key);
  }
  static void remove_from(std::deque<entry> &q, std::uint32_t key) {
    std::deque<entry> rest;
    for (const entry &e : q) {
      if (e.key != key) {
        rest.push_back(e);
      }
    }
    q = rest;
  }
  void remove(std::uint32_t key) {
    values.erase(key);
    remove_from(small, key);
    remove_from(main, key);
  }
  void make_room() {
    for (;;) {
      const bool from_small = main.empty() || small.size() > capacity / 10;
      std::deque<entry> &q = from_small ? small : main;
      entry e = q.at(0);
      RELOCO_UNSAFE("at(0) has just found an entry") { q.pop_front(); }
      if (e.uses <= (from_small ? 1 : 0)) {
        if (from_small) {
          ghosts.add(hash_of(e.key));
        }
        values.erase(e.key);
        return;
      }
      e.uses = from_small ? 0 : e.uses - 1;
      main.push_back(e);
    }
  }
};

TEST(S3FifoCache, AsThePaperSays) {
  reloco::xoshiro256ss random(1);
  for (std::size_t capacity = 1; capacity < 40; capacity += 3) {
    auto made = cache::try_create(capacity);
    ASSERT_TRUE(made);
    cache &c = *made;
    auto ghosts = reloco::detail::cache_ghosts::try_create(capacity - capacity / 10, reloco::default_allocator());
    ASSERT_TRUE(ghosts);
    model m(capacity, std::move(*ghosts));
    for (int i = 0; i < 4000; ++i) {
      const std::uint64_t r = random.next();
      const auto key = static_cast<std::uint32_t>(r % (r % 3 != 0 ? capacity * 3 : capacity));
      const std::uint64_t what = random.next() % 10;
      if (what == 0) {
        const auto removed = c.try_remove(key);
        ASSERT_EQ(removed.has_value(), m.values.count(key) != 0);
        m.remove(key);
      } else if (what < 6) {
        const auto hit = c.try_get(key);
        ASSERT_EQ(hit.has_value(), m.values.count(key) != 0);
        if (hit) {
          ASSERT_EQ(*hit, m.values.at(key));
          m.use(key);
        }
      } else {
        const std::uint64_t value = random.next();
        ASSERT_TRUE(c.try_put(key, value));
        m.put(key, value);
      }
      ASSERT_EQ(c.size(), m.values.size());
      if (i % 16 == 0) {
        for (const auto &[k, v] : m.values) {
          const auto there = c.try_peek(k);
          ASSERT_TRUE(there);
          ASSERT_EQ(*there, v);
        }
      }
    }
  }
}

TEST(S3FifoCache, AlwaysTheLastValue) {
  reloco::xoshiro256ss random(2);
  for (const std::size_t capacity : {1U, 2U, 9U, 10U, 100U}) {
    auto made = cache::try_create(capacity);
    ASSERT_TRUE(made);
    cache &c = *made;
    std::map<std::uint32_t, std::uint64_t> last;
    std::size_t hits = 0;
    for (int i = 0; i < 20000; ++i) {
      const auto key = static_cast<std::uint32_t>(random.next() % (capacity * 3));
      if (const auto hit = c.try_get(key)) {
        ASSERT_EQ(*hit, last.at(key));
        ++hits;
      } else if (random.next() % 8 == 0) {
        ASSERT_EQ(c.try_remove(key).error(), error::not_found);
      }
      if (random.next() % 4 == 0) {
        const std::uint64_t value = random.next();
        ASSERT_TRUE(c.try_put(key, value));
        last[key] = value;
        const auto now = c.try_peek(key);
        ASSERT_TRUE(now);
        ASSERT_EQ(*now, value);
      } else if (random.next() % 16 == 0) {
        const bool there = c.contains(key);
        const auto removed = c.try_remove(key);
        ASSERT_EQ(removed.has_value(), there);
        ASSERT_FALSE(c.contains(key));
      }
      ASSERT_LE(c.size(), capacity);
    }
    EXPECT_GT(hits, 1000U);
    std::size_t entries = 0;
    c.for_each([&entries, &last](std::uint32_t key, std::uint64_t value) noexcept {
      entries += last[key] == value ? 1U : 0U;
    });
    EXPECT_EQ(entries, c.size());
    c.clear();
    EXPECT_TRUE(c.empty());
    ASSERT_TRUE(c.try_put(1, 2));
    EXPECT_EQ(c.size(), 1U);
  }
  EXPECT_EQ(cache::try_create(0).error(), error::invalid_argument);
}

template <typename Cache> std::size_t hits_of(Cache &c, bool with_scans) {
  reloco::xoshiro256ss random(3);
  std::size_t hits = 0;
  std::uint32_t scan = 1'000'000;
  for (int i = 0; i < 60000; ++i) {
    // Small numbers much more often than large ones; and now and then a lot that is never seen again.
    std::uint32_t key = static_cast<std::uint32_t>(random.next() % (1 + random.next() % 1000));
    key = with_scans && i % 3000 >= 2000 ? scan++ : key;
    if (c.try_get(key)) {
      ++hits;
    } else {
      EXPECT_TRUE(c.try_put(key, 1));
    }
  }
  return hits;
}

TEST(S3FifoCache, KeepsMoreThanLru) {
  for (const bool with_scans : {false, true}) {
    auto a = cache::try_create(200);
    auto b = reloco::lru_cache<std::uint32_t, std::uint64_t>::try_create(200);
    ASSERT_TRUE(a && b);
    const std::size_t ours = hits_of(*a, with_scans);
    const std::size_t lru = hits_of(*b, with_scans);
    EXPECT_GT(ours, lru + lru / 50);
  }
}

TEST(S3FifoCache, OwnsWhatIsInIt) {
  auto c = reloco::s3_fifo_cache<int, std::shared_ptr<int>>::try_create(3);
  ASSERT_TRUE(c);
  const auto value = std::make_shared<int>(5);
  for (int i = 0; i < 10; ++i) {
    ASSERT_TRUE(c->try_put(i, value));
  }
  EXPECT_EQ(value.use_count(), 4);
  c->clear();
  EXPECT_EQ(value.use_count(), 1);
}

} // namespace
