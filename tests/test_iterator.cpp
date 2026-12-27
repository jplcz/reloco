// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include "reloco/iterator.hpp"
#include "reloco/ordering.hpp"
#include "reloco/span.hpp"
#include "reloco/vector.hpp"
#include <gtest/gtest.h>

#include <array>
#include <string>
#include <type_traits>
#include <vector>

using namespace reloco;

TEST(IteratorTest, BasicRangeForOverBorrowedItems) {
  std::vector<int> v{1, 2, 3, 4, 5};
  int sum = 0;
  for (auto &x : reloco::iter(v)) {
    sum += x;
    x *= 10; // proves the range-for binding is a real, mutable reference
  }
  EXPECT_EQ(sum, 15);
  EXPECT_EQ(v, (std::vector<int>{10, 20, 30, 40, 50}));
}

TEST(IteratorTest, ConstRangeYieldsConstReferences) {
  const std::vector<int> v{1, 2, 3};
  int sum = 0;
  for (const auto &x : reloco::iter(v))
    sum += x;
  EXPECT_EQ(sum, 6);
}

TEST(IteratorTest, NextDrainsThenReturnsEmpty) {
  std::vector<int> v{1, 2};
  auto it = reloco::iter(v);
  auto a = it.next();
  ASSERT_TRUE(a.has_value());
  EXPECT_EQ(a->get(), 1);
  auto b = it.next();
  ASSERT_TRUE(b.has_value());
  EXPECT_EQ(b->get(), 2);
  EXPECT_FALSE(it.next().has_value());
  EXPECT_FALSE(it.next().has_value()); // stays empty (fused behavior)
}

TEST(IteratorTest, MapProducesOwnedValues) {
  std::vector<int> v{1, 2, 3};
  auto squared = reloco::iter(v).map([](int &x) { return x * x; });
  std::vector<int> out;
  for (auto x : squared)
    out.push_back(x);
  EXPECT_EQ(out, (std::vector<int>{1, 4, 9}));
}

TEST(IteratorTest, FilterKeepsOnlyMatching) {
  std::vector<int> v{1, 2, 3, 4, 5, 6};
  std::vector<int> out;
  for (auto &x : reloco::iter(v).filter([](int &x) { return x % 2 == 0; }))
    out.push_back(x);
  EXPECT_EQ(out, (std::vector<int>{2, 4, 6}));
}

TEST(IteratorTest, EnumeratePairsIndexAndItem) {
  RELOCO_UNSAFE("test code: indexes stay within the sizes the test set up") {
    std::vector<std::string> v{"a", "b", "c"};
    auto e = reloco::iter(v).enumerate();
    std::size_t expected_index = 0;
    while (auto item = e.next()) {
      EXPECT_EQ(item->first, expected_index);
      EXPECT_EQ(item->second.get(), v[expected_index]);
      ++expected_index;
    }
    EXPECT_EQ(expected_index, 3u);
  }
}

TEST(IteratorTest, TakeLimitsCount) {
  std::vector<int> v{1, 2, 3, 4, 5};
  EXPECT_EQ(reloco::iter(v).take(3).count(), 3u);
  EXPECT_EQ(reloco::iter(v).take(100).count(), 5u); // fewer items than requested
  EXPECT_EQ(reloco::iter(v).take(0).count(), 0u);
}

TEST(IteratorTest, SkipDiscardsPrefix) {
  std::vector<int> v{1, 2, 3, 4, 5};
  auto s = reloco::iter(v).skip(2);
  auto first = s.next();
  ASSERT_TRUE(first.has_value());
  EXPECT_EQ(first->get(), 3);
  EXPECT_EQ(reloco::iter(v).skip(100).count(), 0u); // skipping past the end is not an error
}

TEST(IteratorTest, ZipStopsAtShorterSide) {
  RELOCO_UNSAFE("test code: indexes stay within the sizes the test set up") {
    std::vector<int> nums{1, 2, 3, 4};
    std::vector<std::string> names{"a", "b"};
    std::vector<std::pair<int, std::string>> out;
    for (auto pair : reloco::iter(nums).zip(reloco::iter(names)))
      out.emplace_back(pair.first.get(), pair.second.get());
    EXPECT_EQ(out.size(), 2u);
    EXPECT_EQ(out[0], (std::pair<int, std::string>{1, "a"}));
    EXPECT_EQ(out[1], (std::pair<int, std::string>{2, "b"}));
  }
}

TEST(IteratorTest, ChainConcatenatesBothSides) {
  std::vector<int> a{1, 2};
  std::vector<int> b{3, 4, 5};
  std::vector<int> out;
  for (auto &x : reloco::iter(a).chain(reloco::iter(b)))
    out.push_back(x);
  EXPECT_EQ(out, (std::vector<int>{1, 2, 3, 4, 5}));
}

TEST(IteratorTest, FuseKeepsReturningEmptyAfterExhaustion) {
  std::vector<int> v{1};
  auto f = reloco::iter(v).fuse();
  EXPECT_TRUE(f.next().has_value());
  EXPECT_FALSE(f.next().has_value());
  EXPECT_FALSE(f.next().has_value());
}

TEST(IteratorTest, ForEachVisitsEveryItem) {
  std::vector<int> v{1, 2, 3};
  int sum = 0;
  reloco::iter(v).for_each([&](int &x) { sum += x; });
  EXPECT_EQ(sum, 6);
}

TEST(IteratorTest, FoldAccumulates) {
  std::vector<int> v{1, 2, 3, 4};
  auto sum = reloco::iter(v).fold(0, [](int acc, int &x) { return acc + x; });
  EXPECT_EQ(sum, 10);
}

TEST(IteratorTest, CountReturnsRemainingItemCount) {
  std::vector<int> v{1, 2, 3};
  EXPECT_EQ(reloco::iter(v).count(), 3u);
}

TEST(IteratorTest, NthSkipsAndReturns) {
  std::vector<int> v{10, 20, 30, 40};
  auto item = reloco::iter(v).nth(2);
  ASSERT_TRUE(item.has_value());
  EXPECT_EQ(item->get(), 30);
  EXPECT_FALSE(reloco::iter(v).nth(100).has_value());
}

TEST(IteratorTest, AllAndAny) {
  std::vector<int> v{2, 4, 6};
  EXPECT_TRUE(reloco::iter(v).all([](int &x) { return x % 2 == 0; }));
  EXPECT_FALSE(reloco::iter(v).any([](int &x) { return x % 2 != 0; }));
  std::vector<int> empty;
  EXPECT_TRUE(reloco::iter(empty).all([](int &) { return false; })); // vacuously true
  EXPECT_FALSE(reloco::iter(empty).any([](int &) { return true; }));
}

TEST(IteratorTest, FindReturnsFirstMatch) {
  std::vector<int> v{1, 2, 3, 4, 5};
  auto found = reloco::iter(v).find([](int &x) { return x > 3; });
  ASSERT_TRUE(found.has_value());
  EXPECT_EQ(found->get(), 4);
  EXPECT_FALSE(reloco::iter(v).find([](int &x) { return x > 100; }).has_value());
}

TEST(IteratorTest, ChainedAdaptorsComposeInOneRangeFor) {
  std::vector<int> v{1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
  std::size_t total = 0;
  for (auto pair :
       reloco::iter(v).filter([](int &x) { return x % 2 == 0; }).map([](int &x) { return x * x; }).take(2).enumerate())
    total += pair.first + static_cast<std::size_t>(pair.second);
  // even -> {2,4,6,8,10}; squared -> {4,16,36,64,100}; take(2) -> {4,16};
  // enumerate -> (0,4),(1,16); total = 0+4+1+16 = 21.
  EXPECT_EQ(total, 21u);
}

TEST(IteratorTest, RangeForOverTemporaryAdaptorChainWorks) {
  // The range-expression is lifetime-extended for the loop's duration, so
  // this must compile and run even though every adaptor chained onto
  // `reloco::iter(empty_vec)` here is itself a temporary (only the
  // underlying `std::vector` must be a named lvalue -- see the deleted
  // rvalue `iter()` overload).
  std::vector<int> empty_vec;
  std::vector<int> out;
  for (auto x : reloco::iter(empty_vec).map([](int &x) { return x; }))
    out.push_back(x);
  EXPECT_TRUE(out.empty());

  std::vector<int> v{1, 2, 3};
  std::vector<int> collected;
  for (auto &x : reloco::iter(v).filter([](int &x) { return x != 2; }))
    collected.push_back(x);
  EXPECT_EQ(collected, (std::vector<int>{1, 3}));
}

// --- Generating (source) iterators ---

namespace {

// Hand-rolled generator: derives from iterator_adaptor directly, matching
// the documented "write your own generating iterator" recipe.
class counting_iterator : public reloco::iterator_adaptor<counting_iterator, int> {
public:
  using item_type = int;

  [[nodiscard]] optional<item_type> next_impl() noexcept { return next_++; }

private:
  int next_{0};
};

} // namespace

TEST(IteratorTest, HandRolledGeneratorComposesWithAdaptors) {
  std::vector<int> out;
  for (auto x : counting_iterator{}.take(5))
    out.push_back(x);
  EXPECT_EQ(out, (std::vector<int>{0, 1, 2, 3, 4}));
}

TEST(IteratorTest, FromFnDrivesGeneratorFromAClosure) {
  int n = 0;
  auto counter = reloco::from_fn([n]() mutable -> optional<int> {
    if (n >= 3)
      return nullopt;
    return n++;
  });
  std::vector<int> out;
  for (auto x : counter)
    out.push_back(x);
  EXPECT_EQ(out, (std::vector<int>{0, 1, 2}));
}

TEST(IteratorTest, OnceYieldsExactlyOneItem) {
  auto o = reloco::once_item(std::string("hi"));
  auto first = o.next();
  ASSERT_TRUE(first.has_value());
  EXPECT_EQ(*first, "hi");
  EXPECT_FALSE(o.next().has_value());
  EXPECT_FALSE(o.next().has_value());
}

TEST(IteratorTest, RepeatIsInfiniteUnlessBounded) {
  auto r = reloco::repeat(7).take(4);
  std::vector<int> out;
  for (auto x : r)
    out.push_back(x);
  EXPECT_EQ(out, (std::vector<int>{7, 7, 7, 7}));
}

TEST(IteratorTest, SuccessorsStopsWhenGeneratorReturnsEmpty) {
  auto powers =
      reloco::successors(optional<int>(1), [](int &prev) { return prev <= 32 ? optional<int>(prev * 2) : nullopt; });
  std::vector<int> out;
  for (auto x : powers)
    out.push_back(x);
  EXPECT_EQ(out, (std::vector<int>{1, 2, 4, 8, 16, 32, 64}));
}

TEST(IteratorTest, SuccessorsStopsImmediatelyWhenSeedIsEmpty) {
  auto s = reloco::successors(optional<int>(nullopt), [](int &prev) { return optional<int>(prev); });
  EXPECT_EQ(s.count(), 0u);
}

TEST(IteratorTest, EmptyIsAlwaysExhausted) {
  auto e = reloco::empty<int>();
  EXPECT_EQ(e.count(), 0u);
  auto e2 = reloco::empty<int>();
  EXPECT_FALSE(e2.next().has_value());
}

TEST(IteratorTest, PeekablePeeksWithoutConsuming) {
  std::vector<int> v{1, 2, 3};
  auto it = reloco::iter(v).peekable();
  ASSERT_TRUE(it.peek().has_value());
  EXPECT_EQ(it.peek()->get(), 1);
  EXPECT_EQ(it.peek()->get(), 1); // repeated peek() is idempotent
  auto a = it.next();
  ASSERT_TRUE(a.has_value());
  EXPECT_EQ(a->get(), 1);
  auto b = it.next();
  ASSERT_TRUE(b.has_value());
  EXPECT_EQ(b->get(), 2);
  auto c = it.next();
  ASSERT_TRUE(c.has_value());
  EXPECT_EQ(c->get(), 3);
  EXPECT_FALSE(it.next().has_value());
}

TEST(IteratorTest, FlattenConcatenatesInnerRanges) {
  std::vector<std::vector<int>> vv{{1, 2}, {3}, {}, {4, 5}};
  std::vector<int> out;
  reloco::iter(vv).flatten().for_each([&](int x) { out.push_back(x); });
  EXPECT_EQ(out, (std::vector<int>{1, 2, 3, 4, 5}));
}

TEST(IteratorTest, FlatMapMapsThenFlattens) {
  std::vector<int> v{1, 2, 3};
  std::vector<int> out;
  reloco::iter(v).flat_map([](int x) { return std::vector<int>{x, x * 10}; }).for_each([&](int x) {
    out.push_back(x);
  });
  EXPECT_EQ(out, (std::vector<int>{1, 10, 2, 20, 3, 30}));
}

// The containers a flat_map function returns are held by the adaptor and destroyed as it moves on, so their elements
// are handed out by value: an earlier item stays valid after later next() calls (it used to dangle).
TEST(IteratorTest, FlatMapOverOwnedRangesYieldsValues) {
  std::vector<int> v{1, 2, 3};
  auto it = reloco::iter(v).flat_map(
      [](int x) { return std::vector<std::string>{std::string(40, static_cast<char>('a' + x))}; });
  static_assert(std::is_same_v<decltype(it)::item_type, std::string>);
  auto first = it.next();
  auto second = it.next();
  auto third = it.next();
  ASSERT_TRUE(first.has_value() && second.has_value() && third.has_value());
  EXPECT_EQ(*first, std::string(40, 'b'));
  EXPECT_EQ(*second, std::string(40, 'c'));
  EXPECT_EQ(*third, std::string(40, 'd'));
  EXPECT_FALSE(it.next().has_value());
}

// The adaptor's position points into the inner range it holds: a copy or a move of the adaptor mid-range carries on
// from the same element of its own copy (the copied iterators used to point into the source's inline array).
TEST(IteratorTest, FlattenMovedOrCopiedMidRangeContinues) {
  std::vector<int> v{1, 2};
  // Long strings: a moved-from one is left empty, so an iterator into the source's array would read "".
  auto word = [](int x, int k) { return std::string(40, static_cast<char>('a' + x * 3 + k)); };
  auto it = reloco::iter(v).flat_map(
      [&word](int x) { return std::array<std::string, 3>{word(x, 0), word(x, 1), word(x, 2)}; });
  EXPECT_EQ(it.next().value(), word(1, 0));
  auto moved = std::move(it);
  EXPECT_EQ(moved.next().value(), word(1, 1));
  auto copy = moved;
  EXPECT_EQ(copy.next().value(), word(1, 2));
  EXPECT_EQ(moved.next().value(), word(1, 2));
  std::vector<std::string> rest;
  copy.for_each([&](std::string x) { rest.push_back(std::move(x)); });
  EXPECT_EQ(rest, (std::vector<std::string>{word(2, 0), word(2, 1), word(2, 2)}));
}

// Ranges that live elsewhere are flattened into references to their elements.
TEST(IteratorTest, FlattenOverReferencedRangesYieldsReferences) {
  RELOCO_UNSAFE("test code: indexes stay within the sizes the test set up") {
    std::vector<std::vector<int>> vv{{1, 2}, {3}};
    auto it = reloco::iter(vv).flatten();
    auto first = it.next();
    ASSERT_TRUE(first.has_value());
    EXPECT_EQ(&first->get(), &vv[0][0]);
  }
}

// A span the function returns views someone else's elements: they are referred to, never moved from.
TEST(IteratorTest, FlatMapOverSpansReferencesElements) {
  RELOCO_UNSAFE("test code: indexes stay within the sizes the test set up") {
    std::vector<std::string> words{std::string(40, 'x'), std::string(40, 'y')};
    std::vector<int> picks{0, 1};
    std::vector<std::string> out;
    reloco::iter(picks)
        .flat_map([&words](int i) { return reloco::span<std::string>(&words[static_cast<std::size_t>(i)], 1); })
        .for_each([&](const std::string &w) { out.push_back(w); });
    EXPECT_EQ(out, words);
    auto it = reloco::iter(picks).flat_map(
        [&words](int i) { return reloco::span<std::string>(&words[static_cast<std::size_t>(i)], 1); });
    auto first = it.next();
    ASSERT_TRUE(first.has_value());
    EXPECT_EQ(&first->get(), &words[0]);
    EXPECT_EQ(words[0], std::string(40, 'x')); // still there: not moved from
  }
}

TEST(IteratorTest, StepBySkipsElements) {
  std::vector<int> v{0, 1, 2, 3, 4, 5, 6};
  std::vector<int> out;
  reloco::iter(v).step_by(2).for_each([&](int x) { out.push_back(x); });
  EXPECT_EQ(out, (std::vector<int>{0, 2, 4, 6}));
}

TEST(IteratorTest, DedupCollapsesConsecutiveDuplicates) {
  std::vector<int> v{1, 1, 2, 2, 2, 3, 1, 1};
  std::vector<int> out;
  reloco::iter(v).dedup().for_each([&](int x) { out.push_back(x); });
  EXPECT_EQ(out, (std::vector<int>{1, 2, 3, 1}));
}

TEST(IteratorTest, IntersperseInsertsSeparatorBetweenItems) {
  std::vector<int> v{1, 2, 3};
  std::vector<int> out;
  reloco::iter(v).map([](int x) { return x; }).intersperse(0).for_each([&](int x) { out.push_back(x); });
  EXPECT_EQ(out, (std::vector<int>{1, 0, 2, 0, 3}));
}

TEST(IteratorTest, IntersperseOfEmptyRangeIsEmpty) {
  std::vector<int> v{};
  auto it = reloco::iter(v).map([](int x) { return x; }).intersperse(0);
  EXPECT_FALSE(it.next().has_value());
}

TEST(IteratorTest, IntersperseOfSingleElementYieldsNoSeparator) {
  std::vector<int> v{5};
  auto it = reloco::iter(v).map([](int x) { return x; }).intersperse(0);
  auto a = it.next();
  ASSERT_TRUE(a.has_value());
  EXPECT_EQ(*a, 5);
  EXPECT_FALSE(it.next().has_value());
  // Calling next() again past exhaustion must keep returning empty, not
  // resurrect a stale cached item (regression guard for the "moved-from
  // optional stays engaged" pitfall).
  EXPECT_FALSE(it.next().has_value());
}

TEST(IteratorTest, WindowsYieldsOverlappingFixedSizeSlices) {
  RELOCO_UNSAFE("test code: indexes stay within the sizes the test set up") {
    std::vector<int> v{1, 2, 3, 4, 5};
    std::vector<reloco::array<int, 3>> out;
    reloco::iter(v).map([](int x) { return x; }).windows<3>().for_each([&](const reloco::array<int, 3> &a) {
      out.push_back(a);
    });
    ASSERT_EQ(out.size(), 3u);
    EXPECT_EQ(out[0], (reloco::array<int, 3>{1, 2, 3}));
    EXPECT_EQ(out[1], (reloco::array<int, 3>{2, 3, 4}));
    EXPECT_EQ(out[2], (reloco::array<int, 3>{3, 4, 5}));
  }
}

TEST(IteratorTest, WindowsShorterThanNYieldsNothing) {
  std::vector<int> v{1, 2};
  auto it = reloco::iter(v).map([](int x) { return x; }).windows<3>();
  EXPECT_FALSE(it.next().has_value());
}

TEST(IteratorTest, MergeInterleavesTwoSortedRanges) {
  std::vector<int> a{1, 3, 5};
  std::vector<int> b{2, 4, 6};
  std::vector<int> out;
  reloco::iter(a).map([](int x) { return x; }).merge(reloco::iter(b).map([](int x) { return x; })).for_each([&](int x) {
    out.push_back(x);
  });
  EXPECT_EQ(out, (std::vector<int>{1, 2, 3, 4, 5, 6}));
}

TEST(IteratorTest, LastReturnsFinalItem) {
  std::vector<int> v{1, 2, 3};
  auto r = reloco::iter(v).last();
  ASSERT_TRUE(r.has_value());
  EXPECT_EQ(r->get(), 3);
}

TEST(IteratorTest, LastOfEmptyRangeIsEmpty) {
  std::vector<int> v{};
  EXPECT_FALSE(reloco::iter(v).last().has_value());
}

TEST(IteratorTest, MinMaxFindExtremes) {
  std::vector<int> v{3, 1, 4, 1, 5, 9, 2, 6};
  auto mn = reloco::iter(v).map([](int x) { return x; }).min();
  auto mx = reloco::iter(v).map([](int x) { return x; }).max();
  ASSERT_TRUE(mn.has_value());
  ASSERT_TRUE(mx.has_value());
  EXPECT_EQ(*mn, 1);
  EXPECT_EQ(*mx, 9);
}

TEST(IteratorTest, MinByKeyAndMaxByKeyUseProjection) {
  std::vector<std::string> v{"aaa", "b", "cc"};
  auto mn = reloco::iter(v).map([](const std::string &s) { return s; }).min_by_key([](const std::string &s) {
    return s.size();
  });
  auto mx = reloco::iter(v).map([](const std::string &s) { return s; }).max_by_key([](const std::string &s) {
    return s.size();
  });
  ASSERT_TRUE(mn.has_value());
  ASSERT_TRUE(mx.has_value());
  EXPECT_EQ(*mn, "b");
  EXPECT_EQ(*mx, "aaa");
}

TEST(IteratorTest, SumAndProductFoldOverValues) {
  std::vector<int> v{1, 2, 3, 4};
  auto s = reloco::iter(v).map([](int x) { return x; }).sum();
  auto p = reloco::iter(v).map([](int x) { return x; }).product();
  EXPECT_EQ(s, 10);
  EXPECT_EQ(p, 24);
}

namespace {

// void_t-based detection idiom (see tests/test_intrusive_hash_table.cpp for
// the same pattern) -- `std::is_invocable_v<decltype(&T::method), ...>`
// can't be used here since these methods aren't overloaded, but the
// rvalue-qualified overloads are still only reachable through a direct
// call-expression check.
template <typename T, typename = void> struct can_call_begin_on : std::false_type {};
template <typename T> struct can_call_begin_on<T, std::void_t<decltype(std::declval<T>().begin())>> : std::true_type {};

template <typename T, typename = void> struct can_call_next_on : std::false_type {};
template <typename T> struct can_call_next_on<T, std::void_t<decltype(std::declval<T>().next())>> : std::true_type {};

template <typename Range, typename = void> struct can_call_iter_on : std::false_type {};
template <typename Range>
struct can_call_iter_on<Range, std::void_t<decltype(reloco::iter(std::declval<Range>()))>> : std::true_type {};

} // namespace

TEST(IteratorTest, RvalueHardeningIsCompileTimeRejected) {
  using range_type = decltype(reloco::iter(std::declval<std::vector<int> &>()));

  static_assert(can_call_begin_on<range_type &>::value, "lvalue begin() must remain callable");
  static_assert(!can_call_begin_on<range_type>::value, "rvalue-this begin() must be rejected");

  static_assert(can_call_next_on<range_type &>::value, "lvalue next() must remain callable");
  static_assert(!can_call_next_on<range_type>::value, "rvalue-this next() must be rejected");

  static_assert(can_call_iter_on<std::vector<int> &>::value, "reloco::iter() on an lvalue range must be callable");
  static_assert(!can_call_iter_on<std::vector<int>>::value, "reloco::iter() on a temporary range must be rejected");
}

namespace {
// Forward iterator whose operator* computes and returns its element by value (no storage to reference).
struct squares_range {
  struct iterator {
    int n = 0;
    int operator*() const noexcept { return n * n; }
    iterator &operator++() noexcept {
      ++n;
      return *this;
    }
    friend bool operator==(const iterator &a, const iterator &b) noexcept { return a.n == b.n; }
  };
  iterator begin() const & noexcept { return {0}; }
  iterator end() const & noexcept { return {4}; }
};
} // namespace

TEST(IteratorTest, PrvalueYieldingIteratorItemsAreValues) {
  const squares_range r;
  auto it = reloco::iter(r);
  static_assert(std::is_same_v<decltype(it)::item_type, int>,
                "a prvalue element is carried by value, not by reference");
  int sum = 0;
  while (auto item = it.next())
    sum += *item;
  EXPECT_EQ(sum, 0 + 1 + 4 + 9);
}

TEST(IteratorTest, NextBackTakesFromTheEnd) {
  std::vector<int> v{1, 2, 3, 4};
  auto it = reloco::iter(v);
  EXPECT_EQ(it.next_back()->get(), 4);
  EXPECT_EQ(it.next()->get(), 1);
  EXPECT_EQ(it.next_back()->get(), 3);
  EXPECT_EQ(it.next_back()->get(), 2);
  EXPECT_FALSE(it.next_back().has_value());
  EXPECT_FALSE(it.next().has_value());
}

TEST(IteratorTest, RevIteratesBackwards) {
  std::vector<int> v{1, 2, 3};
  std::vector<int> out;
  for (auto &x : reloco::iter(v).rev()) {
    out.push_back(x);
  }
  EXPECT_EQ(out, (std::vector<int>{3, 2, 1}));
}

TEST(IteratorTest, DoubleEndedThroughAdapters) {
  std::vector<int> v{1, 2, 3, 4, 5, 6};
  auto it = reloco::iter(v).filter([](int x) { return x % 2 == 0; }).map([](int x) { return x * 10; });
  EXPECT_EQ(*it.next_back(), 60);
  EXPECT_EQ(*it.next(), 20);
  EXPECT_EQ(*it.next_back(), 40);
  EXPECT_FALSE(it.next().has_value());

  std::vector<int> a{1, 2};
  std::vector<int> b{3, 4};
  auto chained = reloco::iter(a).chain(reloco::iter(b)).rev();
  int expected = 4;
  while (auto item = chained.next()) {
    EXPECT_EQ(item->get(), expected--);
  }
  EXPECT_EQ(expected, 0);
}

TEST(IteratorTest, IotaIsDoubleEnded) {
  auto it = reloco::iota(0, 5);
  EXPECT_EQ(*it.next_back(), 4);
  EXPECT_EQ(*it.next(), 0);
  auto reversed = it.rev();
  EXPECT_EQ(*reversed.next(), 3);
}

TEST(IteratorTest, DoubleEndedTraitAndFolds) {
  using vec_iter = decltype(reloco::iter(std::declval<std::vector<int> &>()));
  auto identity = [](int x) { return x; };
  auto always = [](int) { return true; };
  using mapped = decltype(std::declval<vec_iter>().map(identity));
  using taken = decltype(std::declval<vec_iter>().take_while(always));
  static_assert(is_double_ended_v<vec_iter>);
  static_assert(is_double_ended_v<mapped>);
  static_assert(!is_double_ended_v<taken>);

  std::vector<int> v{1, 2, 3, 4};
  EXPECT_EQ(reloco::iter(v).nth_back(1)->get(), 3);
  EXPECT_FALSE(reloco::iter(v).nth_back(4).has_value());
  EXPECT_EQ(reloco::iter(v).rfold(0, [](int acc, int x) { return acc * 10 + x; }), 4321);
  EXPECT_EQ(reloco::iter(v).rfind([](int x) { return x < 3; })->get(), 2);
}

TEST(IteratorTest, TakeWhileStopsForGood) {
  std::vector<int> v{1, 2, 5, 1};
  auto it = reloco::iter(v).take_while([](int x) { return x < 3; });
  EXPECT_EQ(it.next()->get(), 1);
  EXPECT_EQ(it.next()->get(), 2);
  EXPECT_FALSE(it.next().has_value());
  EXPECT_FALSE(it.next().has_value());
}

TEST(IteratorTest, SkipWhileDropsOnlyThePrefix) {
  std::vector<int> v{1, 2, 5, 1};
  auto it = reloco::iter(v).skip_while([](int x) { return x < 3; });
  EXPECT_EQ(it.next()->get(), 5);
  EXPECT_EQ(it.next()->get(), 1);
  EXPECT_FALSE(it.next().has_value());
}

TEST(IteratorTest, MapWhileAndFilterMap) {
  std::vector<int> v{2, 4, 5, 6};
  auto halves = [](int x) { return x % 2 == 0 ? optional<int>(x / 2) : optional<int>(); };
  auto mw = reloco::iter(v).map_while(halves);
  EXPECT_EQ(*mw.next(), 1);
  EXPECT_EQ(*mw.next(), 2);
  EXPECT_FALSE(mw.next().has_value());

  auto fm = reloco::iter(v).filter_map(halves);
  EXPECT_EQ(*fm.next(), 1);
  EXPECT_EQ(*fm.next(), 2);
  EXPECT_EQ(*fm.next(), 3);
  EXPECT_FALSE(fm.next().has_value());
}

TEST(IteratorTest, CycleRepeatsAndEmptyStaysEmpty) {
  std::vector<int> v{1, 2, 3};
  std::vector<int> out;
  for (auto &x : reloco::iter(v).cycle().take(7)) {
    out.push_back(x);
  }
  EXPECT_EQ(out, (std::vector<int>{1, 2, 3, 1, 2, 3, 1}));

  std::vector<int> empty;
  auto it = reloco::iter(empty).cycle();
  EXPECT_FALSE(it.next().has_value());
}

TEST(IteratorTest, TryFoldShortCircuitsOnError) {
  std::vector<int> v{1, 2, 3, 4};
  int visited = 0;
  auto ok = reloco::iter(v).try_fold(0, [](int acc, int x) { return result<int>(acc + x); });
  ASSERT_TRUE(ok.has_value());
  EXPECT_EQ(ok.value(), 10);

  auto bad = reloco::iter(v).try_fold(0, [&visited](int acc, int x) -> result<int> {
    ++visited;
    if (x == 3) {
      return reloco::unexpected(error::integer_overflow);
    }
    return acc + x;
  });
  ASSERT_FALSE(bad.has_value());
  EXPECT_EQ(bad.error(), error::integer_overflow);
  EXPECT_EQ(visited, 3);
}

TEST(IteratorTest, FallibleCollectAndUnzip) {
  std::vector<int> v{1, 2, 3};
  auto collected = reloco::iter(v).map([](int x) { return x * 2; }).collect<reloco::vector<int>>();
  ASSERT_TRUE(collected.has_value());
  ASSERT_EQ(collected.value().size(), 3u);
  EXPECT_EQ(collected.value()[2], 6);

  std::vector<int> w{10, 20, 30};
  reloco::vector<int> left;
  reloco::vector<int> right;
  auto status = reloco::iter(v).zip(reloco::iter(w)).unzip(left, right);
  ASSERT_TRUE(status.has_value());
  ASSERT_EQ(left.size(), 3u);
  EXPECT_EQ(left[1], 2);
  EXPECT_EQ(right[1], 20);
}

TEST(IteratorTest, FindMapTryCollectAndExtend) {
  std::vector<int> v{1, 3, 4, 5};
  auto first_even_half = reloco::iter(v).find_map([](int x) -> reloco::optional<int> {
    if (x % 2 == 0) {
      return x / 2;
    }
    return reloco::nullopt;
  });
  ASSERT_TRUE(first_even_half.has_value());
  EXPECT_EQ(*first_even_half, 2);
  auto none = reloco::iter(v).find_map([](int) -> reloco::optional<int> { return reloco::nullopt; });
  EXPECT_FALSE(none.has_value());

  auto step = [](int x) -> reloco::result<int> {
    if (x == 5) {
      return reloco::unexpected(reloco::error::out_of_range);
    }
    return x * 10;
  };
  std::vector<int> ok_input{1, 3, 4};
  auto all = reloco::iter(ok_input).map(step).try_collect<reloco::vector<int>>();
  ASSERT_TRUE(all.has_value());
  EXPECT_EQ(all.value().size(), 3u);
  EXPECT_EQ(all.value()[2], 40);
  auto failed = reloco::iter(v).map(step).try_collect<reloco::vector<int>>();
  ASSERT_FALSE(failed.has_value());
  EXPECT_EQ(failed.error(), reloco::error::out_of_range);

  reloco::vector<int> target;
  ASSERT_TRUE(target.try_push_back(100).has_value());
  ASSERT_TRUE(reloco::iter(v).into_extend(target).has_value());
  EXPECT_EQ(target.size(), 5u);
  EXPECT_EQ(target[4], 5);
  auto built = reloco::from_iter<reloco::vector<int>>(reloco::iter(v));
  ASSERT_TRUE(built.has_value());
  EXPECT_EQ(built.value().size(), 4u);
}

TEST(IteratorRustTest, PositionPartitionReduceMinMaxBy) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    std::vector<int> v{3, 1, 4, 1, 5};
    EXPECT_EQ(reloco::iter(v).position([](const int &x) { return x == 4; }), optional<std::size_t>(2));
    EXPECT_FALSE(reloco::iter(v).position([](const int &x) { return x == 9; }).has_value());
    auto parts = reloco::iter(v).cloned().partition<reloco::vector<int>>([](const int &x) { return x % 2 == 1; });
    ASSERT_TRUE(parts);
    EXPECT_EQ(parts->first.size(), 4u);
    EXPECT_EQ(parts->second.size(), 1u);
    EXPECT_EQ(*reloco::iter(v).reduce([](int a, int b) { return a + b; }), 14);
    std::vector<int> none;
    EXPECT_FALSE(reloco::iter(none).reduce([](int a, int b) { return a + b; }).has_value());
    const auto less = [](const int &a, const int &b) { return a < b; };
    EXPECT_EQ(reloco::iter(v).max_by(less)->get(), 5);
    auto first_min = reloco::iter(v).min_by(less);
    EXPECT_EQ(&first_min->get(), &v[1]); // ties keep the first
  }
}

TEST(IteratorRustTest, ScanInspectByRefTryRfold) {
  std::vector<int> v{1, 2, 3, 4};
  auto sums = reloco::iter(v)
                  .scan(0,
                        [](int &acc, const int &x) -> optional<int> {
                          acc += x;
                          return acc > 6 ? optional<int>() : optional<int>(acc);
                        })
                  .collect<reloco::vector<int>>();
  ASSERT_TRUE(sums);
  ASSERT_EQ(sums->size(), 3u); // 1, 3, 6, then stops
  EXPECT_EQ((*sums)[2], 6);
  int seen = 0;
  EXPECT_EQ(reloco::iter(v).inspect([&seen](const int &) { ++seen; }).count(), 4u);
  EXPECT_EQ(seen, 4);
  auto it = reloco::iter(v);
  EXPECT_EQ(it.by_ref().take(2).count(), 2u);
  EXPECT_EQ(it.next()->get(), 3); // the original resumes after what by_ref took
  auto folded = reloco::iter(v).try_rfold(0, [](int acc, int x) -> result<int> { return acc * 10 + x; });
  ASSERT_TRUE(folded);
  EXPECT_EQ(*folded, 4321);
}

TEST(IteratorRustTest, SortedAndComparisons) {
  std::vector<int> up{1, 2, 2, 3};
  std::vector<int> down{3, 1};
  EXPECT_TRUE(reloco::iter(up).is_sorted());
  EXPECT_FALSE(reloco::iter(down).is_sorted());
  EXPECT_TRUE(reloco::iter(down).is_sorted_by_key([](const int &x) { return -x; }));
  std::vector<int> same{1, 2, 2, 3};
  std::vector<int> shorter{1, 2};
  EXPECT_TRUE(reloco::iter(up).eq(reloco::iter(same)));
  EXPECT_TRUE(reloco::iter(up).ne(reloco::iter(shorter)));
  EXPECT_EQ(reloco::iter(shorter).cmp(reloco::iter(up)), ordering::less);
  EXPECT_TRUE(reloco::iter(down).gt(reloco::iter(up)));
  EXPECT_TRUE(reloco::iter(up).le(reloco::iter(same)));
}

TEST(IteratorRustTest, PeekableNextIfAndPeekMut) {
  std::vector<int> v{1, 2, 3};
  auto it = reloco::iter(v).copied().peekable();
  EXPECT_FALSE(it.next_if([](const int &x) { return x > 1; }).has_value());
  EXPECT_EQ(*it.next_if_eq(1), 1);
  auto top = it.peek_mut();
  ASSERT_TRUE(top);
  *top = 20;
  EXPECT_EQ(*it.next(), 20);
  EXPECT_EQ(*it.next(), 3);
  EXPECT_FALSE(it.peek_mut().has_value());
}
