// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// For fuzzers of protocols that seal what they send, as RELOCO_CRYPTO_CUSTOM_HEADER: it protects nothing. What is
// "sealed" stays readable with a tag of zeros, so that the fuzzer gets behind the seal. Never for anything else.

#pragma once

#include <reloco/array.hpp>
#include <reloco/detail/crypto/aead_kind.hpp>
#include <reloco/detail/crypto/hash_kind.hpp>
#include <reloco/span.hpp>

#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief A sum that differs for different texts, most of the time. */
class crypto_custom_engine {
public:
  static constexpr const char *name = "nothing";
  [[nodiscard]] bool begin(detail::hash_kind kind) noexcept {
    size_ = detail::hash_size(kind);
    return true;
  }
  [[nodiscard]] bool begin_keyed(detail::hash_kind kind, span<const std::byte> key) noexcept {
    size_ = detail::hash_size(kind);
    return update(key);
  }
  [[nodiscard]] bool update(span<const std::byte> data) noexcept {
    for (const std::byte b : data) {
      sum_ = (sum_ ^ std::to_integer<std::uint64_t>(b)) * 0x100000001B3U;
    }
    return true;
  }
  [[nodiscard]] bool finish(span<std::byte> out) noexcept {
    for (std::byte &b : out) {
      sum_ = (sum_ ^ (sum_ >> 29U)) * 0x100000001B3U + 1U;
      b = static_cast<std::byte>(sum_ >> 56U);
    }
    return out.size() == size_;
  }

private:
  std::uint64_t sum_{0xCBF29CE484222325U};
  std::size_t size_{0};
};

class crypto_custom_aead_engine {
public:
  static constexpr const char *name = "nothing";
  static constexpr bool supports(detail::aead_kind) noexcept { return true; }
  [[nodiscard]] bool begin(detail::aead_kind, span<const std::byte>) noexcept { return true; }
  [[nodiscard]] bool seal(span<const std::byte>, span<const std::byte>, span<std::byte>, span<std::byte> tag) noexcept {
    tag.fill(std::byte{0});
    return true;
  }
  [[nodiscard]] bool open(span<const std::byte>, span<const std::byte>, span<std::byte>,
                          span<const std::byte> tag) noexcept {
    std::byte any{0};
    for (const std::byte b : tag) {
      any |= b;
    }
    return any == std::byte{0};
  }
};

class crypto_custom_block_engine {
public:
  static constexpr bool supported = true;
  [[nodiscard]] bool begin(span<const std::byte>) noexcept { return true; }
  [[nodiscard]] bool encrypt(span<std::byte> block) noexcept {
    block.fill(std::byte{0});
    return true;
  }
};

} // namespace reloco
