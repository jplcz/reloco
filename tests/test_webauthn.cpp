// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <reloco/base64.hpp>
#include <reloco/digest.hpp>

#include <gtest/gtest.h>

#if !defined(RELOCO_CRYPTO_COMMONCRYPTO) // which has no signatures
#include <reloco/array.hpp>
#include <reloco/rsa.hpp>
#include <reloco/webauthn.hpp>

#include <vector>

namespace {

using reloco::array;
using reloco::error;
using reloco::span;
using reloco::string_view;
using reloco::detail::pk_kind;
using blob = std::vector<std::byte>;

// Made with Python's cryptography and cbor2, for the challenge 0, 1, .. 31.
constexpr string_view create_json =
    "eyJ0eXBlIjoid2ViYXV0aG4uY3JlYXRlIiwiY2hhbGxlbmdlIjoiQUFFQ0F3UUZCZ2NJQ1FvTERBME9EeEFSRWhNVUZSWVhHQmthR3h3ZEhoOC"
    "IsIm9yaWdpbiI6Imh0dHBzOi8vZXhhbXBsZS5jb20iLCJjcm9zc09yaWdpbiI6ZmFsc2V9";
constexpr string_view get_json =
    "eyJ0eXBlIjoid2ViYXV0aG4uZ2V0IiwiY2hhbGxlbmdlIjoiQUFFQ0F3UUZCZ2NJQ1FvTERBME9EeEFSRWhNVUZSWVhHQmthR3h3ZEhoOCIsIm"
    "9yaWdpbiI6Imh0dHBzOi8vZXhhbXBsZS5jb20iLCJjcm9zc09yaWdpbiI6ZmFsc2V9";
constexpr string_view es256_attestation =
    "o2NmbXRkbm9uZWdhdHRTdG10oGhhdXRoRGF0YViYo3mm9u6vuaVeN4wRgDTidR5oL6ufLTCrE9ISVYbOGUdFAAAAAQAAAAAAAAAAAAAAAAAAAA"
    "AAFGNyZWRlbnRpYWwtb2YtZXMyNTYupQECAyYgASFYIM5Db+9ggpewCWexlEUYwCfomZ5pn2l9hcy302Oi/ehxIlggQpiLlUxjcwPkjrpgZMmL"
    "Kkphx6AY8yPPv7LUjMDl5mo=";
constexpr string_view login_data = "o3mm9u6vuaVeN4wRgDTidR5oL6ufLTCrE9ISVYbOGUcdAAAABw==";
constexpr string_view es256_signature =
    "MEUCIGmLZnhnei2+wlFN4L78Z4tsiCwUO4edoecMHqtDlD26AiEA3TV2nUBQLtZFMLY6tI9754bDgBepExG02AS7vTDzPJo=";
constexpr string_view es384_attestation =
    "o2NmbXRkbm9uZWdhdHRTdG10oGhhdXRoRGF0YVi5o3mm9u6vuaVeN4wRgDTidR5oL6ufLTCrE9ISVYbOGUdFAAAAAQAAAAAAAAAAAAAAAAAAAA"
    "AAFGNyZWRlbnRpYWwtb2YtZXMzODQupQECAzgiIAIhWDA3NQ00utMpWlEZaLp5+XSm2ujyiihieeCxra90UM/tCgsIZ3/SM8Djjh5keSpblloi"
    "WDBFxt2DSTZlrjKartllpYDfGzSj6VPLa/F7Gfgbfd7wxZy/1Mse+KPt4o2OZimaMhc=";
constexpr string_view es384_signature =
    "MGUCMExenQrN3ijE3ogzwkaQ5EL5ZcWoLgMENBjotH1Clrb/ZCdekkzowACnP9PbG3oa1QIxAIiODUU+fIu4pZZk4XAvVU9jSshc+2dpLnSHMK"
    "vu03QNv7gink+nvrQBKWG+y/h/zQ==";
constexpr string_view eddsa_attestation =
    "o2NmbXRkbm9uZWdhdHRTdG10oGhhdXRoRGF0YVh1o3mm9u6vuaVeN4wRgDTidR5oL6ufLTCrE9ISVYbOGUdFAAAAAQAAAAAAAAAAAAAAAAAAAA"
    "AAFGNyZWRlbnRpYWwtb2YtZWRkc2EupAEBAycgBiFYID7jjr9RERX3v2c+y9KccL0qNnQrFY4VEHXIeSl3LPT7";
constexpr string_view eddsa_signature =
    "RQ1vgNdTw+M+avCdSRcluVT6gJb4QXkbtg1JdTkUfFAclCBvazvkX79pcN/0iilbbtIUiD+ATXlGQCAhsLyQCw==";
constexpr string_view rs256_attestation =
    "o2NmbXRkbm9uZWdhdHRTdG10oGhhdXRoRGF0YVkBW6N5pvbur7mlXjeMEYA04nUeaC+rny0wqxPSElWGzhlHRQAAAAEAAAAAAAAAAAAAAAAAAA"
    "AAABRjcmVkZW50aWFsLW9mLXJzMjU2LqQBAwM5AQAgWQEAo1kWd4P4WEUaCFzDtnfxPwP+8XNYswCmso3CYtrf+3aJg7+4+L7JWp0js2/azwWB"
    "ZpoMn2MddC87+jwOPssQPGrQIEsAVvou/oMQKAg1soaa7nTmytRPVOpumR1oxHPfgNwGwl+zf6EANyCwB8igEF0PjSxYG256oIm4XZ+NJVCTmG"
    "fSoNDKV48hEcGAeAY8jS4Pjejd9zBDCoRi1psUXHwRi30GeKYRBMFfu2xi8u1mqIJqxtGU57mEc8EF1J8r8OUFuMkA4OEGdSUnpSqo8m8ZK9lE"
    "NnhQ6QcyxtA7NQzXmubg5KyNDB9rWtueooNoGEmQAKURS148zqPN7VzgaSFDAQAB";
constexpr string_view rs256_signature =
    "k1eDEOFyVgXestzIE94Yuliao3EZMZzdpifilvLW3ie3NYyz0QrjOrM0x/F0UUdYln/A2KQaZ8UHQOoFjcC3/ZovqeJpGCLgyl4eGUNjHVcyWa"
    "rlyhUcPAug5xzPuJdBQ8Asq03cPU1CBIN+sl3XQ4nfn9PoxoiAfOe2i5zXHhccoyR16J4o8jGRNjuJ0nGCG8NqbAa1R809F9kMcJk1jcCwAvf7"
    "3YNSFP2j0WNznXSaYoScqVQiUPfszVMnA/yGBJ0eXpy2OfIivxCGbwKQHqfJF8zjbIlkZx9y6h8SeZjAC7HY7hpL9DPobT3ruTpUGevGq1GKB3"
    "b0COMjssM+WQ==";

span<const std::byte> view(const blob &b RELOCO_LIFETIMEBOUND) { return span<const std::byte>(b); }
blob decode(string_view text) {
  blob out(text.size());
  const auto n = reloco::base64_decode(text, span<std::byte>(out));
  EXPECT_TRUE(n);
  out.resize(n.value_or(0));
  return out;
}

class WebAuthn : public ::testing::Test {
protected:
  WebAuthn() {
    for (std::size_t i = 0; i < challenge.size(); ++i) {
      challenge.at(i) = static_cast<std::byte>(i);
    }
  }
  [[nodiscard]] reloco::webauthn_expected mine() const RELOCO_LIFETIMEBOUND {
    reloco::webauthn_expected out;
    out.challenge = view(challenge);
    out.origins = origins;
    out.rp_id = "example.com";
    return out;
  }
  blob challenge = blob(32);
  array<string_view, 2> origins{"https://www.example.com", "https://example.com"};
  blob create = decode(create_json);
  blob get = decode(get_json);
  blob data = decode(login_data);
};

TEST_F(WebAuthn, Registers) {
  const blob object = decode(es256_attestation);
  const auto c = reloco::webauthn_register(view(create), view(object), mine());
  ASSERT_TRUE(c);
  EXPECT_TRUE(string_view::from_bytes(c->id) == "credential-of-es256.");
  EXPECT_EQ(c->counter, 1U);
  EXPECT_TRUE(c->format == "none");
  EXPECT_TRUE(c->statement.empty());
  EXPECT_EQ(c->model.size(), 16U);
  EXPECT_TRUE(c->flags.present && c->flags.verified && !c->flags.can_sync);
  const auto key = reloco::cose_key::parse(c->public_key);
  EXPECT_TRUE(key && key->p256());
  for (std::size_t n = 0; n < object.size(); ++n) {
    EXPECT_FALSE(reloco::webauthn_register(view(create), view(object).first(n), mine())) << n;
  }
  for (std::size_t n = 0; n < create.size(); ++n) {
    EXPECT_FALSE(reloco::webauthn_register(view(create).first(n), view(object), mine())) << n;
  }
}

TEST_F(WebAuthn, RefusesWhatIsForSomethingElse) {
  const blob object = decode(eddsa_attestation);
  const auto why = [&](const reloco::webauthn_expected &m) {
    return reloco::webauthn_register(view(create), view(object), m).error();
  };
  reloco::webauthn_expected m = mine();
  m.challenge = view(challenge).first(31);
  EXPECT_EQ(why(m), error::security_violation);
  m.challenge = {};
  EXPECT_EQ(why(m), error::security_violation);
  m = mine();
  const array<string_view, 1> www{"https://www.example.com"};
  m.origins = www.as_span();
  EXPECT_EQ(why(m), error::security_violation);
  m.origins = {};
  EXPECT_EQ(why(m), error::security_violation);
  m = mine();
  m.rp_id = "example.org";
  EXPECT_EQ(why(m), error::security_violation);
  // A login is no registration, and the other way.
  EXPECT_EQ(reloco::webauthn_register(view(get), view(object), mine()).error(), error::security_violation);
  EXPECT_EQ(reloco::webauthn_check(view(create), view(data), {}, {}, mine()).error(), error::security_violation);
}

/** Registers a credential and logs in with it. */
template <pk_kind Kind>
void log_in(string_view attestation, string_view signature, const blob &create, const blob &get, const blob &data,
            const reloco::webauthn_expected &mine) {
  if constexpr (reloco::detail::pk_engine<Kind>::verifies) {
    const blob object = decode(attestation);
    const blob s = decode(signature);
    const auto c = reloco::webauthn_register(view(create), view(object), mine);
    ASSERT_TRUE(c);
    const auto in = reloco::webauthn_check(view(get), view(data), view(s), c->public_key, mine);
    ASSERT_TRUE(in);
    EXPECT_EQ(in->counter, 7U);
    EXPECT_TRUE(in->flags.synced);
    blob other = data;
    other.at(36) ^= std::byte{1}; // the counter
    EXPECT_EQ(reloco::webauthn_check(view(get), view(other), view(s), c->public_key, mine).error(),
              error::security_violation);
    EXPECT_FALSE(reloco::webauthn_check(view(get), view(data), view(s).first(s.size() - 1U), c->public_key, mine));
  }
}
TEST_F(WebAuthn, LogsIn) {
  log_in<pk_kind::ecdsa_p256>(es256_attestation, es256_signature, create, get, data, mine());
  log_in<pk_kind::ecdsa_p384>(es384_attestation, es384_signature, create, get, data, mine());
  log_in<pk_kind::ed25519>(eddsa_attestation, eddsa_signature, create, get, data, mine());
}
TEST_F(WebAuthn, LogsInWithRsa) {
  const blob object = decode(rs256_attestation);
  const blob s = decode(rs256_signature);
  const auto c = reloco::webauthn_register(view(create), view(object), mine());
  ASSERT_TRUE(c);
  reloco::rsa_verifier rsa;
  EXPECT_TRUE(reloco::webauthn_check(view(get), view(data), view(s), c->public_key, mine(), rsa));
  EXPECT_EQ(reloco::webauthn_check(view(get), view(data), view(s), c->public_key, mine()).error(),
            error::unsupported_operation);
}

TEST_F(WebAuthn, TheUserHasToBeVerifiedIfAskedFor) {
  blob touched = data;
  touched.at(32) = std::byte{1};
  EXPECT_EQ(reloco::webauthn_check(view(get), view(touched), {}, {}, mine()).error(), error::security_violation);
  reloco::webauthn_expected m = mine();
  m.user_verified = false;
  EXPECT_EQ(reloco::webauthn_check(view(get), view(touched), {}, {}, m).error(), error::bad_message); // the key
}

TEST(WebAuthnCounter, Copies) {
  EXPECT_FALSE(reloco::webauthn_is_copy(0, 0));
  EXPECT_FALSE(reloco::webauthn_is_copy(0, 1));
  EXPECT_FALSE(reloco::webauthn_is_copy(5, 6));
  EXPECT_TRUE(reloco::webauthn_is_copy(5, 5));
  EXPECT_TRUE(reloco::webauthn_is_copy(5, 0));
}

} // namespace
#endif
