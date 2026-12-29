// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// cms.hpp, cms_verify.hpp, cms_sign.hpp and der::writer

#include <reloco/base64.hpp>
#include <reloco/cms.hpp>
#include <reloco/der.hpp>
#if !defined(RELOCO_CRYPTO_COMMONCRYPTO) // which has no signatures
#include <reloco/cms_sign.hpp>
#include <reloco/cms_verify.hpp>
#include <reloco/rsa.hpp>
#endif

#include <cstdint>
#include <gtest/gtest.h>
#include <initializer_list>
#include <string>
#include <vector>

namespace {

namespace der = reloco::der;
using reloco::cms_signed_data;
using reloco::error;
using reloco::span;
using reloco::string_view;
using blob = std::vector<std::byte>;

// Made with OpenSSL, for the content "hello, world": with Ed25519 and all in it; with P-256, apart from the content,
// and the signer by the identifier of its key; with RSA, neither attributes nor certificates, as for kernel modules.
constexpr reloco::string_view ed_message =
    "MIICsgYJKoZIhvcNAQcCoIICozCCAp8CAQExDTALBglghkgBZQMEAgMwGwYJKoZIhvcNAQcBoA4EDGhlbGxvLCB3b3JsZKCCAUgwggFE"
    "MIH3oAMCAQICFG0/0oq4aiBFJMVq7D0GwWqHD/DdMAUGAytlcDAdMQ4wDAYDVQQKDAVUZXN0czELMAkGA1UEAwwCZWQwIBcNMjYxMjI5"
    "MTQ1MTU2WhgPMjEzNjA3MDUxNDUxNTZaMB0xDjAMBgNVBAoMBVRlc3RzMQswCQYDVQQDDAJlZDAqMAUGAytlcAMhAKUaQWVGuge6yVrJ"
    "bl89neQ4Q+/07a8+C41PfwmoiwRao0cwRTAdBgNVHQ4EFgQUO/y9APJDd/TTob+OibxFkrNMkRIwDwYDVR0TAQH/BAUwAwEB/zATBgNV"
    "HSUEDDAKBggrBgEFBQcDBDAFBgMrZXADQQBlzwJeQ25tdZVpk3UaBCXysoYwyldvtXRAHTTzJ1fqwsYM5Lb56fQgmujNo6ngA7TPjiT1"
    "l35KBPJcFkeV4vkEMYIBIDCCARwCAQEwNTAdMQ4wDAYDVQQKDAVUZXN0czELMAkGA1UEAwwCZWQCFG0/0oq4aiBFJMVq7D0GwWqHD/Dd"
    "MAsGCWCGSAFlAwQCA6CBiTAYBgkqhkiG9w0BCQMxCwYJKoZIhvcNAQcBMBwGCSqGSIb3DQEJBTEPFw0yNjEyMjkxNDUzMzlaME8GCSqG"
    "SIb3DQEJBDFCBECHEDOdy2gU0NnSKQ70IihckyK3FjlR+aDKj4g9MwUob0QTmqN0hI5BdPWq2mYwJ+RUhje20ZiUrsT7bEahOfv5MAUG"
    "AytlcARAFkhjwPFfZj03RVEpWNQxMUZNcixVXvskhOQF7zTxSui4T373E/d8qb7AosfAAfq+PqCYkvP/JiC7NzN8IobjAA==";
constexpr reloco::string_view ec_message =
    "MIICrwYJKoZIhvcNAQcCoIICoDCCApwCAQMxDTALBglghkgBZQMEAgEwCwYJKoZIhvcNAQcBoIIBjTCCAYkwggEvoAMCAQICFA/mS/0n"
    "MrrGIltT1wuwurmli6PxMAoGCCqGSM49BAMCMB8xDjAMBgNVBAoMBVRlc3RzMQ0wCwYDVQQDDARwMjU2MCAXDTI2MTIyOTE0NTE1NloY"
    "DzIxMzYwNzA1MTQ1MTU2WjAfMQ4wDAYDVQQKDAVUZXN0czENMAsGA1UEAwwEcDI1NjBZMBMGByqGSM49AgEGCCqGSM49AwEHA0IABNi3"
    "OVwcXW7u/j091JUdZ3DSqNnUwCkvjs5wVbT16rdXfe0rQIWV8BbKbREFIKyeU8/QM01h6Ch6p9GPRk6ZqZGjRzBFMB0GA1UdDgQWBBTQ"
    "37OhuEdimeBIl4XBBV9YTILAhDAPBgNVHRMBAf8EBTADAQH/MBMGA1UdJQQMMAoGCCsGAQUFBwMEMAoGCCqGSM49BAMCA0gAMEUCIQCQ"
    "/kIqAnh7gJfERLEaFlkMMdYT0Klk4qCLMa8hLCK2SwIgG2VTnVj+2Iek9armrkL6F5SLMCZjmz4YjwldQkTtbBAxgekwgeYCAQOAFNDf"
    "s6G4R2KZ4EiXhcEFX1hMgsCEMAsGCWCGSAFlAwQCAaBpMBgGCSqGSIb3DQEJAzELBgkqhkiG9w0BBwEwHAYJKoZIhvcNAQkFMQ8XDTI2"
    "MTIyOTE0NTMzOVowLwYJKoZIhvcNAQkEMSIEIAnKfk6qborpx9JhFnEpGEiDZE0H37p8v7xMii4INg1bMAoGCCqGSM49BAMCBEcwRQIg"
    "LoZJ1oFF24JJ3GHHvpKDVZJ4MSvoORslW+MWpGWqMKwCIQDIdHE7gxM8uSO84dfQg7idX8AZIowsAa6Ust79L3+cFA==";
[[maybe_unused]] constexpr reloco::string_view rsa_message =
    "MIIBlQYJKoZIhvcNAQcCoIIBhjCCAYICAQExDTALBglghkgBZQMEAgEwCwYJKoZIhvcNAQcBMYIBXzCCAVsCAQEwNjAeMQ4wDAYDVQQK"
    "DAVUZXN0czEMMAoGA1UEAwwDcnNhAhRzVn2MCMgm0SnG3XtuNNBiov4W6DALBglghkgBZQMEAgEwDQYJKoZIhvcNAQEBBQAEggEAN6/Q"
    "pHoKS7eTdf9JQJGoFgfbQJHqO7I8wwaNy+kNP/PG4FSWSkH1G8p7Sztv0JvGGS6AsbqKf3Ep+ipcWatUymH5mFsjuXfOXzHoPjag7nZ7"
    "My+WAu4S541Nw3Zrb0ksTCYRNnSNuU5LEamOZ/6ircSo1+zYwmAiDEs1MSfgrwOx8w6SfhBfKlQXltEhlmRm5Aq4PL68fZSsiwnvMccF"
    "gItmciIc7O4aaIONtmkjzlTTDkisuNw9CBaLE+vzxO137CtYNPxEHtdhQinYS3ccGhgXI0wJRP7YePihmOHocA5bGY+lByFavky+qED4"
    "9fwKuYukft1V1KK+c9mdwPK4eg==";
constexpr reloco::string_view ed_certificate =
    "MIIBRDCB96ADAgECAhRtP9KKuGogRSTFauw9BsFqhw/w3TAFBgMrZXAwHTEOMAwGA1UECgwFVGVzdHMxCzAJBgNVBAMMAmVkMCAXDTI2"
    "MTIyOTE0NTE1NloYDzIxMzYwNzA1MTQ1MTU2WjAdMQ4wDAYDVQQKDAVUZXN0czELMAkGA1UEAwwCZWQwKjAFBgMrZXADIQClGkFlRroH"
    "uslayW5fPZ3kOEPv9O2vPguNT38JqIsEWqNHMEUwHQYDVR0OBBYEFDv8vQDyQ3f006G/jom8RZKzTJESMA8GA1UdEwEB/wQFMAMBAf8w"
    "EwYDVR0lBAwwCgYIKwYBBQUHAwQwBQYDK2VwA0EAZc8CXkNubXWVaZN1GgQl8rKGMMpXb7V0QB008ydX6sLGDOS2+en0IJrozaOp4AO0"
    "z44k9Zd+SgTyXBZHleL5BA==";
[[maybe_unused]] constexpr reloco::string_view ed_secret = "7B6PPH+RwxjTZwz5CcjP/LIbkZNfBykJyd6a+vClluw=";
[[maybe_unused]] constexpr reloco::string_view rsa_certificate =
    "MIIDEzCCAfugAwIBAgIUc1Z9jAjIJtEpxt17bjTQYqL+FugwDQYJKoZIhvcNAQELBQAwHjEOMAwGA1UECgwFVGVzdHMxDDAKBgNVBAMM"
    "A3JzYTAgFw0yNjEyMjkxNDUxNTZaGA8yMTM2MDcwNTE0NTE1NlowHjEOMAwGA1UECgwFVGVzdHMxDDAKBgNVBAMMA3JzYTCCASIwDQYJ"
    "KoZIhvcNAQEBBQADggEPADCCAQoCggEBAMMzvTeKGhB01MSdj8LjrA4pMqIs6mTaGwp2HMXf60FLfthnCZV41xIqTFMl9USdrTbm99Le"
    "L1Q1qTETrhL1wNqJE0NqCGPMGYgG6dpnrD7nsH2Sq363i4VD9OqLOizfcMMh/VoicGc7mU1qbvAK16eQc1HBBZVtrbkCsHnRmOfWc8cy"
    "XyxNoSx5l9UMZhX7ZP8JG0drEeg8juwNzmP7oOr9sGGgKeRIjA4/32v3PORR1YtGkvtXa1KqE2ORzwbzIAmKA0VCTXpP11634uWMaHMK"
    "QNiC6pMu0JlAv+rXf/X862wRWypaG7awaMPKDomD9haUT0MfDd5D9VF4zyfu2eUCAwEAAaNHMEUwHQYDVR0OBBYEFGwvMNjwlVCuIhb9"
    "QFeiVGhECXXVMA8GA1UdEwEB/wQFMAMBAf8wEwYDVR0lBAwwCgYIKwYBBQUHAwQwDQYJKoZIhvcNAQELBQADggEBAA9UwNTAx66jwnSe"
    "t2gwyGqXxBa8BIHxjmyfF8hTNFDvbmfhlooZnzzsspbLHEkT/kdwrdoZIpodos/Q+BJKEpD/TP+qrN1L5oJAJa7j+UY2u4j8rHEGRiy0"
    "W5/S1PR8Urc6m1+3eGnlviUNHBPirN6T5NDEMSN/dGhURClYbzMzKmOAFbS0rOsvIY0BBPIpkR46X5dPO4jI4nt2tfPr1QeyfhEgl+uI"
    "teJqWdtlaLpJJMihL/AoarGHrKglVhRR6GvgumlJy6aRTC+ZfJEecd/IuYGnjlZOLvuc9Y/4b4g1vMMAo1eymOHPw30chImdFEJ9OlIS"
    "uD9dEF5/TXZ3eT0=";

blob decode(string_view text) {
  blob out(text.size());
  const auto n = reloco::base64_decode(text, span<std::byte>(out.data(), out.size()));
  EXPECT_TRUE(n);
  out.resize(n ? *n : 0);
  return out;
}
span<const std::byte> view(const blob &b RELOCO_LIFETIMEBOUND) { return {b.data(), b.size()}; }
span<std::byte> all(blob &b RELOCO_LIFETIMEBOUND) { return {b.data(), b.size()}; }
blob of(std::initializer_list<unsigned> v) {
  blob out;
  for (const unsigned b : v) {
    out.push_back(static_cast<std::byte>(b));
  }
  return out;
}
constexpr string_view content = "hello, world";

TEST(DerWriter, Values) {
  blob room(64);
  const auto made = [&room](auto &&f) {
    der::writer w(all(room));
    f(w);
    const auto v = w.finish();
    EXPECT_TRUE(v);
    blob out;
    for (const std::byte b : *v) {
      out.push_back(b);
    }
    return out;
  };
  for (const std::int64_t n : std::vector<std::int64_t>{0, 1, 127, 128, 255, 256, 32767, 32768, -1, -128, -129, -32768,
                                                        -32769, INT64_MAX, INT64_MIN}) {
    const blob b = made([n](der::writer &w) { w.integer(n); });
    EXPECT_EQ(der::reader(view(b)).integer().value(), n);
  }
  const blob big = of({0, 0, 0x80, 1});
  EXPECT_EQ(made([&big](der::writer &w) { w.positive(view(big)); }), of({2, 3, 0, 0x80, 1}));
  EXPECT_EQ(made([](der::writer &w) { w.positive({}); }), of({2, 1, 0}));
  EXPECT_EQ(made([](der::writer &w) {
              w.null();
              w.boolean(true);
              w.wrap(der::tag::sequence);
              w.retag(der::context(1, true));
            }),
            of({0xA1, 5, 1, 1, 0xFF, 5, 0}));
  for (const int year : std::vector<int>{1949, 1950, 2049, 2050}) {
    const auto t = reloco::civil_time::from_parts(year, 12, 31, 23, 59, 58);
    ASSERT_TRUE(t);
    const blob b = made([&t](der::writer &w) { w.time(*t); });
    EXPECT_EQ(b.size(), year == 1949 || year == 2050 ? 17U : 15U);
    EXPECT_TRUE(der::reader(view(b)).time().value() == *t);
  }
  blob large(70000);
  for (const std::size_t n : std::vector<std::size_t>{127, 128, 255, 256, 65535, 65536}) {
    const blob value(n);
    der::writer w(all(large));
    w.value(der::tag::octet_string, view(value));
    const auto out = w.finish();
    ASSERT_TRUE(out);
    EXPECT_EQ(der::reader(*out).octets().value().size(), n);
  }
  der::writer small(all(room).first(3));
  small.integer(300);
  EXPECT_EQ(small.finish().error(), error::capacity_exceeded);
}

TEST(Cms, Reads) {
  const blob bytes = decode(ed_message);
  const auto m = cms_signed_data::parse(view(bytes));
  ASSERT_TRUE(m);
  EXPECT_TRUE(m->is_data());
  ASSERT_TRUE(m->content());
  EXPECT_TRUE(string_view::from_bytes(*m->content()) == content);
  const auto s = m->first_signer();
  ASSERT_TRUE(s);
  EXPECT_EQ(s->digest_kind(), reloco::cms_digest_kind::sha512);
  EXPECT_EQ(s->signature_kind(), reloco::x509_signature_kind::ed25519);
  ASSERT_TRUE(s->issuer());
  EXPECT_TRUE(s->issuer()->common_name() == string_view("ed"));
  EXPECT_TRUE(s->has_signed_attributes());
  EXPECT_TRUE(s->has_content_type());
  EXPECT_EQ(s->message_digest().value().size(), 64U);
  const auto when = s->signing_time();
  ASSERT_TRUE(when);
  EXPECT_GE(when->year(), 2026);
  const auto c = m->find_certificate(*s);
  ASSERT_TRUE(c);
  EXPECT_TRUE(c->whole().equals(view(decode(ed_certificate))));

  auto rest = m->signers();
  EXPECT_TRUE(m->next_signer(rest).value());
  EXPECT_FALSE(m->next_signer(rest).value());

  const blob ec = decode(ec_message);
  const auto apart = cms_signed_data::parse(view(ec));
  ASSERT_TRUE(apart);
  EXPECT_FALSE(apart->content());
  const auto by_key = apart->first_signer();
  ASSERT_TRUE(by_key);
  EXPECT_FALSE(by_key->issuer());
  EXPECT_EQ(by_key->key_identifier().size(), 20U);
  EXPECT_TRUE(apart->find_certificate(*by_key));
}

TEST(Cms, DamagedOnesDoNotRead) {
  const blob bytes = decode(ed_message);
  for (std::size_t n = 0; n < bytes.size(); ++n) {
    EXPECT_FALSE(cms_signed_data::parse(view(bytes).first(n))) << n;
  }
  const blob certificate = decode(ed_certificate);
  EXPECT_FALSE(cms_signed_data::parse(view(certificate)));
  blob enveloped = bytes;
  enveloped.at(14) = std::byte{3}; // the last byte of the type: encrypted
  EXPECT_EQ(cms_signed_data::parse(view(enveloped)).error(), error::unsupported_operation);
}

#if !defined(RELOCO_CRYPTO_COMMONCRYPTO)
template <reloco::detail::pk_kind Kind> constexpr bool verifies = reloco::detail::pk_engine<Kind>::verifies;
using reloco::detail::pk_kind;

TEST(Cms, SignaturesOfOthers) {
  const span<const std::byte> text = content.as_bytes();
  blob room(400);
  if constexpr (verifies<pk_kind::ed25519>) {
    const blob bytes = decode(ed_message);
    const auto m = cms_signed_data::parse(view(bytes));
    const auto s = m->first_signer();
    ASSERT_TRUE(s);
    const auto c = m->find_certificate(*s);
    ASSERT_TRUE(c);
    EXPECT_TRUE(reloco::cms_check_signature(*s, text, c->public_key(), all(room)));
    EXPECT_EQ(reloco::cms_check_signature(*s, text.first(3), c->public_key(), all(room)).error(),
              error::security_violation);
    EXPECT_EQ(reloco::cms_check_signature(*s, text, c->public_key()).error(), error::capacity_exceeded);
    const auto digest = reloco::sha512(text);
    const auto short_digest = reloco::sha256(text);
    ASSERT_TRUE(digest && short_digest);
    EXPECT_TRUE(reloco::cms_check_digest(*s, *digest, c->public_key(), all(room)));
    EXPECT_EQ(reloco::cms_check_digest(*s, *short_digest, c->public_key(), all(room)).error(), error::invalid_argument);
    std::size_t good = 0;
    for (std::size_t i = 0; i < bytes.size(); ++i) { // no byte of what is signed can be another
      blob b = bytes;
      b.at(i) ^= std::byte{1};
      const auto other = cms_signed_data::parse(view(b));
      const auto signer =
          other ? other->first_signer() : reloco::result<reloco::cms_signer>(reloco::unexpected(error::bad_message));
      if (signer && reloco::cms_check_signature(*signer, text, c->public_key(), all(room))) {
        ++good;
      }
    }
    EXPECT_LT(good, bytes.size() - 64 - s->signed_part().size());
  }
  if constexpr (verifies<pk_kind::ecdsa_p256>) {
    const blob bytes = decode(ec_message);
    const auto m = cms_signed_data::parse(view(bytes));
    const auto s = m->first_signer();
    ASSERT_TRUE(s);
    const auto c = m->find_certificate(*s);
    ASSERT_TRUE(c);
    EXPECT_TRUE(reloco::cms_check_signature(*s, text, c->public_key()));
    EXPECT_EQ(reloco::cms_check_signature(*s, text.first(3), c->public_key()).error(), error::security_violation);
  }
  const blob bytes = decode(rsa_message);
  const blob certificate = decode(rsa_certificate);
  const auto m = cms_signed_data::parse(view(bytes));
  const auto c = reloco::x509_certificate::parse(view(certificate));
  ASSERT_TRUE(m && c);
  const auto s = m->first_signer();
  ASSERT_TRUE(s);
  EXPECT_FALSE(s->has_signed_attributes());
  EXPECT_TRUE(s->has_certificate(*c));
  EXPECT_EQ(m->find_certificate(*s).error(), error::not_found);
  const auto digest = reloco::sha256(text);
  reloco::rsa_verifier rsa;
  ASSERT_TRUE(digest);
  EXPECT_TRUE(reloco::cms_check_signature(*s, text, c->public_key(), rsa));
  EXPECT_TRUE(reloco::cms_check_digest(*s, *digest, c->public_key(), rsa));
  EXPECT_EQ(reloco::cms_check_signature(*s, text.first(3), c->public_key(), rsa).error(), error::security_violation);
  EXPECT_EQ(reloco::cms_check_signature(*s, text, c->public_key()).error(), error::unsupported_operation);
}

/** What depends on the kind is only made if the library can sign with it. */
template <pk_kind Kind> void sign_with() {
  if constexpr (reloco::detail::pk_engine<Kind>::signs) {
    const blob certificate = decode(ed_certificate);
    const blob secret = decode(ed_secret);
    const auto who = reloco::x509_certificate::parse(view(certificate));
    ASSERT_TRUE(who);
    reloco::detail::signer<Kind> me(view(secret));
    blob room(900);
    blob copy(400);
    const blob long_type = of({0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 1, 9, 16, 1, 4, 1, 1, 1});
    for (unsigned i = 0; i < 16; ++i) {
      reloco::cms_sign_options how;
      how.detached = (i & 1U) != 0;
      how.with_certificate = (i & 2U) != 0;
      if ((i & 4U) != 0) {
        how.signing_time = reloco::civil_time::from_parts(2027, 1, 2, 3, 4, 5).value();
      }
      if ((i & 8U) != 0) {
        how.content_type = view(long_type);
      }
      const auto made = reloco::cms_sign(me, *who, content.as_bytes(), all(room), how);
      ASSERT_TRUE(made);
      const auto m = cms_signed_data::parse(*made);
      ASSERT_TRUE(m);
      EXPECT_EQ(m->content().has_value(), !how.detached);
      EXPECT_EQ(m->is_data(), (i & 8U) == 0);
      const auto s = m->first_signer();
      ASSERT_TRUE(s);
      EXPECT_EQ(s->signing_time().has_value(), (i & 4U) != 0);
      EXPECT_EQ(m->find_certificate(*s).has_value(), how.with_certificate);
      EXPECT_TRUE(reloco::cms_check_signature(*s, content.as_bytes(), who->public_key(), all(copy)));
    }
    EXPECT_EQ(reloco::cms_sign(me, *who, content.as_bytes(), all(room).first(200)).error(), error::capacity_exceeded);
    const blob other = decode(rsa_certificate);
    const auto not_mine = reloco::x509_certificate::parse(view(other));
    ASSERT_TRUE(not_mine);
    EXPECT_EQ(reloco::cms_sign(me, *not_mine, content.as_bytes(), all(room)).error(), error::invalid_argument);
  }
}
TEST(Cms, Signs) { sign_with<pk_kind::ed25519>(); }
#endif

} // namespace
