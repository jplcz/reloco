// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// cmac.hpp: the examples of RFC 4493, in one piece and in many, with the crypto library that RELOCO_CRYPTO_* names.

#include <gtest/gtest.h>

#include <reloco/cmac.hpp>

#include <algorithm>
#include <cstddef>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using bytes = std::vector<std::byte>;
using reloco::span;

[[maybe_unused]] bytes unhex(std::string_view s) {
  bytes out;
  unsigned v = 1;
  for (const char c : s) {
    v = v << 4U | static_cast<unsigned>(c <= '9' ? c - '0' : c - 'a' + 10);
    if (v >= 256U) {
      out.push_back(static_cast<std::byte>(v & 255U));
      v = 1;
    }
  }
  return out;
}
[[maybe_unused]] bytes copy(const reloco::cmac_tag &t) { return {t.begin(), t.end()}; }

template <typename Blocks> void examples() {
  if constexpr (Blocks::supported) {
    const bytes key = unhex("2b7e151628aed2a6abf7158809cf4f3c");
    const bytes all = unhex("6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e51"
                            "30c81c46a35ce411e5fbc1191a0a52eff69f2445df4f9b17ad2b417be66c3710");
    const std::vector<std::pair<std::size_t, std::string_view>> macs{{0, "bb1d6929e95937287fa37d129b756746"},
                                                                     {16, "070a16b46b4d4144f79bdd9dd04a287c"},
                                                                     {40, "dfa66747de9ae63030ca32611497c827"},
                                                                     {64, "51f0bebf7e3b9d92fc49741779363cfe"}};
    for (const auto &[size, mac] : macs) {
      const auto message = span<const std::byte>(all).first(size);
      const auto whole = reloco::aes_128_cmac<Blocks>(span<const std::byte>(key), message);
      ASSERT_TRUE(whole.has_value());
      EXPECT_EQ(copy(*whole), unhex(mac)) << size;
      for (std::size_t piece = 1; piece < 20; ++piece) {
        reloco::detail::checked_cmac<Blocks> h{span<const std::byte>(key)};
        for (std::size_t at = 0; at < size; at += piece) {
          h.update(message.subspan(at, std::min(piece, size - at)));
        }
        const auto same = h.finish();
        ASSERT_TRUE(same.has_value());
        EXPECT_EQ(*same, *whole) << size << " in pieces of " << piece;
      }
    }
  } else {
    GTEST_SKIP() << "no crypto library with AES";
  }
}
TEST(Cmac, ExamplesOfTheRfc) { examples<reloco::detail::block_engine>(); }

} // namespace
