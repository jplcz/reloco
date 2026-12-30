// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// xts.hpp, with the crypto library that RELOCO_CRYPTO_* names; without one there is nothing to test.

#include <gtest/gtest.h>

#include <reloco/xts.hpp>

#include <cstdint>
#include <string>
#include <vector>

TEST(Xts, NeedsALibrary) {
#if defined(RELOCO_TEST_CRYPTO_LIBRARY)
  EXPECT_TRUE(reloco::detail::xts_engine::supported);
  EXPECT_STREQ(reloco::detail::xts_engine::name, RELOCO_TEST_CRYPTO_LIBRARY);
#else
  EXPECT_FALSE(reloco::detail::xts_engine::supported);
#endif
}

#if defined(RELOCO_TEST_CRYPTO_LIBRARY)

namespace {

using bytes = std::vector<std::byte>;

bytes unhex(const std::string &s) {
  bytes out;
  for (std::size_t i = 0; i < s.size(); i += 2) {
    out.push_back(static_cast<std::byte>(std::stoul(s.substr(i, 2), nullptr, 16)));
  }
  return out;
}

template <typename Cipher>
void example(const std::string &key, std::uint64_t number, const std::string &plain, const std::string &sealed) {
  const bytes keys = unhex(key);
  Cipher c(keys);
  bytes data = unhex(plain);
  for (int again = 0; again < 2; ++again) {
    ASSERT_TRUE(c.encrypt(data, number));
    EXPECT_EQ(data, unhex(sealed));
    ASSERT_TRUE(c.decrypt(data, number));
    EXPECT_EQ(data, unhex(plain));
  }
}
bytes part(const bytes &data, std::size_t at) {
  bytes out;
  for (std::size_t i = at; i < at + 32; ++i) {
    out.push_back(data.at(i));
  }
  return out;
}
std::string repeat(const std::string &s, int n) {
  std::string out;
  for (int i = 0; i < n; ++i) {
    out += s;
  }
  return out;
}

} // namespace

TEST(Xts, ExamplesOfTheStandard) { // IEEE 1619, vectors 2 and 3
  example<reloco::aes_128_xts>(repeat("11", 16) + repeat("22", 16), 0x3333333333U, repeat("44", 32),
                               "c454185e6a16936e39334038acef838bfb186fff7480adc4289382ecd6d394f0");
  example<reloco::aes_128_xts>("fffefdfcfbfaf9f8f7f6f5f4f3f2f1f0" + repeat("22", 16), 0x3333333333U, repeat("44", 32),
                               "af85336b597afc1a900b2eb21ec949d292df4c047e0b21532186a5971a227a89");
}

TEST(Xts, SectorsOfADisk) { // vector 10, whose sector is much longer than the libraries' steps
  const bytes key = unhex("2718281828459045235360287471352662497757247093699959574966967627"
                          "3141592653589793238462643383279502884197169399375105820974944592");
  reloco::aes_256_xts c(key);
  bytes plain;
  for (unsigned i = 0; i < 512; ++i) {
    plain.push_back(static_cast<std::byte>(i & 0xFFU));
  }
  bytes data = plain;
  ASSERT_TRUE(c.encrypt(data, 0xFF));
  EXPECT_EQ(part(data, 0), unhex("1c3b3a102f770386e4836c99e370cf9bea00803f5e482357a4ae12d414a3e63b"));
  EXPECT_EQ(part(data, 480), unhex("773dad38014bd2092fa755c824bb5e54c4f36ffda9fcea70b9c6e693e148c151"));
  bytes other = plain;
  ASSERT_TRUE(c.encrypt(other, 0x1'0000'00FF)); // all of the number counts
  EXPECT_NE(other, data);
  ASSERT_TRUE(c.decrypt(data, 0xFF));
  EXPECT_EQ(data, plain);

  for (const std::size_t size : {16U, 48U, 112U, 4096U, 8208U}) {
    bytes some(size, std::byte{7});
    ASSERT_TRUE(c.encrypt(some, 5));
    EXPECT_NE(some, bytes(size, std::byte{7}));
    ASSERT_TRUE(c.decrypt(some, 5));
    EXPECT_EQ(some, bytes(size, std::byte{7})) << size;
  }
}

TEST(Xts, RefusesWhatIsWrong) {
  const bytes twice = unhex(repeat("11", 32));
  reloco::aes_128_xts same(twice);
  bytes data(32);
  EXPECT_EQ(same.encrypt(data, 0).error(), reloco::error::unsupported_operation);
  EXPECT_EQ(same.decrypt(data, 0).error(), reloco::error::unsupported_operation);
  EXPECT_EQ(data, bytes(32));
  const bytes key = unhex(repeat("11", 16) + repeat("22", 16));
  reloco::aes_128_xts good(key);
  bytes odd(24), none, large((std::size_t{1} << 24U) + 16);
  EXPECT_EQ(good.encrypt(odd, 0).error(), reloco::error::invalid_argument);
  EXPECT_EQ(good.encrypt(none, 0).error(), reloco::error::invalid_argument);
  EXPECT_EQ(good.encrypt(large, 0).error(), reloco::error::invalid_argument);
}

#endif
