// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file rsa_gcrypt.hpp
 * @brief libgcrypt behind `rsa.hpp`. */

#include "../../lifetime.hpp"
#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"
#include "rsa_kind.hpp"

#include "gcrypt.hpp"

#include <gcrypt.h>

#include <cstddef>
#include <cstdint>

namespace reloco::detail {

class gcrypt_rsa_engine {
public:
  static constexpr const char *name = "libgcrypt";
  static constexpr bool verifies = true;

  gcrypt_rsa_engine() noexcept = default;
  gcrypt_rsa_engine(const gcrypt_rsa_engine &) = delete;
  gcrypt_rsa_engine &operator=(const gcrypt_rsa_engine &) = delete;
  ~gcrypt_rsa_engine() { drop(); }

  [[nodiscard]] bool verify(const rsa_question &q) noexcept {
    drop();
    const char *const hash = hash_choice<const char *>(q.hash, "sha1", "sha256", "sha384", "sha512");
    RELOCO_UNSAFE("objects of ours, freed by drop; the arguments are those that the formats name") {
      const auto digest = static_cast<int>(q.digest.size());
      return gcrypt_ready() &&
             ::gcry_sexp_build(&key_, nullptr, "(public-key(rsa(n%b)(e%b)))", static_cast<int>(q.modulus.size()),
                               q.modulus.data(), static_cast<int>(q.exponent.size()), q.exponent.data()) == 0 &&
             (q.padding == rsa_padding::pss
                  ? ::gcry_sexp_build(&message_, nullptr, "(data(flags pss)(hash %s %b)(salt-length %d))", hash, digest,
                                      q.digest.data(), digest)
                  : ::gcry_sexp_build(&message_, nullptr, "(data(flags pkcs1)(hash %s %b))", hash, digest,
                                      q.digest.data())) == 0 &&
             ::gcry_sexp_build(&signature_, nullptr, "(sig-val(rsa(s%b)))", static_cast<int>(q.signature.size()),
                               q.signature.data()) == 0 &&
             ::gcry_pk_verify(signature_, message_, key_) == 0;
    }
  }

private:
  void drop() noexcept {
    RELOCO_UNSAFE("each is null or made here, and freed here only") {
      ::gcry_sexp_release(signature_);
      ::gcry_sexp_release(message_);
      ::gcry_sexp_release(key_);
    }
    signature_ = nullptr;
    message_ = nullptr;
    key_ = nullptr;
  }

  ::gcry_sexp_t key_{nullptr};
  ::gcry_sexp_t message_{nullptr};
  ::gcry_sexp_t signature_{nullptr};
};

} // namespace reloco::detail
