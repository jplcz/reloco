// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// xz.hpp and brotli.hpp, with what xz 5.8 and brotli 1.2 make.

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/brotli.hpp>
#include <reloco/hex.hpp>
#include <reloco/xz.hpp>

#include "test_cell.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace {

using reloco::error;
using reloco::span;
using reloco::string_view;
using bytes = std::vector<std::byte>;

constexpr string_view xz_crc64 =
    "fd377a585a000004e6d6b4460200210116000000742fe5a3e0012b00535d00241949986f16028681118aa124a36595a9cd098bf0f39a"
    "bbd359ce47e059d0ec7dae988a017c80f1eb39a5ced4aaa7da1891eafe6aaa1bf3df39cdcc3c92c1b07c0a0976e042ae23debdbe0c94"
    "11c0aab26000000040c8a82a3c7a21e300016fac020000004ed32925b1c467fb020000000004595a";
constexpr string_view xz_sha256 =
    "fd377a585a00000ae1fb0ca10200210116000000742fe5a3e0012b00535d00241949986f16028681118aa124a36595a9cd098bf0f39a"
    "bbd359ce47e059d0ec7dae988a017c80f1eb39a5ced4aaa7da1891eafe6aaa1bf3df39cdcc3c92c1b07c0a0976e042ae23debdbe0c94"
    "11c0aab260000000deb7f5807fcd106e8112fb6b50eec232c09a512bbb319b7bdcd5a33105f4631c00018701ac020000deabb9f9b6e9"
    "df1c02000000000a595a";
constexpr string_view xz_filters =
    "fd377a585a000004e6d6b446030204000301012101160000c56cdee2e00077004c5d0074053ef62b640737e995115cbef1ff64114537"
    "1f12b29f60cdbc2cc22ca59cf4c1343e4685fc47149442e7eb81bd894cbdf08cf5ddec8031e96026bfa7460a32622022913d96802ffc"
    "b5ec4a001369304dff12c45600016c788e6810b71fb6f37d010000000004595a";
constexpr string_view old_format =
    "5d00008000ffffffffffffffff00241949986f16028681118aa124a36595a9cd098bf0f39abbd359ce47e059d0ec7dae988a017c80f1"
    "eb39a5ced4aaa7da1891eafe6aaa1bf3df39cdcc3c92c1b07c0a0976e042ae23debdbe0c9411c0c821fbffffef670000";
constexpr string_view brotli_11 =
    "1b2b01008cd458cdccd120da39ad67976d96edebf3947c61400a51d181430e1cbe059a07a629068681e3f0393391ce884fabddf2333a"
    "32955c02b51d22da32d52feebc61af86fc87ba451628a917a85b8203";
constexpr string_view brotli_5 =
    "1b2b0100c4ff3697eaa3739440e23ad366fe6573d88003f670d46da5417010df636c4c4b70f4298cb55a78a5739d6e125a5e1ac4b143"
    "932d6aa567474f2fe66be3037477fa8cd1d7eaffd0d260110598c15dd0d2e09003";

bytes from_hex(string_view text) {
  bytes out(text.size() / 2);
  EXPECT_TRUE(reloco::hex_decode(text, span<std::byte>(out)));
  return out;
}
span<const std::byte> view(const bytes &b RELOCO_LIFETIMEBOUND) { return span<const std::byte>(b); }
std::string text() {
  std::string out;
  for (int i = 0; i < 3; ++i) {
    out += "Hello, Brotli and XZ! The quick brown fox jumps over the lazy dog, the quick brown fox and the dog. ";
  }
  return out;
}
bool is_text(span<const std::byte> b) {
  const std::string want = text();
  return string_view::from_bytes(b) == string_view(want.data(), want.size());
}

reloco::result<reloco::xz_result> unxz(const bytes &in, bytes &out) {
  const test_cell<reloco::lzma_workspace> work{};
  return reloco::xz_decompress(view(in), span<std::byte>(out), *work);
}
reloco::result<reloco::xz_result> unlzma(const bytes &in, bytes &out) {
  const test_cell<reloco::lzma_workspace> work{};
  return reloco::lzma_decompress(view(in), span<std::byte>(out), *work);
}
reloco::result<reloco::brotli_result> unbrotli(const bytes &in, bytes &out, std::size_t room = 8192) {
  std::vector<std::uint16_t> codes(room);
  return reloco::brotli_decompress(view(in), span<std::byte>(out), span<std::uint16_t>(codes));
}

TEST(Xz, Decompresses) {
  for (const string_view hex : {xz_crc64, xz_sha256}) {
    bytes in = from_hex(hex);
    EXPECT_EQ(reloco::xz_uncompressed_size(view(in)).value_or(0), 300U);
    const std::size_t whole = in.size();
    in.resize(whole + 8); // zeros may follow
    EXPECT_EQ(reloco::xz_uncompressed_size(view(in)).value_or(0), 300U);
    bytes out(300);
    const auto r = unxz(in, out);
    ASSERT_TRUE(r);
    EXPECT_EQ(r->consumed, whole);
    EXPECT_EQ(r->produced, 300U);
    EXPECT_TRUE(is_text(view(out)));
    out.resize(299);
    EXPECT_EQ(unxz(in, out).error(), error::capacity_exceeded);
  }
}

TEST(Xz, Filters) {
  const bytes in = from_hex(xz_filters);
  bytes out(120);
  ASSERT_TRUE(unxz(in, out));
  for (std::size_t i = 0; i < 120; ++i) {
    constexpr reloco::array<unsigned, 6> call{{0xE8, 0x10, 0, 0, 0, 0x90}};
    EXPECT_EQ(std::to_integer<unsigned>(out.at(i)), call[i % 6]) << i;
  }
}

TEST(Xz, Damaged) {
  const bytes good = from_hex(xz_crc64);
  bytes out(400);
  for (std::size_t i = 0; i < good.size(); ++i) {
    bytes bad = good;
    bad.at(i) ^= std::byte{0x10};
    EXPECT_FALSE(unxz(bad, out)) << i;
    bad = good;
    bad.resize(i);
    EXPECT_FALSE(unxz(bad, out)) << i;
    EXPECT_FALSE(reloco::xz_uncompressed_size(view(bad))) << i;
  }
}

TEST(Lzma, OldFormat) {
  bytes in = from_hex(old_format);
  bytes out(300);
  const auto r = unlzma(in, out);
  ASSERT_TRUE(r);
  EXPECT_EQ(r->consumed, in.size());
  EXPECT_TRUE(is_text(view(out)));
  out.resize(299);
  EXPECT_EQ(unlzma(in, out).error(), error::capacity_exceeded);
  out.resize(300);
  for (std::size_t n = 0; n < in.size(); ++n) {
    bytes part = in;
    part.resize(n);
    EXPECT_FALSE(unlzma(part, out)) << n;
  }
  in.at(0) = std::byte{225};
  EXPECT_EQ(unlzma(in, out).error(), error::bad_message);
}

TEST(Brotli, Decompresses) {
  for (const string_view hex : {brotli_11, brotli_5}) {
    bytes in = from_hex(hex);
    const std::size_t whole = in.size();
    in.push_back(std::byte{0x55}); // which belongs to something else
    bytes out(301);
    const auto r = unbrotli(in, out);
    ASSERT_TRUE(r);
    EXPECT_EQ(r->consumed, whole);
    EXPECT_EQ(r->produced, 300U);
    EXPECT_TRUE(is_text(view(out).first(300)));
    EXPECT_EQ(unbrotli(in, out, 740).error(), error::capacity_exceeded);
    EXPECT_EQ(unbrotli(in, out, 0).error(), error::capacity_exceeded);
    out.resize(299);
    EXPECT_EQ(unbrotli(in, out).error(), error::capacity_exceeded);
    out.resize(300);
    for (std::size_t n = 0; n < whole; ++n) {
      bytes part = in;
      part.resize(n);
      EXPECT_EQ(unbrotli(part, out).error(), error::bad_message) << n;
    }
  }
}

TEST(Brotli, Small) {
  bytes out(10);
  const auto empty = unbrotli(from_hex("06"), out);
  ASSERT_TRUE(empty);
  EXPECT_EQ(empty->produced, 0U);
  const auto one = unbrotli(from_hex("0b00807803"), out);
  ASSERT_TRUE(one);
  EXPECT_EQ(one->produced, 1U);
  EXPECT_EQ(out.at(0), std::byte{'x'});
  EXPECT_EQ(unbrotli({}, out).error(), error::bad_message);
  EXPECT_EQ(unbrotli(from_hex("11"), out).error(), error::unsupported_operation); // a window larger than 16 MiB
}

} // namespace
