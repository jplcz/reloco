// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <reloco/base64.hpp>
#include <reloco/der.hpp>
#include <reloco/int_ops.hpp>
#include <reloco/x509.hpp>
#if !defined(RELOCO_CRYPTO_COMMONCRYPTO) // which has no signatures
#include <reloco/x509_verify.hpp>
#endif

#include <cstdint>
#include <gtest/gtest.h>
#include <string>
#include <vector>

namespace {

namespace der = reloco::der;
using reloco::error;
using reloco::span;
using reloco::string_view;
using reloco::x509_certificate;
using blob = std::vector<std::byte>;

// Made with OpenSSL: an authority, a certificate that it issued, and one that is signed by itself with Ed25519.
constexpr reloco::string_view ca_base64 =
    "MIIBwjCCAWmgAwIBAgIUPkRWputJ3itQjm6WUu4d5LCcSEIwCgYIKoZIzj0EAwIwPTELMAkGA1UEBhMCUEwxFTATBgNVBAoMDFJl"
    "bG9jbyBUZXN0czEXMBUGA1UEAwwOVGVzdCBBdXRob3JpdHkwIBcNMjYxMjI3MTY0NzQ3WhgPMjEyNjEyMDMxNjQ3NDdaMD0xCzAJ"
    "BgNVBAYTAlBMMRUwEwYDVQQKDAxSZWxvY28gVGVzdHMxFzAVBgNVBAMMDlRlc3QgQXV0aG9yaXR5MFkwEwYHKoZIzj0CAQYIKoZI"
    "zj0DAQcDQgAEBmD0PdM7KihLB759gh5vLcuDttDQDyNHx9Rj2kQ144u3HgNheskzhnaEuXxUJzyMONEZOI89RT7FTeTp4HnlOKNF"
    "MEMwHQYDVR0OBBYEFLEZmaI9IhALPjs0BT0bZd87+dFEMBIGA1UdEwEB/wQIMAYBAf8CAQEwDgYDVR0PAQH/BAQDAgEGMAoGCCqG"
    "SM49BAMCA0cAMEQCICrytSY4t4RcPQiLL4zSe03MPKN0n7b26DghbQovBeSNAiATUWXH2I87o4wXZf5ejFZYsYl7VRPQYrDFf9cY"
    "/wYgTA==";
constexpr reloco::string_view leaf_base64 =
    "MIIB/DCCAaKgAwIBAgIEAMD/7jAKBggqhkjOPQQDAjA9MQswCQYDVQQGEwJQTDEVMBMGA1UECgwMUmVsb2NvIFRlc3RzMRcwFQYD"
    "VQQDDA5UZXN0IEF1dGhvcml0eTAgFw0yNjEyMjcxNjQ3NDdaGA8yMTA5MDIxNTE2NDc0N1owLDETMBEGA1UEAwwKemHFvMOzxYLE"
    "hzEVMBMGA1UECgwMUmVsb2NvIFRlc3RzMFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAE1Yy/Cw3YyIrvkbWe6PiWeWKwfJ3Pd4c/"
    "88RUEjz1k98hQrpLUjqu0Guppowph5FG5CnoTEutIQoQST2jHY3rE6OBnjCBmzBbBgNVHREEVDBSgg9hcGkuZXhhbXBsZS5jb22C"
    "ESouZGV2LmV4YW1wbGUuY29thwTAAAIHhxAgAQ24AAAAAAAAAAAAAAABhhRodHRwczovL2V4YW1wbGUuY29tLzATBgNVHSUEDDAK"
    "BggrBgEFBQcDATAOBgNVHQ8BAf8EBAMCB4AwCQYDVR0TBAIwADAMBgMqAwQBAf8EAgUAMAoGCCqGSM49BAMCA0gAMEUCIQDWFTHL"
    "DZSKQFBK3s79rVttk6wK/og8oTqIQkWijoLP3wIgGIm2MLPez95D8trH/wNxQrhqM4AzQkDAJFu62GhS3XY=";
[[maybe_unused]] constexpr reloco::string_view ed_base64 =
    "MIIBDzCBwqADAgECAhRpI0fDncVl4N1DKAWLCC2BkVCqSzAFBgMrZXAwDTELMAkGA1UEAwwCZWQwIBcNMjYxMjI3MTY0NzQ3WhgP"
    "MjEyNjEyMDMxNjQ3NDdaMA0xCzAJBgNVBAMMAmVkMCowBQYDK2VwAyEAG5jd/0tem8NpG5fLEBi4yzjxw2hZvW0a6NW0r6uKttaj"
    "MjAwMB0GA1UdDgQWBBR9tN8GEaVIXuXllpqKLNNByW3VKjAPBgNVHRMBAf8EBTADAQH/MAUGAytlcANBAOfpaG8g5Fo+Qgrc8xNt"
    "lwi50aglnen/rxxrCL0Rvg2BdL4t4furDSXyA2oyCGF5ThS6ddZjjGBKDPmpl7diiwc=";

blob decode(string_view text) {
  blob out(text.size());
  const auto n = reloco::base64_decode(text, span<std::byte>(out.data(), out.size()));
  EXPECT_TRUE(n);
  out.resize(n ? *n : 0);
  return out;
}
span<const std::byte> view(const blob &b RELOCO_LIFETIMEBOUND) { return {b.data(), b.size()}; }
blob of(std::initializer_list<unsigned> v) {
  blob out;
  for (const unsigned b : v) {
    out.push_back(static_cast<std::byte>(b));
  }
  return out;
}

TEST(Der, Integers) {
  const auto read = [](std::initializer_list<unsigned> v) { return der::reader(view(of(v))).integer(); };
  EXPECT_EQ(read({2, 1, 0}).value(), 0);
  EXPECT_EQ(read({2, 1, 0x7F}).value(), 127);
  EXPECT_EQ(read({2, 2, 0, 0x80}).value(), 128);
  EXPECT_EQ(read({2, 1, 0x80}).value(), -128);
  EXPECT_EQ(read({2, 2, 0xFF, 0x7F}).value(), -129);
  EXPECT_EQ(read({2, 8, 0x80, 0, 0, 0, 0, 0, 0, 0}).value(), INT64_MIN);
  EXPECT_EQ(read({2, 9, 1, 0, 0, 0, 0, 0, 0, 0, 0}).error(), error::out_of_range);
  EXPECT_FALSE(read({2, 0}));             // empty
  EXPECT_FALSE(read({2, 2, 0, 0x7F}));    // padded
  EXPECT_FALSE(read({2, 2, 0xFF, 0x80})); // padded
  EXPECT_FALSE(read({2, 0x81, 1, 5}));    // the length is longer than it has to be
  EXPECT_FALSE(read({2, 0x80, 5, 0, 0})); // indefinite
  EXPECT_FALSE(read({2, 2, 5}));          // cut off
  EXPECT_FALSE(read({4, 1, 5}));          // not an integer

  const blob big = of({2, 3, 0, 0x90, 1});
  der::reader r(view(big));
  const auto p = r.positive();
  ASSERT_TRUE(p);
  EXPECT_EQ(p->size(), 2U);
  EXPECT_TRUE(r.finish());
  const blob negative = of({2, 1, 0x90});
  der::reader n(view(negative));
  EXPECT_FALSE(n.positive());
  EXPECT_EQ(n.integer().value(), -112); // it is still there
}

TEST(Der, OtherTypes) {
  const blob all = of({1, 1, 0xFF, 5, 0, 3, 2, 4, 0xF0, 6, 3, 0x55, 4, 3, 4, 1, 9, 0x80, 1, 7});
  der::reader r(view(all));
  EXPECT_TRUE(r.boolean().value());
  EXPECT_TRUE(r.null());
  const auto bits = r.bits();
  ASSERT_TRUE(bits);
  EXPECT_EQ(bits->size(), 4U);
  EXPECT_TRUE(bits->test(0) && bits->test(3));
  EXPECT_FALSE(bits->test(4) || bits->test(100));
  const auto oid = r.oid();
  ASSERT_TRUE(oid);
  EXPECT_TRUE(der::is_oid(*oid, reloco::array<std::uint8_t, 3>{0x55, 4, 3}));
  EXPECT_FALSE(der::is_oid(*oid, reloco::array<std::uint8_t, 2>{0x55, 4}));
  EXPECT_FALSE(r.maybe(der::tag::boolean).value().has_value());
  EXPECT_EQ(r.octets().value().size(), 1U);
  EXPECT_FALSE(r.finish());
  EXPECT_TRUE(r.maybe(der::context(0, false)).value().has_value());
  EXPECT_TRUE(r.finish());
  EXPECT_FALSE(r.next());

  EXPECT_FALSE(der::reader(view(of({1, 1, 1}))).boolean());
  EXPECT_FALSE(der::reader(view(of({3, 2, 4, 0xF1}))).bits());      // an unused bit is set
  EXPECT_FALSE(der::reader(view(of({3, 1, 1}))).bits());            // unused bits of nothing
  EXPECT_FALSE(der::reader(view(of({6, 2, 0x55, 0x84}))).oid());    // ends in the middle
  EXPECT_FALSE(der::reader(view(of({6, 3, 0x55, 0x80, 1}))).oid()); // padded
  EXPECT_FALSE(der::reader(view(of({0x1F, 0x81, 1, 0}))).next());   // a large tag number
}

TEST(Der, Times) {
  const auto read = [](der::tag t, string_view text) {
    blob b = of({static_cast<unsigned>(t), static_cast<unsigned>(text.size())});
    for (const std::byte v : text.as_bytes()) {
      b.push_back(v);
    }
    const auto time = der::reader(view(b)).time();
    std::string out;
    if (time) {
      const auto written = time->to_rfc3339();
      for (const char c : written.view()) {
        out += c;
      }
    }
    return out;
  };
  EXPECT_EQ(read(der::tag::utc_time, "491231235959Z"), "2049-12-31T23:59:59Z");
  EXPECT_EQ(read(der::tag::utc_time, "500101000000Z"), "1950-01-01T00:00:00Z");
  EXPECT_EQ(read(der::tag::generalized_time, "20500101000000Z"), "2050-01-01T00:00:00Z");
  EXPECT_EQ(read(der::tag::utc_time, "501301000000Z"), "");
  EXPECT_EQ(read(der::tag::utc_time, "5001010000Z"), "");
  EXPECT_EQ(read(der::tag::utc_time, "50010100000 Z"), "");
  EXPECT_EQ(read(der::tag::generalized_time, "20500101000000.5Z"), "");
  EXPECT_EQ(read(der::tag::integer, "491231235959Z"), "");
}

TEST(Der, EcdsaSignatures) {
  reloco::array<std::byte, 64> s{};
  s[0] = std::byte{0x80}; // needs a zero before it
  s[63] = std::byte{1};   // as short as can be
  reloco::array<std::byte, 72> out{};
  const auto n = der::write_ecdsa_p256(s, out.as_span());
  ASSERT_TRUE(n);
  EXPECT_EQ(*n, 2U + 35U + 3U);
  const auto back = der::read_ecdsa_p256(out.as_span().first(*n));
  ASSERT_TRUE(back);
  EXPECT_EQ(*back, s);
  EXPECT_FALSE(der::read_ecdsa_p256(out.as_span().first(reloco::checked_add<std::size_t>(*n, 1U).value())));
  EXPECT_FALSE(der::write_ecdsa_p256(s, out.as_span().first(*n - 1U)));
  s.as_span().fill(std::byte{0xFF});
  EXPECT_EQ(der::write_ecdsa_p256(s, out.as_span()).value(), 72U);
  EXPECT_EQ(der::read_ecdsa_p256(out.as_span()).value(), s);
}

TEST(X509, Authority) {
  const blob bytes = decode(ca_base64);
  const auto c = x509_certificate::parse(view(bytes));
  ASSERT_TRUE(c);
  EXPECT_EQ(c->version(), 3U);
  EXPECT_EQ(c->subject(), c->issuer());
  EXPECT_EQ(c->subject().common_name(), string_view("Test Authority"));
  EXPECT_EQ(c->subject().organization(), string_view("Reloco Tests"));
  EXPECT_EQ(c->subject().find(6), string_view("PL"));
  EXPECT_FALSE(c->subject().find(11).has_value());
  int parts = 0;
  c->subject().for_each([&parts](const reloco::x509_name_part &p) noexcept { parts += p.text().has_value() ? 1 : 0; });
  EXPECT_EQ(parts, 3);
  EXPECT_TRUE(c->is_authority());
  EXPECT_EQ(c->path_length(), 1U);
  EXPECT_TRUE(c->allows(reloco::x509_usage::sign_certificates));
  EXPECT_FALSE(c->allows(reloco::x509_usage::digital_signature));
  EXPECT_TRUE(c->allows(reloco::x509_purpose::server)); // it does not say
  EXPECT_EQ(c->public_key().kind(), reloco::x509_key_kind::ec_p256);
  EXPECT_TRUE(c->public_key().p256());
  EXPECT_FALSE(c->public_key().ed25519());
  EXPECT_EQ(c->signature_kind(), reloco::x509_signature_kind::ecdsa_sha256);
  EXPECT_FALSE(c->has_unknown_critical());
  EXPECT_FALSE(c->matches_host("Test Authority"));
}

TEST(X509, Certificate) {
  const blob bytes = decode(leaf_base64);
  const auto c = x509_certificate::parse(view(bytes));
  ASSERT_TRUE(c);
  EXPECT_EQ(c->subject().common_name(), string_view("zażółć"));
  EXPECT_EQ(c->issuer().common_name(), string_view("Test Authority"));
  EXPECT_EQ(c->serial().size(), 4U);
  EXPECT_FALSE(c->is_authority());
  EXPECT_FALSE(c->path_length().has_value());
  EXPECT_TRUE(c->allows(reloco::x509_usage::digital_signature));
  EXPECT_FALSE(c->allows(reloco::x509_usage::sign_certificates));
  EXPECT_TRUE(c->allows(reloco::x509_purpose::server));
  EXPECT_FALSE(c->allows(reloco::x509_purpose::client));
  EXPECT_TRUE(c->has_unknown_critical());
  EXPECT_TRUE(c->extension(view(of({0x2A, 3, 4}))).has_value());
  EXPECT_FALSE(c->extension(view(of({0x2A, 3, 5}))).has_value());

  for (const string_view good :
       {"api.example.com", "API.Example.com", "api.example.com.", "x.dev.example.com", "192.0.2.7", "2001:db8::1"}) {
    EXPECT_TRUE(c->matches_host(good)) << good.data();
  }
  for (const string_view bad : {"example.com", "dev.example.com", "a.b.dev.example.com", ".dev.example.com",
                                "192.0.2.8", "2001:db8::2", "", "https://example.com/", "*.dev.example.co"}) {
    EXPECT_FALSE(c->matches_host(bad)) << bad.data();
  }
  const auto day = reloco::civil_time::from_parts(2027, 6, 1);
  const auto before = reloco::civil_time::from_parts(2020, 1, 1);
  const auto after = reloco::civil_time::from_parts(2900, 1, 1);
  EXPECT_TRUE(c->is_valid_at(*day));
  EXPECT_FALSE(c->is_valid_at(*before) || c->is_valid_at(*after));
  EXPECT_TRUE(c->is_valid_at(c->not_after()));
}

#if !defined(RELOCO_CRYPTO_COMMONCRYPTO)
TEST(X509, Signatures) {
  const blob ca_bytes = decode(ca_base64);
  const blob leaf_bytes = decode(leaf_base64);
  const blob ed_bytes = decode(ed_base64);
  const auto ca = x509_certificate::parse(view(ca_bytes));
  const auto leaf = x509_certificate::parse(view(leaf_bytes));
  const auto ed = x509_certificate::parse(view(ed_bytes));
  ASSERT_TRUE(ca && leaf && ed);
  if constexpr (reloco::detail::pk_engine<reloco::detail::pk_kind::ecdsa_p256>::verifies) {
    EXPECT_TRUE(reloco::x509_check_issued(*leaf, *ca));
    EXPECT_TRUE(reloco::x509_check_issued(*ca, *ca));
    EXPECT_EQ(reloco::x509_check_signature(*leaf, leaf->public_key()).error(), error::security_violation);
    blob forged = leaf_bytes;
    forged.at(60) ^= std::byte{1}; // somewhere in the issuer's name
    if (const auto f = x509_certificate::parse(view(forged)); f) {
      EXPECT_FALSE(reloco::x509_check_signature(*f, ca->public_key()));
    }
  } else {
    EXPECT_EQ(reloco::x509_check_issued(*leaf, *ca).error(), error::unsupported_operation);
  }
  EXPECT_EQ(reloco::x509_check_issued(*ca, *leaf).error(), error::security_violation); // the wrong way round
  if constexpr (reloco::detail::pk_engine<reloco::detail::pk_kind::ed25519>::verifies) {
    EXPECT_TRUE(reloco::x509_check_issued(*ed, *ed));
  }
}
#endif

TEST(X509, DamagedOnesDoNotRead) {
  const blob bytes = decode(leaf_base64);
  for (std::size_t n = 0; n < bytes.size(); ++n) {
    EXPECT_FALSE(x509_certificate::parse(view(bytes).first(n))) << n;
  }
  blob longer = bytes;
  longer.push_back(std::byte{0});
  EXPECT_FALSE(x509_certificate::parse(view(longer)));
  for (std::size_t i = 0; i < bytes.size() * 8; ++i) { // any bit: whatever it says, it ends
    blob b = bytes;
    b.at(i / 8) ^= static_cast<std::byte>(1U << (i % 8));
    if (const auto c = x509_certificate::parse(view(b)); c) {
      (void)c->matches_host("api.example.com");
      (void)c->subject().common_name();
      (void)c->allows(reloco::x509_purpose::client);
    }
  }
}

} // namespace
