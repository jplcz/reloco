// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

// A toy in place of AES and P-256, for the tests of ble_security.hpp where there is no crypto library, and for its
// fuzzers: it has the same properties, but for being secret.

#include <reloco/array.hpp>
#include <reloco/span.hpp>

#include <cstddef>
#include <cstdint>

namespace ble_test {

using reloco::array;
using reloco::span;

/** @brief Blocks that depend on the key and on what was in them, and a group with 2^61 - 1 elements. */
struct toy_crypto {
  class blocks {
  public:
    [[nodiscard]] bool begin(span<const std::byte> key) noexcept {
      key_.as_span().copy_from(key);
      return true;
    }
    [[nodiscard]] bool encrypt(span<std::byte> block) noexcept {
      const std::uint64_t a = number(block.first(8), 1);
      const std::uint64_t b = number(block.subspan(8), a);
      const std::uint64_t c = number(block.first(8), b);
      put(block.first(8), b);
      put(block.subspan(8), c);
      return true;
    }

  private:
    [[nodiscard]] std::uint64_t number(span<const std::byte> in, std::uint64_t more) const noexcept {
      std::uint64_t h = more * 0x9E3779B97F4A7C15U;
      for (const auto &part : {in, span<const std::byte>(key_)}) {
        for (const std::byte b : part) {
          h = (h ^ std::to_integer<std::uint64_t>(b)) * 0x100000001B3U;
          h ^= h >> 29U;
        }
      }
      return h;
    }
    array<std::byte, 16> key_{};
  };
  static void put(span<std::byte> out, std::uint64_t v) noexcept {
    for (std::size_t i = 0; i < 8; ++i) {
      out[i] = static_cast<std::byte>(v >> (56U - 8U * i) & 0xFFU);
    }
  }
  [[nodiscard]] static std::uint64_t take(span<const std::byte> in) noexcept {
    std::uint64_t v = 0;
    for (const std::byte b : in.first(8)) {
      v = v << 8U | std::to_integer<std::uint64_t>(b);
    }
    return v;
  }
  static constexpr std::uint64_t prime = (std::uint64_t{1} << 61U) - 1U;
  [[nodiscard]] static std::uint64_t times(std::uint64_t a, std::uint64_t b) noexcept {
    std::uint64_t out = 0;
    for (; b != 0; b >>= 1U) {
      out = (b & 1U) != 0 ? (out + a) % prime : out;
      a = a * 2U % prime;
    }
    return out;
  }
  [[nodiscard]] static std::uint64_t power(std::uint64_t a, std::uint64_t n) noexcept {
    std::uint64_t out = 1;
    for (; n != 0; n >>= 1U) {
      out = (n & 1U) != 0 ? times(out, a) : out;
      a = times(a, a);
    }
    return out;
  }
  [[nodiscard]] static bool public_key(span<const std::byte> secret, span<std::byte> x_and_y) noexcept {
    x_and_y.fill(std::byte{0});
    const std::uint64_t x = power(3, take(secret));
    put(x_and_y.first(8), x);
    put(x_and_y.subspan(32, 8), times(x, 7)); // what is not so is not on the curve
    return true;
  }
  [[nodiscard]] static bool agree(span<const std::byte> secret, span<const std::byte> theirs,
                                  span<std::byte> shared) noexcept {
    const std::uint64_t x = take(theirs);
    shared.fill(std::byte{0});
    put(shared.first(8), power(x % prime, take(secret)));
    for (const auto rest : {theirs.subspan(8, 24), theirs.subspan(40)}) {
      for (const std::byte b : rest) {
        if (b != std::byte{0}) {
          return false;
        }
      }
    }
    return x != 0 && x < prime && take(theirs.subspan(32)) == times(x, 7);
  }
};

} // namespace ble_test
