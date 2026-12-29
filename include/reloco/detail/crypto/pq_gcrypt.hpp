// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file pq_gcrypt.hpp
 * @brief libgcrypt 1.12 or later behind `ml_kem.hpp` and `ml_dsa.hpp`. It has no form of a secret key as short as the
 * seed, so an object for ML-KEM has 1.6 to 3.2 KiB for that.
 *
 * The library keeps secret keys of ML-DSA in lists that it wipes only if the program has set up its secure memory. */

#include "../../array.hpp"
#include "../../lifetime.hpp"
#include "../../mem.hpp"
#include "../../secure_wipe.hpp"
#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"
#include "pq_kind.hpp"

#include "gcrypt.hpp"

#include <cstddef>

namespace reloco::detail {
#if GCRYPT_VERSION_NUMBER >= 0x010C00

template <kem_kind Kind> class kem_engine {
public:
  static constexpr const char *name = "libgcrypt";
  static constexpr bool available = true;

  kem_engine() noexcept = default;
  kem_engine(const kem_engine &) = delete;
  kem_engine &operator=(const kem_engine &) = delete;
  ~kem_engine() { secure_wipe(expanded_); }

  [[nodiscard]] bool public_key(span<const std::byte> seed, span<std::byte> out) noexcept {
    RELOCO_UNSAFE("every buffer is used for its size") {
      return gcrypt_ready() && ::gcry_kem_genkey(algorithm, out.data(), out.size(), expanded_.data(), expanded_.size(),
                                                 seed.data(), seed.size()) == 0;
    }
  }
  [[nodiscard]] bool encapsulate(span<const std::byte> key, span<const std::byte> random, span<std::byte> ciphertext,
                                 span<std::byte> secret) noexcept {
    RELOCO_UNSAFE("every buffer is used for its size") {
      return gcrypt_ready() && is_key(key) &&
             ::gcry_kem_encap(algorithm, key.data(), key.size(), ciphertext.data(), ciphertext.size(), secret.data(),
                              secret.size(), random.data(), random.size()) == 0;
    }
  }
  [[nodiscard]] bool decapsulate(span<const std::byte> seed, span<const std::byte> ciphertext,
                                 span<std::byte> secret) noexcept {
    RELOCO_UNSAFE("every buffer is used for its size") {
      return gcrypt_ready() &&
             ::gcry_kem_genkey(algorithm, public_.data(), public_.size(), expanded_.data(), expanded_.size(),
                               seed.data(), seed.size()) == 0 &&
             ::gcry_kem_decap(algorithm, expanded_.data(), expanded_.size(), ciphertext.data(), ciphertext.size(),
                              secret.data(), secret.size(), nullptr, 0) == 0;
    }
  }

private:
  static constexpr int algorithm = Kind == kem_kind::ml_kem_512   ? ::GCRY_KEM_MLKEM512
                                   : Kind == kem_kind::ml_kem_768 ? ::GCRY_KEM_MLKEM768
                                                                  : ::GCRY_KEM_MLKEM1024;
  /** @brief What FIPS 203 asks for before a key is used: every number in it, of 12 bits, is below 3329. */
  [[nodiscard]] static bool is_key(span<const std::byte> key) noexcept {
    for (std::size_t i = 0; i + 3 <= key.size() - 32; i += 3) {
      const unsigned a = std::to_integer<unsigned>(key[i]);
      const unsigned b = std::to_integer<unsigned>(key[i + 1]);
      const unsigned c = std::to_integer<unsigned>(key[i + 2]);
      if ((a | (b & 0x0FU) << 8U) >= 3329 || (b >> 4U | c << 4U) >= 3329) {
        return false;
      }
    }
    return true;
  }

  array<std::byte, kem_expanded_size(Kind)> expanded_{};
  array<std::byte, kem_public_size(Kind)> public_{};
};

template <ml_dsa_kind Kind> class ml_dsa_engine {
public:
  static constexpr const char *name = "libgcrypt";
  static constexpr bool available = true;

  ml_dsa_engine() noexcept = default;
  ml_dsa_engine(const ml_dsa_engine &) = delete;
  ml_dsa_engine &operator=(const ml_dsa_engine &) = delete;
  ~ml_dsa_engine() { drop(); }

  [[nodiscard]] bool public_key(span<const std::byte> seed, span<std::byte> out) noexcept {
    return load_seed(seed) && part(key_, "p", out);
  }
  [[nodiscard]] bool sign(span<const std::byte> seed, span<const std::byte> message, span<std::byte> out) noexcept {
    RELOCO_UNSAFE("objects of ours, freed by drop") {
      return load_seed(seed) && load_message(message) && ::gcry_pk_sign(&signature_, message_, key_) == 0 &&
             part(signature_, "s", out);
    }
  }
  [[nodiscard]] bool verify(span<const std::byte> key, span<const std::byte> message,
                            span<const std::byte> signature) noexcept {
    drop();
    RELOCO_UNSAFE("objects of ours, freed by drop; the arguments are those that the formats name") {
      return gcrypt_ready() &&
             ::gcry_sexp_build(&key_, nullptr,
                               Kind == ml_dsa_kind::ml_dsa_44   ? "(public-key(dilithium2(p%b)))"
                               : Kind == ml_dsa_kind::ml_dsa_65 ? "(public-key(dilithium3(p%b)))"
                                                                : "(public-key(dilithium5(p%b)))",
                               static_cast<int>(key.size()), key.data()) == 0 &&
             ::gcry_sexp_build(&signature_, nullptr,
                               Kind == ml_dsa_kind::ml_dsa_44   ? "(sig-val(dilithium2(s%b)))"
                               : Kind == ml_dsa_kind::ml_dsa_65 ? "(sig-val(dilithium3(s%b)))"
                                                                : "(sig-val(dilithium5(s%b)))",
                               static_cast<int>(signature.size()), signature.data()) == 0 &&
             load_message(message) && ::gcry_pk_verify(signature_, message_, key_) == 0;
    }
  }

private:
  void drop() noexcept {
    RELOCO_UNSAFE("each is null or made here, and freed here only") {
      ::gcry_sexp_release(signature_);
      ::gcry_sexp_release(message_);
      ::gcry_sexp_release(key_);
    }
    key_ = nullptr;
    message_ = nullptr;
    signature_ = nullptr;
  }
  [[nodiscard]] bool load_seed(span<const std::byte> seed) noexcept {
    drop();
    RELOCO_UNSAFE("objects of ours, freed here or by drop; the arguments are those that the formats name") {
      ::gcry_sexp_t wanted = nullptr;
      ::gcry_sexp_t both = nullptr;
      const bool ready = gcrypt_ready(); // before anything else of the library
      const gcrypt_secret secret(ready ? seed : span<const std::byte>());
      const bool good = ready && secret &&
                        ::gcry_sexp_build(&wanted, nullptr,
                                          Kind == ml_dsa_kind::ml_dsa_44   ? "(genkey(dilithium2(S%b)))"
                                          : Kind == ml_dsa_kind::ml_dsa_65 ? "(genkey(dilithium3(S%b)))"
                                                                           : "(genkey(dilithium5(S%b)))",
                                          secret.size(), secret.data()) == 0 &&
                        ::gcry_pk_genkey(&both, wanted) == 0;
      if (good) {
        key_ = ::gcry_sexp_find_token(both, "private-key", 0);
      }
      ::gcry_sexp_release(wanted);
      ::gcry_sexp_release(both);
    }
    return key_ != nullptr;
  }
  /** @brief The library refuses an empty context, so it gets what FIPS 204 makes of one: two zeros and the message. */
  [[nodiscard]] bool load_message(span<const std::byte> message) noexcept {
    RELOCO_UNSAFE("message_ is freed by drop, and the room here; the arguments are those that the format names") {
      const std::size_t size = message.size() + 2;
      auto *const room = static_cast<std::byte *>(::gcry_malloc(size));
      if (room == nullptr) {
        return false;
      }
      const span<std::byte> all(room, size);
      all[0] = std::byte{0};
      all[1] = std::byte{0};
      all.subspan(2).copy_from(message);
      const bool good = ::gcry_sexp_build(&message_, nullptr, "(data(flags no-prefix)(value %b))",
                                          static_cast<int>(size), static_cast<const void *>(room)) == 0;
      ::gcry_free(room);
      return good;
    }
  }
  /** @brief Copies the bytes of @p which in @p list, which have to be as many as in @p out. */
  [[nodiscard]] static bool part(::gcry_sexp_t list, const char *which, span<std::byte> out) noexcept {
    RELOCO_UNSAFE("what is found is read before it is freed") {
      ::gcry_sexp_t found = ::gcry_sexp_find_token(list, which, 1);
      std::size_t size = 0;
      const char *const at = found == nullptr ? nullptr : ::gcry_sexp_nth_data(found, 1, &size);
      const bool good = at != nullptr && size == out.size();
      if (good) {
        out.copy_from(span<const std::byte>(reinterpret_cast<const std::byte *>(at), size));
      }
      ::gcry_sexp_release(found);
      return good;
    }
  }

  ::gcry_sexp_t key_{nullptr};
  ::gcry_sexp_t message_{nullptr};
  ::gcry_sexp_t signature_{nullptr};
};

#else
template <kem_kind Kind> using kem_engine = no_pq_engine<Kind>;
template <ml_dsa_kind Kind> using ml_dsa_engine = no_pq_engine<Kind>;
#endif
} // namespace reloco::detail
