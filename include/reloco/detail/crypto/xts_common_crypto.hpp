// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file xts_common_crypto.hpp
 * @brief Apple CommonCrypto behind `xts.hpp`, by its AES-ECB: its XTS takes no other sector without a new key. */

#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"

#include "xts_blocks.hpp"
#include "xts_kind.hpp"

#include "../../array.hpp"
#include "../../secure_wipe.hpp"

#include <CommonCrypto/CommonCryptor.h>

#include <cstddef>

namespace reloco::detail {

class common_crypto_aes_blocks {
public:
  static constexpr const char *name = "CommonCrypto";

  common_crypto_aes_blocks() noexcept = default;
  common_crypto_aes_blocks(const common_crypto_aes_blocks &) = delete;
  common_crypto_aes_blocks &operator=(const common_crypto_aes_blocks &) = delete;
  ~common_crypto_aes_blocks() {
    secure_wipe(data_);
    secure_wipe(tweak_);
  }

  [[nodiscard]] bool begin(span<const std::byte> data_key, span<const std::byte> tweak_key) noexcept {
    size_ = data_key.size();
    data_.as_span().first(size_).copy_from(data_key);
    tweak_.as_span().first(size_).copy_from(tweak_key);
    return true;
  }
  [[nodiscard]] bool encrypt_tweak(xts_tweak &tweak) noexcept { return run(tweak_, true, tweak.as_span()); }
  [[nodiscard]] bool blocks(bool encrypting, span<std::byte> data) noexcept { return run(data_, encrypting, data); }

private:
  [[nodiscard]] bool run(const array<std::byte, 32> &key, bool encrypting, span<std::byte> data) const noexcept {
    RELOCO_UNSAFE("key has size_ bytes; data is read and written for its size, which the library allows in place") {
      std::size_t written = 0;
      return ::CCCrypt(encrypting ? ::kCCEncrypt : ::kCCDecrypt, ::kCCAlgorithmAES, ::kCCOptionECBMode, key.data(),
                       size_, nullptr, data.data(), data.size(), data.data(), data.size(), &written) == ::kCCSuccess &&
             written == data.size();
    }
  }

  array<std::byte, 32> data_{};
  array<std::byte, 32> tweak_{};
  std::size_t size_{0};
};
using common_crypto_xts_engine = xts_over_blocks<common_crypto_aes_blocks>;

} // namespace reloco::detail
