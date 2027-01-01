// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file ec_botan.hpp
 * @brief Points of P-256 by the C interface of Botan 3.12 or later, behind `spake2plus.hpp`. */

#include "../../lifetime.hpp"
#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"
#include "ec_sizes.hpp"

#include <botan/build.h>
#include <botan/ffi.h>

#include <cstddef>
#include <cstdint>

namespace reloco::detail {

class botan_ec_engine {
public:
#if BOTAN_VERSION_MAJOR > 3 || (BOTAN_VERSION_MAJOR == 3 && BOTAN_VERSION_MINOR >= 12)
  static constexpr bool available = true;

  botan_ec_engine() noexcept = default;
  botan_ec_engine(const botan_ec_engine &) = delete;
  botan_ec_engine &operator=(const botan_ec_engine &) = delete;
  ~botan_ec_engine() { drop(); }

  [[nodiscard]] bool multiply(span<const std::byte> scalar, span<const std::byte> point, span<std::byte> out) noexcept {
    RELOCO_UNSAFE("objects of ours, written on success only and freed by drop; scalar is read for its size") {
      return begin() && read(group_, point, a_) && ::botan_rng_init(&random_, "system") == 0 &&
             ::botan_mp_init(&number_) == 0 && ::botan_mp_from_bin(number_, bytes(scalar), scalar.size()) == 0 &&
             ::botan_ec_scalar_from_mp(&scalar_, group_, number_) == 0 &&
             ::botan_ec_point_mul(&result_, a_, scalar_, random_) == 0 && write(out);
    }
  }
  [[nodiscard]] bool add(span<const std::byte> a, span<const std::byte> b, span<std::byte> out) noexcept {
    RELOCO_UNSAFE("objects of ours, written on success only and freed by drop") {
      return begin() && read(group_, a, a_) && read(group_, b, b_) && ::botan_ec_point_add(&result_, a_, b_) == 0 &&
             write(out);
    }
  }

private:
  void drop() noexcept {
    RELOCO_UNSAFE("each is null or made here, and freed here only; the library wipes numbers") {
      (void)::botan_ec_point_destroy(result_);
      (void)::botan_ec_point_destroy(b_);
      (void)::botan_ec_point_destroy(a_);
      (void)::botan_ec_scalar_destroy(scalar_);
      (void)::botan_mp_destroy(number_);
      (void)::botan_rng_destroy(random_);
      (void)::botan_ec_group_destroy(group_);
    }
    result_ = nullptr;
    b_ = nullptr;
    a_ = nullptr;
    scalar_ = nullptr;
    number_ = nullptr;
    random_ = nullptr;
    group_ = nullptr;
  }
  [[nodiscard]] bool begin() noexcept {
    drop();
    RELOCO_UNSAFE("written on success only, and freed by drop") {
      return ::botan_ec_group_from_name(&group_, "secp256r1") == 0;
    }
  }
  /** @brief False if it is not on the curve, which the library checks. */
  [[nodiscard]] static bool read(::botan_ec_group_t group, span<const std::byte> from,
                                 ::botan_ec_point_t &to) noexcept {
    RELOCO_UNSAFE("to is written on success only; from is read for its size") {
      return ::botan_ec_point_from_bytes(&to, group, bytes(from), from.size()) == 0;
    }
  }
  [[nodiscard]] bool write(span<std::byte> out) noexcept {
    RELOCO_UNSAFE("the library calls copy before it returns, with what is its argument here") {
      return ::botan_ec_point_is_identity(result_) == 0 &&
             ::botan_ec_point_view_uncompressed(result_, static_cast<void *>(&out), &copy) == 0;
    }
  }
  static int copy(::botan_view_ctx to, const std::uint8_t *from, std::size_t size) noexcept {
    RELOCO_UNSAFE("write gave a span, and the library gives memory and its size") {
      auto &out = *static_cast<span<std::byte> *>(to);
      if (size != out.size()) {
        return -1;
      }
      out.copy_from(span<const std::byte>(reinterpret_cast<const std::byte *>(from), size));
      return 0;
    }
  }
  [[nodiscard]] static const std::uint8_t *bytes(span<const std::byte> v RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("bytes may be read as unsigned char") { return reinterpret_cast<const std::uint8_t *>(v.data()); }
  }

  ::botan_ec_group_t group_{nullptr};
  ::botan_rng_t random_{nullptr};
  ::botan_mp_t number_{nullptr};
  ::botan_ec_scalar_t scalar_{nullptr};
  ::botan_ec_point_t a_{nullptr};
  ::botan_ec_point_t b_{nullptr};
  ::botan_ec_point_t result_{nullptr};
#else
  static constexpr bool available = false; // older ones have no such functions for C
#endif
};

} // namespace reloco::detail
