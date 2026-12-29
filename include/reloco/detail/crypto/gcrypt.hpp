// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file gcrypt.hpp
 * @brief libgcrypt behind `digest.hpp`. */

#include "../../lifetime.hpp"
#include "../../secure_wipe.hpp"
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

/**
 * @brief A copy of a secret in the library's secure memory, so that the lists made from it are there too, which the
 * library wipes when it frees them. In a program that has not set secure memory up, that is ordinary memory, and only
 * this copy is wiped.
 */
class gcrypt_secret {
public:
  explicit gcrypt_secret(span<const std::byte> secret) noexcept : size_(secret.size()) {
    RELOCO_UNSAFE("the room is for as many bytes") {
      at_ = static_cast<std::byte *>(::gcry_malloc_secure(size_));
      if (at_ != nullptr) {
        span<std::byte>(at_, size_).copy_from(secret);
      }
    }
  }
  gcrypt_secret(const gcrypt_secret &) = delete;
  gcrypt_secret &operator=(const gcrypt_secret &) = delete;
  ~gcrypt_secret() {
    RELOCO_UNSAFE("null or made here, and freed here only") {
      if (at_ != nullptr) {
        secure_wipe(span<std::byte>(at_, size_));
      }
      ::gcry_free(at_);
    }
  }
  explicit operator bool() const noexcept { return at_ != nullptr; }
  [[nodiscard]] int size() const noexcept { return static_cast<int>(size_); }
  [[nodiscard]] const void *data() const noexcept RELOCO_LIFETIMEBOUND { return at_; }

private:
  std::byte *at_{nullptr};
  std::size_t size_;
};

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
