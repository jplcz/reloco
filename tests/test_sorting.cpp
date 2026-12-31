// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// sorting.hpp, against std::stable_sort.

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/random.hpp>
#include <reloco/sorting.hpp>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <limits>
#include <vector>

namespace {

using reloco::span;

template <typename T> void sorts_numbers(std::uint64_t seed) {
  reloco::xoshiro256ss random(seed);
  reloco::radix_counts counts{};
  for (std::size_t n = 0; n < 300; ++n) {
    std::vector<T> all(n);
    const unsigned shift = static_cast<unsigned>(random.next() % 64);
    for (T &v : all) {
      v = static_cast<T>(random.next() >> shift);
    }
    if (n > 2) {
      all.at(1) = std::numeric_limits<T>::min();
      all.at(2) = std::numeric_limits<T>::max();
    }
    std::vector<T> expected = all;
    std::sort(expected.begin(), expected.end());
    std::vector<T> scratch(n);
    reloco::radix_sort(span<T>(all), span<T>(scratch), counts);
    ASSERT_EQ(all, expected);
  }
}

TEST(Sorting, Numbers) {
  sorts_numbers<std::uint8_t>(1);
  sorts_numbers<std::int8_t>(2);
  sorts_numbers<std::uint16_t>(3);
  sorts_numbers<std::int32_t>(4);
  sorts_numbers<std::uint64_t>(5);
  sorts_numbers<std::int64_t>(6);
}

enum class level : std::int16_t { low = -300, middle = 0, high = 700 };
struct entry {
  level key{level::low};
  int number{0};
  bool operator==(const entry &o) const { return key == o.key && number == o.number; }
};
struct by_key {
  bool operator()(const entry &a, const entry &b) const noexcept { return a.key < b.key; }
};
level any_level(reloco::xoshiro256ss &random) {
  const std::uint64_t r = random.next() % 3;
  return r == 0 ? level::low : r == 1 ? level::middle : level::high;
}

TEST(Sorting, EqualKeysKeepTheirOrder) {
  reloco::xoshiro256ss random(7);
  std::vector<entry> all(500);
  for (int i = 0; i < 500; ++i) {
    all.at(static_cast<std::size_t>(i)) = {any_level(random), i};
  }
  std::vector<entry> expected = all;
  std::stable_sort(expected.begin(), expected.end(), by_key());
  std::vector<entry> scratch(500);
  reloco::radix_counts counts{};
  reloco::radix_sort_by_key(span<entry>(all), span<entry>(scratch), counts,
                            [](const entry &e) noexcept { return e.key; });
  EXPECT_EQ(all, expected);
}

TEST(Sorting, ManyRunsBecomeOne) {
  reloco::xoshiro256ss random(8);
  for (int i = 0; i < 2000; ++i) {
    const std::size_t count = random.next() % 12;
    std::vector<std::vector<entry>> runs(count);
    std::vector<entry> expected;
    int number = 0;
    for (std::vector<entry> &run : runs) {
      const std::size_t size = random.next() % 8;
      for (std::size_t k = 0; k < size; ++k) {
        run.push_back({any_level(random), number++});
      }
      std::stable_sort(run.begin(), run.end(), by_key());
      for (const entry &e : run) {
        expected.push_back(e);
      }
    }
    std::stable_sort(expected.begin(), expected.end(), by_key());
    // Only a few of each at first.
    std::vector<span<const entry>> parts;
    std::vector<std::size_t> given;
    const std::size_t step = 1 + random.next() % 4;
    for (const std::vector<entry> &run : runs) {
      parts.push_back(span<const entry>(run).first(std::min(step, run.size())));
      given.push_back(std::min(step, run.size()));
    }
    std::vector<std::uint32_t> memory(count);
    std::vector<entry> merged;
    reloco::run_merger<entry, by_key> all(parts, memory);
    while (const auto e = all.peek()) {
      merged.push_back(*e);
      all.pop();
      if (all.has_run_dry()) {
        const std::size_t from = all.last_run();
        const std::size_t done = given.at(from);
        const std::size_t more = std::min(step, runs.at(from).size() - done);
        all.refill(span<const entry>(runs.at(from)).subspan(done, more));
        given.at(from) = done + more;
      }
    }
    EXPECT_FALSE(all.peek());
    ASSERT_EQ(merged, expected);
  }
}

TEST(Sorting, TheBestFew) {
  reloco::xoshiro256ss random(9);
  for (int i = 0; i < 3000; ++i) {
    const std::size_t n = random.next() % 60;
    const std::size_t few = random.next() % 12;
    std::vector<int> all(n);
    for (int &v : all) {
      v = static_cast<int>(random.next() % 50);
    }
    std::vector<int> room(few);
    std::vector<int> other(few);
    reloco::top_n<int> best{span<int>(room)};
    reloco::top_n<int, std::greater<int>> worst{span<int>(other)};
    for (const int v : all) {
      const auto limit = best.limit();
      const bool expected = few != 0 && (!limit || *limit < v);
      ASSERT_EQ(best.add(v), expected);
      worst.add(v);
    }
    std::sort(all.begin(), all.end());
    const auto sorted = best.sorted();
    const auto least = worst.sorted();
    ASSERT_EQ(sorted.size(), std::min(n, few));
    ASSERT_EQ(least.size(), sorted.size());
    for (std::size_t k = 0; k < sorted.size(); ++k) {
      ASSERT_EQ(sorted[k], all.at(n - 1 - k));
      ASSERT_EQ(least[k], all.at(k));
    }
  }
}

} // namespace
