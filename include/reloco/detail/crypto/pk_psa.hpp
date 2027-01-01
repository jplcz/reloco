// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file pk_psa.hpp
 * @brief Mbed TLS 3 or later, and anything else with the PSA Crypto API, behind `signature.hpp` and
 * `key_exchange.hpp`. Mbed TLS itself has no Ed25519. */

#include "../../lifetime.hpp"
#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"
#include "pk_kind.hpp"

#include <psa/crypto.h>

#include <cstddef>
#include <cstdint>

namespace reloco::detail {

template <pk_kind Kind> class psa_pk_engine {
public:
  static constexpr const char *name = "Mbed TLS";
#if defined(PSA_WANT_ALG_PURE_EDDSA) && defined(PSA_WANT_ECC_TWISTED_EDWARDS_255)
  static constexpr bool verifies = true;
#else
  static constexpr bool verifies = Kind != pk_kind::ed25519;
#endif
  static constexpr bool signs = verifies;

  psa_pk_engine() noexcept = default;
  psa_pk_engine(const psa_pk_engine &) = delete;
  psa_pk_engine &operator=(const psa_pk_engine &) = delete;
  ~psa_pk_engine() { drop(); }

  [[nodiscard]] bool public_key(span<const std::byte> secret, span<std::byte> out) noexcept {
    RELOCO_UNSAFE("a key of ours; out is written for its size") {
      std::size_t size = 0;
      return load(secret, true) && ::psa_export_public_key(key_, writable(out), out.size(), &size) == PSA_SUCCESS &&
             size == out.size();
    }
  }
  [[nodiscard]] bool sign(span<const std::byte> secret, span<const std::byte>, span<const std::byte> message,
                          span<std::byte> out) noexcept {
    RELOCO_UNSAFE("a key of ours; every buffer is used for its size") {
      std::size_t size = 0;
      return load(secret, true) &&
             (is_ecdsa(Kind) ? ::psa_sign_hash : ::psa_sign_message)(key_, algorithm(), bytes(message), message.size(),
                                                                     writable(out), out.size(), &size) == PSA_SUCCESS &&
             size == out.size();
    }
  }
  [[nodiscard]] bool verify(span<const std::byte> key, span<const std::byte> message,
                            span<const std::byte> signature) noexcept {
    RELOCO_UNSAFE("a key of ours; every buffer is read for its size") {
      return load(key, false, message.size()) && (is_ecdsa(Kind) ? ::psa_verify_hash : ::psa_verify_message)(
                                                     key_, algorithm(message.size()), bytes(message), message.size(),
                                                     bytes(signature), signature.size()) == PSA_SUCCESS;
    }
  }
  [[nodiscard]] bool agree(span<const std::byte> secret, span<const std::byte> key, span<std::byte> out) noexcept {
    RELOCO_UNSAFE("a key of ours; every buffer is used for its size") {
      std::size_t size = 0;
      return load(secret, true, digest_size, true) &&
             ::psa_raw_key_agreement(PSA_ALG_ECDH, key_, bytes(key), key.size(), writable(out), out.size(), &size) ==
                 PSA_SUCCESS &&
             size == out.size();
    }
  }

private:
  static constexpr std::size_t digest_size = pk_secret_size(Kind); // that goes with the curve
  /** @brief For ECDSA with a digest of so many bytes. */
  [[nodiscard]] static ::psa_algorithm_t algorithm(std::size_t digest = digest_size) noexcept {
    return is_ecdsa(Kind)            ? PSA_ALG_ECDSA(digest == 32   ? PSA_ALG_SHA_256
                                                     : digest == 48 ? PSA_ALG_SHA_384
                                                                    : PSA_ALG_SHA_512)
           : Kind == pk_kind::x25519 ? PSA_ALG_ECDH
                                     : PSA_ALG_PURE_EDDSA;
  }
  void drop() noexcept {
    if (key_ != PSA_KEY_ID_NULL) {
      RELOCO_UNSAFE("key_ is ours, and destroyed here only") { (void)::psa_destroy_key(key_); }
      key_ = PSA_KEY_ID_NULL;
    }
  }
  [[nodiscard]] bool load(span<const std::byte> key, bool secret, std::size_t digest = digest_size,
                          bool agrees = Kind == pk_kind::x25519) noexcept {
    drop();
    constexpr ::psa_ecc_family_t family = is_ecdsa(Kind)            ? PSA_ECC_FAMILY_SECP_R1
                                          : Kind == pk_kind::x25519 ? PSA_ECC_FAMILY_MONTGOMERY
                                                                    : PSA_ECC_FAMILY_TWISTED_EDWARDS;
    RELOCO_UNSAFE("psa_crypto_init may be called again, and key is read for its size") {
      ::psa_key_attributes_t about = PSA_KEY_ATTRIBUTES_INIT;
      ::psa_set_key_type(&about, secret ? PSA_KEY_TYPE_ECC_KEY_PAIR(family) : PSA_KEY_TYPE_ECC_PUBLIC_KEY(family));
      ::psa_set_key_bits(&about, Kind == pk_kind::ecdsa_p256 ? 256U : Kind == pk_kind::ecdsa_p384 ? 384U : 255U);
      ::psa_set_key_usage_flags(&about, agrees           ? PSA_KEY_USAGE_DERIVE
                                        : is_ecdsa(Kind) ? secret ? PSA_KEY_USAGE_SIGN_HASH : PSA_KEY_USAGE_VERIFY_HASH
                                        : secret         ? PSA_KEY_USAGE_SIGN_MESSAGE
                                                         : PSA_KEY_USAGE_VERIFY_MESSAGE);
      ::psa_set_key_algorithm(&about, agrees ? PSA_ALG_ECDH : algorithm(digest));
      return ::psa_crypto_init() == PSA_SUCCESS &&
             ::psa_import_key(&about, bytes(key), key.size(), &key_) == PSA_SUCCESS;
    }
  }
  [[nodiscard]] static const std::uint8_t *bytes(span<const std::byte> v RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("bytes may be read as unsigned char") { return reinterpret_cast<const std::uint8_t *>(v.data()); }
  }
  [[nodiscard]] static std::uint8_t *writable(span<std::byte> v RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("bytes may be written as unsigned char") { return reinterpret_cast<std::uint8_t *>(v.data()); }
  }

  ::psa_key_id_t key_{PSA_KEY_ID_NULL};
};

} // namespace reloco::detail
