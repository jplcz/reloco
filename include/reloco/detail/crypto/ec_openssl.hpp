// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file ec_openssl.hpp
 * @brief Points of P-256 by OpenSSL, LibreSSL, BoringSSL and AWS-LC, behind `spake2plus.hpp`. */

#include "../../lifetime.hpp"
#include "../../mem.hpp"
#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"
#include "ec_sizes.hpp"

#include <openssl/bn.h>
#include <openssl/ec.h>
#include <openssl/obj_mac.h>

#include <cstddef>

namespace reloco::detail {

class openssl_ec_engine {
public:
  static constexpr bool available = true;

  openssl_ec_engine() noexcept = default;
  openssl_ec_engine(const openssl_ec_engine &) = delete;
  openssl_ec_engine &operator=(const openssl_ec_engine &) = delete;
  ~openssl_ec_engine() { drop(); }

  [[nodiscard]] bool multiply(span<const std::byte> scalar, span<const std::byte> point, span<std::byte> out) noexcept {
    RELOCO_UNSAFE("objects of ours, freed by drop; scalar is read for its size") {
      if (!begin() || !read(point, a_)) {
        return false;
      }
      scalar_ = unsafe_unbound(::BN_bin2bn(bytes(scalar), static_cast<int>(scalar.size()), nullptr)); // a copy
      if (scalar_ == nullptr) {
        return false;
      }
      ::BN_set_flags(scalar_, BN_FLG_CONSTTIME);
      return ::EC_POINT_mul(group_, result_, nullptr, a_, scalar_, context_) == 1 && write(out);
    }
  }
  [[nodiscard]] bool add(span<const std::byte> a, span<const std::byte> b, span<std::byte> out) noexcept {
    RELOCO_UNSAFE("objects of ours, freed by drop") {
      return begin() && read(a, a_) && read(b, b_) && ::EC_POINT_add(group_, result_, a_, b_, context_) == 1 &&
             write(out);
    }
  }

private:
  void drop() noexcept {
    RELOCO_UNSAFE("each is null or made by begin or multiply, and freed here only") {
      ::BN_clear_free(scalar_);
      ::EC_POINT_clear_free(result_);
      ::EC_POINT_clear_free(b_);
      ::EC_POINT_clear_free(a_);
      ::BN_CTX_free(context_);
      ::EC_GROUP_free(group_);
    }
    scalar_ = nullptr;
    result_ = nullptr;
    b_ = nullptr;
    a_ = nullptr;
    context_ = nullptr;
    group_ = nullptr;
  }
  [[nodiscard]] bool begin() noexcept {
    drop();
    RELOCO_UNSAFE("freed by drop") {
      group_ = ::EC_GROUP_new_by_curve_name(NID_X9_62_prime256v1);
      context_ = ::BN_CTX_new();
      if (group_ == nullptr || context_ == nullptr) {
        return false;
      }
      a_ = ::EC_POINT_new(group_);
      b_ = ::EC_POINT_new(group_);
      result_ = ::EC_POINT_new(group_);
      return a_ != nullptr && b_ != nullptr && result_ != nullptr;
    }
  }
  /** @brief False if it is not on the curve, which the library checks. */
  [[nodiscard]] bool read(span<const std::byte> from, ::EC_POINT *to) noexcept {
    RELOCO_UNSAFE("objects of ours; from is read for its size") {
      return ::EC_POINT_oct2point(group_, to, bytes(from), from.size(), context_) == 1;
    }
  }
  [[nodiscard]] bool write(span<std::byte> out) noexcept {
    RELOCO_UNSAFE("objects of ours; out is written for its size") { // infinity has one byte
      return ::EC_POINT_point2oct(group_, result_, POINT_CONVERSION_UNCOMPRESSED, writable(out), out.size(),
                                  context_) == out.size();
    }
  }
  [[nodiscard]] static const unsigned char *bytes(span<const std::byte> v RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("bytes may be read as unsigned char") { return reinterpret_cast<const unsigned char *>(v.data()); }
  }
  [[nodiscard]] static unsigned char *writable(span<std::byte> v RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("bytes may be written as unsigned char") { return reinterpret_cast<unsigned char *>(v.data()); }
  }

  ::EC_GROUP *group_{nullptr};
  ::BN_CTX *context_{nullptr};
  ::EC_POINT *a_{nullptr};
  ::EC_POINT *b_{nullptr};
  ::EC_POINT *result_{nullptr};
  ::BIGNUM *scalar_{nullptr};
};

} // namespace reloco::detail
