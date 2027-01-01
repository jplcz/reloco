// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file ec_wolfssl.hpp
 * @brief Points of P-256 by wolfSSL, behind `spake2plus.hpp`. The library seldom exports how it adds points, so that is
 * done here with its numbers, if it exports these (`WOLFSSL_PUBLIC_MP`), and by those of its functions whose time does
 * not depend on them. */

#include "../../lifetime.hpp"
#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"
#include "ec_sizes.hpp"

#include <wolfssl/options.h>

#include <wolfssl/wolfcrypt/ecc.h>
#include <wolfssl/wolfcrypt/wolfmath.h>

#include <cstddef>

namespace reloco::detail {

class wolfssl_ec_engine {
public:
#if defined(HAVE_ECC) && defined(WOLFSSL_PUBLIC_MP) && defined(WOLFSSL_SP_MATH_ALL)
  static constexpr bool available = true;

  wolfssl_ec_engine() noexcept = default;
  wolfssl_ec_engine(const wolfssl_ec_engine &) = delete;
  wolfssl_ec_engine &operator=(const wolfssl_ec_engine &) = delete;
  ~wolfssl_ec_engine() { drop(); }

  [[nodiscard]] bool multiply(span<const std::byte> scalar, span<const std::byte> point, span<std::byte> out) noexcept {
    RELOCO_UNSAFE("objects of ours, freed by drop; scalar is read for its size") {
      return begin() && read(point, a_) && ::mp_read_radix(field_->y, parameters_->Af, MP_RADIX_HEX) == 0 &&
             ::mp_read_unsigned_bin(field_->z, bytes(scalar), static_cast<::word32>(scalar.size())) == 0 &&
             ::wc_ecc_mulmod(field_->z, a_, result_, field_->y, field_->x, 1) == 0 &&
             ::wc_ecc_point_is_at_infinity(result_) == 0 && write(out);
    }
  }
  /**
   * @brief With s = (y2 - y1) / (x2 - x1): x = s^2 - x1 - x2, and y = s (x1 - x) - y1. Two points with the same x give
   * false, also if they are the same point, which secret ones are only by a chance that never happens.
   *
   * A product of two numbers comes out divided by R, a power of two (P. Montgomery), so one of the two is always taken
   * R times, which is what a product with R^2 does.
   */
  [[nodiscard]] bool add(span<const std::byte> a, span<const std::byte> b, span<std::byte> out) noexcept {
    RELOCO_UNSAFE("objects of ours, freed by drop; each of their numbers has room for a product") {
      if (!begin() || !read(a, a_) || !read(b, b_) || ::mp_cmp(a_->x, b_->x) == MP_EQ) {
        return false;
      }
      const ::mp_int *const p = field_->x;
      ::mp_int *const r2 = field_->y;
      ::mp_int *const slope = a_->z;
      ::mp_int *const slope_r = b_->z;
      ::mp_int *const inverse_r = field_->z;
      return ::mp_montgomery_setup(p, &reducer_) == 0 && ::mp_montgomery_calc_normalization(r2, p) == 0 &&
             ::mp_mulmod(r2, r2, p, r2) == 0 && ::mp_submod_ct(b_->x, a_->x, p, slope) == 0 &&
             product(slope, r2, slope) && ::mp_invmod_mont_ct(slope, p, inverse_r, reducer_) == 0 &&
             ::mp_submod_ct(b_->y, a_->y, p, slope) == 0 && product(slope, inverse_r, slope) &&
             product(slope, r2, slope_r) && product(slope, slope_r, result_->x) &&
             ::mp_submod_ct(result_->x, a_->x, p, result_->x) == 0 &&
             ::mp_submod_ct(result_->x, b_->x, p, result_->x) == 0 &&
             ::mp_submod_ct(a_->x, result_->x, p, result_->y) == 0 && product(result_->y, slope_r, result_->y) &&
             ::mp_submod_ct(result_->y, a_->y, p, result_->y) == 0 && write(out);
    }
  }

private:
  [[nodiscard]] bool product(const ::mp_int *a, const ::mp_int *b, ::mp_int *to) noexcept {
    RELOCO_UNSAFE("objects of ours") {
      return ::mp_mul(a, b, to) == 0 && ::mp_montgomery_reduce_ct(to, field_->x, reducer_) == 0;
    }
  }
  void drop() noexcept {
    drop(result_);
    drop(field_);
    drop(b_);
    drop(a_);
  }
  static void drop(::ecc_point *&p) noexcept {
    RELOCO_UNSAFE("null or made by begin, and freed here only") {
      if (p != nullptr) {
        ::wc_ecc_forcezero_point(p);
        ::wc_ecc_del_point(p);
      }
    }
    p = nullptr;
  }
  [[nodiscard]] bool begin() noexcept {
    drop();
    RELOCO_UNSAFE("freed by drop; the parameters are constants of the library") {
      index_ = ::wc_ecc_get_curve_idx(::ECC_SECP256R1);
      parameters_ = ::wc_ecc_get_curve_params(index_);
      a_ = ::wc_ecc_new_point();
      b_ = ::wc_ecc_new_point();
      field_ = ::wc_ecc_new_point();
      result_ = ::wc_ecc_new_point();
      return parameters_ != nullptr && a_ != nullptr && b_ != nullptr && field_ != nullptr && result_ != nullptr &&
             ::mp_read_radix(field_->x, parameters_->prime, MP_RADIX_HEX) == 0;
    }
  }
  [[nodiscard]] bool read(span<const std::byte> from, ::ecc_point *to) noexcept {
    RELOCO_UNSAFE("objects of ours; from is read for its size") {
      return from[0] == std::byte{4} &&
             ::wc_ecc_import_point_der(bytes(from), static_cast<::word32>(from.size()), index_, to) == 0 &&
             ::mp_cmp(to->x, field_->x) == MP_LT && ::mp_cmp(to->y, field_->x) == MP_LT &&
             ::wc_ecc_point_is_on_curve(to, index_) == 0;
    }
  }
  [[nodiscard]] bool write(span<std::byte> out) noexcept {
    constexpr int size = static_cast<int>(ec_coordinate_size);
    out[0] = std::byte{4};
    RELOCO_UNSAFE("objects of ours; each part is written for its size") {
      return ::mp_to_unsigned_bin_len(result_->x, writable(out.subspan(1, ec_coordinate_size)), size) == 0 &&
             ::mp_to_unsigned_bin_len(result_->y, writable(out.subspan(1 + ec_coordinate_size)), size) == 0;
    }
  }
  [[nodiscard]] static const unsigned char *bytes(span<const std::byte> v RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("bytes may be read as unsigned char") { return reinterpret_cast<const unsigned char *>(v.data()); }
  }
  [[nodiscard]] static unsigned char *writable(span<std::byte> v RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("bytes may be written as unsigned char") { return reinterpret_cast<unsigned char *>(v.data()); }
  }

  const ::ecc_set_type *parameters_{nullptr};
  ::ecc_point *a_{nullptr};
  ::ecc_point *b_{nullptr};
  ::ecc_point *field_{nullptr}; // no point: the prime, and two other numbers
  ::ecc_point *result_{nullptr};
  ::mp_digit reducer_{};
  int index_{-1};
#else
  static constexpr bool available = false; // the library was built without
#endif
};

} // namespace reloco::detail
