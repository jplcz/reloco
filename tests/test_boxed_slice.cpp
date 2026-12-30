// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/allocator.hpp>
#include <reloco/boxed_slice.hpp>
#include <reloco/inline_vector.hpp>
#include <reloco/sso_vector.hpp>
#include <reloco/vector.hpp>

#include <cstddef>
#include <cstdint>
#include <utility>

using reloco::boxed_slice;
using reloco::error;
using reloco::vector;

namespace {

// Every allocation request fails, exercising try_allocate's failure path.
struct exhausted_allocator_tag {};

} // namespace

template <> struct reloco::allocator_traits<exhausted_allocator_tag> {
  using context_type = void;

  static reloco::result<reloco::mem_block> allocate(std::size_t, std::size_t) noexcept {
    return reloco::unexpected(reloco::error::allocation_failed);
  }

  static void deallocate(void *, std::size_t) noexcept {}
};

TEST(BoxedSliceTest, TryCreateFromCopiesSpan) {
  RELOCO_UNSAFE("test code: fixed test buffers are indexed within their bounds") {
    const int src[] = {7, 8, 9};
    auto s = boxed_slice<int>::try_create_from(reloco::span<const int>(src, 3));
    ASSERT_TRUE(s);
    EXPECT_EQ(s->size(), 3u);
    EXPECT_EQ((*s)[1], 8);
    auto empty = boxed_slice<int>::try_create_from({});
    ASSERT_TRUE(empty);
    EXPECT_TRUE(empty->empty());
  }
}

TEST(BoxedSliceTest, AsSpanViewsTheElements) {
  auto s = boxed_slice<int>::try_create(3, 5);
  ASSERT_TRUE(s);
  const reloco::span<int> view = s->as_span();
  EXPECT_EQ(view.size(), 3u);
  view[2] = 9;
  EXPECT_EQ(std::as_const(*s).as_span()[2], 9);
  const boxed_slice<int> empty;
  EXPECT_TRUE(empty.as_span().empty());
}

TEST(BoxedSliceTest, DefaultConstructedIsEmpty) {
  boxed_slice<int> bs;
  EXPECT_TRUE(bs.empty());
  EXPECT_EQ(bs.size(), 0u);
  EXPECT_EQ(bs.data(), nullptr);
}

TEST(BoxedSliceTest, TryCreateDefaultConstructsEachElement) {
  auto res = boxed_slice<int>::try_create(5);
  ASSERT_TRUE(res.has_value());
  boxed_slice<int> bs = std::move(res.value());
  EXPECT_EQ(bs.size(), 5u);
  for (std::size_t i = 0; i < bs.size(); ++i) {
    EXPECT_EQ(bs[i], 0);
  }
}

TEST(BoxedSliceTest, TryCreateWithFillValue) {
  auto res = boxed_slice<int>::try_create(3, 7);
  ASSERT_TRUE(res.has_value());
  boxed_slice<int> bs = std::move(res.value());
  ASSERT_EQ(bs.size(), 3u);
  for (int v : bs) {
    EXPECT_EQ(v, 7);
  }
}

TEST(BoxedSliceTest, TryAllocateAlignedPlacesTheBlockOnTheBoundary) {
  auto s = reloco::boxed_slice<std::byte>::try_allocate_aligned(reloco::default_allocator(), 100, std::byte{7}, 4096);
  ASSERT_TRUE(s.has_value());
  ASSERT_EQ(s->size(), 100u);
  RELOCO_UNSAFE("only the address is inspected") {
    EXPECT_EQ(reinterpret_cast<std::uintptr_t>(s->data()) % 4096, 0u);
  }
  for (std::size_t i = 0; i < s->size(); ++i)
    EXPECT_EQ((*s)[i], std::byte{7});
}

TEST(BoxedSliceTest, TryAllocateAlignedRejectsABadAlignment) {
  EXPECT_EQ(reloco::boxed_slice<int>::try_allocate_aligned(reloco::default_allocator(), 4, 0, 3).error(),
            reloco::error::invalid_argument);
  EXPECT_EQ(reloco::boxed_slice<int>::try_allocate_aligned(reloco::default_allocator(), 4, 0, 1).error(),
            reloco::error::invalid_argument);
}

TEST(BoxedSliceTest, TryCreateZeroDoesNotAllocate) {
  auto res = boxed_slice<int>::try_create(0);
  ASSERT_TRUE(res.has_value());
  EXPECT_TRUE(res->empty());
  EXPECT_EQ(res->data(), nullptr);
}

TEST(BoxedSliceTest, TryAllocateReportsAllocationFailure) {
  reloco::allocator<exhausted_allocator_tag> alloc;
  auto res = boxed_slice<int>::try_allocate(alloc.ref(), 4);
  ASSERT_FALSE(res.has_value());
  EXPECT_EQ(res.error(), error::allocation_failed);
}

TEST(BoxedSliceTest, TryFromVectorMovesElementsAndShrinksToExactSize) {
  auto v_res = vector<int>::try_create();
  ASSERT_TRUE(v_res.has_value());
  vector<int> v = std::move(v_res.value());
  for (int x : {1, 2, 3, 4}) {
    ASSERT_TRUE(v.try_push_back(x).has_value());
  }

  auto res = boxed_slice<int>::try_from_vector(std::move(v));
  ASSERT_TRUE(res.has_value());
  boxed_slice<int> bs = std::move(res.value());
  ASSERT_EQ(bs.size(), 4u);
  EXPECT_EQ(bs[0], 1);
  EXPECT_EQ(bs[3], 4);
}

TEST(BoxedSliceTest, TryFromVectorOfEmptyVectorIsEmpty) {
  auto v_res = vector<int>::try_create();
  vector<int> v = std::move(v_res.value());
  auto res = boxed_slice<int>::try_from_vector(std::move(v));
  ASSERT_TRUE(res.has_value());
  EXPECT_TRUE(res->empty());
}

TEST(BoxedSliceTest, TryFromVectorAcceptsOtherVectorFlavours) {
  reloco::sso_vector<int, 4> sv;
  ASSERT_TRUE(sv.try_push_back(7).has_value());
  ASSERT_TRUE(sv.try_push_back(8).has_value());
  auto a = boxed_slice<int>::try_from_vector(std::move(sv));
  ASSERT_TRUE(a.has_value());
  ASSERT_EQ(a->size(), 2u);
  EXPECT_EQ((*a)[1], 8);

  reloco::inline_vector<int, 4> iv;
  ASSERT_TRUE(iv.try_push_back(5).has_value());
  auto b = boxed_slice<int>::try_from_vector(std::move(iv));
  ASSERT_TRUE(b.has_value());
  ASSERT_EQ(b->size(), 1u);
  EXPECT_EQ((*b)[0], 5);
}

TEST(BoxedSliceTest, TryAtChecksBounds) {
  auto res = boxed_slice<int>::try_create(2, 9);
  boxed_slice<int> bs = std::move(res.value());
  EXPECT_TRUE(bs.try_at(0).has_value());
  auto oob = bs.try_at(5);
  ASSERT_FALSE(oob.has_value());
  EXPECT_EQ(oob.error(), error::out_of_bounds);
}

TEST(BoxedSliceTest, FrontAndBack) {
  auto res = boxed_slice<int>::try_create(3, 0);
  boxed_slice<int> bs = std::move(res.value());
  bs[0] = 10;
  bs[2] = 30;
  EXPECT_EQ(bs.front(), 10);
  EXPECT_EQ(bs.back(), 30);
}

TEST(BoxedSliceTest, MoveConstructionTransfersOwnership) {
  // Inspects the moved-from object on purpose: reloco defines its state after a move (empty, null), which safe code
  // never reads.

  auto res = boxed_slice<int>::try_create(2, 5);
  boxed_slice<int> bs = std::move(res.value());
  boxed_slice<int> bs2 = std::move(bs);
  EXPECT_EQ(bs2.size(), 2u);
}

TEST(BoxedSliceTest, MoveAssignmentReleasesPreviousStorage) {
  // Inspects the moved-from object on purpose: reloco defines its state after a move (empty, null), which safe code
  // never reads.

  auto res1 = boxed_slice<int>::try_create(2, 1);
  auto res2 = boxed_slice<int>::try_create(3, 2);
  boxed_slice<int> bs1 = std::move(res1.value());
  boxed_slice<int> bs2 = std::move(res2.value());
  bs1 = std::move(bs2);
  EXPECT_EQ(bs1.size(), 3u);
}

TEST(BoxedSliceTest, IsTriviallyRelocatable) {
  static_assert(reloco::is_trivially_relocatable<boxed_slice<int>>::value,
                "boxed_slice<int> should be trivially relocatable");
}

// A count whose size in bytes does not fit asks for no memory at all: the product used to wrap to a small block.
TEST(BoxedSliceTest, CountsWhoseBytesDoNotFitAreRefused) {
  const std::size_t wraps = SIZE_MAX / sizeof(std::uint64_t) + 2; // 8 bytes once wrapped
  const auto alloc = reloco::default_allocator();
  EXPECT_EQ(boxed_slice<std::uint64_t>::try_create(wraps).error(), error::integer_overflow);
  EXPECT_EQ(boxed_slice<std::uint64_t>::try_create(wraps, 7U).error(), error::integer_overflow);
  EXPECT_FALSE(boxed_slice<std::uint64_t>::try_allocate_aligned(alloc, wraps, 7U, 64));
}
