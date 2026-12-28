// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file botan.hpp
 * @brief Botan 2 or 3, by its C interface, which does not throw, behind `digest.hpp`. */

#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"
#include "hash_kind.hpp"

#include <botan/ffi.h>

#include <cstddef>
#include <cstdint>

namespace reloco::detail {

class botan_engine {
public:
  static constexpr const char *name = "Botan";
  botan_engine() noexcept = default;
  botan_engine(const botan_engine &) = delete;
  botan_engine &operator=(const botan_engine &) = delete;
  ~botan_engine() {
    RELOCO_UNSAFE("each is null or what its _init function gave, freed here only") {
      (void)::botan_hash_destroy(hash_);
      (void)::botan_mac_destroy(mac_);
    }
  }

  [[nodiscard]] bool begin(hash_kind kind) noexcept {
    RELOCO_UNSAFE("hash_ is written on success only, and the name is a literal") {
      return ::botan_hash_init(&hash_, hash_choice<const char *>(kind, "SHA-1", "SHA-256", "SHA-384", "SHA-512"), 0) ==
             0;
    }
  }
  [[nodiscard]] bool begin_keyed(hash_kind kind, span<const std::byte> key) noexcept {
    RELOCO_UNSAFE("mac_ is written on success only, the name is a literal, and key is read for its size") {
      return ::botan_mac_init(
                 &mac_,
                 hash_choice<const char *>(kind, "HMAC(SHA-1)", "HMAC(SHA-256)", "HMAC(SHA-384)", "HMAC(SHA-512)"),
                 0) == 0 &&
             ::botan_mac_set_key(mac_, reinterpret_cast<const std::uint8_t *>(key.data()), key.size()) == 0;
    }
  }
  [[nodiscard]] bool update(span<const std::byte> data) noexcept {
    RELOCO_UNSAFE("a begun object, and data is read for its size") {
      const auto *const bytes = reinterpret_cast<const std::uint8_t *>(data.data());
      return (hash_ != nullptr ? ::botan_hash_update(hash_, bytes, data.size())
                               : ::botan_mac_update(mac_, bytes, data.size())) == 0;
    }
  }
  [[nodiscard]] bool finish(span<std::byte> out) noexcept {
    RELOCO_UNSAFE("a begun object, and out has the size of its hash") {
      auto *const bytes = reinterpret_cast<std::uint8_t *>(out.data());
      return (hash_ != nullptr ? ::botan_hash_final(hash_, bytes) : ::botan_mac_final(mac_, bytes)) == 0;
    }
  }

private:
  ::botan_hash_t hash_{nullptr};
  ::botan_mac_t mac_{nullptr};
};

} // namespace reloco::detail
