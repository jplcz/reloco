// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file pq_wolfssl.hpp
 * @brief wolfSSL (wolfCrypt) behind `ml_kem.hpp`, if it was built with it. ML-DSA is not used from there. */

#include "../../lifetime.hpp"
#include "../../mem.hpp"
#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"
#include "pq_kind.hpp"

#include <wolfssl/options.h>

#include <wolfssl/wolfcrypt/types.h>
#if defined(WOLFSSL_HAVE_MLKEM)
#include <wolfssl/wolfcrypt/wc_mlkem.h>
#endif

#include <cstddef>

namespace reloco::detail {

#if defined(WOLFSSL_HAVE_MLKEM)
template <kem_kind Kind> class wolfssl_kem_engine {
public:
  static constexpr const char *name = "wolfSSL";
  static constexpr bool available = true;

  wolfssl_kem_engine() noexcept = default;
  wolfssl_kem_engine(const wolfssl_kem_engine &) = delete;
  wolfssl_kem_engine &operator=(const wolfssl_kem_engine &) = delete;
  ~wolfssl_kem_engine() { drop(); }

  [[nodiscard]] bool public_key(span<const std::byte> seed, span<std::byte> out) noexcept {
    RELOCO_UNSAFE("an initialized key; every buffer is used for its size") {
      return load_seed(seed) &&
             ::wc_MlKemKey_EncodePublicKey(&key_, writable(out), static_cast<::word32>(out.size())) == 0;
    }
  }
  [[nodiscard]] bool encapsulate(span<const std::byte> key, span<const std::byte> random, span<std::byte> ciphertext,
                                 span<std::byte> secret) noexcept {
    RELOCO_UNSAFE("an initialized key; the buffers have the sizes that the kind has") {
      return begin() && ::wc_MlKemKey_DecodePublicKey(&key_, bytes(key), static_cast<::word32>(key.size())) == 0 &&
             ::wc_MlKemKey_EncapsulateWithRandom(&key_, writable(ciphertext), writable(secret), bytes(random),
                                                 static_cast<int>(random.size())) == 0;
    }
  }
  [[nodiscard]] bool decapsulate(span<const std::byte> seed, span<const std::byte> ciphertext,
                                 span<std::byte> secret) noexcept {
    RELOCO_UNSAFE("an initialized key; the buffers have the sizes that the kind has") {
      return load_seed(seed) && ::wc_MlKemKey_Decapsulate(&key_, writable(secret), bytes(ciphertext),
                                                          static_cast<::word32>(ciphertext.size())) == 0;
    }
  }

private:
  static constexpr int type = Kind == kem_kind::ml_kem_512   ? ::WC_ML_KEM_512
                              : Kind == kem_kind::ml_kem_768 ? ::WC_ML_KEM_768
                                                             : ::WC_ML_KEM_1024;
  void drop() noexcept {
    if (made_) {
      RELOCO_UNSAFE("initialized, and freed once; the library wipes private keys") { (void)::wc_MlKemKey_Free(&key_); }
    }
    made_ = false;
  }
  [[nodiscard]] bool begin() noexcept {
    drop();
    RELOCO_UNSAFE("a member, which does not move, not initialized or freed") {
      made_ = ::wc_MlKemKey_Init(&key_, type, nullptr, INVALID_DEVID) == 0;
    }
    return made_;
  }
  [[nodiscard]] bool load_seed(span<const std::byte> seed) noexcept {
    RELOCO_UNSAFE("an initialized key; the seed is read for its size") {
      return begin() && ::wc_MlKemKey_MakeKeyWithRandom(&key_, bytes(seed), static_cast<int>(seed.size())) == 0;
    }
  }
  [[nodiscard]] static const unsigned char *bytes(span<const std::byte> v RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("bytes may be read as unsigned char") { return reinterpret_cast<const unsigned char *>(v.data()); }
  }
  [[nodiscard]] static unsigned char *writable(span<std::byte> v RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("bytes may be written as unsigned char") { return reinterpret_cast<unsigned char *>(v.data()); }
  }

  ::MlKemKey key_{};
  bool made_{false};
};
template <kem_kind Kind> using kem_engine = wolfssl_kem_engine<Kind>;
#else
template <kem_kind Kind> using kem_engine = no_pq_engine<Kind>;
#endif
template <ml_dsa_kind Kind> using ml_dsa_engine = no_pq_engine<Kind>;

} // namespace reloco::detail
