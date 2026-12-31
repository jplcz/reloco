// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// A container that was given an allocator hands it on to the elements that it makes, whichever function makes them:
// nothing of it comes from the default allocator. The elements here are vectors, which remember their allocator.

#include <gtest/gtest.h>
#include <reloco/allocator.hpp>
#include <reloco/boxed_slice.hpp>
#include <reloco/btree_map.hpp>
#include <reloco/cow.hpp>
#include <reloco/range.hpp>
#include <reloco/ring_buffer.hpp>
#include <reloco/sso_string.hpp>
#include <reloco/sso_vec_deque.hpp>
#include <reloco/sso_vector.hpp>
#include <reloco/string.hpp>
#include <reloco/string_view.hpp>
#include <reloco/tree_map.hpp>
#include <reloco/vec_deque.hpp>
#include <reloco/vector.hpp>

#include <atomic>
#include <cstddef>
#include <cstdlib>
#include <utility>

namespace {

struct given_tag {};
std::atomic<int> given{0};

} // namespace

template <> struct reloco::allocator_traits<given_tag> {
  using context_type = void;
  static reloco::result<reloco::mem_block> allocate(std::size_t bytes, std::size_t alignment) noexcept {
    RELOCO_UNSAFE("a test allocator over malloc: it returns null for alignments malloc cannot give") {
      void *p = alignment <= alignof(std::max_align_t) ? std::malloc(bytes == 0 ? 1 : bytes) : nullptr;
      if (p == nullptr) {
        return reloco::unexpected(reloco::error::allocation_failed);
      }
      ++given;
      return reloco::mem_block{p, bytes};
    }
  }
  static void deallocate(void *p, std::size_t) noexcept {
    RELOCO_UNSAFE("p came from this allocator's malloc and is freed once") { std::free(p); }
  }
};

namespace {

using reloco::allocator_ref;
using inner = reloco::vector<int>;
constexpr std::size_t sixteen = 16;

// Copied by a function that takes the allocator, as elements are that are appended from a span.
struct copied {
  inner values;
  explicit copied(inner v) noexcept : values(std::move(v)) {}
  static reloco::result<copied> try_allocate(allocator_ref alloc RELOCO_LIFETIMEBOUND, int count) noexcept {
    auto v = inner::try_allocate_sized(alloc, static_cast<std::size_t>(count));
    if (!v) {
      return reloco::unexpected(v.error());
    }
    return copied(std::move(*v));
  }
};

// The number of blocks that @p make takes from the given allocator.
template <typename F> int taken(F &&make) {
  const int before = given;
  EXPECT_TRUE(make());
  return given - before;
}

template <typename Container> void emplaces_from_its_allocator() {
  const allocator_ref alloc(given_tag{});
  Container c(alloc);
  ASSERT_TRUE(c.try_reserve(4));
  EXPECT_EQ(taken([&] { return c.try_emplace_back(sixteen).has_value(); }), 1); // there is room
  EXPECT_EQ(taken([&] { return c.try_emplace_back().has_value(); }), 0);
  EXPECT_EQ(taken([&] { return c.back().try_push_back(1).has_value(); }), 1); // the element kept the allocator
  while (c.size() < c.capacity()) {
    ASSERT_TRUE(c.try_emplace_back());
  }
  EXPECT_EQ(taken([&] { return c.try_emplace_back(sixteen).has_value(); }), 2); // it grows as well
}

TEST(AllocatorPropagationTest, VectorHandsItsAllocatorToEmplacedElements) {
  emplaces_from_its_allocator<reloco::vector<inner>>();
}
TEST(AllocatorPropagationTest, SsoVectorHandsItsAllocatorToEmplacedElements) {
  emplaces_from_its_allocator<reloco::sso_vector<inner, 2>>();
}
TEST(AllocatorPropagationTest, VecDequeHandsItsAllocatorToEmplacedElements) {
  emplaces_from_its_allocator<reloco::vec_deque<inner>>();
}
TEST(AllocatorPropagationTest, SsoVecDequeHandsItsAllocatorToEmplacedElements) {
  emplaces_from_its_allocator<reloco::sso_vec_deque<inner, 2>>();
}

TEST(AllocatorPropagationTest, VecDequeHandsItsAllocatorToElementsAtTheFront) {
  const allocator_ref alloc(given_tag{});
  reloco::vec_deque<inner> d(alloc);
  ASSERT_TRUE(d.try_reserve(4));
  EXPECT_EQ(taken([&] { return d.try_emplace_front(sixteen).has_value(); }), 1);
}

TEST(AllocatorPropagationTest, VecDequeClonesIntoItsOwnAllocator) {
  const allocator_ref alloc(given_tag{});
  reloco::vec_deque<inner> d(alloc);
  ASSERT_TRUE(d.try_emplace_back());
  ASSERT_TRUE(d.back().try_push_back(7));
  const int before = given;
  auto copy = d.try_clone();
  ASSERT_TRUE(copy);
  EXPECT_EQ(given - before, 2); // the buffer and the element
  EXPECT_EQ((*copy)[0][0], 7);
}

TEST(AllocatorPropagationTest, ElementsMadeByAFactoryGetTheAllocator) {
  const allocator_ref alloc(given_tag{});
  reloco::vector<copied> v(alloc);
  ASSERT_TRUE(v.try_reserve(1));
  EXPECT_EQ(taken([&] { return v.try_emplace_back(3).has_value(); }), 1);
  EXPECT_EQ(v[0].values.size(), 3U);
}

TEST(AllocatorPropagationTest, ConvertedContainersStayInTheAllocator) {
  const allocator_ref alloc(given_tag{});
  auto v = inner::try_allocate_sized(alloc, 3);
  ASSERT_TRUE(v);
  EXPECT_EQ(taken([&] { return v->try_convert_to<reloco::boxed_slice<int>>().has_value(); }), 1);
  auto slice = v->try_convert_to<reloco::boxed_slice<int>>();
  ASSERT_TRUE(slice);
  EXPECT_EQ(taken([&] { return slice->try_convert_to<inner>().has_value(); }), 1);
  EXPECT_EQ(taken([&] { return v->try_drain<inner>(reloco::range<std::size_t>{0, 1}).has_value(); }), 1);

  const reloco::string_view long_text = "a text that is too long for a string to keep inside itself, on every platform";
  auto s = reloco::string::try_allocate(alloc, long_text);
  ASSERT_TRUE(s);
  EXPECT_EQ(taken([&] { return s->try_convert_to<reloco::sso_string>().has_value(); }), 1);
  auto kept = s->try_convert_to<reloco::sso_string>();
  ASSERT_TRUE(kept);
  EXPECT_EQ(taken([&] { return kept->try_convert_to<reloco::string>().has_value(); }), 1);
}

template <typename Map> void takes_keys_and_values() {
  const allocator_ref alloc(given_tag{});
  for (const bool keys : {true, false}) {
    auto m = Map::try_allocate(alloc);
    ASSERT_TRUE(m);
    ASSERT_TRUE(m->try_insert(1, 2));
    const int before = given;
    const auto out = keys ? std::move(*m).template into_keys<inner>() : std::move(*m).template into_values<inner>();
    ASSERT_TRUE(out);
    EXPECT_EQ(given - before, 1);
  }
}
TEST(AllocatorPropagationTest, KeysAndValuesOfMapsStayInTheAllocator) {
  takes_keys_and_values<reloco::tree_map<int, int>>();
  takes_keys_and_values<reloco::btree_map<int, int>>();
}

TEST(AllocatorPropagationTest, TheCopyOfACowKeepsTheAllocator) {
  const allocator_ref alloc(given_tag{});
  const auto v = inner::try_allocate_sized(alloc, 3);
  ASSERT_TRUE(v);
  const reloco::cow<inner> borrowed(*v, alloc);
  auto copy = borrowed.try_clone();
  ASSERT_TRUE(copy);
  EXPECT_EQ(taken([&] { return copy->try_clone().has_value(); }), 1); // the copy of the copy as well
}

TEST(AllocatorPropagationTest, RingBuffersCloneIntoTheirAllocator) {
  const allocator_ref alloc(given_tag{});
  reloco::ring_buffer<int> r(alloc);
  ASSERT_TRUE(r.try_push_back(1));
  EXPECT_EQ(taken([&] { return r.try_clone().has_value(); }), 1);
}

} // namespace
