// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/array.hpp>
#include <reloco/constant_time.hpp>
#include <reloco/secret.hpp>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <new>
#include <utility>

namespace {

using reloco::ct_bool;
using reloco::ct_eq;
using reloco::ct_less;
using key = reloco::secret<reloco::array<std::byte, 16>>;

static_assert(!std::is_copy_constructible_v<key> && std::is_nothrow_move_constructible_v<key>);
static_assert(!std::is_convertible_v<ct_bool, bool>);

bool open(ct_bool answer) { return answer.declassify(); }

TEST(ConstantTime, ComparesIntegers) {
  const std::uint64_t top = std::numeric_limits<std::uint64_t>::max();
  const reloco::array<std::uint64_t, 7> values{0, 1, 2, 1ULL << 62U, 1ULL << 63U, top - 1, top};
  for (const std::uint64_t a : values) {
    for (const std::uint64_t b : values) {
      EXPECT_EQ(open(ct_eq(a, b)), a == b) << a << " " << b;
      EXPECT_EQ(open(ct_less(a, b)), a < b) << a << " " << b;
    }
  }
  for (unsigned a = 0; a < 256; ++a) {
    EXPECT_EQ(open(ct_eq(static_cast<std::uint8_t>(a), std::uint8_t{200})), a == 200);
    EXPECT_EQ(open(ct_less(static_cast<std::uint8_t>(a), std::uint8_t{200})), a < 200);
  }
}

TEST(ConstantTime, CombinesAnswers) {
  for (const bool a : {false, true}) {
    for (const bool b : {false, true}) {
      EXPECT_EQ(open(ct_bool(a) & ct_bool(b)), a && b);
      EXPECT_EQ(open(ct_bool(a) | ct_bool(b)), a || b);
      EXPECT_EQ(open(ct_bool(a) ^ ct_bool(b)), a != b);
    }
    EXPECT_EQ(open(!ct_bool(a)), !a);
  }
}

TEST(ConstantTime, ComparesBytes) {
  reloco::array<std::uint8_t, 32> a{};
  reloco::array<std::uint8_t, 32> b{};
  const reloco::span<const std::byte> x = reloco::span<const std::uint8_t>(a).as_bytes();
  EXPECT_TRUE(open(ct_eq(x, reloco::span<const std::uint8_t>(b).as_bytes())));
  EXPECT_FALSE(open(ct_eq(x, reloco::span<const std::uint8_t>(b).as_bytes().first(31))));
  EXPECT_TRUE(open(ct_eq(reloco::span<const std::byte>(), reloco::span<const std::byte>())));
  for (std::size_t i = 0; i < b.size(); ++i) {
    b = {};
    b[i] = 0x80;
    EXPECT_FALSE(open(ct_eq(x, reloco::span<const std::uint8_t>(b).as_bytes()))) << i;
  }
}

TEST(ConstantTime, Selects) {
  const std::uint32_t pick = 3;
  const std::uint16_t chosen = reloco::ct_select(ct_eq(pick, 3U), std::uint16_t{0xAAAA}, std::uint16_t{0x5555});
  EXPECT_EQ(chosen, 0xAAAA);
  EXPECT_EQ(reloco::ct_select(ct_bool(false), 1ULL, 2ULL), 2U);

  const reloco::array<std::uint8_t, 4> table{10, 20, 30, 40};
  const std::size_t index = 2;
  const std::uint8_t found = reloco::ct_lookup(reloco::span<const std::uint8_t>(table), index);
  EXPECT_EQ(found, 30);
  EXPECT_EQ(reloco::ct_lookup(reloco::span<const std::uint8_t>(table), 4), 0);

  reloco::array<std::byte, 2> to{std::byte{1}, std::byte{2}};
  const reloco::array<std::byte, 2> from{std::byte{3}, std::byte{4}};
  reloco::ct_assign(ct_bool(false), to, from);
  EXPECT_EQ(to[0], std::byte{1});
  reloco::ct_assign(ct_bool(true), to, from);
  EXPECT_EQ(to[0], std::byte{3});
  EXPECT_EQ(to[1], std::byte{4});
}

key filled(std::byte with) {
  return key::init_with([with](reloco::array<std::byte, 16> &bytes) noexcept { bytes.fill(with); });
}

TEST(Secret, IsReachedOnlyExplicitly) {
  key a = filled(std::byte{0x5A});
  EXPECT_EQ(a.expose()[3], std::byte{0x5A});
  const key b = a.clone();
  EXPECT_TRUE(a.ct_eq(b).declassify());
  a.expose_mut()[15] = std::byte{0};
  EXPECT_FALSE(a.ct_eq(b).declassify());
}

TEST(Secret, TakeWipesTheSource) {
  std::uint64_t plain = 0x1122334455667788;
  const auto s = reloco::secret<std::uint64_t>::take(plain);
  EXPECT_EQ(plain, 0U);
  EXPECT_EQ(s.expose(), 0x1122334455667788U);
}

TEST(Secret, FailedInitGivesTheError) {
  const auto r = key::try_init_with([](reloco::array<std::byte, 16> &) noexcept -> reloco::result<void> {
    return reloco::unexpected(reloco::error::io_error);
  });
  EXPECT_EQ(r.error(), reloco::error::io_error);
  EXPECT_TRUE(key::try_init_with([](reloco::array<std::byte, 16> &) noexcept { return reloco::result<void>(); }));
}

// Reads the bytes of an object that is gone, which only a test may do: the storage is the test's own.
TEST(Secret, IsWipedWhenMovedFromAndDestroyed) {
  RELOCO_UNSAFE("storage is live and large enough; the bytes a destroyed object leaves are read as bytes") {
    alignas(key) std::byte storage[sizeof(key)];
    auto *const first = ::new (static_cast<void *>(storage)) key(filled(std::byte{0x5A}));
    key second = std::move(*first);
    EXPECT_EQ(storage[0], std::byte{0});
    EXPECT_EQ(second.expose()[0], std::byte{0x5A});
    *first = std::move(second);
    EXPECT_EQ(storage[15], std::byte{0x5A});
    first->~key();
    for (const std::byte b : storage) {
      EXPECT_EQ(b, std::byte{0});
    }
  }
}

} // namespace
