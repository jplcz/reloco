// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file ec_mbedtls.hpp
 * @brief Points of P-256 by Mbed TLS 2 and 3, behind `spake2plus.hpp`. What hides the scalar from side channels is
 * derived from it. */

#include "../../lifetime.hpp"
#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"
#include "ec_sizes.hpp"

#include <mbedtls/bignum.h>
#include <mbedtls/ecp.h>
#include <mbedtls/hmac_drbg.h>
#include <mbedtls/md.h>

#include <cstddef>

namespace reloco::detail {

class mbedtls_ec_engine {
public:
#if defined(MBEDTLS_ECP_C) && defined(MBEDTLS_HMAC_DRBG_C) && defined(MBEDTLS_ECP_DP_SECP256R1_ENABLED)
  static constexpr bool available = true;

  mbedtls_ec_engine() noexcept {
    RELOCO_UNSAFE("they are this object's own") {
      ::mbedtls_ecp_group_init(&group_);
      ::mbedtls_ecp_point_init(&a_);
      ::mbedtls_ecp_point_init(&b_);
      ::mbedtls_ecp_point_init(&result_);
      ::mbedtls_mpi_init(&scalar_);
      ::mbedtls_hmac_drbg_init(&random_);
    }
  }
  mbedtls_ec_engine(const mbedtls_ec_engine &) = delete;
  mbedtls_ec_engine &operator=(const mbedtls_ec_engine &) = delete;
  ~mbedtls_ec_engine() {
    RELOCO_UNSAFE("initialized by the constructor; wipes them") {
      ::mbedtls_hmac_drbg_free(&random_);
      ::mbedtls_mpi_free(&scalar_);
      ::mbedtls_ecp_point_free(&result_);
      ::mbedtls_ecp_point_free(&b_);
      ::mbedtls_ecp_point_free(&a_);
      ::mbedtls_ecp_group_free(&group_);
    }
  }

  [[nodiscard]] bool multiply(span<const std::byte> scalar, span<const std::byte> point, span<std::byte> out) noexcept {
    RELOCO_UNSAFE("initialized objects; scalar is read for its size") {
      ::mbedtls_hmac_drbg_free(&random_);
      ::mbedtls_hmac_drbg_init(&random_);
      return begin() && read(group_, point, a_) &&
             ::mbedtls_mpi_read_binary(&scalar_, bytes(scalar), scalar.size()) == 0 &&
             ::mbedtls_hmac_drbg_seed_buf(&random_, ::mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), bytes(scalar),
                                          scalar.size()) == 0 &&
             ::mbedtls_ecp_mul(&group_, &result_, &scalar_, &a_, ::mbedtls_hmac_drbg_random, &random_) == 0 &&
             write(out);
    }
  }
  [[nodiscard]] bool add(span<const std::byte> a, span<const std::byte> b, span<std::byte> out) noexcept {
    RELOCO_UNSAFE("initialized objects") { // once each: the library then only adds
      return begin() && read(group_, a, a_) && read(group_, b, b_) && ::mbedtls_mpi_lset(&scalar_, 1) == 0 &&
             ::mbedtls_ecp_muladd(&group_, &result_, &scalar_, &a_, &scalar_, &b_) == 0 && write(out);
    }
  }

private:
  [[nodiscard]] bool begin() noexcept {
    RELOCO_UNSAFE("an initialized object") { return ::mbedtls_ecp_group_load(&group_, MBEDTLS_ECP_DP_SECP256R1) == 0; }
  }
  [[nodiscard]] static bool read(const ::mbedtls_ecp_group &group, span<const std::byte> from,
                                 ::mbedtls_ecp_point &to) noexcept {
    RELOCO_UNSAFE("initialized objects; from is read for its size") {
      return ::mbedtls_ecp_point_read_binary(&group, &to, bytes(from), from.size()) == 0 &&
             ::mbedtls_ecp_check_pubkey(&group, &to) == 0;
    }
  }
  [[nodiscard]] bool write(span<std::byte> out) noexcept {
    RELOCO_UNSAFE("initialized objects; out is written for its size") { // infinity has one byte
      std::size_t size = 0;
      return ::mbedtls_ecp_point_write_binary(&group_, &result_, MBEDTLS_ECP_PF_UNCOMPRESSED, &size, writable(out),
                                              out.size()) == 0 &&
             size == out.size();
    }
  }
  [[nodiscard]] static const unsigned char *bytes(span<const std::byte> v RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("bytes may be read as unsigned char") { return reinterpret_cast<const unsigned char *>(v.data()); }
  }
  [[nodiscard]] static unsigned char *writable(span<std::byte> v RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("bytes may be written as unsigned char") { return reinterpret_cast<unsigned char *>(v.data()); }
  }

  ::mbedtls_ecp_group group_{};
  ::mbedtls_ecp_point a_{};
  ::mbedtls_ecp_point b_{};
  ::mbedtls_ecp_point result_{};
  ::mbedtls_mpi scalar_{};
  ::mbedtls_hmac_drbg_context random_{};
#else
  static constexpr bool available = false; // the library was built without
#endif
};

} // namespace reloco::detail
