// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

// `reallocate` is optional for an allocator (allocator_traits): containers that grow by resizing their buffer must
// fall back to allocate + copy + deallocate when it is missing. Found by fuzzing: a vector<std::byte> on such an
// allocator stopped growing at its first capacity with error::unsupported_operation.

#include <gtest/gtest.h>
#include <reloco/allocator.hpp>
#include <reloco/json.hpp>
#include <reloco/ring_buffer.hpp>
#include <reloco/sso_string.hpp>
#include <reloco/string.hpp>
#include <reloco/vec_deque.hpp>
#include <reloco/vector.hpp>

#include <cstdlib>
#include <string>

namespace {

struct allocate_only_tag {};
long outstanding = 0;

} // namespace

template <> struct reloco::allocator_traits<allocate_only_tag> {
  using context_type = void;
  static reloco::result<reloco::mem_block> allocate(std::size_t bytes, std::size_t alignment) noexcept {
    RELOCO_UNSAFE("a test allocator over malloc: it returns null for alignments malloc cannot give") {
      void *p = alignment <= alignof(std::max_align_t) ? std::malloc(bytes == 0 ? 1 : bytes) : nullptr;
      if (p == nullptr) {
        return reloco::unexpected(reloco::error::allocation_failed);
      }
      ++outstanding;
      return reloco::mem_block{p, bytes};
    }
  }
  static void deallocate(void *p, std::size_t) noexcept {
    RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
      --outstanding;
      RELOCO_UNSAFE("p came from this allocator's malloc and is freed once") { std::free(p); }
    }
  }
};

namespace {

class NoReallocateTest : public ::testing::Test {
protected:
  void SetUp() override {
    RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
      outstanding = 0;
      ASSERT_FALSE(alloc.ref().can_reallocate());
    }
  }
  void TearDown() override {
    RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
      EXPECT_EQ(outstanding, 0);
    }
  }

  reloco::allocator<allocate_only_tag> alloc;
};

TEST_F(NoReallocateTest, VectorOfRelocatableElementsGrowsAndShrinks) {
  auto v = reloco::vector<int>::try_allocate(alloc.ref());
  ASSERT_TRUE(v);
  for (int i = 0; i < 1000; ++i) {
    ASSERT_TRUE(v->try_push_back(i)) << i;
  }
  for (int i = 0; i < 1000; ++i) {
    ASSERT_EQ((*v)[static_cast<std::size_t>(i)], i);
  }
  while (v->size() > 10) {
    ASSERT_TRUE(v->try_pop_back());
  }
  ASSERT_TRUE(v->shrink_to_fit());
  EXPECT_EQ((*v)[9], 9);
}

TEST_F(NoReallocateTest, VecDequeGrowsAcrossTheWrap) {
  auto d = reloco::vec_deque<int>::try_allocate(alloc.ref());
  ASSERT_TRUE(d);
  for (int i = 0; i < 300; ++i) {
    ASSERT_TRUE(i % 2 == 0 ? d->try_push_back(i) : d->try_push_front(i)) << i;
  }
  EXPECT_EQ(d->size(), 300U);
}

TEST_F(NoReallocateTest, StringsGrowAndShrink) {
  RELOCO_UNSAFE("test code: pointers and iterators passed come from the same live container") {
    auto s = reloco::string::try_allocate(alloc.ref());
    ASSERT_TRUE(s);
    auto sso = reloco::sso_string::try_allocate(alloc.ref());
    ASSERT_TRUE(sso);
    std::string expect;
    for (int i = 0; i < 200; ++i) {
      ASSERT_TRUE(s->try_append(reloco::string_view("abc")));
      ASSERT_TRUE(sso->try_append(reloco::string_view("abc")));
      expect += "abc";
    }
    EXPECT_EQ(std::string(s->data(), s->size()), expect);
    EXPECT_EQ(std::string(sso->data(), sso->size()), expect);
    ASSERT_TRUE(s->shrink_to_fit());
    ASSERT_TRUE(sso->shrink_to_fit());
    EXPECT_EQ(std::string(s->data(), s->size()), expect);
    EXPECT_EQ(std::string(sso->data(), sso->size()), expect);
  }
}

TEST_F(NoReallocateTest, RingBufferGrowsAcrossTheWrap) {
  reloco::ring_buffer<char> rb(alloc.ref());
  ASSERT_TRUE(rb.try_reserve(8));
  const std::string chunk = "0123456";
  ASSERT_TRUE(rb.try_write(reloco::span<const char>(chunk.data(), chunk.size())));
  for (int i = 0; i < 4; ++i) {
    ASSERT_TRUE(rb.try_pop_front());
  }
  // try_write does not grow: 4 more bytes fit in the 5 free ones, wrapping around the end.
  ASSERT_TRUE(rb.try_write(reloco::span<const char>(chunk.data(), 4)));
  ASSERT_TRUE(rb.try_reserve(64)); // grows with the contents wrapped
  std::string rest;
  while (auto c = rb.try_pop_front()) {
    rest += *c;
  }
  EXPECT_EQ(rest, "4560123");
}

TEST_F(NoReallocateTest, JsonToCbor) {
  auto doc = reloco::json::parse(R"({"a":[1,2,3,4,5,6,7,8,9,10],"b":"a string long enough to grow"})", alloc.ref());
  ASSERT_TRUE(doc);
  auto cbor = doc->to_cbor(alloc.ref());
  ASSERT_TRUE(cbor);
  auto back = reloco::json::from_cbor(reloco::span<const std::byte>(cbor->data(), cbor->size()), alloc.ref());
  ASSERT_TRUE(back);
  EXPECT_EQ(*back, *doc);
  auto text = doc->dump(alloc.ref());
  ASSERT_TRUE(text);
}

} // namespace
