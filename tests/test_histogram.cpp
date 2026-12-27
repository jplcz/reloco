// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "scoped_threads.hpp"

#include <gtest/gtest.h>
#include <reloco/histogram.hpp>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <memory>
#include <random>
#include <thread>
#include <vector>

namespace {

using reloco::duration;
using reloco::histogram;

constexpr std::uint64_t most = std::numeric_limits<std::uint64_t>::max();

TEST(HistogramTest, SmallValuesAreExact) {
  const histogram<5, 16, std::uint32_t> h;
  EXPECT_FALSE(h.quantile(1, 2).has_value());
  for (std::uint64_t v = 0; v < 64; ++v) {
    h.record(v);
  }
  EXPECT_EQ(h.count(), 64U);
  EXPECT_EQ(*h.quantile(0, 1), 0U);
  EXPECT_EQ(*h.quantile(1, 2), 31U);
  EXPECT_EQ(*h.quantile(1, 1), 63U);
  int buckets = 0;
  h.for_each_bucket([&](histogram<5, 16, std::uint32_t>::bucket b) noexcept {
    EXPECT_EQ(b.low, b.high);
    EXPECT_EQ(b.count, 1U);
    ++buckets;
  });
  EXPECT_EQ(buckets, 64);
}

// The buckets cover every value once, in order, and are as narrow as promised.
TEST(HistogramTest, BucketsHaveNoGaps) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    const auto h = std::make_unique<histogram<3>>();
    std::vector<std::uint64_t> edges{0, 1, 2, 3, 4, 5, 6, 7, most};
    for (unsigned b = 1; b < 64; ++b) {
      for (std::uint64_t i = 0; i < 8; ++i) {
        const std::uint64_t base = std::uint64_t{1} << b;
        edges.push_back(b < 3 ? base : base + i * (base >> 3U));
        edges.push_back(edges.back() - 1);
      }
    }
    for (const std::uint64_t v : edges) {
      h->record(v);
    }
    std::uint64_t next = 0;
    std::uint64_t last = 0;
    h->for_each_bucket([&](histogram<3>::bucket b) noexcept {
      EXPECT_EQ(b.low, next);
      EXPECT_LE(b.high - b.low, b.low / 8);
      next = b.high + 1;
      last = b.high;
    });
    EXPECT_EQ(last, most);
  }
}

TEST(HistogramTest, QuantilesAreCloseAndNeverLow) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    const auto h = std::make_unique<histogram<>>();
    std::mt19937_64 random(7);
    std::vector<std::uint64_t> values(10000);
    for (auto &v : values) {
      v = random() >> (random() % 64);
      h->record(v);
    }
    std::sort(values.begin(), values.end());
    for (const std::uint32_t q : {0U, 1U, 250U, 500U, 900U, 990U, 999U, 1000U}) {
      const std::size_t rank = q == 0 ? 0 : (values.size() * q + 999) / 1000 - 1;
      const std::uint64_t exact = values[rank];
      const std::uint64_t got = *h->quantile(q, 1000);
      EXPECT_GE(got, exact) << q;
      EXPECT_LE(got - exact, exact / 32) << q;
    }
  }
}

TEST(HistogramTest, LargeValuesAndTimes) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    const histogram<4, 12, std::uint32_t> h;
    static_assert(histogram<4, 12>::bucket_count == 9U * 16U && histogram<>::bucket_count == 1920U);
    h.record(5000);
    EXPECT_EQ(*h.quantile(1, 1), 4095U);
    const auto t = std::make_unique<histogram<>>();
    t->record(duration::from_micros(1));
    EXPECT_LE(*t->quantile(1, 1) - 1000U, 1000U / 32U);
    t->record(duration::max());
    EXPECT_EQ(*t->quantile(1, 1), most);
  }
}

TEST(HistogramTest, MergeDrainClear) {
  const histogram<2, 8> a;
  const histogram<2, 8> b;
  a.record(1, 3);
  b.record(200, 2);
  a.merge(b);
  EXPECT_EQ(a.count(), 5U);
  EXPECT_EQ(b.count(), 2U);
  a.drain_into(b);
  EXPECT_EQ(a.count(), 0U);
  EXPECT_EQ(b.count(), 7U);
  b.clear();
  EXPECT_EQ(b.count(), 0U);
}

TEST(HistogramTest, ThreadsLoseNothing) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    const auto h = std::make_unique<histogram<>>();
    const auto total = std::make_unique<histogram<>>();
    with_threads([&](scoped_threads &threads) {
      for (std::uint64_t t = 0; t < 4; ++t) {
        threads.spawn([&h, t]() noexcept {
          for (std::uint64_t i = 0; i < 20000; ++i) {
            h->record(i * (t + 1));
          }
        });
      }
      for (int i = 0; i < 20; ++i) {
        h->drain_into(*total);
      }
    });
    h->drain_into(*total);
    EXPECT_EQ(total->count(), 80000U);
  }
}

} // namespace
