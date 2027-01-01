// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file ec_gcrypt.hpp
 * @brief Points of P-256 by libgcrypt, behind `spake2plus.hpp`. */

#include "../../lifetime.hpp"
#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"
#include "ec_sizes.hpp"
#include "gcrypt.hpp"

#include <gcrypt.h>

#include <algorithm>
#include <cstddef>

namespace reloco::detail {

class gcrypt_ec_engine {
public:
  static constexpr bool available = true;

  gcrypt_ec_engine() noexcept = default;
  gcrypt_ec_engine(const gcrypt_ec_engine &) = delete;
  gcrypt_ec_engine &operator=(const gcrypt_ec_engine &) = delete;
  ~gcrypt_ec_engine() { drop(); }

  /** @brief The scalar is in the library's secure memory, and with such a number it takes the same steps for each. */
  [[nodiscard]] bool multiply(span<const std::byte> scalar, span<const std::byte> point, span<std::byte> out) noexcept {
    RELOCO_UNSAFE("objects of ours, freed by drop; the copy is read for its size") {
      if (!begin() || !read(point, a_)) {
        return false;
      }
      const gcrypt_secret d(scalar);
      if (!d ||
          ::gcry_mpi_scan(&scalar_, ::GCRYMPI_FMT_USG, d.data(), static_cast<std::size_t>(d.size()), nullptr) != 0) {
        return false;
      }
      ::gcry_mpi_ec_mul(result_, scalar_, a_, context_);
      return write(out);
    }
  }
  [[nodiscard]] bool add(span<const std::byte> a, span<const std::byte> b, span<std::byte> out) noexcept {
    RELOCO_UNSAFE("objects of ours, freed by drop") {
      if (!begin() || !read(a, a_) || !read(b, b_)) {
        return false;
      }
      ::gcry_mpi_ec_add(result_, a_, b_, context_);
      return write(out);
    }
  }

private:
  void drop() noexcept {
    RELOCO_UNSAFE("each is null or made here, and freed here only") {
      ::gcry_mpi_release(y_);
      ::gcry_mpi_release(x_);
      ::gcry_mpi_release(scalar_);
      ::gcry_mpi_point_release(result_);
      ::gcry_mpi_point_release(b_);
      ::gcry_mpi_point_release(a_);
      ::gcry_ctx_release(context_);
    }
    y_ = nullptr;
    x_ = nullptr;
    scalar_ = nullptr;
    result_ = nullptr;
    b_ = nullptr;
    a_ = nullptr;
    context_ = nullptr;
  }
  [[nodiscard]] bool begin() noexcept {
    drop();
    RELOCO_UNSAFE("freed by drop; the library ends the program if it has no memory for a number") {
      if (!gcrypt_ready() || ::gcry_mpi_ec_new(&context_, nullptr, "secp256r1") != 0) {
        return false;
      }
      a_ = ::gcry_mpi_point_new(0);
      b_ = ::gcry_mpi_point_new(0);
      result_ = ::gcry_mpi_point_new(0);
      x_ = ::gcry_mpi_snew(0);
      y_ = ::gcry_mpi_snew(0);
      return true;
    }
  }
  [[nodiscard]] bool read(span<const std::byte> from, ::gcry_mpi_point_t to) noexcept {
    RELOCO_UNSAFE("objects of ours; from is read for its size, and the numbers made here are the point's after that") {
      ::gcry_mpi_t x = nullptr;
      ::gcry_mpi_t y = nullptr;
      if (from.size() != ec_point_size || from[0] != std::byte{4} ||
          ::gcry_mpi_scan(&x, ::GCRYMPI_FMT_USG, bytes(from.subspan(1)), ec_coordinate_size, nullptr) != 0 ||
          ::gcry_mpi_scan(&y, ::GCRYMPI_FMT_USG, bytes(from.subspan(1 + ec_coordinate_size)), ec_coordinate_size,
                          nullptr) != 0) {
        ::gcry_mpi_release(x);
        ::gcry_mpi_release(y);
        return false;
      }
      ::gcry_mpi_t prime = ::gcry_mpi_ec_get_mpi("p", context_, 0);
      const bool small = prime != nullptr && ::gcry_mpi_cmp(x, prime) < 0 && ::gcry_mpi_cmp(y, prime) < 0;
      ::gcry_mpi_release(prime);
      (void)::gcry_mpi_point_snatch_set(to, x, y, ::gcry_mpi_set_ui(nullptr, 1));
      return small && ::gcry_mpi_ec_curve_point(to, context_) != 0;
    }
  }
  [[nodiscard]] bool write(span<std::byte> out) noexcept {
    RELOCO_UNSAFE("objects of ours") {
      if (::gcry_mpi_ec_get_affine(x_, y_, result_, context_) != 0) { // infinity
        return false;
      }
    }
    out[0] = std::byte{4};
    return write(x_, out.subspan(1, ec_coordinate_size)) && write(y_, out.subspan(1 + ec_coordinate_size));
  }
  /** @brief Writes a number, with zeros before it. */
  [[nodiscard]] static bool write(::gcry_mpi_t from, span<std::byte> out) noexcept {
    std::size_t size = 0;
    RELOCO_UNSAFE("a number of ours; out is written for its size") {
      if (::gcry_mpi_print(::GCRYMPI_FMT_USG, writable(out), out.size(), &size, from) != 0) {
        return false;
      }
    }
    std::rotate(out.begin(), out.begin() + static_cast<std::ptrdiff_t>(size), out.end());
    out.first(out.size() - size).fill(std::byte{0});
    return true;
  }
  [[nodiscard]] static const unsigned char *bytes(span<const std::byte> v RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("bytes may be read as unsigned char") { return reinterpret_cast<const unsigned char *>(v.data()); }
  }
  [[nodiscard]] static unsigned char *writable(span<std::byte> v RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("bytes may be written as unsigned char") { return reinterpret_cast<unsigned char *>(v.data()); }
  }

  ::gcry_ctx_t context_{nullptr};
  ::gcry_mpi_point_t a_{nullptr};
  ::gcry_mpi_point_t b_{nullptr};
  ::gcry_mpi_point_t result_{nullptr};
  ::gcry_mpi_t scalar_{nullptr};
  ::gcry_mpi_t x_{nullptr};
  ::gcry_mpi_t y_{nullptr};
};

} // namespace reloco::detail
