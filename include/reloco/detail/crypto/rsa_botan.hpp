// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file rsa_botan.hpp
 * @brief Botan 2 or 3 behind `rsa.hpp`. */

#include "../../lifetime.hpp"
#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"
#include "rsa_kind.hpp"

#include <botan/ffi.h>

#include <cstddef>
#include <cstdint>

namespace reloco::detail {

class botan_rsa_engine {
public:
  static constexpr const char *name = "Botan";
  static constexpr bool verifies = true;

  botan_rsa_engine() noexcept = default;
  botan_rsa_engine(const botan_rsa_engine &) = delete;
  botan_rsa_engine &operator=(const botan_rsa_engine &) = delete;
  ~botan_rsa_engine() { drop(); }

  [[nodiscard]] bool verify(const rsa_question &q) noexcept {
    drop();
    const char *const pkcs1 =
        hash_choice<const char *>(q.hash, "", "EMSA3(Raw,SHA-256)", "EMSA3(Raw,SHA-384)", "EMSA3(Raw,SHA-512)");
    const char *const pss = hash_choice<const char *>(q.hash, "", "PSSR_Raw(SHA-256,MGF1,32)",
                                                      "PSSR_Raw(SHA-384,MGF1,48)", "PSSR_Raw(SHA-512,MGF1,64)");
    RELOCO_UNSAFE("objects of ours, freed by drop; every buffer is read for its size") {
      return ::botan_mp_init(&modulus_) == 0 && ::botan_mp_init(&exponent_) == 0 &&
             ::botan_mp_from_bin(modulus_, bytes(q.modulus), q.modulus.size()) == 0 &&
             ::botan_mp_from_bin(exponent_, bytes(q.exponent), q.exponent.size()) == 0 &&
             ::botan_pubkey_load_rsa(&key_, modulus_, exponent_) == 0 &&
             ::botan_pk_op_verify_create(&verify_, key_, q.padding == rsa_padding::pss ? pss : pkcs1, 0) == 0 &&
             ::botan_pk_op_verify_update(verify_, bytes(q.digest), q.digest.size()) == 0 &&
             ::botan_pk_op_verify_finish(verify_, bytes(q.signature), q.signature.size()) == 0; // 1: a wrong one
    }
  }

private:
  void drop() noexcept {
    RELOCO_UNSAFE("each is null or made here, and freed here only") {
      (void)::botan_pk_op_verify_destroy(verify_);
      (void)::botan_pubkey_destroy(key_);
      (void)::botan_mp_destroy(modulus_);
      (void)::botan_mp_destroy(exponent_);
    }
    verify_ = nullptr;
    key_ = nullptr;
    modulus_ = nullptr;
    exponent_ = nullptr;
  }
  [[nodiscard]] static const std::uint8_t *bytes(span<const std::byte> v RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("bytes may be read as unsigned char") { return reinterpret_cast<const std::uint8_t *>(v.data()); }
  }

  ::botan_mp_t modulus_{nullptr};
  ::botan_mp_t exponent_{nullptr};
  ::botan_pubkey_t key_{nullptr};
  ::botan_pk_op_verify_t verify_{nullptr};
};

} // namespace reloco::detail
