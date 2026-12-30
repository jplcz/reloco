// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file soft_sha512.hpp
 * @brief SHA-512 and SHA-384 (FIPS 180-4) in plain C++.
 *
 * @warning This code is NOT meant for security. Nobody reviewed it, and it is not hardened against side channels or
 * faults. It is there for tests, for bringing up a system, and for uses where nothing depends on it being secure. A
 * product must use a proper crypto library instead of this fallback: define one of the `RELOCO_CRYPTO_*` macros (see
 * `digest.hpp`).
 */

#include "../../array.hpp"
#include "../../bit_ops.hpp"
#include "../../secure_wipe.hpp"
#include "../../span.hpp"
#include "../compat.hpp"
#include "hash_kind.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco::detail {

class soft_sha512 {
public:
  soft_sha512() noexcept = default;
  soft_sha512(const soft_sha512 &) = delete;
  soft_sha512 &operator=(const soft_sha512 &) = delete;
  ~soft_sha512() { wipe(); }

  using block_type = array<std::byte, 128>;

  void begin(hash_kind kind = hash_kind::sha512) noexcept {
    if (kind == hash_kind::sha384) {
      h_ = {0xCBBB9D5DC1059ED8U, 0x629A292A367CD507U, 0x9159015A3070DD17U, 0x152FECD8F70E5939U,
            0x67332667FFC00B31U, 0x8EB44A8768581511U, 0xDB0C2E0D64F98FA7U, 0x47B5481DBEFA4FA4U};
      size_ = 0;
      return;
    }
    h_ = {0x6A09E667F3BCC908U, 0xBB67AE8584CAA73BU, 0x3C6EF372FE94F82BU, 0xA54FF53A5F1D36F1U,
          0x510E527FADE682D1U, 0x9B05688C2B3E6C1FU, 0x1F83D9ABFB41BD6BU, 0x5BE0CD19137E2179U};
    size_ = 0;
  }
  void update(span<const std::byte> data) noexcept {
    for (const std::byte b : data) {
      put(b);
    }
  }
  /** @brief Writes as much of the hash as @p out holds, at most 64 bytes. */
  void finish(span<std::byte> out) noexcept {
    const std::uint64_t bits = size_ * 8U;
    put(std::byte{0x80});
    while (size_ % 128U != 112U) {
      put(std::byte{0});
    }
    for (int i = 0; i < 8; ++i) { // the upper half of the size
      put(std::byte{0});
    }
    for (std::size_t i = 0; i < 8; ++i) {
      put(static_cast<std::byte>(bits >> (56U - 8U * i) & 0xFFU));
    }
    for (std::size_t i = 0; i < out.size(); ++i) {
      out[i] = static_cast<std::byte>(h_[i / 8U] >> (56U - 8U * (i % 8U)) & 0xFFU);
    }
  }

  void wipe() noexcept {
    secure_wipe(h_);
    secure_wipe(s_);
    secure_wipe(w_);
  }

private:
  static constexpr array<std::uint64_t, 80> k{
      0x428A2F98D728AE22U, 0x7137449123EF65CDU, 0xB5C0FBCFEC4D3B2FU, 0xE9B5DBA58189DBBCU, 0x3956C25BF348B538U,
      0x59F111F1B605D019U, 0x923F82A4AF194F9BU, 0xAB1C5ED5DA6D8118U, 0xD807AA98A3030242U, 0x12835B0145706FBEU,
      0x243185BE4EE4B28CU, 0x550C7DC3D5FFB4E2U, 0x72BE5D74F27B896FU, 0x80DEB1FE3B1696B1U, 0x9BDC06A725C71235U,
      0xC19BF174CF692694U, 0xE49B69C19EF14AD2U, 0xEFBE4786384F25E3U, 0x0FC19DC68B8CD5B5U, 0x240CA1CC77AC9C65U,
      0x2DE92C6F592B0275U, 0x4A7484AA6EA6E483U, 0x5CB0A9DCBD41FBD4U, 0x76F988DA831153B5U, 0x983E5152EE66DFABU,
      0xA831C66D2DB43210U, 0xB00327C898FB213FU, 0xBF597FC7BEEF0EE4U, 0xC6E00BF33DA88FC2U, 0xD5A79147930AA725U,
      0x06CA6351E003826FU, 0x142929670A0E6E70U, 0x27B70A8546D22FFCU, 0x2E1B21385C26C926U, 0x4D2C6DFC5AC42AEDU,
      0x53380D139D95B3DFU, 0x650A73548BAF63DEU, 0x766A0ABB3C77B2A8U, 0x81C2C92E47EDAEE6U, 0x92722C851482353BU,
      0xA2BFE8A14CF10364U, 0xA81A664BBC423001U, 0xC24B8B70D0F89791U, 0xC76C51A30654BE30U, 0xD192E819D6EF5218U,
      0xD69906245565A910U, 0xF40E35855771202AU, 0x106AA07032BBD1B8U, 0x19A4C116B8D2D0C8U, 0x1E376C085141AB53U,
      0x2748774CDF8EEB99U, 0x34B0BCB5E19B48A8U, 0x391C0CB3C5C95A63U, 0x4ED8AA4AE3418ACBU, 0x5B9CCA4F7763E373U,
      0x682E6FF3D6B2B8A3U, 0x748F82EE5DEFB2FCU, 0x78A5636F43172F60U, 0x84C87814A1F0AB72U, 0x8CC702081A6439ECU,
      0x90BEFFFA23631E28U, 0xA4506CEBDE82BDE9U, 0xBEF9A3F7B2C67915U, 0xC67178F2E372532BU, 0xCA273ECEEA26619CU,
      0xD186B8C721C0C207U, 0xEADA7DD6CDE0EB1EU, 0xF57D4F7FEE6ED178U, 0x06F067AA72176FBAU, 0x0A637DC5A2C898A6U,
      0x113F9804BEF90DAEU, 0x1B710B35131C471BU, 0x28DB77F523047D84U, 0x32CAAB7B40C72493U, 0x3C9EBE0A15C9BEBCU,
      0x431D67C49C100D4CU, 0x4CC5D4BECB3E42B6U, 0x597F299CFC657E2AU, 0x5FCB6FAB3AD6FAECU, 0x6C44198C4A475817U};

  [[nodiscard]] static constexpr std::uint64_t turn(std::uint64_t v, unsigned n) noexcept {
    return reloco::rotate_right(v, n);
  }
  void put(std::byte b) noexcept {
    const std::size_t at = static_cast<std::size_t>(size_ % 128U);
    w_[at / 8U] = w_[at / 8U] << 8U | std::to_integer<std::uint64_t>(b);
    ++size_;
    if (at == 127U) {
      block();
    }
  }
  RELOCO_NOINLINE void block() noexcept {
    array<std::uint64_t, 8> &s = s_;
    s = h_;
    for (std::size_t i = 0; i < 80; ++i) {
      if (i >= 16) {
        const std::uint64_t a = w_[(i + 1U) % 16U];
        const std::uint64_t b = w_[(i + 14U) % 16U];
        w_[i % 16U] += w_[(i + 9U) % 16U] + (turn(a, 1) ^ turn(a, 8) ^ a >> 7U) + (turn(b, 19) ^ turn(b, 61) ^ b >> 6U);
      }
      const std::uint64_t t = s[7] + (turn(s[4], 14) ^ turn(s[4], 18) ^ turn(s[4], 41)) +
                              ((s[4] & s[5]) ^ (~s[4] & s[6])) + k[i] + w_[i % 16U];
      const std::uint64_t u =
          (turn(s[0], 28) ^ turn(s[0], 34) ^ turn(s[0], 39)) + ((s[0] & s[1]) ^ (s[0] & s[2]) ^ (s[1] & s[2]));
      s[7] = s[6];
      s[6] = s[5];
      s[5] = s[4];
      s[4] = s[3] + t;
      s[3] = s[2];
      s[2] = s[1];
      s[1] = s[0];
      s[0] = t + u;
    }
    for (std::size_t i = 0; i < 8; ++i) {
      h_[i] += s[i];
    }
  }

  array<std::uint64_t, 8> h_{};
  array<std::uint64_t, 8> s_{};
  array<std::uint64_t, 16> w_{};
  std::uint64_t size_{0};
};

} // namespace reloco::detail
