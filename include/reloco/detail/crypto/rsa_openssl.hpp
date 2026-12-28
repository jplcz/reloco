// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file rsa_openssl.hpp
 * @brief OpenSSL 1.1.1 or later behind `rsa.hpp`. */

#include "../../lifetime.hpp"
#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"
#include "rsa_kind.hpp"

#include "../../mem.hpp"

#include <openssl/evp.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>

#include <cstddef>
#include <cstdint>

namespace reloco::detail {

class openssl_rsa_engine {
public:
  static constexpr const char *name = "OpenSSL";
  static constexpr bool verifies = true;

  openssl_rsa_engine() noexcept = default;
  openssl_rsa_engine(const openssl_rsa_engine &) = delete;
  openssl_rsa_engine &operator=(const openssl_rsa_engine &) = delete;
  ~openssl_rsa_engine() { drop(); }

  [[nodiscard]] bool verify(const rsa_question &q) noexcept {
    drop();
    der_.set(q.modulus, q.exponent);
    RELOCO_UNSAFE("every buffer is read for its size; what is made is freed by drop") {
      const unsigned char *from = bytes(der_.bytes());
      const ::EVP_MD *const hash = hash_choice(q.hash, ::EVP_sha1(), ::EVP_sha256(), ::EVP_sha384(), ::EVP_sha512());
      key_ = unsafe_unbound(::d2i_PublicKey(EVP_PKEY_RSA, nullptr, &from, static_cast<long>(der_.bytes().size())));
      context_ = key_ == nullptr ? nullptr : ::EVP_PKEY_CTX_new(key_, nullptr);
      const bool pss = q.padding == rsa_padding::pss;
      return context_ != nullptr && ::EVP_PKEY_verify_init(context_) == 1 &&
             ::EVP_PKEY_CTX_set_rsa_padding(context_, pss ? RSA_PKCS1_PSS_PADDING : RSA_PKCS1_PADDING) == 1 &&
             ::EVP_PKEY_CTX_set_signature_md(context_, hash) == 1 &&
             (!pss || ::EVP_PKEY_CTX_set_rsa_pss_saltlen(context_, -1) == 1) && // as long as the digest
             ::EVP_PKEY_verify(context_, bytes(q.signature), q.signature.size(), bytes(q.digest), q.digest.size()) == 1;
    }
  }

private:
  void drop() noexcept {
    RELOCO_UNSAFE("each is null or made here, and freed here only") {
      ::EVP_PKEY_CTX_free(context_);
      ::EVP_PKEY_free(key_);
    }
    context_ = nullptr;
    key_ = nullptr;
  }
  [[nodiscard]] static const unsigned char *bytes(span<const std::byte> v RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("bytes may be read as unsigned char") { return reinterpret_cast<const unsigned char *>(v.data()); }
  }

  rsa_key_der der_{};
  ::EVP_PKEY *key_{nullptr};
  ::EVP_PKEY_CTX *context_{nullptr};
};

} // namespace reloco::detail
