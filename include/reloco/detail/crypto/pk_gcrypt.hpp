// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file pk_gcrypt.hpp
 * @brief libgcrypt behind `signature.hpp` and `key_exchange.hpp`. It wipes the lists that it keeps secret keys in only
 * if the program has set up its secure memory. */

#include "../../lifetime.hpp"
#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"
#include "pk_kind.hpp"

#include "gcrypt.hpp"

#include <algorithm>
#include <cstddef>

namespace reloco::detail {

template <pk_kind Kind> class gcrypt_pk_engine {
public:
  static constexpr const char *name = "libgcrypt";
  static constexpr bool verifies = true;
  static constexpr bool signs = true;

  gcrypt_pk_engine() noexcept = default;
  gcrypt_pk_engine(const gcrypt_pk_engine &) = delete;
  gcrypt_pk_engine &operator=(const gcrypt_pk_engine &) = delete;
  ~gcrypt_pk_engine() { drop(); }

  [[nodiscard]] bool public_key(span<const std::byte> secret, span<std::byte> out) noexcept {
    drop();
    RELOCO_UNSAFE("objects of ours, freed by drop; the arguments are those that the formats name") {
      const bool ready = gcrypt_ready(); // before anything else of the library
      const gcrypt_secret d(ready ? secret : span<const std::byte>());
      if (!ready || !d ||
          ::gcry_sexp_build(&key_, nullptr,
                            p384 ? "(private-key(ecc(curve secp384r1)(d%b)))"
                            : ec ? "(private-key(ecc(curve secp256r1)(d%b)))"
                                 : "(private-key(ecc(curve Ed25519)(flags eddsa)(d%b)))",
                            d.size(), d.data()) != 0 ||
          ::gcry_mpi_ec_new(&context_, key_, nullptr) != 0) {
        return false;
      }
      point_ = ::gcry_mpi_ec_get_mpi(ec ? "q" : "q@eddsa", context_, 1);
      if (point_ == nullptr) {
        return false;
      }
      if (::gcry_mpi_get_flag(point_, ::GCRYMPI_FLAG_OPAQUE) != 0) {
        unsigned bits = 0;
        const void *const at = ::gcry_mpi_get_opaque(point_, &bits);
        if (at == nullptr || (bits + 7U) / 8U != out.size()) {
          return false;
        }
        out.copy_from(span<const std::byte>(static_cast<const std::byte *>(at), out.size()));
        return true;
      }
      std::size_t size = 0; // that of ECDSA begins with a 4, so no zeros are missing
      return ::gcry_mpi_print(::GCRYMPI_FMT_USG, writable(out), out.size(), &size, point_) == 0 && size == out.size();
    }
  }
  [[nodiscard]] bool sign(span<const std::byte> secret, span<const std::byte> key, span<const std::byte> message,
                          span<std::byte> out) noexcept {
    drop();
    RELOCO_UNSAFE("objects of ours, freed by drop; the arguments are those that the formats name") {
      const bool ready = gcrypt_ready();
      const gcrypt_secret d(ready ? secret : span<const std::byte>());
      return ready && d &&
             ::gcry_sexp_build(&key_, nullptr,
                               p384 ? "(private-key(ecc(curve secp384r1)(q%b)(d%b)))"
                               : ec ? "(private-key(ecc(curve secp256r1)(q%b)(d%b)))"
                                    : "(private-key(ecc(curve Ed25519)(flags eddsa)(q%b)(d%b)))",
                               static_cast<int>(key.size()), key.data(), d.size(), d.data()) == 0 &&
             load_message(message) && ::gcry_pk_sign(&signature_, message_, key_) == 0 && part("r", out.first(half)) &&
             part("s", out.subspan(half));
    }
  }
  [[nodiscard]] bool verify(span<const std::byte> key, span<const std::byte> message,
                            span<const std::byte> signature) noexcept {
    drop();
    RELOCO_UNSAFE("objects of ours, freed by drop; the arguments are those that the formats name") {
      return gcrypt_ready() &&
             ::gcry_sexp_build(&key_, nullptr,
                               p384 ? "(public-key(ecc(curve secp384r1)(q%b)))"
                               : ec ? "(public-key(ecc(curve secp256r1)(q%b)))"
                                    : "(public-key(ecc(curve Ed25519)(flags eddsa)(q%b)))",
                               static_cast<int>(key.size()), key.data()) == 0 &&
             (!ec || on_curve()) && load_message(message) &&
             ::gcry_sexp_build(&signature_, nullptr, ec ? "(sig-val(ecdsa(r%b)(s%b)))" : "(sig-val(eddsa(r%b)(s%b)))",
                               static_cast<int>(half), signature.first(half).data(), static_cast<int>(half),
                               signature.subspan(half).data()) == 0 &&
             ::gcry_pk_verify(signature_, message_, key_) == 0;
    }
  }
  [[nodiscard]] bool agree(span<const std::byte> secret, span<const std::byte> key, span<std::byte> out) noexcept {
    if constexpr (ec) {
      return agree_ec(secret, key, out);
    } else {
      RELOCO_UNSAFE("each has the 32 bytes that the curve has") {
        return gcrypt_ready() &&
               ::gcry_ecc_mul_point(::GCRY_ECC_CURVE25519, writable(out), bytes(secret), bytes(key)) == 0;
      }
    }
  }

private:
  static constexpr bool ec = is_ecdsa(Kind);
  static constexpr bool p384 = Kind == pk_kind::ecdsa_p384;
  static constexpr std::size_t half = pk_secret_size(Kind); // of a signature

  void drop() noexcept {
    RELOCO_UNSAFE("each is null or made here, and freed here only") {
      ::gcry_sexp_release(signature_);
      ::gcry_sexp_release(message_);
      ::gcry_sexp_release(key_);
      ::gcry_mpi_release(point_);
      ::gcry_ctx_release(context_);
    }
    key_ = nullptr;
    message_ = nullptr;
    signature_ = nullptr;
    point_ = nullptr;
    context_ = nullptr;
  }
  [[nodiscard]] bool load_message(span<const std::byte> message) noexcept {
    RELOCO_UNSAFE("message_ is freed by drop; the arguments are those that the formats name") {
      const char none = 0;
      return ::gcry_sexp_build(&message_, nullptr,
                               !ec                    ? "(data(flags eddsa)(hash-algo sha512)(value %b))"
                               : message.size() == 32 ? "(data(flags rfc6979)(hash sha256 %b))"
                               : message.size() == 48 ? "(data(flags rfc6979)(hash sha384 %b))"
                                                      : "(data(flags rfc6979)(hash sha512 %b))",
                               static_cast<int>(message.size()),
                               message.empty() ? static_cast<const void *>(&none) : message.data()) == 0;
    }
  }
  /** @brief The x of the point @p key, @p secret times. The secret is in the library's secure memory, and with such a
   * number it takes the same steps for each. */
  [[nodiscard]] bool agree_ec(span<const std::byte> secret, span<const std::byte> key, span<std::byte> out) noexcept {
    drop();
    RELOCO_UNSAFE("objects of ours, freed here or by drop; the arguments are those that the format names") {
      const bool ready = gcrypt_ready();
      const gcrypt_secret d(ready ? secret : span<const std::byte>());
      if (!ready || !d ||
          ::gcry_sexp_build(&key_, nullptr,
                            p384 ? "(public-key(ecc(curve secp384r1)(q%b)))"
                                 : "(public-key(ecc(curve secp256r1)(q%b)))",
                            static_cast<int>(key.size()), key.data()) != 0 ||
          !on_curve() ||
          ::gcry_mpi_scan(&point_, ::GCRYMPI_FMT_USG, d.data(), static_cast<std::size_t>(d.size()), nullptr) != 0) {
        return false;
      }
      ::gcry_mpi_point_t q = ::gcry_mpi_ec_get_point("q", context_, 1);
      ::gcry_mpi_point_t product = ::gcry_mpi_point_new(0);
      ::gcry_mpi_t x = ::gcry_mpi_snew(0);
      ::gcry_mpi_ec_mul(product, point_, q, context_);
      std::size_t size = 0;
      const bool good = ::gcry_mpi_ec_get_affine(x, nullptr, product, context_) == 0 &&
                        ::gcry_mpi_print(::GCRYMPI_FMT_USG, writable(out), out.size(), &size, x) == 0;
      ::gcry_mpi_release(x);
      ::gcry_mpi_point_release(product);
      ::gcry_mpi_point_release(q);
      if (good) { // zeros before it
        std::rotate(out.begin(), out.begin() + static_cast<std::ptrdiff_t>(size), out.end());
        out.first(out.size() - size).fill(std::byte{0});
      }
      return good;
    }
  }
  [[nodiscard]] bool on_curve() noexcept {
    RELOCO_UNSAFE("objects of ours, freed here or by drop") {
      if (::gcry_mpi_ec_new(&context_, key_, nullptr) != 0) {
        return false;
      }
      ::gcry_mpi_point_t q = ::gcry_mpi_ec_get_point("q", context_, 1);
      const bool good = q != nullptr && ::gcry_mpi_ec_curve_point(q, context_) != 0;
      ::gcry_mpi_point_release(q);
      return good;
    }
  }
  /** @brief Writes a number of the signature, with zeros before it. */
  [[nodiscard]] bool part(const char *which, span<std::byte> out) noexcept {
    RELOCO_UNSAFE("signature_ is a list; what is found in it is read before it is freed") {
      ::gcry_sexp_t found = ::gcry_sexp_find_token(signature_, which, 1);
      if (found == nullptr) {
        return false;
      }
      std::size_t size = 0;
      const char *at = ::gcry_sexp_nth_data(found, 1, &size);
      while (at != nullptr && size > out.size() && *at == 0) {
        ++at;
        --size;
      }
      const bool good = at != nullptr && size <= out.size();
      if (good) {
        out.fill(std::byte{0});
        out.subspan(out.size() - size).copy_from(span<const std::byte>(reinterpret_cast<const std::byte *>(at), size));
      }
      ::gcry_sexp_release(found);
      return good;
    }
  }
  [[nodiscard]] static const unsigned char *bytes(span<const std::byte> v RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("bytes may be read as unsigned char") { return reinterpret_cast<const unsigned char *>(v.data()); }
  }
  [[nodiscard]] static unsigned char *writable(span<std::byte> v RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("bytes may be written as unsigned char") { return reinterpret_cast<unsigned char *>(v.data()); }
  }

  ::gcry_sexp_t key_{nullptr};
  ::gcry_sexp_t message_{nullptr};
  ::gcry_sexp_t signature_{nullptr};
  ::gcry_mpi_t point_{nullptr};
  ::gcry_ctx_t context_{nullptr};
};

} // namespace reloco::detail
