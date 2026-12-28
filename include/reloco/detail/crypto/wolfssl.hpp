// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file wolfssl.hpp
 * @brief wolfSSL (wolfCrypt) behind `digest.hpp`. */

#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"
#include "hash_kind.hpp"

#include <wolfssl/options.h>

#include <wolfssl/wolfcrypt/hash.h>
#include <wolfssl/wolfcrypt/hmac.h>

#include <cstddef>

namespace reloco::detail {

class wolfssl_engine {
public:
  static constexpr const char *name = "wolfSSL";
  wolfssl_engine() noexcept = default;
  wolfssl_engine(const wolfssl_engine &) = delete;
  wolfssl_engine &operator=(const wolfssl_engine &) = delete;
  ~wolfssl_engine() {
    RELOCO_UNSAFE("only what begin or begin_keyed initialized is freed, once") {
      if (begun_ && keyed_) {
        ::wc_HmacFree(&mac_);
      } else if (begun_) {
        (void)::wc_HashFree(&hash_, kind_);
      }
    }
  }

  [[nodiscard]] bool begin(hash_kind kind) noexcept {
    kind_ = hash_choice(kind, ::WC_HASH_TYPE_SHA, ::WC_HASH_TYPE_SHA256, ::WC_HASH_TYPE_SHA384, ::WC_HASH_TYPE_SHA512);
    RELOCO_UNSAFE("hash_ is a member, which does not move") { begun_ = ::wc_HashInit(&hash_, kind_) == 0; }
    return begun_;
  }
  [[nodiscard]] bool begin_keyed(hash_kind kind, span<const std::byte> key) noexcept {
    keyed_ = true;
    RELOCO_UNSAFE("mac_ is a member, which does not move, and key is read for its size") {
      begun_ = ::wc_HmacInit(&mac_, nullptr, INVALID_DEVID) == 0;
      return begun_ &&
             ::wc_HmacSetKey(&mac_, hash_choice<int>(kind, WC_SHA, WC_SHA256, WC_SHA384, WC_SHA512),
                             reinterpret_cast<const ::byte *>(key.data()), static_cast<::word32>(key.size())) == 0;
    }
  }
  [[nodiscard]] bool update(span<const std::byte> data) noexcept {
    RELOCO_UNSAFE("a begun object, and data, which fits in 32 bits, is read for its size") {
      const auto *const bytes = reinterpret_cast<const ::byte *>(data.data());
      const auto size = static_cast<::word32>(data.size());
      return (keyed_ ? ::wc_HmacUpdate(&mac_, bytes, size) : ::wc_HashUpdate(&hash_, kind_, bytes, size)) == 0;
    }
  }
  [[nodiscard]] bool finish(span<std::byte> out) noexcept {
    RELOCO_UNSAFE("a begun object, and out has the size of its hash") {
      auto *const bytes = reinterpret_cast<::byte *>(out.data());
      return (keyed_ ? ::wc_HmacFinal(&mac_, bytes) : ::wc_HashFinal(&hash_, kind_, bytes)) == 0;
    }
  }

private:
  ::wc_HashAlg hash_{};
  ::Hmac mac_{};
  ::wc_HashType kind_{::WC_HASH_TYPE_SHA256};
  bool keyed_{false};
  bool begun_{false};
};

} // namespace reloco::detail
