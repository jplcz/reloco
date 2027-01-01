// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file pk_botan.hpp
 * @brief Botan 2 or 3, by its C interface, which does not throw, behind `signature.hpp` and `key_exchange.hpp`. */

#include "../../lifetime.hpp"
#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"
#include "pk_kind.hpp"

#include <botan/ffi.h>

#include <cstddef>
#include <cstdint>

namespace reloco::detail {

template <pk_kind Kind> class botan_pk_engine {
public:
  static constexpr const char *name = "Botan";
  static constexpr bool verifies = true;
  static constexpr bool signs = true;

  botan_pk_engine() noexcept = default;
  botan_pk_engine(const botan_pk_engine &) = delete;
  botan_pk_engine &operator=(const botan_pk_engine &) = delete;
  ~botan_pk_engine() { drop(); }

  [[nodiscard]] bool public_key(span<const std::byte> secret, span<std::byte> out) noexcept {
    RELOCO_UNSAFE("objects of ours; out is written for its size") {
      if (!load_secret(secret) || ::botan_privkey_export_pubkey(&public_, secret_) != 0) {
        return false;
      }
      if constexpr (is_ecdsa(Kind)) {
        out[0] = std::byte{4};
        return coordinate("public_x", out.subspan(1, half)) && coordinate("public_y", out.subspan(1 + half, half));
      } else {
#if BOTAN_FFI_API_VERSION >= 20250506 // Botan 3.8
        return ::botan_pubkey_view_raw(public_, &out, &copy_view) == 0;
#else
        return ::botan_pubkey_ed25519_get_pubkey(public_, writable(out)) == 0;
#endif
      }
    }
  }
  [[nodiscard]] bool sign(span<const std::byte> secret, span<const std::byte>, span<const std::byte> message,
                          span<std::byte> out) noexcept {
    RELOCO_UNSAFE("objects of ours; every buffer is used for its size") {
      std::size_t size = out.size();
      return load_secret(secret) && ::botan_rng_init(&random_, "system") == 0 &&
             ::botan_pk_op_sign_create(&sign_, secret_, padding, 0) == 0 &&
             ::botan_pk_op_sign_update(sign_, bytes(message), message.size()) == 0 &&
             ::botan_pk_op_sign_finish(sign_, random_, writable(out), &size) == 0 && size == out.size();
    }
  }
  [[nodiscard]] bool verify(span<const std::byte> key, span<const std::byte> message,
                            span<const std::byte> signature) noexcept {
    RELOCO_UNSAFE("objects of ours; every buffer is read for its size") {
      return load_public(key) && ::botan_pk_op_verify_create(&verify_, public_, padding, 0) == 0 &&
             ::botan_pk_op_verify_update(verify_, bytes(message), message.size()) == 0 &&
             ::botan_pk_op_verify_finish(verify_, bytes(signature), signature.size()) == 0; // 1: a wrong one
    }
  }
  [[nodiscard]] bool agree(span<const std::byte> secret, span<const std::byte> key, span<std::byte> out) noexcept {
    RELOCO_UNSAFE("objects of ours; every buffer is used for its size, and there is no salt") {
      std::size_t size = out.size();
      const std::uint8_t none = 0;
      return load_secret(secret, true) && ::botan_pk_op_key_agreement_create(&agree_, secret_, "Raw", 0) == 0 &&
             ::botan_pk_op_key_agreement(agree_, writable(out), &size, bytes(key), key.size(), &none, 0) == 0 &&
             size == out.size();
    }
  }

private:
  static constexpr std::size_t half = pk_secret_size(Kind); // of a point
  static constexpr const char *curve = Kind == pk_kind::ecdsa_p384 ? "secp384r1" : "secp256r1";
  static constexpr const char *padding = is_ecdsa(Kind) ? "Raw" : "Pure";

  void drop() noexcept {
    RELOCO_UNSAFE("each is null or made here, and freed and wiped here only") {
      (void)::botan_pk_op_sign_destroy(sign_);
      (void)::botan_pk_op_verify_destroy(verify_);
      (void)::botan_pk_op_key_agreement_destroy(agree_);
      (void)::botan_pubkey_destroy(public_);
      (void)::botan_privkey_destroy(secret_);
      (void)::botan_mp_destroy(first_);
      (void)::botan_mp_destroy(second_);
      (void)::botan_rng_destroy(random_);
    }
    sign_ = nullptr;
    verify_ = nullptr;
    agree_ = nullptr;
    public_ = nullptr;
    secret_ = nullptr;
    first_ = nullptr;
    second_ = nullptr;
    random_ = nullptr;
  }
  [[nodiscard]] bool load_secret(span<const std::byte> secret, bool agrees = false) noexcept {
    drop();
    RELOCO_UNSAFE("objects of ours; secret is read for its size") {
      if constexpr (is_ecdsa(Kind)) {
        return ::botan_mp_init(&first_) == 0 && ::botan_mp_from_bin(first_, bytes(secret), secret.size()) == 0 &&
               (agrees ? ::botan_privkey_load_ecdh : ::botan_privkey_load_ecdsa)(&secret_, first_, curve) == 0;
      } else if constexpr (Kind == pk_kind::ed25519) {
        return ::botan_privkey_load_ed25519(&secret_, bytes(secret)) == 0;
      } else {
        return ::botan_privkey_load_x25519(&secret_, bytes(secret)) == 0;
      }
    }
  }
  [[nodiscard]] bool load_public(span<const std::byte> key) noexcept {
    drop();
    RELOCO_UNSAFE("objects of ours; key is read for its size; loading may not check that a point is on the curve") {
      if constexpr (is_ecdsa(Kind)) {
        return key[0] == std::byte{4} && ::botan_mp_init(&first_) == 0 && ::botan_mp_init(&second_) == 0 &&
               ::botan_mp_from_bin(first_, bytes(key.subspan(1, half)), half) == 0 &&
               ::botan_mp_from_bin(second_, bytes(key.subspan(1 + half, half)), half) == 0 &&
               ::botan_pubkey_load_ecdsa(&public_, first_, second_, curve) == 0 &&
               ::botan_rng_init(&random_, "system") == 0 && ::botan_pubkey_check_key(public_, random_, 0) == 0;
      } else {
        return ::botan_pubkey_load_ed25519(&public_, bytes(key)) == 0;
      }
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
  /** @brief Writes a number of the public key, with zeros before it. */
  [[nodiscard]] bool coordinate(const char *which, span<std::byte> out) noexcept {
    RELOCO_UNSAFE("objects of ours; which is a literal, and out has room for the number, which is asked for first") {
      std::size_t size = 0;
      if ((first_ == nullptr && ::botan_mp_init(&first_) != 0) ||
          ::botan_pubkey_get_field(first_, public_, which) != 0 || ::botan_mp_num_bytes(first_, &size) != 0 ||
          size > out.size()) {
        return false;
      }
      out.fill(std::byte{0});
      return size == 0 || ::botan_mp_to_bin(first_, writable(out.subspan(out.size() - size))) == 0;
    }
  }
  [[nodiscard]] static const std::uint8_t *bytes(span<const std::byte> v RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("bytes may be read as unsigned char") { return reinterpret_cast<const std::uint8_t *>(v.data()); }
  }
  [[nodiscard]] static std::uint8_t *writable(span<std::byte> v RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("bytes may be written as unsigned char") { return reinterpret_cast<std::uint8_t *>(v.data()); }
  }

  ::botan_privkey_t secret_{nullptr};
  ::botan_pubkey_t public_{nullptr};
  ::botan_pk_op_sign_t sign_{nullptr};
  ::botan_pk_op_verify_t verify_{nullptr};
  ::botan_pk_op_ka_t agree_{nullptr};
  ::botan_mp_t first_{nullptr};
  ::botan_mp_t second_{nullptr};
  ::botan_rng_t random_{nullptr};
};

} // namespace reloco::detail
