// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// nearest.hpp: the distances, how much of what a look at all vectors finds the index finds too, equal vectors, removed
// ones, an index that is opened again, and damaged ones.

#include <reloco/nearest.hpp>
#include <reloco/random.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <vector>

namespace {

using reloco::array;
using reloco::error;
using reloco::nearest_bits;
using reloco::nearest_cosine;
using reloco::nearest_found;
using reloco::nearest_index;
using reloco::nearest_squared;
using reloco::nearest_view;
using reloco::span;

template <typename T> span<const T> view(const std::vector<T> &v RELOCO_LIFETIMEBOUND) noexcept {
  return span<const T>(v);
}
template <typename T> span<T> room(std::vector<T> &v RELOCO_LIFETIMEBOUND) noexcept { return span<T>(v); }

template <typename Metric>
std::uint32_t distance(const std::vector<typename Metric::element> &a, const std::vector<typename Metric::element> &b) {
  return Metric::distance(view(a), Metric::length(view(a)), view(b), Metric::length(view(b)));
}

TEST(Nearest, Distances) {
  EXPECT_EQ(distance<nearest_squared>({1, -2, 3}, {4, 2, 3}), 25U);
  EXPECT_EQ(distance<nearest_squared>(std::vector<std::int8_t>(65535, -128), std::vector<std::int8_t>(65535, 127)),
            4261413375U);
  const std::uint32_t one = nearest_cosine::one;
  EXPECT_EQ(distance<nearest_cosine>({100, 0}, {0, 1}), one);
  EXPECT_LE(distance<nearest_cosine>({3, 4}, {30, 40}), 2000U); // rounded, at most 0.2 % of a right angle
  EXPECT_GE(distance<nearest_cosine>({3, 4}, {-30, -40}), 2U * one - 2000U);
  EXPECT_NEAR(distance<nearest_cosine>({100, 0}, {100, 100}), 307120.0, 200.0); // 1 - sqrt(1/2)
  EXPECT_EQ(distance<nearest_cosine>({0, 0}, {5, 5}), one);
  const std::vector<std::int8_t> longest(4096, -128);
  EXPECT_LE(distance<nearest_cosine>(longest, longest), 1U);
  EXPECT_GE(distance<nearest_cosine>(longest, std::vector<std::int8_t>(4096, 127)), 2U * one - 1U);
  EXPECT_EQ(distance<nearest_bits>({0xFF, 0, 1, 1, 1, 1, 1, 1, 0x80, 3}, {0, 0, 1, 1, 1, 1, 1, 0, 0, 1}), 11U);
}

TEST(Nearest, SmallerNumbers) {
  const array<std::int32_t, 5> large{1000, -500, 0, 4, 3};
  array<std::int8_t, 5> small{};
  reloco::to_int8(large, small);
  EXPECT_EQ(small, (array<std::int8_t, 5>{127, -64, 0, 1, 0}));
  const array<std::int32_t, 2> ends{INT32_MIN, INT32_MAX};
  array<std::int8_t, 2> two{};
  reloco::to_int8(ends, two);
  EXPECT_EQ(two, (array<std::int8_t, 2>{-127, 127}));
  const array<std::int32_t, 2> zeros{};
  reloco::to_int8(zeros, two);
  EXPECT_EQ(two, (array<std::int8_t, 2>{}));
}

TEST(Nearest, LooksAtAll) {
  const std::vector<std::int8_t> all{0, 0, 5, 5, 1, 1, 0, 0, 9, 9, 7}; // the last one is no whole vector
  const array<std::int8_t, 2> q{0, 1};
  array<nearest_found, 3> out{};
  EXPECT_EQ(reloco::nearest_scan<nearest_squared>(view(all), q, out), 3U);
  EXPECT_EQ(out, (array<nearest_found, 3>{{{0, 1}, {2, 1}, {3, 1}}}));
  array<nearest_found, 9> more{};
  EXPECT_EQ(reloco::nearest_scan<nearest_squared>(view(all), q, more), 5U);
  EXPECT_EQ(more[4], (nearest_found{4, 145}));
  EXPECT_EQ(reloco::nearest_scan<nearest_squared>(view(all), q, {}), 0U);
}

/** @brief Vectors around @p centers, a few numbers off. */
template <typename T>
std::vector<T> groups(std::size_t count, std::size_t numbers, std::uint32_t centers, std::uint64_t seed) {
  std::vector<T> out;
  reloco::xoshiro256ss r(seed);
  for (std::size_t n = 0; n < count; ++n) {
    reloco::xoshiro256ss center(r.next() % centers);
    for (std::size_t i = 0; i < numbers; ++i) {
      const std::uint64_t v = center.next();
      const std::uint64_t off = r.next();
      if constexpr (std::is_signed_v<T>) {
        out.push_back(static_cast<T>(static_cast<int>(v % 200U) - 100 + static_cast<int>(off % 41U) - 20));
      } else {
        out.push_back(static_cast<T>(v ^ (off & off >> 8U & off >> 16U))); // one bit of eight
      }
    }
  }
  return out;
}

/** @brief An index with its arrays. */
template <typename Metric> struct RELOCO_OWNER made {
  using element = typename Metric::element;
  std::vector<element> source;
  std::vector<element> vectors;
  std::vector<std::uint32_t> words{};
  std::vector<std::uint64_t> work{};
  std::uint32_t numbers;

  made(std::vector<element> from, std::uint32_t with, std::uint32_t links = 16)
      : source(std::move(from)), vectors(source.size()), numbers(with) {
    const auto count = static_cast<std::uint32_t>(source.size() / with);
    words.resize(nearest_index<Metric>::words_for(count, links).value_or(0));
    auto index = nearest_index<Metric>::try_create(with, room(vectors), room(words), links);
    EXPECT_TRUE(index);
    EXPECT_EQ(index->capacity(), count);
    work.resize(index->build_work(200));
    for (std::uint32_t n = 0; n < count; ++n) {
      const auto number = index->add(view(source).subspan(std::size_t{n} * with, with), room(work));
      EXPECT_TRUE(number && *number == n);
    }
    const auto full = index->add(view(source).first(with), room(work));
    EXPECT_EQ(full.error(), error::capacity_exceeded);
  }
  /** @brief Of 1000 that are nearest to something, how many are found. */
  std::size_t finds(const std::vector<element> &questions, std::size_t effort) {
    const auto index = nearest_view<Metric>::open(view(vectors), view(words));
    EXPECT_TRUE(index);
    std::size_t found = 0;
    std::size_t wanted = 0;
    for (std::size_t at = 0; at + numbers <= questions.size(); at += numbers) {
      const auto q = view(questions).subspan(at, numbers);
      array<nearest_found, 10> right{};
      array<nearest_found, 10> got{};
      const std::size_t n = reloco::nearest_scan<Metric>(view(vectors), q, right);
      const auto m = index->search(q, got, effort, room(work));
      EXPECT_TRUE(m && *m <= n);
      for (std::size_t i = 0; i < m.value_or(0); ++i) {
        EXPECT_TRUE(i == 0 || got[i - 1U].distance <= got[i].distance);
        const auto v = index->vector(got[i].number);
        EXPECT_EQ(got[i].distance, Metric::distance(q, Metric::length(q), v, Metric::length(v)));
        for (std::size_t j = 0; j < i; ++j) {
          EXPECT_NE(got[i].number, got[j].number);
        }
        found += got[i].distance <= right[n - 1U].distance ? 1U : 0U;
      }
      wanted += n;
    }
    return found * 1000U / wanted;
  }
};

TEST(Nearest, FindsNearlyAll) {
  made<nearest_squared> squares(groups<std::int8_t>(3000, 16, 40, 1), 16);
  EXPECT_GE(squares.finds(groups<std::int8_t>(100, 16, 40, 2), 50), 980U);
  made<nearest_cosine> angles(groups<std::int8_t>(3000, 48, 40, 3), 48);
  EXPECT_GE(angles.finds(groups<std::int8_t>(100, 48, 40, 4), 50), 980U);
  made<nearest_bits> bits(groups<std::uint8_t>(3000, 20, 40, 5), 20);
  EXPECT_GE(bits.finds(groups<std::uint8_t>(100, 20, 40, 6), 50), 980U);
  made<nearest_squared> wide(groups<std::int8_t>(2000, 8, 1'000'000, 7), 8); // no groups
  EXPECT_GE(wide.finds(groups<std::int8_t>(100, 8, 1'000'000, 8), 100), 980U);
  made<nearest_squared> few(groups<std::int8_t>(7, 3, 3, 9), 3, 2); // all of them
  EXPECT_EQ(few.finds(groups<std::int8_t>(20, 3, 3, 10), 10), 1000U);
}

TEST(Nearest, FindsEqualOnes) { // 8 different vectors, each 250 times
  std::vector<std::int8_t> all;
  reloco::xoshiro256ss r(11);
  for (unsigned n = 0; n < 2000; ++n) {
    const std::uint64_t which = r.next();
    for (unsigned i = 0; i < 3; ++i) {
      all.push_back((which >> i & 1U) != 0 ? std::int8_t{10} : std::int8_t{-10});
    }
  }
  made<nearest_squared> index(all, 3, 4);
  EXPECT_EQ(index.finds({10, 10, 10, -10, -10, -10, 10, -10, 9, 0, 0, 0}, 20), 1000U);
}

TEST(Nearest, RemovedOnesAreNotFound) {
  made<nearest_squared> m(groups<std::int8_t>(500, 4, 10, 12), 4);
  auto index = nearest_index<nearest_squared>::open(room(m.vectors), room(m.words));
  ASSERT_TRUE(index);
  array<nearest_found, 20> before{};
  const auto q = view(m.source).first(4);
  ASSERT_EQ(index->view().search(q, before, 100, room(m.work)), 20U);
  for (std::size_t i = 0; i < before.size(); i += 2) {
    index->remove(before[i].number);
    EXPECT_TRUE(index->view().is_removed(before[i].number));
  }
  array<nearest_found, 20> after{};
  ASSERT_EQ(index->view().search(q, after, 100, room(m.work)), 20U);
  for (std::size_t i = 0; i < 10; ++i) {
    EXPECT_EQ(after[i], before[2 * i + 1]);
  }
  EXPECT_TRUE(nearest_view<nearest_squared>::open(view(m.vectors), view(m.words)));
}

TEST(Nearest, GoesOnLater) {
  const auto source = groups<std::int8_t>(400, 6, 10, 13);
  const auto add = [&source](nearest_index<nearest_squared> &index, std::uint32_t from, std::uint32_t to,
                             std::vector<std::uint64_t> &work) {
    for (std::uint32_t n = from; n < to; ++n) {
      EXPECT_EQ(index.add(view(source).subspan(std::size_t{n} * 6U, 6), room(work)), n);
    }
  };
  made<nearest_squared> whole(source, 6);
  std::vector<std::int8_t> vectors(source.size());
  std::vector<std::uint32_t> words(whole.words.size());
  std::vector<std::uint64_t> work(whole.work.size());
  {
    auto index = nearest_index<nearest_squared>::try_create(6, room(vectors), room(words));
    ASSERT_TRUE(index);
    add(*index, 0, 150, work);
  }
  {
    auto index = nearest_index<nearest_squared>::open(room(vectors), room(words));
    ASSERT_TRUE(index);
    EXPECT_EQ(index->size(), 150U);
    add(*index, 150, 400, work);
  }
  // Word for word as if it was made at once, but for room that was never used.
  array<nearest_found, 10> a{};
  array<nearest_found, 10> b{};
  const auto one = nearest_view<nearest_squared>::open(view(whole.vectors), view(whole.words));
  const auto two = nearest_view<nearest_squared>::open(view(vectors), view(words));
  ASSERT_TRUE(one && two);
  for (std::size_t n = 0; n < 50; ++n) {
    const auto q = view(source).subspan(n * 6U, 6);
    EXPECT_EQ(one->search(q, a, 10, room(work)), two->search(q, b, 10, room(work)));
    EXPECT_EQ(a, b);
  }
}

TEST(Nearest, Refuses) {
  using index = nearest_index<nearest_squared>;
  std::vector<std::int8_t> vectors(40);
  std::vector<std::uint32_t> words(index::words_for(10, 4).value_or(0));
  EXPECT_EQ(index::words_for(10, 1).error(), error::out_of_range);
  EXPECT_EQ(index::words_for(10, 65).error(), error::out_of_range);
  EXPECT_EQ(index::words_for(0x8000'0000U).error(), error::out_of_range);
  EXPECT_EQ(index::try_create(0, room(vectors), room(words)).error(), error::invalid_argument);
  EXPECT_EQ(index::try_create(65536, room(vectors), room(words)).error(), error::invalid_argument);
  EXPECT_EQ(index::try_create(4, room(vectors), room(words), 1).error(), error::invalid_argument);
  EXPECT_EQ(index::try_create(41, room(vectors), room(words)).error(), error::no_space);
  EXPECT_EQ(index::try_create(4, room(vectors), room(words).first(20)).error(), error::no_space);
  auto i = index::try_create(4, room(vectors), room(words), 4);
  ASSERT_TRUE(i);
  EXPECT_EQ(i->capacity(), 10U);
  std::vector<std::uint64_t> work(i->build_work(10));
  const array<std::int8_t, 5> v{1, 2, 3, 4, 5};
  array<nearest_found, 2> out{};
  EXPECT_EQ(i->view().search(v.as_span().first(4), out, 5, room(work)), 0U); // empty
  EXPECT_EQ(i->add(v, room(work), 10).error(), error::invalid_argument);
  EXPECT_EQ(i->add(v.as_span().first(4), room(work), 11).error(), error::no_space);
  EXPECT_EQ(i->add(v.as_span().first(4), room(work), 0).error(), error::no_space);
  EXPECT_EQ(i->add(v.as_span().first(4), room(work), 10), 0U);
  EXPECT_EQ(i->view().search(v, out, 5, room(work)).error(), error::invalid_argument);
  EXPECT_EQ(i->view().search(v.as_span().first(4), out, 5, room(work).first(5)).error(), error::no_space);
  EXPECT_EQ(i->view().search(v.as_span().first(4), out, 1, room(work)), 1U);
  EXPECT_EQ(out[0], (nearest_found{0, 0}));
}

TEST(Nearest, DamagedOnesDoNoHarm) {
  const made<nearest_squared> good(groups<std::int8_t>(60, 4, 5, 14), 4, 4);
  using view_type = nearest_view<nearest_squared>;
  EXPECT_EQ(view_type::open(view(good.vectors), view(good.words).first(5)).error(), error::no_space);
  EXPECT_EQ(view_type::open(view(good.vectors), view(good.words).first(good.words.size() - 1U)).error(),
            error::no_space);
  EXPECT_EQ(view_type::open(view(good.vectors).first(239), view(good.words)).error(), error::no_space);
  EXPECT_EQ(nearest_view<nearest_cosine>::open(view(good.vectors), view(good.words)).error(), error::bad_message);
  std::size_t refused = 0;
  std::vector<std::uint64_t> work(good.work.size());
  for (std::size_t at = 0; at < good.words.size(); ++at) {
    for (const std::uint32_t change : {1U, 0x100U, 0x8000'0000U, 0xFFFF'FFFFU}) {
      std::vector<std::uint32_t> words = good.words;
      words.at(at) ^= change;
      const auto index = view_type::open(view(good.vectors), view(words));
      if (!index) {
        ++refused;
        continue;
      }
      array<nearest_found, 5> out{};
      if (index->numbers() == 4 && index->search_work(20) <= work.size()) {
        EXPECT_TRUE(index->search(view(good.source).first(4), out, 20, room(work)));
      }
    }
  }
  EXPECT_GT(refused, good.words.size());
}

} // namespace
