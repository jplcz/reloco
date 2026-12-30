// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/array.hpp>
#include <reloco/span.hpp>
#include <reloco/vector.hpp>

#include <algorithm>
#include <cstdint>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

template <typename Span, typename = void> struct can_index_temporary_span : std::false_type {};

template <typename Span>
struct can_index_temporary_span<Span, std::void_t<decltype(std::declval<Span &&>()[0])>> : std::true_type {};

template <typename Span, typename = void> struct can_borrow_temporary_span_data : std::false_type {};

template <typename Span>
struct can_borrow_temporary_span_data<Span, std::void_t<decltype(std::declval<Span &&>().data())>> : std::true_type {};

template <typename Span, typename = void> struct can_iterate_temporary_span : std::false_type {};

template <typename Span>
struct can_iterate_temporary_span<Span, std::void_t<decltype(std::declval<Span &&>().begin())>> : std::true_type {};

template <typename Span, typename = void> struct can_borrow_temporary_span_unsafe_front : std::false_type {};

template <typename Span>
struct can_borrow_temporary_span_unsafe_front<Span, std::void_t<decltype(std::declval<Span &&>().unsafe_front())>>
    : std::true_type {};

template <typename Span, typename = void> struct can_borrow_temporary_span_unsafe_back : std::false_type {};

template <typename Span>
struct can_borrow_temporary_span_unsafe_back<Span, std::void_t<decltype(std::declval<Span &&>().unsafe_back())>>
    : std::true_type {};

// Like a Rust slice, what a span yields borrows the data, not the span object: reading through a temporary span is fine.
static_assert(can_index_temporary_span<reloco::span<int>>::value);
static_assert(can_borrow_temporary_span_data<reloco::span<int>>::value);
static_assert(can_iterate_temporary_span<reloco::span<int>>::value);
static_assert(can_borrow_temporary_span_unsafe_front<reloco::span<int>>::value);
static_assert(can_borrow_temporary_span_unsafe_back<reloco::span<int>>::value);

// Compiled with -Wreturn-stack-address and -Wlifetime-safety: an element of a by-value span outlives the span.
// lifetimebound on a view by value: the result borrows what the view refers to (Rust: `&'a [T] -> &'a T`).
int &first_of(reloco::span<int> values RELOCO_LIFETIMEBOUND) { return values.front(); }
reloco::result<int &> try_first_of(reloco::span<int> values RELOCO_LIFETIMEBOUND) { return values.try_front(); }

} // namespace

TEST(SpanTest, ElementsOutliveTheSpanObject) {
  reloco::array<int, 3> values{{1, 2, 3}};
  int &head = first_of(values.as_span());
  head = 10;
  EXPECT_EQ(values[0], 10);
  ASSERT_TRUE(try_first_of(values.as_span()).has_value());
  *try_first_of(values.as_span()) = 11;
  EXPECT_EQ(values[0], 11);
  EXPECT_EQ(values.as_span().subspan(1)[1], 3);
}

TEST(SpanTest, CastToSmallerByteLikeUnits) {
  RELOCO_UNSAFE("test code: fixed test buffers are indexed within their bounds") {
    std::uint32_t words[] = {0x04030201u, 0x08070605u};
    reloco::span<std::uint32_t> w(words);
    auto u8 = w.cast_to<std::uint8_t>();
    ASSERT_EQ(u8.size(), 8u);
    EXPECT_EQ(u8[0], 0x01u);
    EXPECT_EQ(u8[7], 0x08u);
    u8[0] = 0xff; // writable, aliases the original
    EXPECT_EQ(w.as_chars().size(), 8u);
    EXPECT_EQ(w.as_writable_bytes().size(), 8u);
    EXPECT_EQ(words[0] & 0xffu, 0xffu);

    char text[] = {'a', 'b', 'c'};
    reloco::span<char> chars(text, 3);
    auto same_size = chars.as_uint8(); // char <-> uint8_t: same size and alignment
    static_assert(std::is_same_v<decltype(same_size), reloco::span<unsigned char>>);
    EXPECT_EQ(same_size[1], static_cast<unsigned char>('b'));

    reloco::span<const std::uint32_t> cw(words);
    static_assert(std::is_same_v<decltype(cw.as_chars()), reloco::span<const char>>);
    static_assert(std::is_same_v<decltype(cw.cast_to<const std::byte>()), reloco::span<const std::byte>>);
  }
}

TEST(SpanTest, UnsafeCastToNonByteUnitsAndTryCastUp) {
  RELOCO_UNSAFE("test code: fixed test buffers are indexed within their bounds") {
    std::uint64_t big[] = {0x0000000200000001ull};
    reloco::span<std::uint64_t> b(big);

    RELOCO_UNSAFE("big is suitably aligned for uint32_t and every bit pattern is a valid uint32_t") {
      auto halves = b.unsafe_cast_to<std::uint32_t>();

      ASSERT_EQ(halves.size(), 2u);

      alignas(4) unsigned char raw[8] = {1, 0, 0, 0, 2, 0, 0, 0};
      reloco::span<const unsigned char> bytes(raw, 8);
      auto ints = bytes.try_cast_to<const std::uint32_t>();
      ASSERT_TRUE(ints);
      ASSERT_EQ(ints->size(), 2u);
      EXPECT_EQ((*ints)[1], 2u);
      EXPECT_FALSE(bytes.subspan(0, 7).try_cast_to<const std::uint32_t>()); // not a multiple of 4
      EXPECT_FALSE(bytes.subspan(1, 4).try_cast_to<const std::uint32_t>());
    } // misaligned
  }
}

TEST(SpanTest, FromEmptyRelocoContainerDoesNotTripDataAssert) {
  reloco::vector<int> empty;
  const reloco::span<int> view(empty);
  EXPECT_TRUE(view.empty());
  EXPECT_EQ(view.size(), 0U);
  const reloco::vector<int> &const_empty = empty;
  EXPECT_TRUE(reloco::span<const int>(const_empty).empty());
}

TEST(SpanTest, DefaultAndPointerConstruction) {
  RELOCO_UNSAFE("test code: fixed test buffers are indexed within their bounds") {
    reloco::span<char> empty_span;
    EXPECT_TRUE(empty_span.empty());
    EXPECT_EQ(empty_span.size(), 0u);
    EXPECT_EQ(empty_span.data(), nullptr);

    constexpr char raw_arr[] = "0123456789abcdef";
    reloco::span<const char> arr_span(raw_arr, sizeof(raw_arr) - 1);
    EXPECT_FALSE(arr_span.empty());
    EXPECT_EQ(arr_span.size(), 16u);
    EXPECT_EQ(arr_span.data(), raw_arr);
    EXPECT_EQ(arr_span[0], '0');
    EXPECT_EQ(arr_span[15], 'f');

    reloco::span<const char> null_with_size(nullptr, 16);
    EXPECT_TRUE(null_with_size.empty());
    EXPECT_EQ(null_with_size.data(), nullptr);
  }
}

TEST(SpanTest, ArrayDeductionAndIterators) {
  RELOCO_UNSAFE("test code: fixed test buffers are indexed within their bounds") {
    int nums[] = {10, 20, 30, 40};
    reloco::span<int> s(nums);

    EXPECT_EQ(s.size(), 4u);
    EXPECT_EQ(*s.begin(), 10);

    EXPECT_EQ(*(s.end() - 1), 40);

    size_t count = 0;
    for (int n : s) {
      count += static_cast<size_t>(n);
    }
    EXPECT_EQ(count, 100u);

    const reloco::span<int> const_view(nums);
    *const_view.begin() = 11;
    EXPECT_EQ(*const_view.cbegin(), 11);
    EXPECT_EQ(nums[0], 11);
  }
}

TEST(SpanTest, UncheckedAtReadsAndWritesWithoutChecks) {
  RELOCO_UNSAFE("test code: fixed test buffers are indexed within their bounds") {
    int values[] = {10, 20, 30, 40};
    reloco::span<int> view(values);

    RELOCO_UNSAFE("index 3 is below the 4 elements of values") {
      view.unchecked_at(3) = 41;
      EXPECT_EQ(view.unchecked_at(3), 41);
      EXPECT_EQ(view.unchecked_at(0), 10);
    }
  }
}

TEST(SpanTest, ProvidesCheckedAndFallibleAccess) {
  RELOCO_UNSAFE("test code: fixed test buffers are indexed within their bounds; iterators stay within the containers "
                "the test built") {
    int values[] = {10, 20, 30, 40};
    reloco::span<int> view(values);

    EXPECT_EQ(view.front(), 10);
    EXPECT_EQ(view.back(), 40);

    RELOCO_UNSAFE("index 2 is below the 4 elements of values") { EXPECT_EQ(view.unsafe_at(2), 30); }

    EXPECT_EQ(*view.rbegin(), 40);

    ASSERT_TRUE(view.try_at(1).has_value());
    EXPECT_EQ(view.try_at(1).value(), 20);
    EXPECT_FALSE(view.try_at(view.size()).has_value());
    EXPECT_EQ(view.try_at(view.size()).error(), reloco::error::out_of_bounds);

    ASSERT_TRUE(view.try_front().has_value());
    EXPECT_EQ(view.try_front().value(), 10);
    ASSERT_TRUE(view.try_back().has_value());
    EXPECT_EQ(view.try_back().value(), 40);
    ASSERT_TRUE(view.try_data().has_value());
    EXPECT_EQ(view.try_data().value(), values);

    reloco::span<int> empty;
    EXPECT_FALSE(empty.try_data().has_value());
    EXPECT_EQ(empty.try_data().error(), reloco::error::container_empty);
    EXPECT_FALSE(empty.try_front().has_value());
    EXPECT_FALSE(empty.try_back().has_value());
  }
}

TEST(SpanTest, ProvidesCheckedAndFallibleSubviews) {
  RELOCO_UNSAFE(
      "test code: casts recover the type the test stored; fixed test buffers are indexed within their bounds") {

    uint32_t values[] = {0x11223344, 0x55667788, 0x99aabbcc, 0xddeeff00};
    reloco::span<uint32_t> view(values);

    const auto first = view.first(2);
    EXPECT_EQ(first.size(), 2u);
    EXPECT_EQ(first.front(), values[0]);

    const auto last = view.last(2);
    EXPECT_EQ(last.size(), 2u);
    EXPECT_EQ(last.front(), values[2]);

    ASSERT_TRUE(view.try_subspan(1, 2).has_value());
    const auto middle = view.try_subspan(1, 2).value();
    EXPECT_EQ(middle.size(), 2u);
    EXPECT_EQ(middle.front(), values[1]);
    EXPECT_FALSE(view.try_subspan(3, 2).has_value());
    EXPECT_EQ(view.try_subspan(1, static_cast<std::size_t>(-1)).error(), reloco::error::out_of_bounds); // no "rest"
    EXPECT_EQ(view.try_subspan(view.size()).value().size(), 0u);
    EXPECT_FALSE(view.try_subspan(view.size() + 1).has_value());
    EXPECT_FALSE(view.try_first(5).has_value());
    EXPECT_FALSE(view.try_last(5).has_value());

    const auto bytes = view.as_bytes();
    EXPECT_EQ(bytes.size(), sizeof(values));
    EXPECT_EQ(bytes.data(), reinterpret_cast<const std::byte *>(values));

    reloco::span<const uint32_t> const_view = view;
    EXPECT_EQ(const_view.data(), values);
    EXPECT_EQ(const_view.size_bytes(), sizeof(values));
  }
}

TEST(SpanTest, Contains) {
  RELOCO_UNSAFE("test code: fixed test buffers are indexed within their bounds") {
    int values[] = {1, 2, 3, 4, 5};
    reloco::span<int> view(values);

    EXPECT_TRUE(view.contains(3));
    EXPECT_FALSE(view.contains(42));
  }
}

TEST(SpanTest, Sort) {
  RELOCO_UNSAFE("test code: fixed test buffers are indexed within their bounds") {
    int values[] = {5, 3, 1, 4, 2};
    reloco::span<int> view(values);
    view.sort();
    EXPECT_TRUE(std::is_sorted(view.begin(), view.end()));
    EXPECT_EQ(view[0], 1);
    EXPECT_EQ(view[4], 5);
  }
}

TEST(SpanTest, SortBy) {
  RELOCO_UNSAFE("test code: fixed test buffers are indexed within their bounds") {
    int values[] = {5, 3, 1, 4, 2};
    reloco::span<int> view(values);
    view.sort_by([](int a, int b) { return a > b; });
    EXPECT_EQ(view[0], 5);
    EXPECT_EQ(view[4], 1);
  }
}

TEST(SpanTest, SortUnstable) {
  RELOCO_UNSAFE("test code: fixed test buffers are indexed within their bounds") {
    int values[] = {5, 3, 1, 4, 2};
    reloco::span<int> view(values);
    view.sort_unstable();
    EXPECT_TRUE(std::is_sorted(view.begin(), view.end()));
  }
}

TEST(SpanTest, SortIsStableAndMatchesStdForLargeInputs) {
  RELOCO_UNSAFE("test code: indexes stay within the sizes the test set up") {
    struct item {
      int key;
      int seq;
    };
    std::vector<item> items;
    unsigned state = 12345;
    for (int i = 0; i < 1000; ++i) {
      state = state * 1664525u + 1013904223u;
      items.push_back({static_cast<int>((state >> 16) % 37), i});
    }
    reloco::span<item> view(items.data(), items.size());
    view.sort_by([](const item &a, const item &b) { return a.key < b.key; });
    for (std::size_t i = 1; i < items.size(); ++i) {
      ASSERT_LE(items[i - 1].key, items[i].key);
      if (items[i - 1].key == items[i].key) {
        ASSERT_LT(items[i - 1].seq, items[i].seq);
      }
    }
  }
}

TEST(SpanTest, SortByKeyAndCachedKey) {
  RELOCO_UNSAFE("test code: fixed test buffers are indexed within their bounds") {
    int a[] = {-5, 3, -1, 4, 2, -3};
    int b[] = {-5, 3, -1, 4, 2, -3};
    reloco::span<int>(a).sort_by_key([](int v) { return v < 0 ? -v : v; });
    int calls = 0;
    ASSERT_TRUE(reloco::span<int>(b).sort_by_cached_key([&calls](int v) {
      ++calls;
      return v < 0 ? -v : v;
    }));
    EXPECT_EQ(calls, 6);
    reloco::span<int> sa(a);
    reloco::span<int> sb(b);
    const std::vector<int> expected = {-1, 2, 3, -3, 4, -5};
    EXPECT_TRUE(std::equal(sa.begin(), sa.end(), expected.begin()));
    EXPECT_TRUE(std::equal(sb.begin(), sb.end(), expected.begin()));
  }
}

TEST(SpanTest, SortUnstableByAndByKey) {
  RELOCO_UNSAFE("test code: fixed test buffers are indexed within their bounds") {
    int a[] = {5, 3, 1, 4, 2};
    reloco::span<int>(a).sort_unstable_by([](int x, int y) { return x > y; });
    EXPECT_EQ(a[0], 5);
    reloco::span<int>(a).sort_unstable_by_key([](int x) { return x; });
    EXPECT_TRUE(std::is_sorted(std::begin(a), std::end(a)));
  }
}

TEST(SpanTest, BinarySearch) {
  RELOCO_UNSAFE("test code: fixed test buffers are indexed within their bounds") {
    int values[] = {1, 2, 3, 4, 5};
    reloco::span<int> view(values);

    const auto found = view.binary_search(3);
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(*found, 2u);

    EXPECT_FALSE(view.binary_search(42).has_value());
  }
}

TEST(SpanTest, BinarySearchBy) {
  RELOCO_UNSAFE("test code: fixed test buffers are indexed within their bounds") {
    int values[] = {5, 4, 3, 2, 1};
    reloco::span<int> view(values);

    const auto found = view.binary_search_by(3, [](int a, int b) { return a > b; });
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(*found, 2u);

    EXPECT_FALSE(view.binary_search_by(42, [](int a, int b) { return a > b; }).has_value());
  }
}

TEST(SpanTest, BinarySearchByKey) {
  RELOCO_UNSAFE("test code: fixed test buffers are indexed within their bounds") {
    struct item {
      int id;
      int weight;
    };
    item items[] = {{1, 10}, {2, 20}, {3, 30}};
    reloco::span<item> view(items);

    const auto found = view.binary_search_by_key(20, [](const item &i) { return i.weight; });
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(*found, 1u);
    EXPECT_FALSE(view.binary_search_by_key(25, [](const item &i) { return i.weight; }).has_value());
    EXPECT_FALSE(view.binary_search_by_key(99, [](const item &i) { return i.weight; }).has_value());
    EXPECT_FALSE(reloco::span<item>().binary_search_by_key(1, [](const item &i) { return i.id; }).has_value());
  }
}

#if RELOCO_HAS_STD_SPAN
TEST(SpanTest, StdSpanInteroperability) {
  char data[] = "interop_test";
  std::span<char> std_s(data, sizeof(data));

  // Implicit construct from std::span
  reloco::span<char> custom_s(std_s);
  EXPECT_EQ(custom_s.size(), std_s.size());
  EXPECT_EQ(custom_s.data(), std_s.data());

  // Conversion to std::span
  std::span<char> roundtrip = custom_s.operator std::span<char>();
  EXPECT_EQ(roundtrip.data(), data);

  // The std::span views the data, not the reloco span, so converting a temporary is fine.
  static_assert(std::is_convertible_v<reloco::span<char> &&, std::span<char>>);
}
#endif

TEST(SpanTest, ChunkByGroupsRuns) {
  reloco::array<int, 7> data{1, 1, 2, 3, 3, 3, 4};
  reloco::span<const int> s(data);
  auto runs = s.chunk_by([](int a, int b) { return a == b; });
  std::size_t count = 0;
  std::size_t total = 0;
  std::size_t longest = 0;
  for (auto run : runs) {
    ++count;
    total += run.size();
    longest = std::max(longest, run.size());
  }
  EXPECT_EQ(count, 4u);
  EXPECT_EQ(total, 7u);
  EXPECT_EQ(longest, 3u);

  reloco::array<int, 5> asc{1, 2, 4, 3, 5};
  std::size_t ascending_runs = 0;
  reloco::span<const int> asc_span(asc);
  auto asc_runs = asc_span.chunk_by([](int a, int b) { return a < b; });
  for (auto run : asc_runs) {
    (void)run;
    ++ascending_runs;
  }
  EXPECT_EQ(ascending_runs, 2u);

  reloco::span<const int> empty;
  EXPECT_TRUE(empty.chunk_by([](int, int) { return true; }).empty());
}

namespace {
struct wire_header {
  std::uint16_t kind;
  std::uint16_t length;
};
enum class wire_kind : std::uint8_t { ping, pong };
struct wire_flagged {
  bool live;
};
} // namespace

RELOCO_FROM_BYTES(wire_header);

TEST(FromBytesTest, BuiltInAndDeclaredTypes) {
  static_assert(reloco::is_from_bytes_v<std::uint32_t>);
  static_assert(reloco::is_from_bytes_v<const double>);
  static_assert(reloco::is_from_bytes_v<std::byte>);
  static_assert(reloco::is_from_bytes_v<wire_kind>);
  static_assert(reloco::is_from_bytes_v<char[4]>);
  static_assert(reloco::is_from_bytes_v<const wire_header[2]>);
  static_assert(reloco::is_from_bytes_v<reloco::array<wire_header, 3>>);
  static_assert(!reloco::is_from_bytes_v<bool>);
  static_assert(!reloco::is_from_bytes_v<int *>);
  static_assert(!reloco::is_from_bytes_v<wire_flagged>);
  static_assert(!reloco::is_from_bytes_v<reloco::array<bool, 2>>);
  SUCCEED();
}

TEST(FromBytesTest, TryCastToDeclaredType) {
  alignas(wire_header) reloco::array<std::byte, 8> raw{};
  raw[0] = std::byte{1};
  const reloco::span<const std::byte> bytes(raw);
  auto headers = bytes.try_cast_to<const wire_header>();
  ASSERT_TRUE(headers);
  EXPECT_EQ(headers->size(), 2U);
}

TEST(FromBytesTest, OneObjectAsASpan) {
  std::uint32_t value = 7;
  const reloco::span<std::uint32_t> one = reloco::from_ref(value);
  ASSERT_EQ(one.size(), 1U);
  one[0] = 9;
  EXPECT_EQ(value, 9U);
}

TEST(FromBytesTest, BytesOfMutWritesTheObject) {
  std::uint16_t value = 0;
  const reloco::span<std::byte> bytes = reloco::bytes_of_mut(value);
  ASSERT_EQ(bytes.size(), sizeof(value));
  bytes[0] = std::byte{0xff};
  bytes[1] = std::byte{0xff};
  EXPECT_EQ(value, 0xffffU);
}

TEST(FromBytesTest, ReadFromPrefix) {
  reloco::array<std::byte, 5> raw{};
  raw[1] = std::byte{3}; // unaligned: the value is copied out, not viewed
  raw[2] = std::byte{3};
  const reloco::span<const std::byte> bytes(raw);
  auto value = reloco::read_from_prefix<std::uint16_t>(bytes.subspan(1, 4));
  ASSERT_TRUE(value);
  EXPECT_EQ(*value, 0x0303U);
  EXPECT_FALSE(reloco::read_from_prefix<std::uint64_t>(bytes));
}

TEST(SpanRustTest, SplitInclusiveAndRsplitn) {
  reloco::array<int, 6> data{1, 0, 2, 3, 0, 4};
  const reloco::span<int> s = data.as_span();
  const auto is_zero = [](const int &x) noexcept { return x == 0; };
  std::vector<std::size_t> sizes;
  for (const reloco::span<int> piece : s.split_inclusive(is_zero))
    sizes.push_back(piece.size());
  EXPECT_EQ(sizes, (std::vector<std::size_t>{2, 3, 1}));
  sizes.clear();
  for (const reloco::span<int> piece : s.rsplit_inclusive(is_zero))
    sizes.push_back(piece.size());
  EXPECT_EQ(sizes, (std::vector<std::size_t>{1, 3, 2}));
  sizes.clear();
  for (const reloco::span<int> piece : s.rsplitn(2, is_zero))
    sizes.push_back(piece.size());
  EXPECT_EQ(sizes, (std::vector<std::size_t>{1, 4}));
  reloco::array<int, 2> ends{5, 0};
  sizes.clear();
  for (const reloco::span<int> piece : ends.as_span().split_inclusive(is_zero))
    sizes.push_back(piece.size());
  EXPECT_EQ(sizes, (std::vector<std::size_t>{2})); // a final match ends the last piece
  int count = 0;
  for (const reloco::span<int> piece : reloco::span<int>().split_inclusive(is_zero)) {
    (void)piece;
    ++count;
  }
  EXPECT_EQ(count, 0);
}

TEST(SpanRustTest, RchunksExactTrimEscape) {
  reloco::array<int, 5> data{1, 2, 3, 4, 5};
  std::vector<int> firsts;
  for (const reloco::span<int> chunk : data.as_span().rchunks_exact(2))
    firsts.push_back(chunk.front());
  EXPECT_EQ(firsts, (std::vector<int>{4, 2}));
  EXPECT_EQ(data.as_span().rchunks_exact_remainder(2).size(), 1u);

  reloco::array<unsigned char, 6> text{' ', 'a', '\n', 'b', '\v', '\t'};
  const auto trimmed = reloco::span<const unsigned char>(text.as_span()).trim_ascii();
  EXPECT_EQ(trimmed.size(), 4u); // '\v' is not ASCII whitespace in Rust
  reloco::array<unsigned char, 4> raw{'a', '\n', 0x9d, '"'};
  std::string escaped;
  for (const char c : reloco::span<const unsigned char>(raw.as_span()).escape_ascii())
    escaped += c;
  EXPECT_EQ(escaped, "a\\n\\x9d\\\"");
}

TEST(SpanRustTest, DisjointMutSelectByKeyFlattenJoin) {
  reloco::array<int, 4> data{4, 3, 2, 1};
  const reloco::span<int> s = data.as_span();
  auto refs = s.try_get_disjoint_mut(reloco::array<std::size_t, 2>{0, 3});
  ASSERT_TRUE(refs);
  std::swap(*(*refs)[0], *(*refs)[1]);
  EXPECT_EQ(data[0], 1);
  EXPECT_EQ(data[3], 4);
  EXPECT_EQ(s.try_get_disjoint_mut(reloco::array<std::size_t, 2>{1, 1}).error(), reloco::error::invalid_argument);
  EXPECT_EQ(s.try_get_disjoint_mut(reloco::array<std::size_t, 1>{4}).error(), reloco::error::out_of_bounds);

  auto [low, nth, high] = s.select_nth_unstable_by_key(1, [](const int &x) noexcept { return -x; });
  EXPECT_EQ(nth, 3);
  EXPECT_EQ(low.size(), 1u);
  EXPECT_EQ(high.size(), 2u);

  reloco::array<reloco::array<int, 2>, 2> grid{reloco::array<int, 2>{1, 2}, reloco::array<int, 2>{3, 4}};
  const reloco::span<int> flat = reloco::as_flattened(grid.as_span());
  ASSERT_EQ(flat.size(), 4u);
  EXPECT_EQ(flat[2], 3);

  reloco::array<int, 2> a{1, 2};
  reloco::array<int, 1> b{3};
  reloco::array<reloco::span<const int>, 2> parts{reloco::span<const int>(a.as_span()),
                                                  reloco::span<const int>(b.as_span())};
  const reloco::span<const reloco::span<const int>> slices = parts.as_span();
  auto joined = slices.try_join(reloco::array<int, 1>{0});
  ASSERT_TRUE(joined);
  ASSERT_EQ(joined->size(), 4u);
  EXPECT_EQ((*joined)[2], 0);
  auto concatenated = slices.try_concat();
  ASSERT_TRUE(concatenated);
  EXPECT_EQ(concatenated->size(), 3u);
}

TEST(SpanTest, ChunksByNumber) {
  const reloco::array<int, 7> all{0, 1, 2, 3, 4, 5, 6};
  const reloco::span<const int> s = all.as_span();
  EXPECT_EQ(s.nth_chunk(1, 3)[0], 3);
  EXPECT_EQ(s.nth_chunk(1, 3).size(), 3U);
  EXPECT_EQ(s.first_chunks(2, 3).size(), 6U);
  EXPECT_EQ(s.skip_chunks(2, 3).size(), 1U);
  EXPECT_EQ(s.skip_chunks(2, 3)[0], 6);
  EXPECT_EQ(s.skip_chunks(0, 3).size(), 7U);
}

TEST(SpanDeathTest, ChunksOutsideTheSpan) {
  const reloco::array<int, 7> all{};
  const reloco::span<const int> s = all.as_span();
  EXPECT_DEATH((void)s.nth_chunk(2, 3), "");
  EXPECT_DEATH((void)s.nth_chunk(SIZE_MAX / 2 + 1, 2), ""); // the product is 0 once wrapped
  EXPECT_DEATH((void)s.skip_chunks(SIZE_MAX / 2 + 1, 2), "");
  EXPECT_DEATH((void)s.first_chunks(SIZE_MAX / 2 + 1, 2), "");
}
