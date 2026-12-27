// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>

#include <reloco/ptr.hpp>

#include <cstdint>
#include <string>

namespace ptr = reloco::ptr;

TEST(Ptr, FromMutAndFromRefGiveTheAddress) {
  int x = 1;
  const int y = 2;
  EXPECT_EQ(ptr::from_mut(x), &x);
  EXPECT_EQ(ptr::from_ref(y), &y);
  static_assert(std::is_same_v<decltype(ptr::from_ref(x)), const int *>);
}

TEST(Ptr, NullAndDangling) {
  EXPECT_EQ(ptr::null_mut<int>(), nullptr);
  EXPECT_EQ(ptr::null<int>(), nullptr);
  double *const d = ptr::dangling<double>();
  EXPECT_NE(d, nullptr);
  EXPECT_EQ(ptr::expose_provenance(d) % alignof(double), 0U);
}

TEST(Ptr, CastAndProvenanceRoundTrip) {
  std::uint32_t word = 0;
  unsigned char *const bytes = ptr::cast<unsigned char>(ptr::from_mut(word));
  EXPECT_EQ(static_cast<void *>(bytes), static_cast<void *>(&word));
  const std::uintptr_t addr = ptr::expose_provenance(&word);
  EXPECT_EQ(ptr::with_exposed_provenance<std::uint32_t>(addr), &word);
}

TEST(Ptr, WrappingByteAddMovesTheAddressOnly) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    std::uint32_t words[2] = {};
    std::uint32_t *const first = ptr::from_mut(words[0]);
    EXPECT_EQ(ptr::wrapping_byte_add(first, sizeof(std::uint32_t)), ptr::from_mut(words[1]));
    EXPECT_EQ(ptr::expose_provenance(ptr::wrapping_byte_add(first, 4096)), ptr::expose_provenance(first) + 4096);
  }
}

TEST(Ptr, SameObjectComparesAddresses) {
  const int a = 1;
  const int b = 1;
  EXPECT_TRUE(ptr::same_object(a, a));
  EXPECT_FALSE(ptr::same_object(a, b));
  EXPECT_TRUE(ptr::eq(&a, &a));
}

TEST(Ptr, ReadWriteReplaceSwap) {
  RELOCO_UNSAFE("raw-API test: every pointer refers to a live local") {
    std::string s = "one";
    std::string t = "two";
    EXPECT_EQ(ptr::replace(&s, std::string("three")), "one");
    EXPECT_EQ(s, "three");
    ptr::swap(&s, &t);
    EXPECT_EQ(s, "two");
    EXPECT_EQ(t, "three");
    ptr::swap(&s, &s);
    EXPECT_EQ(s, "two");

    alignas(std::string) unsigned char storage[sizeof(std::string)];
    std::string *const slot = ptr::cast<std::string>(ptr::from_mut(storage));
    ptr::write(slot, std::string("four"));
    EXPECT_EQ(ptr::as_ref(slot), "four");
    ptr::as_mut(slot) += "!";
    const std::string moved = ptr::read(slot);
    ptr::drop_in_place(slot);
    EXPECT_EQ(moved, "four!");
  }
}

TEST(Ptr, CopyAndWriteBytes) {
  RELOCO_UNSAFE("raw-API test: the ranges are inside the local arrays") {
    int a[4] = {1, 2, 3, 4};
    int b[4] = {};
    ptr::copy_nonoverlapping(a, b, 4);
    EXPECT_EQ(b[3], 4);
    ptr::copy(a, a + 1, 3); // overlapping: memmove
    EXPECT_EQ(a[1], 1);
    EXPECT_EQ(a[3], 3);
    ptr::write_bytes(b, 0, 4);
    EXPECT_EQ(b[0] + b[1] + b[2] + b[3], 0);
    ptr::copy(a, b, 0); // zero counts touch nothing
  }
}
