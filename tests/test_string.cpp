// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include "test_cell.hpp"

#include <gtest/gtest.h>
#include <reloco/allocator.hpp>
#include <reloco/default_allocator.hpp>
#include <reloco/heap_allocator.hpp>
#include <reloco/inline_string.hpp>
#include <reloco/span.hpp>
#include <reloco/sso_string.hpp>
#include <reloco/string.hpp>
#include <reloco/unique_ptr.hpp>

#include <array>
#include <cstddef>
#include <string>
#include <utility>

using reloco::error;
using reloco::string;
using reloco::string_view;

TEST(StringTest, TryConvertToOtherOwners) {
  auto s = reloco::string::try_create(reloco::string_view("hello"));
  ASSERT_TRUE(s);
  auto sso = s->try_convert_to<reloco::sso_string>();
  ASSERT_TRUE(sso);
  EXPECT_EQ(sso->view(), reloco::string_view("hello"));
  auto back = sso->try_convert_to<reloco::string>();
  ASSERT_TRUE(back);
  EXPECT_EQ(back->view(), reloco::string_view("hello"));
  auto fixed = back->try_convert_to<reloco::inline_string<8>>();
  ASSERT_TRUE(fixed);
  EXPECT_EQ(fixed->view(), reloco::string_view("hello"));
  auto tiny = back->try_convert_to<reloco::inline_string<3>>();
  EXPECT_FALSE(tiny);
}

TEST(StringTest, AssigningEmptyKeepsTheStringTerminated) {
  auto s = reloco::string::try_create("abc");
  ASSERT_TRUE(s);
  ASSERT_TRUE(s->try_assign(""));
  EXPECT_TRUE(s->empty());

  RELOCO_UNSAFE("unsafe_c_str of a live empty string points at its NUL terminator") {
    EXPECT_STREQ(s->unsafe_c_str(), "");
  } // was "abc": the old characters stayed unterminated
}

TEST(StringTest, InsertGrowsOnlyWhenFull) {
  // Each try_insert used to double the capacity even with room to spare: 40 inserts asked for terabytes.
  reloco::string s;
  reloco::sso_string t;
  for (int i = 0; i < 40; ++i) {
    ASSERT_TRUE(s.try_insert(0, "x"));
    ASSERT_TRUE(t.try_insert(0, "x"));
  }
  EXPECT_LE(s.capacity(), 128U);
  EXPECT_LE(t.capacity(), 128U);
}

TEST(StringTest, TryConcatJoinsPartsWithOneAllocation) {
  auto s =
      reloco::string::try_concat(reloco::string_view("dir"), reloco::string_view("/"), reloco::string_view("file"));
  ASSERT_TRUE(s);
  EXPECT_EQ(s->view(), reloco::string_view("dir/file"));
}

TEST(StringTest, TryAppendAllHandlesAliasingViews) {
  auto s = reloco::string::try_create(reloco::string_view("ab"));
  ASSERT_TRUE(s);
  ASSERT_TRUE(s->try_append_all(test_alias(s->view()), reloco::string_view("-"), test_alias(s->view())));
  EXPECT_EQ(s->view(), reloco::string_view("abab-ab"));
}

TEST(StringTest, AppendAllOfNothing) {
  reloco::string s; // without a buffer
  ASSERT_TRUE(s.try_append_all(reloco::string_view(), reloco::string_view("")));
  EXPECT_TRUE(s.empty());
}

TEST(StringTest, TryJoinInsertsSeparatorsBetweenItems) {
  RELOCO_UNSAFE("test code: fixed test buffers are indexed within their bounds") {
    const reloco::string_view parts[] = {"a", "b", "c"};
    auto s = reloco::string::try_join(parts, ", ");
    ASSERT_TRUE(s);
    EXPECT_EQ(s->view(), reloco::string_view("a, b, c"));
    auto empty = reloco::string::try_join(std::array<reloco::string_view, 0>{}, ",");
    ASSERT_TRUE(empty);
    EXPECT_TRUE(empty->empty());
  }
}

TEST(StringTest, DefaultConstructedIsEmpty) {
  string s;
  EXPECT_TRUE(s.empty());
  EXPECT_EQ(s.size(), 0u);
  EXPECT_EQ(s.capacity(), 0u);
  EXPECT_STREQ(s.data(), "");
}

TEST(StringTest, StringViewTryToStringCopies) {
  const reloco::string_view sv("hello");
  auto s = sv.try_to_string();
  ASSERT_TRUE(s);
  EXPECT_EQ(s->view(), "hello");
}

TEST(StringTest, TryCreateFromView) {
  auto s = string::try_create(string_view("hello"));
  ASSERT_TRUE(s);
  EXPECT_EQ(s->size(), 5u);
  EXPECT_EQ(s->view(), "hello");
}

TEST(StringTest, TryAllocateUsesExplicitAllocator) {
  reloco::allocator_ref heap = reloco::allocator<reloco::heap_allocator_tag>::ref();
  auto s = string::try_allocate(heap, string_view("world"));
  ASSERT_TRUE(s);
  EXPECT_EQ(s->view(), "world");
}

TEST(StringTest, TryAppendGrowsAndConcatenates) {
  auto s = string::try_create();
  ASSERT_TRUE(s);
  ASSERT_TRUE(s->try_append(string_view("foo")));
  ASSERT_TRUE(s->try_append(string_view("bar")));
  EXPECT_EQ(s->view(), "foobar");
  EXPECT_STREQ(s->data(), "foobar");
}

TEST(StringTest, TryAppendEmptyViewIsNoop) {
  auto s = string::try_create(string_view("abc"));
  ASSERT_TRUE(s);
  ASSERT_TRUE(s->try_append(string_view()));
  EXPECT_EQ(s->view(), "abc");
}

TEST(StringTest, TryReserveGrowsCapacityWithoutChangingSize) {
  auto s = string::try_create(string_view("hi"));
  ASSERT_TRUE(s);
  ASSERT_TRUE(s->try_reserve(64));
  EXPECT_GE(s->capacity(), 64u);
  EXPECT_EQ(s->size(), 2u);
  EXPECT_EQ(s->view(), "hi");
}

TEST(StringTest, TryAssignReplacesContent) {
  auto s = string::try_create(string_view("first"));
  ASSERT_TRUE(s);
  ASSERT_TRUE(s->try_assign(string_view("second-longer")));
  EXPECT_EQ(s->view(), "second-longer");
}

TEST(StringTest, TryPushBackAndPopBack) {
  auto s = string::try_create();
  ASSERT_TRUE(s);
  ASSERT_TRUE(s->try_push_back('a'));
  ASSERT_TRUE(s->try_push_back('b'));
  EXPECT_EQ(s->view(), "ab");
  s->pop_back();
  EXPECT_EQ(s->view(), "a");
}

TEST(StringTest, TryPopBackFailsOnEmpty) {
  auto s = string::try_create();
  ASSERT_TRUE(s);
  auto res = s->try_pop_back();
  ASSERT_FALSE(res);
  EXPECT_EQ(res.error(), error::container_empty);
}

TEST(StringTest, TryInsertShiftsTail) {
  auto s = string::try_create(string_view("ac"));
  ASSERT_TRUE(s);
  ASSERT_TRUE(s->try_insert(1, string_view("b")));
  EXPECT_EQ(s->view(), "abc");
}

TEST(StringTest, TryInsertOutOfBoundsFails) {
  auto s = string::try_create(string_view("ac"));
  ASSERT_TRUE(s);
  auto res = s->try_insert(10, string_view("x"));
  ASSERT_FALSE(res);
  EXPECT_EQ(res.error(), error::out_of_bounds);
}

TEST(StringTest, EraseAndTryErase) {
  auto s = string::try_create(string_view("abcdef"));
  ASSERT_TRUE(s);
  s->erase(1, 2);
  EXPECT_EQ(s->view(), "adef");

  auto ok = s->try_erase(0, 1);
  ASSERT_TRUE(ok);
  EXPECT_EQ(s->view(), "def");

  auto failed = s->try_erase(100);
  ASSERT_FALSE(failed);
  EXPECT_EQ(failed.error(), error::out_of_bounds);
}

TEST(StringTest, TryResizeGrowsAndShrinks) {
  auto s = string::try_create(string_view("ab"));
  ASSERT_TRUE(s);
  ASSERT_TRUE(s->try_resize(5, 'x'));
  EXPECT_EQ(s->view(), "abxxx");
  ASSERT_TRUE(s->try_resize(1));
  EXPECT_EQ(s->view(), "a");
}

TEST(StringTest, ClearEmptiesButKeepsCapacity) {
  auto s = string::try_create(string_view("hello"));
  ASSERT_TRUE(s);
  const std::size_t cap_before = s->capacity();
  s->clear();
  EXPECT_TRUE(s->empty());
  EXPECT_EQ(s->capacity(), cap_before);
}

TEST(StringTest, ShrinkToFitReducesCapacity) {
  auto s = string::try_create(string_view("hi"));
  ASSERT_TRUE(s);
  ASSERT_TRUE(s->try_reserve(128));
  ASSERT_TRUE(s->shrink_to_fit());
  EXPECT_EQ(s->capacity(), s->size());
}

TEST(StringTest, ElementAccessTiers) {
  auto s = string::try_create(string_view("xyz"));
  ASSERT_TRUE(s);
  EXPECT_EQ(s->front(), 'x');
  EXPECT_EQ(s->back(), 'z');
  EXPECT_EQ((*s)[1], 'y');
  EXPECT_EQ(s->at(1), 'y');

  auto at_ok = s->try_at(0);
  ASSERT_TRUE(at_ok);
  EXPECT_EQ(at_ok.value(), 'x');

  auto at_bad = s->try_at(99);
  ASSERT_FALSE(at_bad);
  EXPECT_EQ(at_bad.error(), error::out_of_bounds);

  RELOCO_UNSAFE("the string holds more than 2 characters (assigned above), so index 2 is in range") {
    EXPECT_EQ(s->unsafe_at(2), 'z');
    EXPECT_EQ(s->unsafe_front(), 'x');
    EXPECT_EQ(s->unsafe_back(), 'z');
    EXPECT_STREQ(s->unsafe_c_str(), "xyz");
  }
}

TEST(StringTest, IterationVisitsEachCharacter) {
  auto s = string::try_create(string_view("abc"));
  ASSERT_TRUE(s);
  std::string collected;
  for (char c : *s)
    collected.push_back(c);
  EXPECT_EQ(collected, "abc");
}

TEST(StringTest, SearchHelpers) {
  auto s = string::try_create(string_view("hello world"));
  ASSERT_TRUE(s);
  EXPECT_EQ(s->find(string_view("world")), 6u);
  EXPECT_TRUE(s->contains(string_view("lo w")));
  EXPECT_TRUE(s->starts_with(string_view("hello")));
  EXPECT_FALSE(s->contains(string_view("nope")));
}

TEST(StringTest, ComparisonOperators) {
  auto a = string::try_create(string_view("abc"));
  auto b = string::try_create(string_view("abc"));
  auto c = string::try_create(string_view("abd"));
  ASSERT_TRUE(a);
  ASSERT_TRUE(b);
  ASSERT_TRUE(c);
  EXPECT_TRUE(*a == *b);
  EXPECT_TRUE(*a != *c);
  EXPECT_TRUE(*a < *c);
  EXPECT_TRUE(*a == string_view("abc"));
  EXPECT_TRUE(string_view("abc") == *a);
}

TEST(StringTest, ConversionsToStandardTypes) {
  auto s = string::try_create(string_view("conv"));
  ASSERT_TRUE(s);
  std::string_view std_view = *s;
  EXPECT_EQ(std_view, "conv");
  auto std_str = static_cast<std::string>(*s);
  EXPECT_EQ(std_str, "conv");
}

TEST(StringTest, MoveConstructionTransfersOwnership) {
  auto s = string::try_create(string_view("move-me"));
  ASSERT_TRUE(s);
  string moved(test_moved(s));
  EXPECT_EQ(moved.view(), "move-me");
  EXPECT_TRUE(s->empty());
}

TEST(StringTest, MoveAssignmentReleasesPreviousStorage) {
  auto a = string::try_create(string_view("first"));
  auto b = string::try_create(string_view("second"));
  ASSERT_TRUE(a);
  ASSERT_TRUE(b);
  *a = test_moved(b);
  EXPECT_EQ(a->view(), "second");
  EXPECT_TRUE(b->empty());
}

TEST(StringTest, TryCloneDeepCopiesWithOwnAllocator) {
  auto s = string::try_create(string_view("clone-me"));
  ASSERT_TRUE(s);
  auto clone = s->try_clone();
  ASSERT_TRUE(clone);
  EXPECT_EQ(clone->view(), "clone-me");
  EXPECT_NE(clone->data(), s->data());
}

TEST(StringTest, TryCloneWithExplicitAllocator) {
  auto s = string::try_create(string_view("clone-me"));
  ASSERT_TRUE(s);
  reloco::allocator_ref heap = reloco::allocator<reloco::heap_allocator_tag>::ref();
  auto clone = s->try_clone(heap);
  ASSERT_TRUE(clone);
  EXPECT_EQ(clone->view(), "clone-me");
}

TEST(StringTest, ComposesWithUniquePtrViaTryCreateTier) {
  auto ptr = reloco::unique_ptr<string>::try_create(string_view("boxed"));
  ASSERT_TRUE(ptr);
  EXPECT_EQ((*ptr)->view(), "boxed");
}

TEST(StringTest, EmptyStringNeverAllocates) {
  auto s = string::try_create();
  ASSERT_TRUE(s);
  EXPECT_EQ(s->capacity(), 0u);
  EXPECT_NE(s->data(), nullptr);
}

TEST(StringTest, SelfAppendWithoutGrowthIsSafe) {
  auto s = string::try_create(string_view("ab"));
  ASSERT_TRUE(s);
  ASSERT_TRUE(s->try_reserve(16));
  ASSERT_TRUE(s->try_append(test_alias(s->view())));
  EXPECT_EQ(s->view(), "abab");
}

TEST(StringTest, SelfAppendForcingGrowthIsSafe) {
  auto s = string::try_create(string_view("xy"));
  ASSERT_TRUE(s);
  ASSERT_TRUE(s->try_append(test_alias(s->view())));
  EXPECT_EQ(s->view(), "xyxy");
  ASSERT_TRUE(s->try_append(test_alias(s->view())));
  EXPECT_EQ(s->view(), "xyxyxyxy");
}

TEST(StringTest, SelfAssignWithOverlappingSubstringIsSafe) {
  auto s = string::try_create(string_view("abcdef"));
  ASSERT_TRUE(s);
  ASSERT_TRUE(s->try_assign(test_alias(s->view().substr(2))));
  EXPECT_EQ(s->view(), "cdef");
}

TEST(StringTest, SelfInsertOfWholeStringIsSafe) {
  auto s = string::try_create(string_view("abcdef"));
  ASSERT_TRUE(s);
  ASSERT_TRUE(s->try_insert(2, test_alias(s->view())));
  EXPECT_EQ(s->view(), "ababcdefcdef");
}

TEST(StringTest, SelfInsertOfOverlappingSubstringIsSafe) {
  auto s = string::try_create(string_view("hello world"));
  ASSERT_TRUE(s);
  ASSERT_TRUE(s->try_insert(0, test_alias(s->view().substr(6))));
  EXPECT_EQ(s->view(), "worldhello world");
}

TEST(StringRustTest, CharOperations) {
  auto s = reloco::string::try_create("ab").value();
  ASSERT_TRUE(s.try_insert_char(1, U'\u00E9'));
  EXPECT_EQ(s.view(), "a\xC3\xA9"
                      "b");
  EXPECT_EQ(s.try_insert_char(2, U'x').error(), reloco::error::invalid_argument); // inside 'é'
  ASSERT_TRUE(s.try_push_char(U'\U0001F600'));
  const auto popped = s.pop_char();
  ASSERT_TRUE(popped);
  EXPECT_EQ(*popped, U'\U0001F600');
  EXPECT_EQ(s.try_remove_char(1).value(), U'\u00E9');
  EXPECT_EQ(s.view(), "ab");
  ASSERT_TRUE(s.try_insert_str(1, "--"));
  EXPECT_EQ(s.view(), "a--b");
  ASSERT_TRUE(s.try_reserve(64));
  ASSERT_TRUE(s.try_shrink_to(16));
  EXPECT_GE(s.capacity(), 16u);
  EXPECT_LT(s.capacity(), 64u);
}

TEST(StringRustTest, FromUtf8) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    const unsigned char good[] = {'h', 0xC3, 0xA9};
    const unsigned char bad[] = {'h', 0xC3};
    auto ok = reloco::string::try_from_utf8(reloco::span<const unsigned char>(good));
    ASSERT_TRUE(ok);
    EXPECT_EQ(ok->size(), 3u);
    EXPECT_EQ(reloco::string::try_from_utf8(reloco::span<const unsigned char>(bad)).error(),
              reloco::error::invalid_argument);
  }
}

TEST(StringTest, Truncate) {
  for (const char *text : {"short", "long enough not to fit in the string object itself, whatever its layout"}) {
    auto s = reloco::string::try_create(text);
    ASSERT_TRUE(s);
    s->truncate(1000);
    EXPECT_EQ(s->view(), text);
    s->truncate(3);
    EXPECT_EQ(s->view(), reloco::string_view(text).substr(0, 3));
    ASSERT_TRUE(s->try_append("!"));
    EXPECT_EQ(s->size(), 4u);
    s->truncate(0);
    EXPECT_TRUE(s->empty());
  }
}

// The room for the NUL made this wrap to a block of no bytes, of which the string then believed it held all.
TEST(StringTest, ReserveOfAnImpossibleCapacityFails) {
  auto s = reloco::string::try_create("abc");
  ASSERT_TRUE(s);
  const std::size_t before = s->capacity();
  EXPECT_FALSE(s->try_reserve(SIZE_MAX));
  EXPECT_FALSE(s->try_reserve(SIZE_MAX - 1));
  EXPECT_EQ(s->capacity(), before);
  EXPECT_EQ(s->view(), "abc");
}
