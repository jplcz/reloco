// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/one_time_password.hpp>

#include <cstdint>
#include <random>
#include <string>
#include <vector>

namespace {

using reloco::base32_variant;
using reloco::civil_time;
using reloco::error;
using reloco::otp_hash;
using reloco::otp_options;
using reloco::span;
using reloco::string_view;

std::string str(string_view s) {
  std::string out;
  for (const char c : s) {
    out += c;
  }
  return out;
}
std::string encoded(string_view in, base32_variant v = base32_variant::standard) {
  reloco::array<char, 64> out{};
  const auto n = reloco::base32_encode(in.as_bytes(), out.as_span(), v);
  EXPECT_TRUE(n);
  EXPECT_EQ(n.value_or(0), reloco::base32_encoded_size(in.size(), v));
  return str(string_view(span<const char>(out.as_span().first(n.value_or(0)))));
}
std::string decoded(string_view in, base32_variant v = base32_variant::standard) {
  reloco::array<std::byte, 16> out{};
  const auto n = reloco::base32_decode(in, out.as_span(), v);
  if (!n) {
    return n.error() == error::invalid_argument ? std::string("wrong") : std::string("full");
  }
  std::string text;
  for (const std::byte b : out.as_span().first(*n)) {
    text += static_cast<char>(b);
  }
  return text;
}

TEST(Base32, Rfc4648) {
  const reloco::array<string_view, 7> plain{"", "f", "fo", "foo", "foob", "fooba", "foobar"};
  const reloco::array<string_view, 7> text{
      "", "MY======", "MZXQ====", "MZXW6===", "MZXW6YQ=", "MZXW6YTB", "MZXW6YTBOI======"};
  for (std::size_t i = 0; i < plain.size(); ++i) {
    EXPECT_EQ(encoded(plain[i]), str(text[i]));
    EXPECT_EQ(decoded(text[i]), str(plain[i]));
    const string_view bare = text[i].substr(0, text[i].find('='));
    EXPECT_EQ(encoded(plain[i], base32_variant::typed), str(bare));
    EXPECT_EQ(decoded(bare, base32_variant::standard_unpadded), str(plain[i]));
    EXPECT_EQ(decoded(bare, base32_variant::typed), str(plain[i]));
    EXPECT_EQ(decoded(text[i], base32_variant::typed), str(plain[i]));
  }
  EXPECT_EQ(decoded("mzxw-6ytb oi", base32_variant::typed), "foobar");
}

TEST(Base32, Refused) {
  for (const string_view text :
       {"MY", "MY=====", "MY=======", "MZ======", "M=======", "my======", "MY======MY======", "M1======", "MZXW6Y==",
        "MY==== =", "M\xC3\x89======", "@Y======", "[Y======", "8Y======"}) {
    EXPECT_EQ(decoded(text), "wrong") << str(text);
  }
  EXPECT_EQ(decoded("MY======", base32_variant::standard_unpadded), "wrong");
  EXPECT_EQ(decoded("m y=", base32_variant::typed), "wrong");
  EXPECT_EQ(decoded("AAAAAAAAAAAAAAAAAAAAAAAAAAAA", base32_variant::typed), "full");
  reloco::array<char, 7> small{};
  EXPECT_EQ(reloco::base32_encode(string_view("f").as_bytes(), small.as_span()).error(), error::capacity_exceeded);
}

TEST(Base32, Random) {
  std::mt19937 random(2);
  for (int i = 0; i < 2000; ++i) {
    std::string bytes;
    for (auto n = random() % 16; n != 0; --n) {
      bytes += static_cast<char>(random() % 256);
    }
    const std::string text = encoded(string_view(bytes), base32_variant::standard_unpadded);
    EXPECT_EQ(decoded(string_view(text), base32_variant::standard_unpadded), bytes);
  }
}

span<const std::byte> key_of(string_view text RELOCO_LIFETIMEBOUND) { return text.as_bytes(); }
constexpr string_view key20 = "12345678901234567890";

std::string code(const reloco::result<reloco::otp_code> &c) { return c ? str(c->view()) : "none"; }

TEST(OneTimePassword, Rfc4226) {
  const reloco::array<string_view, 10> codes{"755224", "287082", "359152", "969429", "338314",
                                             "254676", "287922", "162583", "399871", "520489"};
  for (std::size_t i = 0; i < codes.size(); ++i) {
    EXPECT_EQ(code(reloco::hotp(key_of(key20), i)), str(codes[i]));
  }
}

TEST(OneTimePassword, Rfc6238) {
  struct example {
    std::int64_t time;
    string_view sha1;
    string_view sha256;
    string_view sha512;
  };
  const reloco::array<example, 6> all{{{59, "94287082", "46119246", "90693936"},
                                       {1111111109, "07081804", "68084774", "25091201"},
                                       {1111111111, "14050471", "67062674", "99943326"},
                                       {1234567890, "89005924", "91819424", "93441116"},
                                       {2000000000, "69279037", "90698825", "38618901"},
                                       {20000000000, "65353130", "77737706", "47863826"}}};
  for (const auto &e : all) {
    const auto now = civil_time::from_unix(e.time);
    ASSERT_TRUE(now);
    otp_options o;
    o.digits = 8;
    EXPECT_EQ(code(reloco::totp(key_of(key20), *now, o)), str(e.sha1));
    o.hash = otp_hash::sha256;
    EXPECT_EQ(code(reloco::totp(key_of("12345678901234567890123456789012"), *now, o)), str(e.sha256));
    o.hash = otp_hash::sha512;
    EXPECT_EQ(code(reloco::totp(key_of("1234567890123456789012345678901234567890123456789012345678901234"), *now, o)),
              str(e.sha512));
  }
}

TEST(OneTimePassword, CheckByTime) {
  const auto at = [](std::int64_t t) {
    const auto v = civil_time::from_unix(t);
    return v ? *v : civil_time();
  };
  const auto key = key_of(key20);
  std::uint64_t last = 0;
  // "287082" is the code from 30 to 59 seconds.
  EXPECT_EQ(reloco::check_totp(key, "287083", at(59), last).error(), error::security_violation);
  EXPECT_EQ(reloco::check_totp(key, "", at(59), last).error(), error::security_violation);
  EXPECT_EQ(reloco::check_totp(key, "287082", at(90), last).error(), error::security_violation);
  EXPECT_EQ(last, 0U);
  EXPECT_TRUE(reloco::check_totp(key, "287082", at(89), last));
  EXPECT_EQ(last, 1U);
  EXPECT_EQ(reloco::check_totp(key, "287082", at(59), last).error(), error::security_violation); // a second time
  EXPECT_TRUE(reloco::check_totp(key, "969429", at(60), last));                                  // a clock ahead
  EXPECT_EQ(last, 3U);
  EXPECT_EQ(reloco::check_totp(key, "359152", at(60), last).error(), error::security_violation); // older than that
  otp_options wrong;
  wrong.period = 0;
  EXPECT_EQ(reloco::check_totp(key, "1", at(60), last, wrong).error(), error::invalid_argument);
  wrong = {};
  wrong.digits = 10;
  EXPECT_EQ(reloco::check_totp(key, "1", at(600), last, wrong).error(), error::invalid_argument);
  EXPECT_EQ(reloco::totp(key, at(-1)).error(), error::invalid_argument);
}

TEST(OneTimePassword, CheckByCounter) {
  const auto key = key_of(key20);
  std::uint64_t next = 0;
  otp_options o;
  o.window = 3;
  EXPECT_TRUE(reloco::check_hotp(key, "969429", next, o));
  EXPECT_EQ(next, 4U);
  EXPECT_FALSE(reloco::check_hotp(key, "969429", next, o));
  EXPECT_FALSE(reloco::check_hotp(key, "399871", next, o)); // that is 4 ahead
  EXPECT_TRUE(reloco::check_hotp(key, "338314", next, o));
  EXPECT_EQ(next, 5U);
}

TEST(OneTimePassword, Uri) {
  reloco::array<char, 200> room{};
  const auto uri =
      reloco::write_otp_uri(room.as_span(), "Big Corp", "ann@example.org", key_of("Hello!\xDE\xAD\xBE\xEF"));
  ASSERT_TRUE(uri);
  EXPECT_EQ(str(*uri), "otpauth://totp/Big%20Corp:ann%40example.org?secret=JBSWY3DPEHPK3PXP&issuer=Big%20Corp");
  const std::size_t size = uri->size();
  otp_options o;
  o.digits = 8;
  o.period = 60;
  o.hash = otp_hash::sha256;
  const auto more = reloco::write_otp_uri(room.as_span(), "x", "y", key_of("f"), o);
  ASSERT_TRUE(more);
  EXPECT_EQ(str(*more), "otpauth://totp/x:y?secret=MY&issuer=x&algorithm=SHA256&digits=8&period=60");
  EXPECT_EQ(reloco::write_otp_uri(room.as_span(), "a:b", "c", key_of("f")).error(), error::invalid_argument);
  for (std::size_t n = 0; n < size; ++n) {
    const auto small =
        reloco::write_otp_uri(room.as_span().first(n), "Big Corp", "ann@example.org", key_of("Hello!\xDE\xAD\xBE\xEF"));
    ASSERT_FALSE(small);
    EXPECT_EQ(small.error(), error::capacity_exceeded);
  }
}

} // namespace
