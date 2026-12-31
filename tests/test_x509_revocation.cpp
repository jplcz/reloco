// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// x509_revocation.hpp and ocsp.hpp

#include <reloco/base64.hpp>
#include <reloco/digest.hpp>

#include <gtest/gtest.h>

#if !defined(RELOCO_CRYPTO_COMMONCRYPTO) // which has no signatures
#include <reloco/ocsp.hpp>
#include <reloco/rsa.hpp>
#include <reloco/x509_revocation.hpp>

#include <vector>

namespace {

using reloco::civil_time;
using reloco::error;
using reloco::ocsp_response;
using reloco::span;
using reloco::string_view;
using reloco::x509_certificate;
using reloco::x509_revocation;
using reloco::x509_revocation_list;
using reloco::x509_revocation_reason;
using blob = std::vector<std::byte>;

// Made with OpenSSL: an authority with Ed25519, two certificates of which the second was taken back, and answers about
// both, signed by the authority without a nonce, and by a certificate for that with one.
constexpr string_view ca_text =
    "MIIBADCBs6ADAgECAhRN9qwp0o/Nj+Oevu5w227pZx5HvTAFBgMrZXAwDTELMAkGA1UEAwwCQ0EwIBcNMjYxMjMxMTEyNjM4WhgPMjEyNjEyMD"
    "cxMTI2MzhaMA0xCzAJBgNVBAMMAkNBMCowBQYDK2VwAyEAndlecCVgvOGzUe0Fl4TX8QNdceiLaUSH5BfrTj7uI6yjIzAhMA8GA1UdEwEB/wQF"
    "MAMBAf8wDgYDVR0PAQH/BAQDAgEGMAUGAytlcANBAJAWhEYJ0pTWWIJQBQEGp269thtuI8VZ6Q35fGIfCBaAUiHWFgNdegb4iJMOYy8c72UIE9"
    "2yHq7CP2CgURylZww=";
constexpr string_view good_leaf_text =
    "MIIBNTCB6KADAgECAgIQADAFBgMrZXAwDTELMAkGA1UEAwwCQ0EwIBcNMjYxMjMxMTEyNjM4WhgPMjEyNjEyMDcxMTI2MzhaMBAxDjAMBgNVBA"
    "MMBWxlYWYxMCowBQYDK2VwAyEA0+X08OiGJOdJ4R8hWAjNtZb63pwTn8zKaUXEcUrYrcejZzBlMDQGCCsGAQUFBwEBBCgwJjAkBggrBgEFBQcw"
    "AYYYaHR0cDovL29jc3AuZXhhbXBsZS5jb20vMC0GA1UdHwQmMCQwIqAgoB6GHGh0dHA6Ly9jcmwuZXhhbXBsZS5jb20vYS5jcmwwBQYDK2VwA0"
    "EA9pnQ9xdXsWt4dIrSebLqH2N/6IMEWCRrunyyMFnxmejBiuI8VuMy4o0OrI7ArhPDO9Ybf8Syeaa1FButULrKCQ==";
constexpr string_view bad_leaf_text =
    "MIIBNTCB6KADAgECAgIQATAFBgMrZXAwDTELMAkGA1UEAwwCQ0EwIBcNMjYxMjMxMTEyNjM4WhgPMjEyNjEyMDcxMTI2MzhaMBAxDjAMBgNVBA"
    "MMBWxlYWYyMCowBQYDK2VwAyEATYEUZBtQqBSMuQInQ1VIMHpM8UOnLsart1fZEfRyI1qjZzBlMDQGCCsGAQUFBwEBBCgwJjAkBggrBgEFBQcw"
    "AYYYaHR0cDovL29jc3AuZXhhbXBsZS5jb20vMC0GA1UdHwQmMCQwIqAgoB6GHGh0dHA6Ly9jcmwuZXhhbXBsZS5jb20vYS5jcmwwBQYDK2VwA0"
    "EAVhXHDAxYiwc/mZwYOvc/i5USIllG56c8qR93AsyTXyiPSEXWqQGmmDg/aIlcsGhkOonUtpmD1woigFYyLxaSDw==";
constexpr string_view list_text =
    "MIG4MGwCAQEwBQYDK2VwMA0xCzAJBgNVBAMMAkNBFw0yNjEyMzExMTI2MzhaFw0zNjEyMjgxMTI2MzhaMCMwIQICEAEXDTI2MTIzMTExMjYzOF"
    "owDDAKBgNVHRUEAwoBAaAOMAwwCgYDVR0UBAMCAQcwBQYDK2VwA0EAlbyCHv5a42pD7DYvThYvIS8EzNQTHf37qvcrdmN99wnOgN9r9OH861PQ"
    "HhBxtO0iGocoy1dqkoqtcgjZ/DG4Cw==";
constexpr string_view request_text =
    "MEMwQTA/MD0wOzAJBgUrDgMCGgUABBRxHTl2ccn6zyJCCVkll5oGmORrEQQUYnIUhAVbssKGL41IOFSI98yK3YMCAhAA";
constexpr string_view good_by_ca_text =
    "MIICAAoBAKCCAfkwggH1BgkrBgEFBQcwAQEEggHmMIIB4jCBiaEPMA0xCzAJBgNVBAMMAkNBGA8yMDI2MTIzMTExMjYzOFowZTBjMDswCQYFKw"
    "4DAhoFAAQUcR05dnHJ+s8iQglZJZeaBpjkaxEEFGJyFIQFW7LChi+NSDhUiPfMit2DAgIQAIAAGA8yMDI2MTIzMTExMjYzOFqgERgPMjEyNjEy"
    "MDcxMTI2MzhaMAUGAytlcANBAJl7aJPiuC7n1Sf9gJjPSgCqmjszktlqo5NY3iR+RmWiQAGn4BKRaT2kxyCi51xIywCFdCpJ5wnmyw3ov3d0fw"
    "qgggEIMIIBBDCCAQAwgbOgAwIBAgIUTfasKdKPzY/jnr7ucNtu6WceR70wBQYDK2VwMA0xCzAJBgNVBAMMAkNBMCAXDTI2MTIzMTExMjYzOFoY"
    "DzIxMjYxMjA3MTEyNjM4WjANMQswCQYDVQQDDAJDQTAqMAUGAytlcAMhAJ3ZXnAlYLzhs1HtBZeE1/EDXXHoi2lEh+QX604+7iOsoyMwITAPBg"
    "NVHRMBAf8EBTADAQH/MA4GA1UdDwEB/wQEAwIBBjAFBgMrZXADQQCQFoRGCdKU1liCUAUBBqduvbYbbiPFWekN+XxiHwgWgFIh1hYDXXoG+IiT"
    "DmMvHO9lCBPdsh6uwj9goFEcpWcM";
constexpr string_view good_by_other_text =
    "MIICCwoBAKCCAgQwggIABgkrBgEFBQcwAQEEggHxMIIB7TCBsKERMA8xDTALBgNVBAMMBHJlc3AYDzIwMjYxMjMxMTEyNjM4WjBlMGMwOzAJBg"
    "UrDgMCGgUABBRxHTl2ccn6zyJCCVkll5oGmORrEQQUYnIUhAVbssKGL41IOFSI98yK3YMCAhAAgAAYDzIwMjYxMjMxMTEyNjM4WqARGA8yMTI2"
    "MTIwNzExMjYzOFqhIzAhMB8GCSsGAQUFBzABAgQSBBCiDSPetyGVQchBsiavz/icMAUGAytlcANBAJRXTFYP6qBjvfaCEUHtM+gzbTS0F97c7+"
    "ILt1fih5HzrKPirprlTjtWaaSOheNvljDnkbCWvc7s+4IQu6Fe0wygge0wgeowgecwgZqgAwIBAgICEAIwBQYDK2VwMA0xCzAJBgNVBAMMAkNB"
    "MCAXDTI2MTIzMTExMjYzOFoYDzIxMjYxMjA3MTEyNjM4WjAPMQ0wCwYDVQQDDARyZXNwMCowBQYDK2VwAyEAkl1CR782YqndeCMJ0oPzfYo5yN"
    "PQnJ/4Frmd9Y+GFayjGjAYMBYGA1UdJQEB/wQMMAoGCCsGAQUFBwMJMAUGAytlcANBAGjsjmIRZ0PoLm8GEU5PYL9mpklflianzhL7V0JKa45L"
    "oFtqH0PI5R+VMiFaUeiEMbnDgWCDdFMTu54vDebM9Qg=";
constexpr string_view bad_by_ca_text =
    "MIICFgoBAKCCAg8wggILBgkrBgEFBQcwAQEEggH8MIIB+DCBn6EPMA0xCzAJBgNVBAMMAkNBGA8yMDI2MTIzMTExMjYzOFowezB5MDswCQYFKw"
    "4DAhoFAAQUcR05dnHJ+s8iQglZJZeaBpjkaxEEFGJyFIQFW7LChi+NSDhUiPfMit2DAgIQAaEWGA8yMDI2MTIzMTExMjYzOFqgAwoBARgPMjAy"
    "NjEyMzExMTI2MzhaoBEYDzIxMjYxMjA3MTEyNjM4WjAFBgMrZXADQQCfsXqke1doAvq7ntpzBtKLUhveavOpAeItLyD+ut7VsDoZAGGmIOwncl"
    "G/sg87xVKuBIRYhGCl2H3JuyemOhoHoIIBCDCCAQQwggEAMIGzoAMCAQICFE32rCnSj82P456+7nDbbulnHke9MAUGAytlcDANMQswCQYDVQQD"
    "DAJDQTAgFw0yNjEyMzExMTI2MzhaGA8yMTI2MTIwNzExMjYzOFowDTELMAkGA1UEAwwCQ0EwKjAFBgMrZXADIQCd2V5wJWC84bNR7QWXhNfxA1"
    "1x6ItpRIfkF+tOPu4jrKMjMCEwDwYDVR0TAQH/BAUwAwEB/zAOBgNVHQ8BAf8EBAMCAQYwBQYDK2VwA0EAkBaERgnSlNZYglAFAQanbr22G24j"
    "xVnpDfl8Yh8IFoBSIdYWA116BviIkw5jLxzvZQgT3bIersI/YKBRHKVnDA==";
constexpr string_view bad_by_other_text =
    "MIICIQoBAKCCAhowggIWBgkrBgEFBQcwAQEEggIHMIICAzCBxqERMA8xDTALBgNVBAMMBHJlc3AYDzIwMjYxMjMxMTEyNjM4WjB7MHkwOzAJBg"
    "UrDgMCGgUABBRxHTl2ccn6zyJCCVkll5oGmORrEQQUYnIUhAVbssKGL41IOFSI98yK3YMCAhABoRYYDzIwMjYxMjMxMTEyNjM4WqADCgEBGA8y"
    "MDI2MTIzMTExMjYzOFqgERgPMjEyNjEyMDcxMTI2MzhaoSMwITAfBgkrBgEFBQcwAQIEEgQQzrW8TlfBae4n2w2T/eieRzAFBgMrZXADQQCxUl"
    "YRvK1PKqCVl4Hb1qxIGW9xMuCytINQU1JZbBw2pr7NcAIRDMbbxjqKPZyNyQ/4GjMAWNUJ0OHqAOmvUiEFoIHtMIHqMIHnMIGaoAMCAQICAhAC"
    "MAUGAytlcDANMQswCQYDVQQDDAJDQTAgFw0yNjEyMzExMTI2MzhaGA8yMTI2MTIwNzExMjYzOFowDzENMAsGA1UEAwwEcmVzcDAqMAUGAytlcA"
    "MhAJJdQke/NmKp3XgjCdKD832KOcjT0Jyf+Ba5nfWPhhWsoxowGDAWBgNVHSUBAf8EDDAKBggrBgEFBQcDCTAFBgMrZXADQQBo7I5iEWdD6C5v"
    "BhFOT2C/ZqZJX5Ymp84S+1dCSmuOS6Bbah9DyOUflTIhWlHohDG5w4Fgg3RTE7ueLw3mzPUI";

span<const std::byte> view(const blob &b RELOCO_LIFETIMEBOUND) { return span<const std::byte>(b); }
span<std::byte> all(blob &b RELOCO_LIFETIMEBOUND) { return span<std::byte>(b); }
blob decode(string_view text) {
  blob out(text.size());
  const auto n = reloco::base64_decode(text, all(out));
  EXPECT_TRUE(n);
  out.resize(n.value_or(0));
  return out;
}
civil_time year(int y) { return civil_time::from_parts(y, 6, 1, 0, 0, 0).value(); }
constexpr bool can_verify = reloco::detail::pk_engine<reloco::detail::pk_kind::ed25519>::verifies;

class X509Revocation : public ::testing::Test {
protected:
  blob ca_ = decode(ca_text);
  blob good_ = decode(good_leaf_text);
  blob bad_ = decode(bad_leaf_text);
  blob list_ = decode(list_text);
  x509_certificate ca = x509_certificate::parse(view(ca_)).value();
  x509_certificate good = x509_certificate::parse(view(good_)).value();
  x509_certificate bad = x509_certificate::parse(view(bad_)).value();
};

TEST_F(X509Revocation, ReadsALIst) {
  const auto list = x509_revocation_list::parse(view(list_));
  ASSERT_TRUE(list);
  EXPECT_TRUE(list->issuer().common_name() == string_view("CA"));
  EXPECT_EQ(list->this_update().year(), 2026);
  ASSERT_TRUE(list->next_update());
  EXPECT_EQ(list->next_update()->year(), 2036);
  EXPECT_FALSE(list->has_unknown_critical());
  const auto entry = list->find(bad.serial());
  ASSERT_TRUE(entry && entry->has_value());
  EXPECT_EQ((*entry)->reason, x509_revocation_reason::key_compromise);
  EXPECT_EQ((*entry)->when.year(), 2026);
  const auto none = list->find(good.serial());
  EXPECT_TRUE(none && !none->has_value());
  for (std::size_t n = 0; n < list_.size(); ++n) {
    EXPECT_FALSE(x509_revocation_list::parse(view(list_).first(n))) << n;
  }
  EXPECT_FALSE(x509_revocation_list::parse(view(ca_)));
}

TEST_F(X509Revocation, ChecksAList) {
  const auto list = x509_revocation_list::parse(view(list_));
  ASSERT_TRUE(list);
  if constexpr (can_verify) {
    const auto g = x509_check_revoked(good, *list, ca, year(2030));
    ASSERT_TRUE(g);
    EXPECT_EQ(g->what, x509_revocation::good);
    const auto b = x509_check_revoked(bad, *list, ca, year(2030));
    ASSERT_TRUE(b);
    EXPECT_EQ(b->what, x509_revocation::revoked);
    EXPECT_EQ(b->revoked.reason, x509_revocation_reason::key_compromise);
    EXPECT_EQ(x509_check_revoked(good, *list, ca, year(2037)).error(), error::timed_out);
    EXPECT_EQ(x509_check_revoked(good, *list, ca, year(2026)).error(), error::timed_out);
    blob other = list_;
    other.at(other.size() - 100) ^= std::byte{1};
    const auto changed = x509_revocation_list::parse(view(other));
    EXPECT_FALSE(changed && x509_check_revoked(good, *changed, ca, year(2030)));
  }
  EXPECT_EQ(x509_check_revoked(good, *list, good, year(2030)).error(), error::security_violation);
  reloco::rsa_verifier rsa;
  EXPECT_EQ(x509_check_revoked(good, *list, good, year(2030), rsa).error(), error::security_violation);
}

TEST_F(X509Revocation, Addresses) {
  EXPECT_TRUE(reloco::x509_revocation_list_url(good) == string_view("http://crl.example.com/a.crl"));
  EXPECT_TRUE(reloco::ocsp_url(good) == string_view("http://ocsp.example.com/"));
  EXPECT_FALSE(reloco::x509_revocation_list_url(ca).has_value());
  EXPECT_FALSE(reloco::ocsp_url(ca).has_value());
}

TEST_F(X509Revocation, AsksLikeOpenSsl) {
  blob room(256);
  const auto r = reloco::ocsp_make_request(good, ca, {}, all(room));
  ASSERT_TRUE(r);
  EXPECT_TRUE(r->equals(view(decode(request_text))));
  const blob nonce(16, std::byte{5});
  const auto with = reloco::ocsp_make_request(good, ca, view(nonce), all(room));
  ASSERT_TRUE(with);
  EXPECT_EQ(with->size(), 106U); // as that of OpenSSL
  EXPECT_EQ(reloco::ocsp_make_request(good, ca, view(blob(33)), all(room)).error(), error::invalid_argument);
  EXPECT_EQ(reloco::ocsp_make_request(good, ca, {}, all(room).first(68)).error(), error::capacity_exceeded);
}

TEST_F(X509Revocation, Answers) {
  for (const bool by_ca : {true, false}) {
    const blob yes = decode(by_ca ? good_by_ca_text : good_by_other_text);
    const blob no = decode(by_ca ? bad_by_ca_text : bad_by_other_text);
    const auto g = ocsp_response::parse(view(yes));
    const auto b = ocsp_response::parse(view(no));
    ASSERT_TRUE(g && b);
    EXPECT_EQ(g->nonce().size(), by_ca ? 0U : 16U);
    ASSERT_TRUE(g->signer_name());
    EXPECT_TRUE(g->signer_name()->common_name() == string_view(by_ca ? "CA" : "resp"));
    for (std::size_t n = 0; n < yes.size(); ++n) {
      EXPECT_FALSE(ocsp_response::parse(view(yes).first(n))) << n;
    }
    if constexpr (can_verify) {
      const auto state = reloco::ocsp_check(*g, good, ca, year(2030));
      ASSERT_TRUE(state) << by_ca;
      EXPECT_EQ(state->what, x509_revocation::good);
      const auto revoked = reloco::ocsp_check(*b, bad, ca, year(2030), b->nonce());
      ASSERT_TRUE(revoked);
      EXPECT_EQ(revoked->what, x509_revocation::revoked);
      EXPECT_EQ(revoked->revoked.reason, x509_revocation_reason::key_compromise);
      EXPECT_EQ(reloco::ocsp_check(*g, bad, ca, year(2030)).error(), error::not_found);
      EXPECT_EQ(reloco::ocsp_check(*g, good, ca, year(2025)).error(),
                by_ca ? error::timed_out : error::security_violation); // the certificate of the signer is as new
      const blob other_nonce(16);
      EXPECT_EQ(reloco::ocsp_check(*g, good, ca, year(2030), view(other_nonce)).has_value(), by_ca);
      std::size_t taken = 0;
      const std::size_t looked_at =
          yes.size() - (by_ca ? ca_.size() : 0U);       // that of the authority is there for nothing
      for (std::size_t i = 0; i < looked_at; i += 13) { // no byte of what is signed can be another
        blob x = yes;
        x.at(i) ^= std::byte{1};
        const auto changed = ocsp_response::parse(view(x));
        taken += changed && reloco::ocsp_check(*changed, good, ca, year(2030)) ? 1U : 0U;
      }
      EXPECT_EQ(taken, 0U);
    }
    EXPECT_FALSE(reloco::ocsp_check(*g, good, good, year(2030)));
  }
}

TEST_F(X509Revocation, ServersThatDoNotAnswer) {
  const auto status = [](unsigned n) {
    const blob b{std::byte{0x30}, std::byte{3}, std::byte{0x0A}, std::byte{1}, static_cast<std::byte>(n)};
    return ocsp_response::parse(view(b)).error();
  };
  EXPECT_EQ(status(0), error::bad_message);
  EXPECT_EQ(status(1), error::invalid_argument);
  EXPECT_EQ(status(2), error::try_again);
  EXPECT_EQ(status(3), error::try_again);
  EXPECT_EQ(status(4), error::bad_message);
  EXPECT_EQ(status(6), error::permission_denied);
}

} // namespace
#endif
