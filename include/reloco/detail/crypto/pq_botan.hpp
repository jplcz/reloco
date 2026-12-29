// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file pq_botan.hpp
 * @brief Botan 3.6 or later, by its C interface, which does not throw, behind `ml_kem.hpp` and `ml_dsa.hpp`. */

#include "../../lifetime.hpp"
#include "../../mem.hpp"
#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"
#include "pq_kind.hpp"

#include <botan/build.h>
#include <botan/ffi.h>

#include <cstddef>
#include <cstdint>

namespace reloco::detail {
#if BOTAN_FFI_API_VERSION >= 20250506 && defined(BOTAN_HAS_ML_KEM) && defined(BOTAN_HAS_ML_DSA) // Botan 3.8

/** @brief A key by the name of its algorithm, and what works with it. */
class botan_pq_key {
public:
  botan_pq_key() noexcept = default;
  botan_pq_key(const botan_pq_key &) = delete;
  botan_pq_key &operator=(const botan_pq_key &) = delete;
  ~botan_pq_key() { drop(); }

  [[nodiscard]] bool load_seed(const char *algorithm, bool kem, span<const std::byte> seed) noexcept {
    drop();
    RELOCO_UNSAFE("objects of ours; the seed is read for its size") {
      return (kem ? ::botan_privkey_load_ml_kem(&secret_, bytes(seed), seed.size(), algorithm)
                  : ::botan_privkey_load_ml_dsa(&secret_, bytes(seed), seed.size(), algorithm)) == 0;
    }
  }
  [[nodiscard]] bool load_public(const char *algorithm, bool kem, span<const std::byte> key) noexcept {
    drop();
    RELOCO_UNSAFE("objects of ours; the key is read for its size") {
      return (kem ? ::botan_pubkey_load_ml_kem(&public_, bytes(key), key.size(), algorithm)
                  : ::botan_pubkey_load_ml_dsa(&public_, bytes(key), key.size(), algorithm)) == 0;
    }
  }
  [[nodiscard]] bool public_key(span<std::byte> out) noexcept {
    RELOCO_UNSAFE("objects of ours; copy_view writes out for its size") {
      return ::botan_privkey_export_pubkey(&public_, secret_) == 0 &&
             ::botan_pubkey_view_raw(public_, &out, &copy_view) == 0;
    }
  }
  [[nodiscard]] bool encapsulate(span<const std::byte> random, span<std::byte> ciphertext,
                                 span<std::byte> secret) noexcept {
    RELOCO_UNSAFE("objects of ours, which are gone before random is; every buffer is used for its size") {
      std::size_t size = ciphertext.size();
      std::size_t secret_size = secret.size();
      const std::uint8_t none = 0;
      const bool good =
          ::botan_rng_init_custom(&random_, "given", &random, &take_random, nullptr, nullptr) == 0 &&
          ::botan_pk_op_kem_encrypt_create(&encrypt_, public_, "Raw") == 0 &&
          ::botan_pk_op_kem_encrypt_create_shared_key(encrypt_, random_, &none, 0, secret.size(), writable(secret),
                                                      &secret_size, writable(ciphertext), &size) == 0 &&
          size == ciphertext.size() && secret_size == secret.size();
      drop();
      return good;
    }
  }
  [[nodiscard]] bool decapsulate(span<const std::byte> ciphertext, span<std::byte> secret) noexcept {
    RELOCO_UNSAFE("objects of ours; every buffer is used for its size") {
      std::size_t size = secret.size();
      const std::uint8_t none = 0;
      return ::botan_pk_op_kem_decrypt_create(&decrypt_, secret_, "Raw") == 0 &&
             ::botan_pk_op_kem_decrypt_shared_key(decrypt_, &none, 0, bytes(ciphertext), ciphertext.size(),
                                                  secret.size(), writable(secret), &size) == 0 &&
             size == secret.size();
    }
  }
  [[nodiscard]] bool sign(span<const std::byte> message, span<std::byte> out) noexcept {
    RELOCO_UNSAFE("objects of ours; every buffer is used for its size") {
      std::size_t size = out.size();
      return ::botan_rng_init(&random_, "system") == 0 &&
             ::botan_pk_op_sign_create(&sign_, secret_, "Randomized", 0) == 0 &&
             ::botan_pk_op_sign_update(sign_, bytes(message), message.size()) == 0 &&
             ::botan_pk_op_sign_finish(sign_, random_, writable(out), &size) == 0 && size == out.size();
    }
  }
  [[nodiscard]] bool verify(span<const std::byte> message, span<const std::byte> signature) noexcept {
    RELOCO_UNSAFE("objects of ours; every buffer is read for its size") {
      return ::botan_pk_op_verify_create(&verify_, public_, "", 0) == 0 &&
             ::botan_pk_op_verify_update(verify_, bytes(message), message.size()) == 0 &&
             ::botan_pk_op_verify_finish(verify_, bytes(signature), signature.size()) == 0; // 1: a wrong one
    }
  }

private:
  void drop() noexcept {
    RELOCO_UNSAFE("each is null or made here, and freed and wiped here only") {
      (void)::botan_pk_op_kem_encrypt_destroy(encrypt_);
      (void)::botan_pk_op_kem_decrypt_destroy(decrypt_);
      (void)::botan_pk_op_sign_destroy(sign_);
      (void)::botan_pk_op_verify_destroy(verify_);
      (void)::botan_pubkey_destroy(public_);
      (void)::botan_privkey_destroy(secret_);
      (void)::botan_rng_destroy(random_);
    }
    encrypt_ = nullptr;
    decrypt_ = nullptr;
    sign_ = nullptr;
    verify_ = nullptr;
    public_ = nullptr;
    secret_ = nullptr;
    random_ = nullptr;
  }
  /** @brief Gives the library the random bytes that the caller has, and no others. */
  static int take_random(void *from, std::uint8_t *out, std::size_t size) noexcept {
    RELOCO_UNSAFE("called by the library, during a call from here, with the context given there") {
      span<const std::byte> &random = *static_cast<span<const std::byte> *>(from);
      if (size > random.size()) {
        return -1;
      }
      span<std::byte>(reinterpret_cast<std::byte *>(out), size).copy_from(random.first(size));
      random = random.subspan(size);
      return 0;
    }
  }
  /** @brief For the functions that lend their result: @p to is a `span<std::byte>` with the size that it must have. */
  static int copy_view(::botan_view_ctx to, const std::uint8_t *data, std::size_t size) noexcept {
    RELOCO_UNSAFE("called by the library, during a call from here, with the context given there") {
      const span<std::byte> out = *static_cast<span<std::byte> *>(to);
      if (size != out.size()) {
        return -1;
      }
      out.copy_from(span<const std::byte>(reinterpret_cast<const std::byte *>(data), size));
      return 0;
    }
  }
  [[nodiscard]] static const unsigned char *bytes(span<const std::byte> v RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("bytes may be read as unsigned char") { return reinterpret_cast<const unsigned char *>(v.data()); }
  }
  [[nodiscard]] static unsigned char *writable(span<std::byte> v RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("bytes may be written as unsigned char") { return reinterpret_cast<unsigned char *>(v.data()); }
  }

  ::botan_privkey_t secret_{nullptr};
  ::botan_pubkey_t public_{nullptr};
  ::botan_pk_op_kem_encrypt_t encrypt_{nullptr};
  ::botan_pk_op_kem_decrypt_t decrypt_{nullptr};
  ::botan_pk_op_sign_t sign_{nullptr};
  ::botan_pk_op_verify_t verify_{nullptr};
  ::botan_rng_t random_{nullptr};
};

template <kem_kind Kind> class kem_engine {
public:
  static constexpr const char *name = "Botan";
  static constexpr bool available = true;

  [[nodiscard]] bool public_key(span<const std::byte> seed, span<std::byte> out) noexcept {
    return key_.load_seed(algorithm, true, seed) && key_.public_key(out);
  }
  [[nodiscard]] bool encapsulate(span<const std::byte> key, span<const std::byte> random, span<std::byte> ciphertext,
                                 span<std::byte> secret) noexcept {
    return key_.load_public(algorithm, true, key) && key_.encapsulate(random, ciphertext, secret);
  }
  [[nodiscard]] bool decapsulate(span<const std::byte> seed, span<const std::byte> ciphertext,
                                 span<std::byte> secret) noexcept {
    return key_.load_seed(algorithm, true, seed) && key_.decapsulate(ciphertext, secret);
  }

private:
  static constexpr const char *algorithm = Kind == kem_kind::ml_kem_512   ? "ML-KEM-512"
                                           : Kind == kem_kind::ml_kem_768 ? "ML-KEM-768"
                                                                          : "ML-KEM-1024";
  botan_pq_key key_{};
};
template <ml_dsa_kind Kind> class ml_dsa_engine {
public:
  static constexpr const char *name = "Botan";
  static constexpr bool available = true;

  [[nodiscard]] bool public_key(span<const std::byte> seed, span<std::byte> out) noexcept {
    return key_.load_seed(algorithm, false, seed) && key_.public_key(out);
  }
  [[nodiscard]] bool sign(span<const std::byte> seed, span<const std::byte> message, span<std::byte> out) noexcept {
    return key_.load_seed(algorithm, false, seed) && key_.sign(message, out);
  }
  [[nodiscard]] bool verify(span<const std::byte> key, span<const std::byte> message,
                            span<const std::byte> signature) noexcept {
    return key_.load_public(algorithm, false, key) && key_.verify(message, signature);
  }

private:
  static constexpr const char *algorithm = Kind == ml_dsa_kind::ml_dsa_44   ? "ML-DSA-4x4"
                                           : Kind == ml_dsa_kind::ml_dsa_65 ? "ML-DSA-6x5"
                                                                            : "ML-DSA-8x7";
  botan_pq_key key_{};
};

#else
template <kem_kind Kind> using kem_engine = no_pq_engine<Kind>;
template <ml_dsa_kind Kind> using ml_dsa_engine = no_pq_engine<Kind>;
#endif
} // namespace reloco::detail
