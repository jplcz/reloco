// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file mbedtls_md.hpp
 * @brief Mbed TLS 2 and 3 by their own functions (`mbedtls/md.h`), without the PSA API, behind `digest.hpp`. */

#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"
#include "hash_kind.hpp"

#include <mbedtls/version.h>
#if MBEDTLS_VERSION_NUMBER >= 0x04000000
#error "Mbed TLS 4 has only the PSA API: define RELOCO_CRYPTO_MBEDTLS instead of RELOCO_CRYPTO_MBEDTLS_DIRECT"
#endif
#include <mbedtls/md.h>

#include <cstddef>

namespace reloco::detail {

class mbedtls_md_engine {
public:
  static constexpr const char *name = "Mbed TLS";
  mbedtls_md_engine() noexcept {
    RELOCO_UNSAFE("it is this object's own") { ::mbedtls_md_init(&context_); }
  }
  mbedtls_md_engine(const mbedtls_md_engine &) = delete;
  mbedtls_md_engine &operator=(const mbedtls_md_engine &) = delete;
  ~mbedtls_md_engine() {
    RELOCO_UNSAFE("initialized by the constructor; wipes what it holds") { ::mbedtls_md_free(&context_); }
  }

  [[nodiscard]] bool begin(hash_kind kind) noexcept {
    RELOCO_UNSAFE("the context is initialized") { return setup(kind, 0) && ::mbedtls_md_starts(&context_) == 0; }
  }
  [[nodiscard]] bool begin_keyed(hash_kind kind, span<const std::byte> key) noexcept {
    keyed_ = true;
    RELOCO_UNSAFE("the context is initialized, and key is read for its size") {
      return setup(kind, 1) &&
             ::mbedtls_md_hmac_starts(&context_, reinterpret_cast<const unsigned char *>(key.data()), key.size()) == 0;
    }
  }
  [[nodiscard]] bool update(span<const std::byte> data) noexcept {
    RELOCO_UNSAFE("a begun context, and data is read for its size") {
      const auto *const bytes = reinterpret_cast<const unsigned char *>(data.data());
      return (keyed_ ? ::mbedtls_md_hmac_update(&context_, bytes, data.size())
                     : ::mbedtls_md_update(&context_, bytes, data.size())) == 0;
    }
  }
  [[nodiscard]] bool finish(span<std::byte> out) noexcept {
    RELOCO_UNSAFE("a begun context, and out has the size of its hash") {
      auto *const bytes = reinterpret_cast<unsigned char *>(out.data());
      return (keyed_ ? ::mbedtls_md_hmac_finish(&context_, bytes) : ::mbedtls_md_finish(&context_, bytes)) == 0;
    }
  }

private:
  [[nodiscard]] bool setup(hash_kind kind, int keyed) noexcept {
    RELOCO_UNSAFE("the context is initialized; the algorithm is null, or a constant of the library") {
      const ::mbedtls_md_info_t *const what = ::mbedtls_md_info_from_type(
          hash_choice(kind, MBEDTLS_MD_SHA1, MBEDTLS_MD_SHA256, MBEDTLS_MD_SHA384, MBEDTLS_MD_SHA512));
      return what != nullptr && ::mbedtls_md_setup(&context_, what, keyed) == 0;
    }
  }

  ::mbedtls_md_context_t context_{};
  bool keyed_{false};
};

} // namespace reloco::detail
