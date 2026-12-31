// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/property.hpp>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <set>
#include <vector>

namespace {

namespace property = reloco::property;
using property::outcome;
using property::source;
using memory = reloco::array<std::uint64_t, 1024>;

TEST(Property, HoldsInAllRuns) {
  memory choices{};
  int runs = 0;
  const auto r = property::check(choices, [&](source &any) noexcept {
    ++runs;
    const int a = any.in(-1000, 1000);
    const int b = any.in(-1000, 1000);
    return a + b - b == a;
  });
  EXPECT_TRUE(r);
  EXPECT_EQ(r.runs, 256U);
  EXPECT_EQ(runs, 256);
}

TEST(Property, FindsTheSmallestNumber) {
  memory choices{};
  int shown = 0;
  const auto r = property::check(choices, [&](source &any) noexcept {
    const auto v = any.any<std::uint32_t>();
    if (any.last()) {
      EXPECT_EQ(v, 1000U);
      ++shown;
    }
    return v < 1000;
  });
  EXPECT_EQ(r.what, outcome::failed);
  EXPECT_EQ(shown, 1);
  ASSERT_EQ(r.choices.size(), 1U);
  EXPECT_EQ(r.choices[0], 1000U);
}

TEST(Property, NegativeNumbersGetNearerToZero) {
  memory choices{};
  int last = 0;
  const auto r = property::check(choices, [&](source &any) noexcept {
    last = any.in(-100'000, 50);
    return last > -77;
  });
  EXPECT_FALSE(r);
  EXPECT_EQ(last, -77);
}

/** The items of a list that `more` made. */
std::vector<int> list(source &any) {
  std::vector<int> v;
  while (any.more()) {
    v.push_back(any.in(0, 10'000));
  }
  return v;
}

TEST(Property, ListsGetShort) {
  memory choices{};
  std::vector<int> last;
  const auto r = property::check(choices, [&](source &any) noexcept { // wrong: a list has no two items that differ
    last = list(any);
    return std::set<int>(last.begin(), last.end()).size() < 2;
  });
  EXPECT_EQ(r.what, outcome::failed);
  EXPECT_EQ(last, (std::vector<int>{0, 1}));
}

TEST(Property, ListsWithASizeGetShortToo) {
  memory choices{};
  std::vector<int> last;
  const auto r = property::check(choices, [&](source &any) noexcept {
    last.assign(static_cast<std::size_t>(any.up_to(60)), 0);
    for (int &v : last) {
      v = any.in(0, 10'000);
    }
    return std::none_of(last.begin(), last.end(), [](int v) { return v >= 500; });
  });
  EXPECT_FALSE(r);
  EXPECT_EQ(last, std::vector<int>{500});
}

TEST(Property, TheSameSeedGivesTheSame) {
  const auto values = [](std::uint64_t seed) {
    memory choices{};
    std::vector<std::uint64_t> out;
    property::options o;
    o.seed = seed;
    o.runs = 20;
    EXPECT_TRUE(property::check(
        choices,
        [&out](source &any) noexcept {
          out.push_back(any.any<std::uint64_t>());
          return true;
        },
        o));
    return out;
  };
  EXPECT_EQ(values(5), values(5));
  EXPECT_NE(values(5), values(6));
}

TEST(Property, TheSeedOfAFailureBeginsWithIt) {
  const auto bad = [](source &any) noexcept { return any.up_to(1'000'000) % 10 != 7; };
  memory choices{};
  const auto r = property::check(choices, bad);
  ASSERT_FALSE(r);
  property::options o;
  o.seed = r.seed;
  memory again{};
  const auto second = property::check(again, bad, o);
  EXPECT_FALSE(second);
  EXPECT_EQ(second.runs, 1U);
  EXPECT_EQ(second.choices[0], 7U);
  EXPECT_FALSE(property::replay(r.choices, again, bad));
  EXPECT_TRUE(property::replay({}, again, bad)); // all 0
}

TEST(Property, ResultsAndRefusedInputs) {
  memory choices{};
  const auto r = property::check(choices, [](source &any) noexcept -> reloco::result<void> {
    const int v = any.in(1, 100);
    if (!any.assume(v % 2 == 0)) {
      return {};
    }
    if (v % 2 != 0) {
      return reloco::unexpected(reloco::error::invalid_argument);
    }
    return {};
  });
  EXPECT_TRUE(r);
  EXPECT_EQ(r.runs, 256U);
  EXPECT_GT(r.refused, 50U);
  EXPECT_EQ(property::check(choices, [](source &any) noexcept { return any.assume(false); }).what, outcome::gave_up);
}

TEST(Property, OutOfRoom) {
  reloco::array<std::uint64_t, 8> few{};
  const auto r = property::check(few, [](source &any) noexcept {
    for (int i = 0; i < 5; ++i) {
      (void)any.boolean();
    }
    return false;
  });
  EXPECT_EQ(r.what, outcome::gave_up);
  EXPECT_EQ(property::check({}, [](source &any) noexcept { return any.boolean(); }).what, outcome::gave_up);
}

TEST(Property, AnUnstableProperty) {
  memory choices{};
  int calls = 0;
  EXPECT_EQ(property::check(choices, [&](source &) noexcept { return ++calls != 3; }).what, outcome::unstable);
}

template <typename Int> void ranges_are_whole(Int low, Int high) {
  const auto last = static_cast<std::uint64_t>(static_cast<std::int64_t>(high) - low);
  std::set<Int> seen;
  for (std::uint64_t i = 0; i <= last; ++i) {
    reloco::array<std::uint64_t, 1> given{i};
    reloco::array<std::uint64_t, 2> room{};
    EXPECT_TRUE(property::replay(given, room, [&](source &any) noexcept {
      const Int v = any.in(low, high);
      EXPECT_GE(v, low);
      EXPECT_LE(v, high);
      seen.insert(v);
      return true;
    }));
  }
  EXPECT_EQ(seen.size() - 1U, last) << +low << ' ' << +high;
}
TEST(Property, EveryNumberOfARange) {
  for (int low = -6; low <= 6; ++low) {
    for (int high = low; high <= 6; ++high) {
      ranges_are_whole<int>(low, high);
    }
  }
  ranges_are_whole<signed char>(-128, 127);
  ranges_are_whole<unsigned char>(0, 255);
  ranges_are_whole<unsigned>(5, 9);
  memory choices{};
  bool least = false;
  bool most = false;
  using limits = std::numeric_limits<std::int64_t>;
  property::options o;
  o.runs = 2000;
  EXPECT_TRUE(property::check(
      choices,
      [&](source &any) noexcept {
        const auto v = any.any<std::int64_t>();
        least = least || v == limits::min();
        most = most || v == limits::max();
        return true;
      },
      o));
  EXPECT_TRUE(least);
  EXPECT_TRUE(most);
}

TEST(Property, PicksAndBytes) {
  memory choices{};
  const reloco::array<int, 3> primes{2, 3, 5};
  int last = 0;
  reloco::array<std::byte, 4> bytes{};
  const auto r = property::check(choices, [&](source &any) noexcept {
    last = any.pick(primes.as_span());
    any.fill(bytes);
    return last == 2 || bytes[2] == std::byte{0};
  });
  EXPECT_FALSE(r);
  EXPECT_EQ(last, 3);
  EXPECT_EQ(bytes[2], std::byte{1});
  EXPECT_EQ(bytes[0], std::byte{0});
}

TEST(Property, InputsOfAFuzzer) {
  memory choices{};
  const auto bad = [](source &any) noexcept { return any.up_to(0xFFFF) != 0x1234 || !any.more(); };
  const reloco::array<std::byte, 3> bytes{std::byte{0x12}, std::byte{0x34}, std::byte{1}};
  EXPECT_FALSE(property::check_bytes(bytes, choices, bad));
  EXPECT_TRUE(property::check_bytes(reloco::span<const std::byte>(bytes).first(2), choices, bad));
  EXPECT_TRUE(property::check_bytes({}, choices, bad));
}

} // namespace
