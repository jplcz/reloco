// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/shamir.hpp>

#include <algorithm>
#include <cstdint>
#include <random>
#include <vector>

namespace {

using reloco::error;
using reloco::shamir_part;
using reloco::span;
using bytes = std::vector<std::byte>;

span<const std::byte> all(const bytes &b RELOCO_LIFETIMEBOUND) { return span<const std::byte>(b); }
bytes numbers(std::size_t n, unsigned seed) {
  std::mt19937 random(seed);
  bytes out(n);
  for (std::byte &b : out) {
    b = static_cast<std::byte>(random() & 0xFFU);
  }
  return out;
}
std::vector<bytes> split(const bytes &secret, std::size_t needed, unsigned count) {
  const bytes random = numbers((needed - 1) * secret.size(), 7);
  std::vector<bytes> out;
  for (unsigned n = 1; n <= count; ++n) {
    bytes part(secret.size());
    EXPECT_TRUE(reloco::shamir_share(all(secret), all(random), static_cast<std::uint8_t>(n), span<std::byte>(part)));
    out.push_back(part);
  }
  return out;
}

TEST(Shamir, Field) {
  EXPECT_EQ(reloco::detail::shamir_mul(0x57, 0x83), 0xC1U); // FIPS 197, 4.2
  EXPECT_EQ(reloco::detail::shamir_mul(0x57, 0x13), 0xFEU);
  for (unsigned a = 1; a < 256; ++a) {
    EXPECT_EQ(reloco::detail::shamir_mul(a, reloco::detail::shamir_inverse(a)), 1U);
  }
}

TEST(Shamir, AnyThreeOfFive) {
  const bytes secret = numbers(32, 1);
  const auto parts = split(secret, 3, 5);
  unsigned right = 0;
  for (unsigned chosen = 1; chosen < 32; ++chosen) {
    std::vector<shamir_part> some;
    std::uint8_t number = 0;
    for (const bytes &part : parts) {
      ++number;
      if ((chosen >> (number - 1U) & 1U) != 0) {
        some.push_back({number, all(part)});
      }
    }
    std::reverse(some.begin(), some.end());
    bytes out(secret.size());
    ASSERT_TRUE(reloco::shamir_combine(span<const shamir_part>(some), span<std::byte>(out)));
    EXPECT_EQ(out == secret, some.size() >= 3) << chosen;
    right += out == secret ? 1U : 0U;
  }
  EXPECT_EQ(right, 16U);
}

TEST(Shamir, OnlyOneIsNeeded) {
  const bytes secret = numbers(5, 1);
  const auto parts = split(secret, 1, 255);
  EXPECT_EQ(parts.at(254), secret);
}

TEST(Shamir, WhatIsWrong) {
  bytes a(4);
  bytes b(4);
  const auto share = [&](std::size_t secret, std::size_t random, std::uint8_t number, std::size_t out) {
    const bytes s(secret);
    const bytes r(random);
    bytes to(out);
    const auto ok = reloco::shamir_share(all(s), all(r), number, span<std::byte>(to));
    return ok ? error{} : ok.error();
  };
  EXPECT_EQ(share(4, 8, 1, 4), error{});
  EXPECT_EQ(share(1, 254, 255, 1), error{});
  EXPECT_EQ(share(1, 255, 255, 1), error::invalid_argument);
  EXPECT_EQ(share(4, 7, 1, 4), error::invalid_argument);
  EXPECT_EQ(share(4, 8, 0, 4), error::invalid_argument);
  EXPECT_EQ(share(4, 8, 1, 3), error::invalid_argument);
  EXPECT_EQ(share(0, 0, 1, 0), error::invalid_argument);

  bytes out(4);
  const auto combine = [&](const std::vector<shamir_part> &parts) {
    const auto ok = reloco::shamir_combine(span<const shamir_part>(parts), span<std::byte>(out));
    return ok ? error{} : ok.error();
  };
  EXPECT_EQ(combine({{1, all(a)}, {2, all(b)}}), error{});
  EXPECT_EQ(combine({}), error::invalid_argument);
  EXPECT_EQ(combine({{1, all(a)}, {1, all(b)}}), error::invalid_argument);
  EXPECT_EQ(combine({{0, all(a)}}), error::invalid_argument);
  EXPECT_EQ(combine({{1, all(a).first(3)}}), error::invalid_argument);
}

} // namespace
