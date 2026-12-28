// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/hex.hpp>
#include <reloco/password.hpp>
#include <reloco/vector.hpp>

#include <cstddef>
#include <cstdint>

namespace {

using reloco::array;
using reloco::error;
using reloco::pbkdf2_cost;
using reloco::scrypt_cost;
using reloco::span;
using reloco::string_view;

constexpr scrypt_cost quick{10, 8, 2};

/** Memory for reloco's own scrypt; the libraries take none. */
reloco::vector<std::byte> work_for(const scrypt_cost &cost) {
  reloco::vector<std::byte> v;
  EXPECT_TRUE(v.try_resize(reloco::scrypt_work_size(cost)));
  return v;
}

array<std::byte, 16> counted_salt() {
  array<std::byte, 16> s{};
  for (std::size_t i = 0; i < s.size(); ++i) {
    s[i] = static_cast<std::byte>(i);
  }
  return s;
}

void expect_hex(span<const std::byte> actual, string_view hex) {
  array<std::byte, 128> expected{};
  const auto n = reloco::hex_decode(hex, expected.as_span());
  ASSERT_TRUE(n);
  ASSERT_EQ(*n, actual.size());
  for (std::size_t i = 0; i < actual.size(); ++i) {
    EXPECT_EQ(actual[i], expected[i]) << i;
  }
}

constexpr string_view scrypt_string =
    "$scrypt$ln=10,r=8,p=2$AAECAwQFBgcICQoLDA0ODw$RBjCXYboo4yjHH0P1K75vrL4xGciLt6io+o2v0yqSlo";
constexpr string_view pbkdf2_string =
    "$pbkdf2-sha256$i=1000,l=32$AAECAwQFBgcICQoLDA0ODw$yRTMTwbMbo9G0VfjobWqerzuuxe7BETNTErBbKKumGQ";

} // namespace

TEST(PasswordTest, Pbkdf2GivesTheKeysOfTheStandard) {
  array<std::byte, 64> out{};
  ASSERT_TRUE(reloco::pbkdf2_sha256("passwd", string_view("salt").as_bytes(), 1, out.as_span())); // RFC 7914
  expect_hex(out.as_span(), "55ac046e56e3089fec1691c22544b605f94185216dde0465e68b9d57c20dacbc"
                            "49ca9cccf179b645991664b39d77ef317c71b845b1e30bd509112041d3a19783");
}

TEST(PasswordTest, Pbkdf2TakesAnEmptyPasswordAndAnySizeOfKey) {
  array<std::byte, 70> out{};
  ASSERT_TRUE(reloco::pbkdf2_sha256("", string_view("salt").as_bytes(), 3, out.as_span()));
  expect_hex(out.as_span(), "5ddf839afa2d5fb4be56e1a0f48917617559bef61ec122bfca1c7f75ac8f401d"
                            "060b470b704034975a53c7c7eb727409dd53a038c71e2271bcf1b0cc3427533ce660c1f9b058");
}

TEST(PasswordTest, Pbkdf2RefusesNonsense) {
  array<std::byte, 32> out{};
  const array<std::byte, 1025> large{};
  const auto salt = string_view("salt").as_bytes();
  EXPECT_EQ(reloco::pbkdf2_sha256("p", {}, 1, out.as_span()).error(), error::invalid_argument);
  EXPECT_EQ(reloco::pbkdf2_sha256("p", salt, 0, out.as_span()).error(), error::invalid_argument);
  EXPECT_EQ(reloco::pbkdf2_sha256("p", salt, 0x80000000U, out.as_span()).error(), error::invalid_argument);
  EXPECT_EQ(reloco::pbkdf2_sha256("p", salt, 1, {}).error(), error::invalid_argument);
  EXPECT_EQ(reloco::pbkdf2_sha256(large.as_span(), salt, 1, out.as_span()).error(), error::invalid_argument);
}

TEST(PasswordTest, ScryptGivesTheKeysOfTheStandard) {
  if (!reloco::password_has_scrypt) {
    GTEST_SKIP() << "the library has no scrypt";
  }
  constexpr scrypt_cost cost{10, 8, 16};
  auto work = work_for(cost);
  array<std::byte, 64> out{};
  ASSERT_TRUE(reloco::scrypt("password", string_view("NaCl").as_bytes(), cost, out.as_span(), work)); // RFC 7914
  expect_hex(out.as_span(), "fdbabe1c9d3472007856e7190d01e9fe7c6ad7cbc8237830e77376634b373162"
                            "2eaf30d92e22a3886ff109279d9830dac727afb94a83ee6d8360cbdfa2cc0640");
  ASSERT_TRUE(reloco::scrypt("", string_view("x").as_bytes(), scrypt_cost{4, 8, 1}, out.as_span(), work));
  expect_hex(out.as_span(), "edcc0fd12cf999c3faf7b3071da9eafc2f7c0b2805583920395ecdaead22c5bc"
                            "6eadc9426ebd0d2488a0ad446b1d154c0323e55434fad926a99e270c2512351f");
}

TEST(PasswordTest, ScryptRefusesNonsense) {
  array<std::byte, 32> out{};
  const auto salt = string_view("salt").as_bytes();
  for (const scrypt_cost &c :
       {scrypt_cost{0, 8, 1}, scrypt_cost{41, 8, 1}, scrypt_cost{10, 0, 1}, scrypt_cost{10, 8, 0},
        scrypt_cost{16, 1, 1}, scrypt_cost{10, 1025, 1}, scrypt_cost{10, 8, 1025}}) {
    EXPECT_EQ(reloco::scrypt("p", salt, c, out.as_span()).error(), error::invalid_argument);
  }
  if (!reloco::password_has_scrypt) {
    EXPECT_EQ(reloco::scrypt("p", salt, quick, out.as_span()).error(), error::unsupported_operation);
  } else if (reloco::scrypt_work_size(quick) != 0) {
    EXPECT_EQ(reloco::scrypt("p", salt, quick, out.as_span()).error(), error::capacity_exceeded);
  }
}

TEST(PasswordTest, StoresAndChecksWithScrypt) {
  const auto salt = counted_salt();
  array<char, reloco::password_hash_size> out{};
  auto work = work_for(quick);
  const auto stored = reloco::hash_password("correct horse", salt.as_span(), quick, out.as_span(), work);
  if (!reloco::password_has_scrypt) {
    EXPECT_EQ(stored.error(), error::unsupported_operation);
    EXPECT_EQ(reloco::verify_password("correct horse", scrypt_string).error(), error::unsupported_operation);
    return;
  }
  ASSERT_TRUE(stored);
  EXPECT_EQ(*stored, scrypt_string);
  EXPECT_TRUE(reloco::verify_password("correct horse", *stored, work));
  EXPECT_EQ(reloco::verify_password("correct horsf", *stored, work).error(), error::security_violation);
  EXPECT_EQ(reloco::verify_password("", *stored, work).error(), error::security_violation);
}

TEST(PasswordTest, StoresAndChecksWithPbkdf2) {
  const auto salt = counted_salt();
  array<char, reloco::password_hash_size> out{};
  const auto stored = reloco::hash_password("correct horse", salt.as_span(), pbkdf2_cost{1000}, out.as_span());
  ASSERT_TRUE(stored);
  EXPECT_EQ(*stored, pbkdf2_string);
  EXPECT_TRUE(reloco::verify_password("correct horse", *stored));
  EXPECT_EQ(reloco::verify_password("Correct horse", *stored).error(), error::security_violation);
  // Others leave the length out.
  EXPECT_TRUE(reloco::verify_password(
      "correct horse", "$pbkdf2-sha256$i=1000$AAECAwQFBgcICQoLDA0ODw$yRTMTwbMbo9G0VfjobWqerzuuxe7BETNTErBbKKumGQ"));
}

TEST(PasswordTest, NeedsASaltAndRoom) {
  const auto salt = counted_salt();
  array<char, reloco::password_hash_size> out{};
  EXPECT_EQ(reloco::hash_password("p", salt.as_span().first(7), pbkdf2_cost{1}, out.as_span()).error(),
            error::invalid_argument);
  EXPECT_EQ(reloco::hash_password("p", salt.as_span(), pbkdf2_cost{1}, out.as_span().first(89)).error(),
            error::capacity_exceeded);
  const array<std::byte, 32> longest{};
  EXPECT_TRUE(reloco::hash_password("p", longest.as_span(), pbkdf2_cost{1}, out.as_span()));
}

TEST(PasswordTest, RefusesDamagedStrings) {
  for (const string_view s : {
           string_view("$scrypt$"),
           string_view("$scrypt$ln=10,r=8$AAECAwQFBgcICQoLDA0ODw$RBjCXYboo4yjHH0P1K75vrL4xGciLt6io+o2v0yqSlo"),
           string_view("$scrypt$ln=010,r=8,p=2$AAECAwQFBgcICQoLDA0ODw$RBjCXYboo4yjHH0P1K75vrL4xGciLt6io+o2v0yqSlo"),
           string_view("$scrypt$ln=99999999999,r=8,p=2$AAECAwQFBgcICQoLDA0ODw$RBjCXYboo4yjHH0P1K75vrL4xGciLt6io"),
           string_view("$scrypt$ln=10,r=8,p=2$AAECAwQFBgcICQoLDA0ODw"),
           string_view("$scrypt$ln=10,r=8,p=2$AAECAwQFBgcICQoLDA0ODw$RBjCXYboo4yjHH0P1K75vrL4xGciLt6io+o2v0yqSl"),
           string_view("$scrypt$ln=10,r=8,p=2$AAEC$RBjCXYboo4yjHH0P1K75vrL4xGciLt6io+o2v0yqSlo"),
           string_view("$pbkdf2-sha256$i=1000,l=16$AAECAwQFBgcICQoLDA0ODw$yRTMTwbMbo9G0VfjobWqeg"),
           string_view("$pbkdf2-sha256$i=0$AAECAwQFBgcICQoLDA0ODw$yRTMTwbMbo9G0VfjobWqerzuuxe7BETNTErBbKKumGQ"),
           string_view("$pbkdf2-sha256$i=$AAECAwQFBgcICQoLDA0ODw$yRTMTwbMbo9G0VfjobWqerzuuxe7BETNTErBbKKumGQ"),
       }) {
    EXPECT_EQ(reloco::verify_password("correct horse", s).error(), error::bad_message);
  }
  EXPECT_EQ(reloco::verify_password("p", "").error(), error::unsupported_operation);
  EXPECT_EQ(reloco::verify_password("p", "$2b$12$abcdefghijklmnopqrstuv").error(), error::unsupported_operation);
}

TEST(PasswordTest, DoesNotDoMoreWorkThanAllowed) {
  EXPECT_EQ(reloco::verify_password(
                "p", "$scrypt$ln=30,r=8,p=1$AAECAwQFBgcICQoLDA0ODw$RBjCXYboo4yjHH0P1K75vrL4xGciLt6io+o2v0yqSlo")
                .error(),
            error::out_of_range);
  EXPECT_EQ(reloco::verify_password(
                "p", "$scrypt$ln=999,r=8,p=1$AAECAwQFBgcICQoLDA0ODw$RBjCXYboo4yjHH0P1K75vrL4xGciLt6io+o2v0yqSlo")
                .error(),
            error::out_of_range);
  EXPECT_EQ(reloco::verify_password("correct horse", pbkdf2_string, {}, {0, 999}).error(), error::out_of_range);
  EXPECT_TRUE(reloco::verify_password("correct horse", pbkdf2_string, {}, {0, 1000}));
}

TEST(PasswordTest, SaysWhenToMakeANewString) {
  EXPECT_FALSE(reloco::needs_rehash(scrypt_string, quick));
  EXPECT_TRUE(reloco::needs_rehash(scrypt_string, scrypt_cost{}));
  EXPECT_TRUE(reloco::needs_rehash(scrypt_string, pbkdf2_cost{1000}));
  EXPECT_FALSE(reloco::needs_rehash(pbkdf2_string, pbkdf2_cost{1000}));
  EXPECT_TRUE(reloco::needs_rehash(pbkdf2_string, pbkdf2_cost{}));
  EXPECT_TRUE(reloco::needs_rehash("", quick));
}
