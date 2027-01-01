// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file pk_wolfssl.hpp
 * @brief wolfSSL (wolfCrypt) behind `signature.hpp` and `key_exchange.hpp`. */

#include "../../array.hpp"
#include "../../lifetime.hpp"
#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"
#include "pk_kind.hpp"

#include <wolfssl/options.h>

#include <wolfssl/wolfcrypt/curve25519.h>
#include <wolfssl/wolfcrypt/ecc.h>
#include <wolfssl/wolfcrypt/ed25519.h>
#include <wolfssl/wolfcrypt/random.h>

#include <cstddef>
#include <type_traits>

namespace reloco::detail {

/** @brief Stands for a type of key that the library was built without. */
struct wolfssl_no_key {};
#if defined(HAVE_ED25519)
using wolfssl_ed25519_key = ::ed25519_key;
#else
using wolfssl_ed25519_key = wolfssl_no_key;
#endif
#if defined(HAVE_CURVE25519)
using wolfssl_x25519_key = ::curve25519_key;
#else
using wolfssl_x25519_key = wolfssl_no_key;
#endif
#if defined(HAVE_ECC)
using wolfssl_p256_key = ::ecc_key;
#else
using wolfssl_p256_key = wolfssl_no_key;
#endif
#if defined(HAVE_ECC) && (defined(HAVE_ECC384) || defined(HAVE_ALL_CURVES))
using wolfssl_p384_key = ::ecc_key;
#else
using wolfssl_p384_key = wolfssl_no_key;
#endif

template <pk_kind Kind> class wolfssl_pk_engine {
  using key_type = std::conditional_t<
      Kind == pk_kind::ed25519, wolfssl_ed25519_key,
      std::conditional_t<Kind == pk_kind::x25519, wolfssl_x25519_key,
                         std::conditional_t<Kind == pk_kind::ecdsa_p384, wolfssl_p384_key, wolfssl_p256_key>>>;

public:
  static constexpr const char *name = "wolfSSL";
  /** @brief What the library was built with. */
  static constexpr bool verifies = !std::is_same_v<key_type, wolfssl_no_key>;
  static constexpr bool signs = verifies;

  wolfssl_pk_engine() noexcept = default;
  wolfssl_pk_engine(const wolfssl_pk_engine &) = delete;
  wolfssl_pk_engine &operator=(const wolfssl_pk_engine &) = delete;
  ~wolfssl_pk_engine() { drop(); }

  [[nodiscard]] bool public_key(span<const std::byte> secret, span<std::byte> out) noexcept {
    RELOCO_UNSAFE("an initialized key; out is written for its size") {
      if (!begin()) {
        return false;
      }
      auto size = static_cast<::word32>(out.size());
      if constexpr (is_ecdsa(Kind)) {
        return ::wc_ecc_import_private_key_ex(bytes(secret), static_cast<::word32>(secret.size()), nullptr, 0, &key_,
                                              curve) == 0 &&
               ::wc_ecc_make_pub_ex(&key_, nullptr, &random_) == 0 &&
               ::wc_ecc_export_x963(&key_, writable(out), &size) == 0 && size == out.size();
      } else {
        return ::wc_ed25519_import_private_only(bytes(secret), static_cast<::word32>(secret.size()), &key_) == 0 &&
               ::wc_ed25519_make_public(&key_, writable(out), size) == 0;
      }
    }
  }
  [[nodiscard]] bool sign(span<const std::byte> secret, span<const std::byte> key, span<const std::byte> message,
                          span<std::byte> out) noexcept {
    RELOCO_UNSAFE("an initialized key; every buffer is used for its size") {
      if (!begin()) {
        return false;
      }
      const auto secret_size = static_cast<::word32>(secret.size());
      const auto key_size = static_cast<::word32>(key.size());
      const auto message_size = static_cast<::word32>(message.size());
      if constexpr (is_ecdsa(Kind)) {
        array<::byte, 112> der{};
        auto size = static_cast<::word32>(der.size());
        if (::wc_ecc_import_private_key_ex(bytes(secret), secret_size, bytes(key), key_size, &key_, curve) != 0 ||
            ::wc_ecc_sign_hash(bytes(message), message_size, der.data(), &size, &random_, &key_) != 0) {
          return false;
        }
        array<::byte, 49> part{};
        array<::byte, 49> other{};
        auto r = static_cast<::word32>(part.size());
        auto s = static_cast<::word32>(other.size());
        return ::wc_ecc_sig_to_rs(der.data(), size, part.data(), &r, other.data(), &s) == 0 &&
               number(part.as_span().first(r), out.first(half)) && number(other.as_span().first(s), out.subspan(half));
      } else {
        const ::byte none = 0; // the library takes no null
        auto size = static_cast<::word32>(out.size());
        return ::wc_ed25519_import_private_key(bytes(secret), secret_size, bytes(key), key_size, &key_) == 0 &&
               ::wc_ed25519_sign_msg(message.empty() ? &none : bytes(message), message_size, writable(out), &size,
                                     &key_) == 0 &&
               size == out.size();
      }
    }
  }
  [[nodiscard]] bool verify(span<const std::byte> key, span<const std::byte> message,
                            span<const std::byte> signature) noexcept {
    RELOCO_UNSAFE("an initialized key; every buffer is read for its size") {
      if (!begin()) {
        return false;
      }
      int good = 0;
      const auto key_size = static_cast<::word32>(key.size());
      const auto message_size = static_cast<::word32>(message.size());
      if constexpr (is_ecdsa(Kind)) {
        array<::byte, 112> der{};
        auto size = static_cast<::word32>(der.size());
        return ::wc_ecc_import_x963_ex(bytes(key), key_size, &key_, curve) == 0 && ::wc_ecc_check_key(&key_) == 0 &&
               ::wc_ecc_rs_raw_to_sig(bytes(signature.first(half)), half, bytes(signature.subspan(half)), half,
                                      der.data(), &size) == 0 &&
               ::wc_ecc_verify_hash(der.data(), size, bytes(message), message_size, &good, &key_) == 0 && good == 1;
      } else {
        const ::byte none = 0; // the library takes no null
        return ::wc_ed25519_import_public(bytes(key), key_size, &key_) == 0 &&
               ::wc_ed25519_verify_msg(bytes(signature), static_cast<::word32>(signature.size()),
                                       message.empty() ? &none : bytes(message), message_size, &good, &key_) == 0 &&
               good == 1;
      }
    }
  }
  [[nodiscard]] bool agree(span<const std::byte> secret, span<const std::byte> key, span<std::byte> out) noexcept {
    RELOCO_UNSAFE("an initialized generator; every buffer is used for its size") {
      if (!begin()) {
        return false;
      }
      if constexpr (is_ecdsa(Kind)) {
        return agree_ec(secret, key, out);
      } else {
#if defined(WOLFSSL_CURVE25519_BLINDING)
        return ::wc_curve25519_generic_blind(static_cast<int>(out.size()), writable(out),
                                             static_cast<int>(secret.size()), bytes(secret),
                                             static_cast<int>(key.size()), bytes(key), &random_) == 0;
#else
        return ::wc_curve25519_generic(static_cast<int>(out.size()), writable(out), static_cast<int>(secret.size()),
                                       bytes(secret), static_cast<int>(key.size()), bytes(key)) == 0;
#endif
      }
    }
  }

private:
  static constexpr ::word32 half = static_cast<::word32>(pk_secret_size(Kind)); // of a signature
  static constexpr int curve = Kind == pk_kind::ecdsa_p384 ? ::ECC_SECP384R1 : ::ECC_SECP256R1;

  /** @brief The x of the point @p key, @p secret times; `begin` was called. */
  [[nodiscard]] bool agree_ec([[maybe_unused]] span<const std::byte> secret, [[maybe_unused]] span<const std::byte> key,
                              [[maybe_unused]] span<std::byte> out) noexcept {
#if defined(HAVE_ECC_DHE)
    RELOCO_UNSAFE("key_ and random_ are initialized, and peer is freed if it is; every buffer is used for its size") {
      key_type peer{};
      if (::wc_ecc_init(&peer) != 0) {
        return false;
      }
      auto size = static_cast<::word32>(out.size());
      const bool good = ::wc_ecc_import_private_key_ex(bytes(secret), static_cast<::word32>(secret.size()), nullptr, 0,
                                                       &key_, curve) == 0 &&
                        ::wc_ecc_import_x963_ex(bytes(key), static_cast<::word32>(key.size()), &peer, curve) == 0 &&
                        ::wc_ecc_check_key(&peer) == 0 &&
                        ::wc_ecc_shared_secret(&key_, &peer, writable(out), &size) == 0 && size == out.size();
      (void)::wc_ecc_free(&peer);
      return good;
    }
#else
    return false; // the library was built without
#endif
  }
  void drop() noexcept {
    RELOCO_UNSAFE("what is freed was initialized, and is freed once; the library wipes private keys") {
      if (key_made_) {
        if constexpr (is_ecdsa(Kind)) {
          (void)::wc_ecc_free(&key_);
        } else if constexpr (Kind == pk_kind::ed25519) {
          ::wc_ed25519_free(&key_);
        } else {
          ::wc_curve25519_free(&key_);
        }
      }
      if (random_made_) {
        (void)::wc_FreeRng(&random_);
      }
    }
    key_made_ = false;
    random_made_ = false;
  }
  [[nodiscard]] bool begin() noexcept {
    drop();
    RELOCO_UNSAFE("members, which do not move, not initialized or freed") {
      if constexpr (is_ecdsa(Kind)) {
        key_made_ = ::wc_ecc_init(&key_) == 0;
      } else if constexpr (Kind == pk_kind::ed25519) {
        key_made_ = ::wc_ed25519_init(&key_) == 0;
      } else {
        key_made_ = ::wc_curve25519_init(&key_) == 0;
      }
      if (!key_made_ || Kind == pk_kind::ed25519) {
        return key_made_;
      }
      random_made_ = ::wc_InitRng(&random_) == 0;
#if defined(ECC_TIMING_RESISTANT)
      if constexpr (is_ecdsa(Kind)) {
        return random_made_ && ::wc_ecc_set_rng(&key_, &random_) == 0;
      }
#endif
      return random_made_;
    }
  }
  /** @brief Copies a number to @p out, with zeros before it. */
  [[nodiscard]] static bool number(span<const ::byte> in, span<std::byte> out) noexcept {
    while (in.size() > out.size() && in[0] == 0) {
      in = in.subspan(1);
    }
    if (in.size() > out.size()) {
      return false;
    }
    out.fill(std::byte{0});
    for (std::size_t i = 0; i < in.size(); ++i) {
      out[out.size() - in.size() + i] = static_cast<std::byte>(in[i]);
    }
    return true;
  }
  [[nodiscard]] static const ::byte *bytes(span<const std::byte> v RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("bytes may be read as unsigned char") { return reinterpret_cast<const ::byte *>(v.data()); }
  }
  [[nodiscard]] static ::byte *writable(span<std::byte> v RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("bytes may be written as unsigned char") { return reinterpret_cast<::byte *>(v.data()); }
  }

  key_type key_{};
  ::WC_RNG random_{};
  bool key_made_{false};
  bool random_made_{false};
};

} // namespace reloco::detail
