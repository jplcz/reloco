// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file signs_with.hpp
 * @brief What X.509 and CMS write for a kind of signer: algorithms, public keys, signatures. */

#include "../../array.hpp"
#include "../../der.hpp"
#include "../../lifetime.hpp"
#include "../../signature.hpp"
#include "../../span.hpp"
#include "hash_kind.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco::detail::x509 {

template <typename Signer> struct signs_with;
template <> struct signs_with<ecdsa_p256_signer> {
  static constexpr hash_kind hash = hash_kind::sha256;
  static constexpr std::uint8_t digest = 1;
  static constexpr array<std::uint8_t, 8> oid{0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x04, 0x03, 0x02};
  static constexpr array<std::uint8_t, 8> curve{0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x07};
};
template <> struct signs_with<ecdsa_p384_signer> {
  static constexpr hash_kind hash = hash_kind::sha384;
  static constexpr std::uint8_t digest = 2;
  static constexpr array<std::uint8_t, 8> oid{0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x04, 0x03, 0x03};
  static constexpr array<std::uint8_t, 5> curve{0x2B, 0x81, 0x04, 0x00, 0x22};
};
template <> struct signs_with<ed25519_signer> {
  static constexpr hash_kind hash = hash_kind::sha512;
  static constexpr std::uint8_t digest = 3;
  static constexpr array<std::uint8_t, 3> oid{0x2B, 0x65, 0x70};
};

/** @brief Makes a BIT STRING of what was written since the size was @p from. */
inline void end_bits(der::writer &w, std::size_t from) noexcept {
  w.byte(0);
  w.wrap(der::tag::bit_string, from);
}

/** @brief The AlgorithmIdentifier of the signatures. */
template <typename Signer> void write_algorithm(der::writer &w) noexcept {
  const std::size_t from = w.size();
  w.oid(signs_with<Signer>::oid);
  w.wrap(der::tag::sequence, from);
}
/** @brief SubjectPublicKeyInfo. */
template <typename Signer> void write_public_key(der::writer &w, span<const std::byte> key) noexcept {
  const std::size_t from = w.size();
  w.raw(key);
  end_bits(w, from);
  const std::size_t algorithm = w.size();
  if constexpr (signs_with<Signer>::digest == 3) {
    w.oid(signs_with<Signer>::oid);
  } else {
    w.oid(signs_with<Signer>::curve);
    w.oid(array<std::uint8_t, 7>{0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x02, 0x01});
  }
  w.wrap(der::tag::sequence, algorithm);
  w.wrap(der::tag::sequence, from);
}
/** @brief The bytes of a signature as X.509 and CMS have them: ECDSA as a sequence of two numbers. */
template <typename Signer> void write_signature(der::writer &w, span<const std::byte> signature) noexcept {
  if constexpr (signs_with<Signer>::digest == 3) {
    w.raw(signature);
  } else {
    const std::size_t from = w.size();
    const std::size_t half = signature.size() / 2U;
    w.positive(signature.subspan(half));
    w.positive(signature.first(half));
    w.wrap(der::tag::sequence, from);
  }
}

} // namespace reloco::detail::x509
