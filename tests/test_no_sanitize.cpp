// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/detail/compat.hpp>
#include <reloco/detail/sanitizer.hpp>

#include <cstddef>

namespace {

// The access must be in the attributed function itself: a helper it calls (span::operator[]) is instrumented.
RELOCO_NO_SANITIZE_ADDRESS unsigned sum_bytes(const unsigned char *p, std::size_t n) noexcept {
  unsigned sum = 0;
  RELOCO_BEGIN_UNSAFE_BUFFER_USAGE
  for (std::size_t i = 0; i < n; ++i) {
    sum += p[i];
  }
  RELOCO_END_UNSAFE_BUFFER_USAGE
  return sum;
}

RELOCO_NO_SANITIZE_THREAD int unsynchronized_read(const int &v) noexcept { return v; }
RELOCO_NO_SANITIZE_MEMORY int uninitialized_ok(const int &v) noexcept { return v; }
RELOCO_NO_SANITIZE_UNDEFINED int wrapping_add(int a, int b) noexcept {
  return static_cast<int>(static_cast<unsigned>(a) + static_cast<unsigned>(b));
}

} // namespace

TEST(NoSanitizeTest, AddressSanitizerSkipsTheAttributedFunction) {
  alignas(16) reloco::array<unsigned char, 64> buf{};
  unsigned want = 0;
  for (std::size_t i = 0; i < buf.size(); ++i) {
    buf[i] = static_cast<unsigned char>(i);
    want += static_cast<unsigned>(i);
  }
  // Poisoned (with ASan; a no-op otherwise): an instrumented read here would abort the test.
  reloco::detail::poison_memory_region(buf.data(), buf.size());
  const unsigned got = sum_bytes(buf.data(), buf.size());
  reloco::detail::unpoison_memory_region(buf.data(), buf.size());
  EXPECT_EQ(got, want);
}

TEST(NoSanitizeTest, OtherAttributesCompile) {
  const int v = 41;
  EXPECT_EQ(unsynchronized_read(v), 41);
  EXPECT_EQ(uninitialized_ok(v), 41);
  EXPECT_EQ(wrapping_add(v, 1), 42);
}
