// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// lms.hpp. The signatures are Botan's.

#include <reloco/base64.hpp>
#include <reloco/lms.hpp>
#include <reloco/string_view.hpp>

#include <cstddef>
#include <gtest/gtest.h>
#include <vector>

namespace {

using reloco::error;
using reloco::span;
using blob = std::vector<std::byte>;

const span<const std::byte> message = reloco::string_view("hello, world").as_bytes();
// One level, SHA-256, digits of 4 bits, height 5.
constexpr reloco::string_view key_1 =
    "AAAAAQAAAAUAAAAD1F6QmYxU4hY5GsQo0oBDEY9oB3upss06SSHRRfb9TbsySN3/daP2iVLurXbRlDDR";
constexpr reloco::string_view signature_1 =
    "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"
    "kvKF";
// Two levels, SHA-256 cut to 24 bytes, digits of 8 bits, height 5.
constexpr reloco::string_view key_2 = "AAAAAgAAAAoAAAAIoZjOF5FkrOvOk0h2Un5VI7T6qB2tf1ccPqr9edVqbNl5fAvvU1e7KQ==";
constexpr reloco::string_view signature_2 =
    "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";

blob decode(reloco::string_view text) {
  blob out(text.size() / 4 * 3);
  const auto n = reloco::base64_decode(text, out);
  EXPECT_TRUE(n);
  out.resize(n ? *n : 0);
  return out;
}

TEST(Lms, OneLevel) {
  const blob key = decode(key_1);
  const blob signature = decode(signature_1);
  EXPECT_EQ(key.size(), 60U);
  EXPECT_TRUE(reloco::lms_verify(key, message, signature));
  reloco::lms_verifier v(key, signature); // in pieces
  v.update(message.first(5)).update({}).update(message.subspan(5));
  EXPECT_TRUE(v.finish());
  auto bare =
      reloco::lms_verifier::bare(span<const std::byte>(key).subspan(4), span<const std::byte>(signature).subspan(4));
  EXPECT_TRUE(bare.update(message).finish());
  auto not_bare = reloco::lms_verifier::bare(key, signature);
  EXPECT_FALSE(not_bare.update(message).finish());
}
TEST(Lms, TwoLevels) {
  const blob key = decode(key_2);
  const blob signature = decode(signature_2);
  EXPECT_EQ(key.size(), 52U);
  EXPECT_TRUE(reloco::lms_verify(key, message, signature));
}
TEST(Lms, WhatWasChangedIsRefused) {
  for (const bool two : {false, true}) {
    blob key = decode(two ? key_2 : key_1);
    blob signature = decode(two ? signature_2 : signature_1);
    EXPECT_EQ(reloco::lms_verify(key, message.first(11), signature).error(), error::security_violation);
    EXPECT_EQ(reloco::lms_verify(key, {}, signature).error(), error::security_violation);
    for (std::size_t i = 0; i < signature.size(); i += i < 40 ? 1 : 23) {
      signature.at(i) ^= std::byte{0x10};
      EXPECT_FALSE(reloco::lms_verify(key, message, signature)) << i;
      signature.at(i) ^= std::byte{0x10};
    }
    for (std::size_t i = 0; i < key.size(); ++i) {
      key.at(i) ^= std::byte{1};
      EXPECT_FALSE(reloco::lms_verify(key, message, signature)) << i;
      key.at(i) ^= std::byte{1};
    }
    EXPECT_TRUE(reloco::lms_verify(key, message, signature));
  }
}
TEST(Lms, WrongSizesAndTypes) {
  blob key = decode(key_2);
  blob signature = decode(signature_2);
  const span<const std::byte> all(signature);
  for (std::size_t n = 0; n < all.size(); n += n < 8 ? 1 : 7) {
    EXPECT_EQ(reloco::lms_verify(key, message, all.first(n)).error(), error::bad_message) << n;
  }
  for (std::size_t n = 0; n < key.size(); ++n) {
    EXPECT_EQ(reloco::lms_verify(span<const std::byte>(key).first(n), message, signature).error(), error::bad_message);
  }
  signature.push_back(std::byte{0});
  EXPECT_EQ(reloco::lms_verify(key, message, signature).error(), error::bad_message);
  signature.resize(signature.size() - 1);
  key.push_back(std::byte{0});
  EXPECT_EQ(reloco::lms_verify(key, message, signature).error(), error::bad_message);
  key.resize(key.size() - 1);
  key.at(7) = std::byte{15}; // SHAKE
  EXPECT_EQ(reloco::lms_verify(key, message, signature).error(), error::unsupported_operation);
  key.at(7) = std::byte{5}; // 32 bytes for the tree, and 24 for the rest
  EXPECT_EQ(reloco::lms_verify(key, message, signature).error(), error::unsupported_operation);
  key.at(7) = std::byte{10};
  key.at(3) = std::byte{9}; // levels
  EXPECT_EQ(reloco::lms_verify(key, message, signature).error(), error::bad_message);
}

} // namespace
