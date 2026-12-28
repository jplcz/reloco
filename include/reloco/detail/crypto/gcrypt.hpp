// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file gcrypt.hpp
 * @brief libgcrypt behind `digest.hpp`. */

#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"
#include "hash_kind.hpp"

#include <gcrypt.h>

#include <cstddef>

namespace reloco::detail {

/** @brief Initializes the library once, unless the program did so. */
[[nodiscard]] inline bool gcrypt_ready() noexcept {
  RELOCO_UNSAFE("the library allows these calls before any other, and the initialization of a static runs once") {
    static const bool ready = [] {
      if (::gcry_control(::GCRYCTL_INITIALIZATION_FINISHED_P) == 0) {
        if (::gcry_check_version(nullptr) == nullptr) {
          return false;
        }
        (void)::gcry_control(::GCRYCTL_DISABLE_SECMEM, 0);
        (void)::gcry_control(::GCRYCTL_INITIALIZATION_FINISHED, 0);
      }
      return true;
    }();
    return ready;
  }
}

class gcrypt_engine {
public:
  static constexpr const char *name = "libgcrypt";
  gcrypt_engine() noexcept = default;
  gcrypt_engine(const gcrypt_engine &) = delete;
  gcrypt_engine &operator=(const gcrypt_engine &) = delete;
  ~gcrypt_engine() {
    RELOCO_UNSAFE("null or what gcry_md_open gave, closed here only") { ::gcry_md_close(hash_); }
  }

  [[nodiscard]] bool begin(hash_kind kind) noexcept { return open(kind, 0); }
  [[nodiscard]] bool begin_keyed(hash_kind kind, span<const std::byte> key) noexcept {
    RELOCO_UNSAFE("hash_ is open when the key is set, and key is read for its size") {
      return open(kind, ::GCRY_MD_FLAG_HMAC) && ::gcry_md_setkey(hash_, key.data(), key.size()) == 0;
    }
  }
  [[nodiscard]] bool update(span<const std::byte> data) noexcept {
    RELOCO_UNSAFE("hash_ is open, and data is read for its size") { ::gcry_md_write(hash_, data.data(), data.size()); }
    return true;
  }
  [[nodiscard]] bool finish(span<std::byte> out) noexcept {
    RELOCO_UNSAFE("hash_ is open, and what gcry_md_read gives has the size of its hash, as out does") {
      const auto *const hash = reinterpret_cast<const std::byte *>(::gcry_md_read(hash_, 0));
      if (hash == nullptr) {
        return false;
      }
      out.copy_from(span<const std::byte>(hash, out.size()));
      return true;
    }
  }

private:
  [[nodiscard]] bool open(hash_kind kind, unsigned flags) noexcept {
    RELOCO_UNSAFE("hash_ is null on failure") {
      return gcrypt_ready() &&
             ::gcry_md_open(
                 &hash_, hash_choice<int>(kind, ::GCRY_MD_SHA1, ::GCRY_MD_SHA256, ::GCRY_MD_SHA384, ::GCRY_MD_SHA512),
                 flags) == 0;
    }
  }

  ::gcry_md_hd_t hash_{nullptr};
};

} // namespace reloco::detail
