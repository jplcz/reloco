// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file xts_botan.hpp
 * @brief Botan 2 or 3, by its C interface, behind `xts.hpp`. */

#include "../../lifetime.hpp"
#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"

#include "xts_kind.hpp"

#include <botan/ffi.h>

#include <cstddef>
#include <cstdint>

namespace reloco::detail {

class botan_xts_engine {
public:
  static constexpr const char *name = "Botan";
  static constexpr bool supported = true;

  botan_xts_engine() noexcept = default;
  botan_xts_engine(const botan_xts_engine &) = delete;
  botan_xts_engine &operator=(const botan_xts_engine &) = delete;
  ~botan_xts_engine() {
    RELOCO_UNSAFE("each is null or what botan_cipher_init gave, freed and wiped here only") {
      (void)::botan_cipher_destroy(encrypt_);
      (void)::botan_cipher_destroy(decrypt_);
    }
  }

  [[nodiscard]] bool begin(span<const std::byte> key) noexcept {
    const char *const what = key.size() == 32 ? "AES-128/XTS" : "AES-256/XTS";
    RELOCO_UNSAFE("the objects are written on success only, and key is read for its size") {
      return ::botan_cipher_init(&encrypt_, what, BOTAN_CIPHER_INIT_FLAG_ENCRYPT) == 0 &&
             ::botan_cipher_init(&decrypt_, what, BOTAN_CIPHER_INIT_FLAG_DECRYPT) == 0 &&
             ::botan_cipher_set_key(encrypt_, bytes(key), key.size()) == 0 &&
             ::botan_cipher_set_key(decrypt_, bytes(key), key.size()) == 0;
    }
  }
  [[nodiscard]] bool crypt(bool encrypting, const xts_tweak &tweak, span<std::byte> data) noexcept {
    ::botan_cipher_t const c = encrypting ? encrypt_ : decrypt_;
    RELOCO_UNSAFE(
        "a cipher with its key; the library copies the input before it writes the output, each for at most the "
        "size given") {
      std::size_t written = 0;
      std::size_t consumed = 0;
      auto *const at = reinterpret_cast<std::uint8_t *>(data.data());
      return ::botan_cipher_reset(c) == 0 && ::botan_cipher_start(c, bytes(tweak.as_span()), tweak.size()) == 0 &&
             ::botan_cipher_update(c, BOTAN_CIPHER_UPDATE_FLAG_FINAL, at, data.size(), &written, at, data.size(),
                                   &consumed) == 0 &&
             written == data.size();
    }
  }

private:
  [[nodiscard]] static const std::uint8_t *bytes(span<const std::byte> v RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("bytes may be read as unsigned char") { return reinterpret_cast<const std::uint8_t *>(v.data()); }
  }

  ::botan_cipher_t encrypt_{nullptr};
  ::botan_cipher_t decrypt_{nullptr};
};

} // namespace reloco::detail
