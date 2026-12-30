// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// heatshrink.hpp

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/heatshrink.hpp>
#include <reloco/hex.hpp>

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace {

using reloco::error;
using reloco::heatshrink_format;
using reloco::span;
using reloco::string_view;
using bytes = std::vector<std::byte>;

span<const std::byte> view(const bytes &v RELOCO_LIFETIMEBOUND) { return {v.data(), v.size()}; }
span<std::byte> room(bytes &v RELOCO_LIFETIMEBOUND) { return {v.data(), v.size()}; }

reloco::result<bytes> unpack(const bytes &in, heatshrink_format f, std::size_t in_piece, std::size_t out_piece) {
  bytes window(f.window_size(), std::byte{0xEE});
  bytes buffer(out_piece);
  bytes out;
  reloco::heatshrink_decoder d(room(window), f);
  for (std::size_t at = 0; at <= in.size();) {
    const std::size_t n = std::min(in_piece, in.size() - at);
    const auto step = d.next(view(in).subspan(at, n), room(buffer));
    if (!step) {
      EXPECT_FALSE(d.next({}, room(buffer)));
      EXPECT_FALSE(d.can_end());
      return reloco::unexpected(step.error());
    }
    for (const std::byte b : view(buffer).first(step->produced)) {
      out.push_back(b);
    }
    at += step->consumed;
    if (at == in.size() && step->produced < buffer.size()) {
      break;
    }
  }
  EXPECT_TRUE(d.can_end());
  return out;
}
bytes pack(const bytes &in, heatshrink_format f) {
  bytes out(reloco::heatshrink_bound(in.size()));
  const auto n = reloco::heatshrink_compress(view(in), room(out), f);
  EXPECT_TRUE(n);
  out.resize(n ? *n : 0);
  return out;
}

struct RELOCO_POINTER sample {
  heatshrink_format format;
  string_view hex; // what the heatshrink library makes of the text
};
TEST(Heatshrink, AsTheLibrary) {
  const std::string text = "The quick brown fox jumps over the lazy dog. The quick brown fox sleeps. "
                           "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
  bytes data;
  for (const char c : text) {
    data.push_back(static_cast<std::byte>(c));
  }
  const reloco::array<sample, 4> samples{
      sample{{8, 4},
             "aa5a2cb20b8dd6d363b5c82c572b7ddedd20b35bef120b55d6db70b9c82df76b2dca41740f15b2c37abcc82c96fb3cba402cf161d"
             "ced965"
             "b28b4436361007803c014"},
      sample{{4, 3},
             "aa5a2cb20b8dd6d363b5c82c572b7ddedd20b35bef120b55d6db70b9c82df76b2dca4174b4596416cb0deaf320b25becf2e90551a"
             "ae375b"
             "4d8ed720b15cadf77b7482cd6fbc482e76cb2d96e17397482c20e0e0e0e0e04"},
      sample{{11, 5},
             "aa5a2cb20b8dd6d363b5c82c572b7ddedd20b35bef120b55d6db70b9c82df76b2dca417401e15b2c37abcc82c96fb3cba400593b9"
             "db2cb6"
             "5b85ce5d20b08007c0014"},
      sample{{15, 14},
             "aa5a2cb20b8dd6d363b5c82c572b7ddedd20b35bef120b55d6db70b9c82df76b2dca4174b4596416cb0deaf320b25becf2e90552d"
             "165905"
             "c6eb69b1dae4162b95beef6e9059adf78905ced965b2dc2e72e90586c361b0d86c361b0d86c361b0d86c361b0d86c361b0d86c361"
             "b0d86c"
             "361b0d86c361b0d86c361b0d86c361b0d86c361b08"},
  };
  for (const sample &s : samples) {
    bytes packed(s.hex.size() / 2);
    ASSERT_TRUE(reloco::hex_decode(s.hex, room(packed)));
    EXPECT_EQ(unpack(packed, s.format, 1, 1).value(), data);
    EXPECT_EQ(unpack(packed, s.format, 7, 100).value(), data);
    const bytes ours = pack(data, s.format);
    EXPECT_LE(ours.size(), packed.size());
    EXPECT_EQ(unpack(ours, s.format, 1000, 1000).value(), data);
  }
}
TEST(Heatshrink, RoundTrips) {
  std::uint32_t seed = 5;
  auto random = [&seed](std::uint32_t n) {
    seed = seed * 1664525U + 1013904223U;
    return (seed >> 16U) % n;
  };
  for (int i = 0; i < 300; ++i) {
    const unsigned w = 4 + random(7);
    const heatshrink_format f{w, 3 + random(w - 3)};
    bytes data(random(1500));
    const std::uint32_t kinds = 1 + random(i % 3 == 0 ? 255 : 4);
    for (std::byte &b : data) {
      b = static_cast<std::byte>(random(kinds));
    }
    const bytes packed = pack(data, f);
    EXPECT_LE(packed.size(), reloco::heatshrink_bound(data.size()));
    EXPECT_EQ(unpack(packed, f, std::size_t{1} + random(40), std::size_t{1} + random(40)).value(), data);
  }
}
TEST(Heatshrink, WhatIsWrong) {
  EXPECT_FALSE((heatshrink_format{3, 3}.is_valid()));
  EXPECT_FALSE((heatshrink_format{8, 8}.is_valid()));
  EXPECT_FALSE((heatshrink_format{16, 8}.is_valid()));
  const bytes data(100, std::byte{7});
  bytes small(3);
  EXPECT_EQ(reloco::heatshrink_compress(view(data), room(small)).error(), error::capacity_exceeded);
  EXPECT_EQ(reloco::heatshrink_compress(view(data), room(small), {2, 1}).error(), error::invalid_argument);
  // A copy at the very beginning, of nothing.
  EXPECT_EQ(unpack({std::byte{0}, std::byte{0}, std::byte{0}}, {}, 10, 10).error(), error::bad_message);
  // Data that stops in the middle of a byte's code.
  reloco::array<std::byte, 256> window{};
  reloco::array<std::byte, 8> out{};
  reloco::heatshrink_decoder d(window.as_span());
  EXPECT_TRUE(d.can_end());
  const reloco::array<std::byte, 1> half{std::byte{0x90}};
  ASSERT_TRUE(d.next(half.as_span(), out.as_span()));
  EXPECT_FALSE(d.can_end());
  d.reset();
  EXPECT_TRUE(d.can_end());
}

} // namespace
