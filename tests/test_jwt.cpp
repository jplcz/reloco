// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// jwt.hpp and jwk.hpp, with the crypto library that RELOCO_CRYPTO_* names, if any.

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/jwk.hpp>
#include <reloco/jwt.hpp>
#if !defined(RELOCO_CRYPTO_COMMONCRYPTO)
#include <reloco/rsa.hpp>
#endif

#include <cstddef>
#include <string>
#include <vector>

namespace {

using reloco::civil_time;
using reloco::error;
using reloco::jwk_kind;
using reloco::jwt;
using reloco::jwt_algorithm;
using reloco::jwt_claims;
using reloco::jwt_secret;
using reloco::span;
using reloco::string_view;
#if !defined(RELOCO_CRYPTO_COMMONCRYPTO)
using reloco::detail::pk_kind;
#endif

// Made with the "cryptography" package of Python; `rfc8037` is the example in A.4 there.
constexpr string_view payload =
    R"({"iss":"https:\/\/id.example.org","sub":"ann","aud":["web","https:\/\/api.example.org"],"exp":1700000600.75,"nbf":1700000000,"iat":1700000000,"jti":"7","role":{"admin":[true,null]}})";
constexpr string_view token_hs256 =
    R"(eyJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCIsImtpZCI6ImgifQ.eyJpc3MiOiJodHRwczpcL1wvaWQuZXhhbXBsZS5vcmciLCJzdWIiO)"
    R"(iJhbm4iLCJhdWQiOlsid2ViIiwiaHR0cHM6XC9cL2FwaS5leGFtcGxlLm9yZyJdLCJleHAiOjE3MDAwMDA2MDAuNzUsIm5iZiI6MTcwM)"
    R"(DAwMDAwMCwiaWF0IjoxNzAwMDAwMDAwLCJqdGkiOiI3Iiwicm9sZSI6eyJhZG1pbiI6W3RydWUsbnVsbF19fQ.8KXM5xlDyQz211K_bt)"
    R"(KRuvxZQ5R8GGGCt-OLrezjX2M)";
constexpr string_view token_hs384 =
    R"(eyJhbGciOiJIUzM4NCIsInR5cCI6IkpXVCIsImtpZCI6ImgifQ.eyJpc3MiOiJodHRwczpcL1wvaWQuZXhhbXBsZS5vcmciLCJzdWIiO)"
    R"(iJhbm4iLCJhdWQiOlsid2ViIiwiaHR0cHM6XC9cL2FwaS5leGFtcGxlLm9yZyJdLCJleHAiOjE3MDAwMDA2MDAuNzUsIm5iZiI6MTcwM)"
    R"(DAwMDAwMCwiaWF0IjoxNzAwMDAwMDAwLCJqdGkiOiI3Iiwicm9sZSI6eyJhZG1pbiI6W3RydWUsbnVsbF19fQ.BScjdBrBLI1qP73F9M)"
    R"(9V0GP43YSR_CJ96StkaN6VuKBxaOrIHFXlsrZrZgWTa5vf)";
constexpr string_view token_hs512 =
    R"(eyJhbGciOiJIUzUxMiIsInR5cCI6IkpXVCIsImtpZCI6ImgifQ.eyJpc3MiOiJodHRwczpcL1wvaWQuZXhhbXBsZS5vcmciLCJzdWIiO)"
    R"(iJhbm4iLCJhdWQiOlsid2ViIiwiaHR0cHM6XC9cL2FwaS5leGFtcGxlLm9yZyJdLCJleHAiOjE3MDAwMDA2MDAuNzUsIm5iZiI6MTcwM)"
    R"(DAwMDAwMCwiaWF0IjoxNzAwMDAwMDAwLCJqdGkiOiI3Iiwicm9sZSI6eyJhZG1pbiI6W3RydWUsbnVsbF19fQ.FPeNHTXL-DbEAcjDiP)"
    R"(5tf4GtpdG2DQWEMB5EKl0xlRRYPw5buMKZYUNUqbDKGmoamNL6dfvp9sT_6SeKGgRxUA)";
#if !defined(RELOCO_CRYPTO_COMMONCRYPTO)
constexpr string_view token_es256 =
    R"(eyJhbGciOiJFUzI1NiIsInR5cCI6IkpXVCIsImtpZCI6InAyIn0.eyJpc3MiOiJodHRwczpcL1wvaWQuZXhhbXBsZS5vcmciLCJzdWIi)"
    R"(OiJhbm4iLCJhdWQiOlsid2ViIiwiaHR0cHM6XC9cL2FwaS5leGFtcGxlLm9yZyJdLCJleHAiOjE3MDAwMDA2MDAuNzUsIm5iZiI6MTcw)"
    R"(MDAwMDAwMCwiaWF0IjoxNzAwMDAwMDAwLCJqdGkiOiI3Iiwicm9sZSI6eyJhZG1pbiI6W3RydWUsbnVsbF19fQ.eFWNxFw2ytRnb4_Oh)"
    R"(U3bRFZFL1NRmYMgXARo-ZoKV39uX57BIL68gTGPZHXExlXz-UgKm4li3nfO7AK_UElT6A)";
constexpr string_view token_es384 =
    R"(eyJhbGciOiJFUzM4NCIsInR5cCI6IkpXVCIsImtpZCI6InAzIn0.eyJpc3MiOiJodHRwczpcL1wvaWQuZXhhbXBsZS5vcmciLCJzdWIi)"
    R"(OiJhbm4iLCJhdWQiOlsid2ViIiwiaHR0cHM6XC9cL2FwaS5leGFtcGxlLm9yZyJdLCJleHAiOjE3MDAwMDA2MDAuNzUsIm5iZiI6MTcw)"
    R"(MDAwMDAwMCwiaWF0IjoxNzAwMDAwMDAwLCJqdGkiOiI3Iiwicm9sZSI6eyJhZG1pbiI6W3RydWUsbnVsbF19fQ.2cwEBVA9kFLdBP8w_)"
    R"(dAMOMMkl6EoK4Sy8Md7iVD48ccf13C5kJUXKtYWUO9v0_L6c8bbTUJ72RZYWIOGRulvnHpkbT-apCiatvyGyHFmSYA9uVD8AmNDgi9-J)"
    R"(-v5RI3A)";
constexpr string_view token_eddsa =
    R"(eyJhbGciOiJFZERTQSIsInR5cCI6IkpXVCIsImtpZCI6ImUifQ.eyJpc3MiOiJodHRwczpcL1wvaWQuZXhhbXBsZS5vcmciLCJzdWIiO)"
    R"(iJhbm4iLCJhdWQiOlsid2ViIiwiaHR0cHM6XC9cL2FwaS5leGFtcGxlLm9yZyJdLCJleHAiOjE3MDAwMDA2MDAuNzUsIm5iZiI6MTcwM)"
    R"(DAwMDAwMCwiaWF0IjoxNzAwMDAwMDAwLCJqdGkiOiI3Iiwicm9sZSI6eyJhZG1pbiI6W3RydWUsbnVsbF19fQ.aaKXkAChwPQBJEfQK0)"
    R"(SyD_m8gCQbUEIdYL0cEQcQyd3oB-RlYY0gA7FqIYohTgTkPTIJciSoo7Clc1p3UZgMAw)";
constexpr string_view token_rs256 =
    R"(eyJhbGciOiJSUzI1NiIsInR5cCI6IkpXVCIsImtpZCI6InIifQ.eyJpc3MiOiJodHRwczpcL1wvaWQuZXhhbXBsZS5vcmciLCJzdWIiO)"
    R"(iJhbm4iLCJhdWQiOlsid2ViIiwiaHR0cHM6XC9cL2FwaS5leGFtcGxlLm9yZyJdLCJleHAiOjE3MDAwMDA2MDAuNzUsIm5iZiI6MTcwM)"
    R"(DAwMDAwMCwiaWF0IjoxNzAwMDAwMDAwLCJqdGkiOiI3Iiwicm9sZSI6eyJhZG1pbiI6W3RydWUsbnVsbF19fQ.hpK76sbgkVOAy3O-Ec)"
    R"(wx2vqESkAd4CxYtm9jYVKLZAv6JA9bUiK5vkKiik5y32zIA7l8G1FZ1Zma07A_WuzYEBEyh5QQNSEYSou2v8tNA7n1U-ysG02GQluZP8)"
    R"(WviXkBasVOGH9WtsqlQUgARFaEtZhaQ6zdm65X_gHRBYFzo9NdHMaVtAs6XBpL81U5zLEve9FBUSry_YiJ4fXncxF47Wp0CxfHk3qz5b)"
    R"(p-K2LakACUQPiui_a3DMelcmkeDbXOf_HsUThGVSBrOCvvqUlDNne1ZUUfSJY0co2ZepCMCv9dx8P62JHpPUj4AP1vtP65xxX8aOupzO)"
    R"(XZpG8LRpXFxw)";
constexpr string_view token_rs384 =
    R"(eyJhbGciOiJSUzM4NCIsInR5cCI6IkpXVCIsImtpZCI6InIifQ.eyJpc3MiOiJodHRwczpcL1wvaWQuZXhhbXBsZS5vcmciLCJzdWIiO)"
    R"(iJhbm4iLCJhdWQiOlsid2ViIiwiaHR0cHM6XC9cL2FwaS5leGFtcGxlLm9yZyJdLCJleHAiOjE3MDAwMDA2MDAuNzUsIm5iZiI6MTcwM)"
    R"(DAwMDAwMCwiaWF0IjoxNzAwMDAwMDAwLCJqdGkiOiI3Iiwicm9sZSI6eyJhZG1pbiI6W3RydWUsbnVsbF19fQ.RM8Tt05bKpcKspvzSg)"
    R"(f-tykW6G-L-Jl1ELxjAMqwtvNCJAYiznDHt3wA7E8hBF_Q_ZnMQMq5M0hSGgV_MKaX-x1GzCFWSrm0M18MQgx35Oiralz_2JkPlqT2GN)"
    R"(bAvf_ugC3g5P-eHzhRrBDNSlOvB9t0d7AutDFGBM56aFq9ILNVi2-2oMJlVsy2ku1i5_1M7NPuLHAzrI0zYygP6M_Mi4pIJNnste0kUU)"
    R"(_EJdwJYuOhL8pf88Mq5DDM26wGXv1Ad41KCJW1H3Y7txqmvDXkaBcWPNBtrlkeGZnjjnjRyjjkAYf_yrl72MfmtLkEHb_azdWPRh0xr6)"
    R"(wX5qMvLsRtPA)";
constexpr string_view token_rs512 =
    R"(eyJhbGciOiJSUzUxMiIsInR5cCI6IkpXVCIsImtpZCI6InIifQ.eyJpc3MiOiJodHRwczpcL1wvaWQuZXhhbXBsZS5vcmciLCJzdWIiO)"
    R"(iJhbm4iLCJhdWQiOlsid2ViIiwiaHR0cHM6XC9cL2FwaS5leGFtcGxlLm9yZyJdLCJleHAiOjE3MDAwMDA2MDAuNzUsIm5iZiI6MTcwM)"
    R"(DAwMDAwMCwiaWF0IjoxNzAwMDAwMDAwLCJqdGkiOiI3Iiwicm9sZSI6eyJhZG1pbiI6W3RydWUsbnVsbF19fQ.dxHQ7Li5dP4lw52FLp)"
    R"(vfp4X7Oz-zmCCWLQu4of0zyOb_GIzZ_AdW0-_-HTJ9L-tk71KjQ1jrcYCn33dScGvbV8H-B-HXIQDCy94aZOdFjk9wmxornxt2BOaTw2)"
    R"(xeBSw1rCgtuhW3v0AKp0L2014-RBZNwXxE8OYK2eueBe9ehTEw86FL50rg9tHFj5pn8yGrMkQ2O0rAAJiAHZXb9ZMwoNgenPlEY2-bes)"
    R"(kcs8NgdU38HxcJZLjOxCai7CdpAXUB9EINhixigUeGG9VpT0GzvuFgCEQk70Wor7A08GdeERsicL6TTeVOjOxtf71LEIHoukXaB_-Dmn)"
    R"(UjAwrQrhQxAA)";
constexpr string_view token_ps256 =
    R"(eyJhbGciOiJQUzI1NiIsInR5cCI6IkpXVCIsImtpZCI6InIifQ.eyJpc3MiOiJodHRwczpcL1wvaWQuZXhhbXBsZS5vcmciLCJzdWIiO)"
    R"(iJhbm4iLCJhdWQiOlsid2ViIiwiaHR0cHM6XC9cL2FwaS5leGFtcGxlLm9yZyJdLCJleHAiOjE3MDAwMDA2MDAuNzUsIm5iZiI6MTcwM)"
    R"(DAwMDAwMCwiaWF0IjoxNzAwMDAwMDAwLCJqdGkiOiI3Iiwicm9sZSI6eyJhZG1pbiI6W3RydWUsbnVsbF19fQ.thUzei4L-6mHdLGeei)"
    R"(PzrKsaoHIYrcTSZ-4LkVgTIh58H3lwRAcWYL0cFxQ6glw6L0bx62qJotrpuSkMCu2LRPHSPYCq9RrwdcHo-_-l6EOeK-yiQakkPE1r7h)"
    R"(vZfJHMB3w6Vz21vpYEU0Pmb66-RRoZcDZlhSM_sOMjrYrXjsYnhnci-C5x0DfvngmlKs6zOc8ZOktOrAZWv3rCSPGq87ucX0l9X_Ve0J)"
    R"(TnWx9E8RMt0LpjRaqFn--mrlprhtaI3uReCCBYyCDbzUxFwgDY28y0ItYwCwis_Lsk3iaHizXKGMnLvTObWAZmT_x5OEf3ZPPkgOzfUj)"
    R"(Nd6foVh9-91A)";
constexpr string_view token_ps512 =
    R"(eyJhbGciOiJQUzUxMiIsInR5cCI6IkpXVCIsImtpZCI6InIifQ.eyJpc3MiOiJodHRwczpcL1wvaWQuZXhhbXBsZS5vcmciLCJzdWIiO)"
    R"(iJhbm4iLCJhdWQiOlsid2ViIiwiaHR0cHM6XC9cL2FwaS5leGFtcGxlLm9yZyJdLCJleHAiOjE3MDAwMDA2MDAuNzUsIm5iZiI6MTcwM)"
    R"(DAwMDAwMCwiaWF0IjoxNzAwMDAwMDAwLCJqdGkiOiI3Iiwicm9sZSI6eyJhZG1pbiI6W3RydWUsbnVsbF19fQ.AJf1uRJJLg9KgALCek)"
    R"(jqoISNSi4GWI0p6s-6c4iu59YWRpqnbbLPmpnALfL8GiubscO1w_VIwC12RVbKWPCLqUw9WxZH2U8Ict83DR9j4iSMFvHLtxDShv_sY1)"
    R"(jEuznC13j8thPLLhGFtVU-eSmAs0AmboRWxEZ0gyXCq6e2Tkbe8ntG42Ou7lT15VM5nT0z80LlRr8VbDEpdkoc6zIbuBz9ldd_aAjd-a)"
    R"(VNDLlD0DzKPJJM4cwYfFjrRhgRkrNW21rSbISs0K-cE-FUMO5KWWlb18EqefVzNl5x9pAzWhzN8SNwTx0MYXVAyXwEnNEYkPIPI-8Fk_)"
    R"(z9kAP8Me3wCw)";
#endif
constexpr string_view key_set =
    R"({"keys":[{"kty":"oct","k":"AAAA","kid":"h"},{"kty":"RSA","use":"enc","kid":"r","n":"AQAB","e":"AQAB"},{")"
    R"(kty":"EC","crv":"P-256","x":"YP7UuiVanTHJYet0xjVtaMBJuJI7Yfps5mliLmDyn7Y","y":"eQP-EAi4vJmkGunpVii8ZPLxs)"
    R"(gwtfp9Rd6PClNRGIpk","kid":"p2","use":"sig"},{"kty":"EC","crv":"P-384","x":"7DpOQVtOGaRWhhgCn0J_pdqai8Suk)"
    R"(uAuBqrlKGswDGTe-PDqkFWGYGSiVFFUgLwT","y":"gBXZty19VyROqO-awMYhiWcIpZNn-d-59UyoSz8cnbEoiyMcOuDU_nNE_SUzJk)"
    R"(cg","kid":"p3","use":"sig"},{"kty":"OKP","crv":"Ed25519","x":"11qYAYKxCrfVS_7TyWQHOg7hcvPapiMlrwIaaPcHUR)"
    R"(o","kid":"e","alg":"EdDSA"},{"kty":"RSA","kid":"r","alg":"RS256","n":"vd4zgKkcBgEThkxHFh-N9SKbXeC1PvupD0)"
    R"(RSHnNbYrfCNeJjKxoMX1Chnzz7hS8tijVKOQQheptVibC3VVNJ0DijUpUGBUPuF7MAg2SK89tomoCQ1c7kHmnqQeWCMZtD06AkbHzL7l)"
    R"(Mwpw-YhNmgUf3tAypq0gFxUEr6XgRwPdiHLpH7SA8DI9zCyZzPMIEl-YuTapMV9HihZQfCQ8r0lSb5tXhs_LutvthfGPeRzBvhnSZNzZ)"
    R"(LTTr99UBSvwzA31LlZs7WOA66ZMTi8CLCgS53E_sCXj-pLoSI-Mypx9o8Pd6yq8mw6OYDW4KNFv6KsLaYu72pQUtuwGK-8bj-1cw","e)"
    R"(":"AQAB","x5c":["AAAA",{"a":[]}]}]})";
#if !defined(RELOCO_CRYPTO_COMMONCRYPTO)
constexpr string_view token_rfc8037 =
    R"(eyJhbGciOiJFZERTQSJ9.RXhhbXBsZSBvZiBFZDI1NTE5IHNpZ25pbmc.hgyY0il_MGCjP0JzlnLWG1PPOt7-09PGcvMg3AIbQR6dWbh)"
    R"(ijcNR4ki4iylGjg5BhVsPt9g7sVvpAr_MuM0KAg)";
#endif

std::string str(string_view s) {
  std::string out;
  for (const char c : s) {
    out += c;
  }
  return out;
}
span<char> room(std::vector<char> &v RELOCO_LIFETIMEBOUND) { return {v.data(), v.size()}; }

const std::vector<std::byte> &secret_bytes() {
  static const std::vector<std::byte> all = [] {
    std::vector<std::byte> v(64);
    std::size_t i = 0;
    for (std::byte &b : v) {
      b = static_cast<std::byte>(i++);
    }
    return v;
  }();
  return all;
}
span<const std::byte> secret(std::size_t n) {
  return span<const std::byte>(secret_bytes().data(), secret_bytes().size()).first(n);
}
civil_time at(std::int64_t t) {
  const auto v = civil_time::from_unix(t);
  return v ? *v : civil_time();
}

/** Checks a token, and that no change of it goes through. */
template <typename Verify> void checks(string_view text, jwt_algorithm algorithm, Verify verify) {
  std::vector<char> memory(text.size());
  const auto token = jwt::parse(text, room(memory));
  ASSERT_TRUE(token);
  EXPECT_EQ(token->algorithm(), algorithm);
  EXPECT_EQ(str(token->type()), "JWT");
  const auto got = verify(*token);
  ASSERT_TRUE(got);
  EXPECT_EQ(str(*got), str(payload));
  const std::string good = str(text);
  const std::size_t step = text.size() > 600 ? 23 : 7;
  for (std::size_t i = 0; i < good.size(); i += step) {
    std::string bad = good;
    bad.at(i) = bad.at(i) == 'A' ? 'B' : 'A';
    std::vector<char> other(bad.size());
    const auto t = jwt::parse(string_view(bad), room(other));
    if (t) {
      const auto v = verify(*t);
      EXPECT_FALSE(v) << i;
    }
  }
}

TEST(Jwt, Secrets) {
  const auto with = [](std::size_t n, jwt_algorithm a) {
    return [n, a](const jwt &t) { return reloco::jwt_verify(t, jwt_secret(secret(n), a)); };
  };
  checks(token_hs256, jwt_algorithm::hs256, with(32, jwt_algorithm::hs256));
  checks(token_hs384, jwt_algorithm::hs384, with(48, jwt_algorithm::hs384));
  checks(token_hs512, jwt_algorithm::hs512, with(64, jwt_algorithm::hs512));
  std::vector<char> memory(token_hs256.size());
  const auto token = jwt::parse(token_hs256, room(memory));
  ASSERT_TRUE(token);
  EXPECT_EQ(str(token->key_id()), "h");
  EXPECT_EQ(with(31, jwt_algorithm::hs256)(*token).error(), error::invalid_argument);
  EXPECT_EQ(with(33, jwt_algorithm::hs256)(*token).error(), error::security_violation);
  EXPECT_EQ(with(64, jwt_algorithm::hs512)(*token).error(), error::security_violation);
  EXPECT_EQ(with(64, jwt_algorithm::es256)(*token).error(), error::invalid_argument);
}

#if !defined(RELOCO_CRYPTO_COMMONCRYPTO)
template <pk_kind Kind> void signatures(string_view text, jwt_algorithm algorithm, string_view id) {
  if constexpr (reloco::detail::pk_engine<Kind>::verifies) {
    std::vector<char> memory(97);
    const auto key = reloco::find_jwk(key_set, id, room(memory));
    ASSERT_TRUE(key);
    const auto point = key->template point<reloco::detail::pk_public_size(Kind)>();
    ASSERT_TRUE(point);
    reloco::detail::verifier<Kind> them(*point);
    checks(text, algorithm, [&them](const jwt &t) { return reloco::jwt_verify(t, them); });
    // With another algorithm, a key is not even tried.
    std::vector<char> more(token_hs256.size());
    const auto other = jwt::parse(token_hs256, room(more));
    ASSERT_TRUE(other);
    EXPECT_EQ(reloco::jwt_verify(*other, them).error(), error::security_violation);
  } else {
    GTEST_SKIP() << "the library does not have this";
  }
}
TEST(Jwt, Es256) { signatures<pk_kind::ecdsa_p256>(token_es256, jwt_algorithm::es256, "p2"); }
TEST(Jwt, Es384) { signatures<pk_kind::ecdsa_p384>(token_es384, jwt_algorithm::es384, "p3"); }
TEST(Jwt, EdDsa) { signatures<pk_kind::ed25519>(token_eddsa, jwt_algorithm::eddsa, "e"); }

template <pk_kind Kind> void signs() {
  if constexpr (reloco::detail::pk_engine<Kind>::signs) {
    reloco::detail::signer<Kind> me(secret(reloco::detail::pk_secret_size(Kind)));
    const auto key = me.public_key();
    ASSERT_TRUE(key);
    std::vector<char> out(700);
    reloco::jwt_options options;
    options.key_id = "k\"1";
    const auto made = reloco::jwt_sign(me, payload, room(out), options);
    ASSERT_TRUE(made);
    std::vector<char> memory(700);
    const auto token = jwt::parse(*made, room(memory));
    ASSERT_TRUE(token);
    EXPECT_EQ(str(token->key_id()), "k\"1");
    reloco::detail::verifier<Kind> them(*key);
    const auto got = reloco::jwt_verify(*token, them);
    ASSERT_TRUE(got);
    EXPECT_EQ(str(*got), str(payload));
  } else {
    GTEST_SKIP() << "the library cannot sign with this";
  }
}
TEST(Jwt, SignsEs256) { signs<pk_kind::ecdsa_p256>(); }
TEST(Jwt, SignsEs384) { signs<pk_kind::ecdsa_p384>(); }
TEST(Jwt, SignsEdDsa) { signs<pk_kind::ed25519>(); }
#endif

TEST(Jwt, SignsWithSecrets) {
  std::vector<char> out(token_hs512.size());
  reloco::jwt_options options;
  options.key_id = "h";
  const auto made = reloco::jwt_sign(jwt_secret(secret(64), jwt_algorithm::hs512), payload, room(out), options);
  ASSERT_TRUE(made);
  EXPECT_EQ(str(*made), str(token_hs512));
  EXPECT_EQ(reloco::jwt_sign(jwt_secret(secret(16)), payload, room(out)).error(), error::invalid_argument);
  for (std::size_t n = 0; n < token_hs512.size(); n += 5) {
    const auto small =
        reloco::jwt_sign(jwt_secret(secret(64), jwt_algorithm::hs512), payload, room(out).first(n), options);
    ASSERT_FALSE(small);
    EXPECT_EQ(small.error(), error::capacity_exceeded);
  }
}

#if !defined(RELOCO_CRYPTO_COMMONCRYPTO)
TEST(Jwt, Rsa) {
  std::vector<char> memory(259);
  const auto key = reloco::find_jwk(key_set, "r", room(memory));
  ASSERT_TRUE(key);
  EXPECT_EQ(key->kind, jwk_kind::rsa);
  EXPECT_EQ(key->algorithm, jwt_algorithm::rs256);
  reloco::rsa_verifier rsa;
  auto with = [&key, &rsa](jwt_algorithm a) {
    return [&key, &rsa, a](const jwt &t) { return reloco::jwt_verify(t, rsa, key->rsa, a); };
  };
  checks(token_rs256, jwt_algorithm::rs256, with(jwt_algorithm::rs256));
  checks(token_rs384, jwt_algorithm::rs384, with(jwt_algorithm::rs384));
  checks(token_rs512, jwt_algorithm::rs512, with(jwt_algorithm::rs512));
  checks(token_ps256, jwt_algorithm::ps256, with(jwt_algorithm::ps256));
  checks(token_ps512, jwt_algorithm::ps512, with(jwt_algorithm::ps512));
  std::vector<char> more(token_rs256.size());
  const auto token = jwt::parse(token_rs256, room(more));
  ASSERT_TRUE(token);
  EXPECT_EQ(with(jwt_algorithm::ps256)(*token).error(), error::security_violation);
  EXPECT_EQ(with(jwt_algorithm::hs256)(*token).error(), error::invalid_argument);
}
#endif

std::string encoded(string_view text) {
  std::vector<char> out(200);
  const auto n = reloco::base64_encode(text.as_bytes(), room(out), reloco::base64_variant::url_unpadded);
  EXPECT_TRUE(n);
  return str(string_view(span<const char>(room(out).first(n.value_or(0)))));
}
error refused(const std::string &text) {
  std::vector<char> memory(text.size());
  const auto t = jwt::parse(string_view(text), room(memory));
  error out{};
  if (!t) {
    out = t.error();
  }
  return out;
}

TEST(Jwt, Headers) {
  const std::string rest = "." + encoded("{}") + ".AAAA";
  EXPECT_EQ(refused(encoded(R"({"alg":"HS256"})") + rest), error{});
  EXPECT_EQ(refused(encoded(R"({"alg":"none"})") + "." + encoded("{}") + "."), error{});
  EXPECT_EQ(refused(encoded(R"({"typ":"JWT"})") + rest), error::bad_message);
  EXPECT_EQ(refused(encoded(R"({"alg":"HS256","alg":"none"})") + rest), error::bad_message);
  EXPECT_EQ(refused(encoded(R"({"alg":"HS256","\u0061lg":"none"})") + rest), error::bad_message);
  EXPECT_EQ(refused(encoded(R"({"alg":5})") + rest), error::bad_message);
  EXPECT_EQ(refused(encoded(R"({"alg":"HS256"}x)") + rest), error::bad_message);
  EXPECT_EQ(refused(encoded(R"(["alg"])") + rest), error::bad_message);
  EXPECT_EQ(refused(encoded(R"({"alg":"HS256","crit":["x"]})") + rest), error::unsupported_operation);
  EXPECT_EQ(refused(encoded(R"({"alg":"HS256"})") + "=" + rest), error::bad_message);
  EXPECT_EQ(refused(encoded(R"({"alg":"HS256"})") + rest + ".AA.AA"), error::unsupported_operation);
  EXPECT_EQ(refused(encoded(R"({"alg":"HS256"})") + ".e30"), error::bad_message);
  EXPECT_EQ(refused(""), error::bad_message);
  std::vector<char> memory(200);
  const std::string text = encoded(R"({"kid":"a\/b","x":[{"alg":"HS512"}],"alg":"none"})") + rest;
  const auto t = jwt::parse(string_view(text), room(memory));
  ASSERT_TRUE(t);
  EXPECT_EQ(str(t->key_id()), "a/b");
  EXPECT_EQ(t->algorithm(), jwt_algorithm::unknown);
  EXPECT_EQ(reloco::jwt_verify(*t, jwt_secret(secret(32))).error(), error::security_violation);
}

TEST(Jwt, Claims) {
  std::vector<char> memory(64);
  const auto c = jwt_claims::parse(payload, room(memory));
  ASSERT_TRUE(c);
  EXPECT_EQ(str(c->issuer), "https://id.example.org");
  EXPECT_EQ(str(c->subject), "ann");
  EXPECT_EQ(str(c->id), "7");
  EXPECT_EQ(c->expires, 1700000600);
  EXPECT_EQ(c->issued, 1700000000);
  EXPECT_TRUE(c->is_for("web") && c->is_for("https://api.example.org"));
  EXPECT_FALSE(c->is_for("https://api.example.or") || c->is_for("https://api.example.orgs") || c->is_for("") ||
               c->is_for("ann"));
  EXPECT_FALSE(c->is_valid_at(at(1699999990)));
  EXPECT_TRUE(c->is_valid_at(at(1699999990), 10));
  EXPECT_TRUE(c->is_valid_at(at(1700000599)));
  EXPECT_FALSE(c->is_valid_at(at(1700000600)));
  EXPECT_TRUE(c->is_valid_at(at(1700000600), 1));
  EXPECT_EQ(jwt_claims::parse(payload).error(), error::capacity_exceeded);
  for (const string_view text :
       {"", "[]", "1", "{", R"({"exp":"1"})", R"({"exp":1e9})", R"({"exp":99999999999999999999})", R"({"nbf":-1.5})",
        R"({"iss":1})", R"({"iss":"a","iss":"b"})", R"({"aud":["a",1]})", R"({"aud":{}})", R"({"aud":[["a"]]})",
        R"({} {})"}) {
    const auto bad = jwt_claims::parse(text);
    ASSERT_FALSE(bad) << str(text);
    EXPECT_EQ(bad.error(), error::bad_message) << str(text);
  }
  const auto none = jwt_claims::parse("{}");
  ASSERT_TRUE(none);
  EXPECT_TRUE(none->is_valid_at(at(0)));
  EXPECT_FALSE(none->is_for(""));
  const auto odd = jwt_claims::parse(R"({"aud":["\ud83d\ude00\n\u00e9x"]})");
  ASSERT_TRUE(odd);
  EXPECT_TRUE(odd->is_for("\xF0\x9F\x98\x80\n\xC3\xA9x"));
  EXPECT_FALSE(odd->is_for("\xF0\x9F\x98\x81\n\xC3\xA9x"));
}

TEST(Jwt, WritesClaims) {
  const auto write = [](const jwt_claims &c, std::size_t size = 200) {
    std::vector<char> out(size);
    const auto text = reloco::write_jwt_claims(c, room(out));
    if (!text) {
      return text.error() == error::invalid_argument ? std::string("wrong") : std::string("full");
    }
    return str(*text);
  };
  jwt_claims c;
  EXPECT_EQ(write(c), "{}");
  c.more = R"( {"role":["a", 1]} )";
  EXPECT_EQ(write(c), R"({"role":["a", 1]})");
  c.subject = "a\"b";
  c.expires = 5;
  c.not_before = -5;
  const std::string all = R"({"sub":"a\"b","exp":5,"nbf":-5,"aud":["x","y"],"role":["a", 1]})";
  c.audiences = R"(["x","y"])";
  EXPECT_EQ(write(c), all);
  for (std::size_t n = 0; n < all.size(); ++n) {
    EXPECT_EQ(write(c, n), "full") << n;
  }
  EXPECT_EQ(write(c, all.size()), all);
  c.more = "{ }";
  EXPECT_EQ(write(c), R"({"sub":"a\"b","exp":5,"nbf":-5,"aud":["x","y"]})");
  c.audience = "z";
  EXPECT_EQ(write(c), R"({"sub":"a\"b","aud":"z","exp":5,"nbf":-5})");
  c.audience = {};
  for (const string_view bad : {"[]", "{", "{}{}", R"({"exp":7})", R"({"e\u0078p":7})", "x"}) {
    c.more = bad;
    EXPECT_EQ(write(c), "wrong") << str(bad);
  }
  c.more = {};
  for (const string_view bad : {"\"a\"", "[1]", "[\"a\"", "[\"a\"]1"}) {
    c.audiences = bad;
    EXPECT_EQ(write(c), "wrong") << str(bad);
  }
}

TEST(Jwk, Sets) {
  std::vector<char> memory(400);
  const auto find = [&memory](string_view json, string_view id, std::size_t size = 400) {
    const auto k = reloco::find_jwk(json, id, room(memory).first(size));
    error out{};
    if (!k) {
      out = k.error();
    }
    return out;
  };
  auto look = find;
  EXPECT_EQ(look(key_set, "h"), error::not_found);
  EXPECT_EQ(look(key_set, "x"), error::not_found);
  EXPECT_EQ(look(key_set, ""), error::not_found); // several
  EXPECT_EQ(look(key_set, "p2"), error{});
  EXPECT_EQ(look(key_set, "p2", 65), error{});
  EXPECT_EQ(look(key_set, "p2", 64), error::capacity_exceeded);
  EXPECT_EQ(look(key_set, "p2", 0), error::capacity_exceeded);
  EXPECT_EQ(look(R"({"keys":[]})", ""), error::not_found);
  EXPECT_EQ(look(R"({"keys":[1]})", ""), error::bad_message);
  EXPECT_EQ(look(R"({"keys":[{"kty":"RSA"}]})", ""), error::bad_message);
  EXPECT_EQ(look(R"({"kty":"OKP","crv":"Ed25519","x":"AAAA"})", ""), error::bad_message);
  EXPECT_EQ(look(R"({"kty":"EC","crv":"Ed25519","x":"AAAA"})", ""), error::not_found);
  EXPECT_EQ(look("[]", ""), error::bad_message);
  EXPECT_EQ(look(R"({"kty":"OKP","crv":"Ed25519","x":"11qYAYKxCrfVS_7TyWQHOg7hcvPapiMlrwIaaPcHURo"})", ""), error{});
}

#if !defined(RELOCO_CRYPTO_COMMONCRYPTO)
template <pk_kind Kind> void rfc_example() {
  if constexpr (reloco::detail::pk_engine<Kind>::verifies) {
    std::vector<char> memory(400);
    const auto key = reloco::find_jwk(key_set, "e", room(memory));
    ASSERT_TRUE(key);
    const auto point = key->point<32>();
    ASSERT_TRUE(point);
    EXPECT_FALSE(key->point<65>());
    reloco::detail::verifier<Kind> them(*point);
    std::vector<char> more(400);
    const auto token = jwt::parse(token_rfc8037, room(more));
    ASSERT_TRUE(token);
    const auto got = reloco::jwt_verify(*token, them);
    ASSERT_TRUE(got);
    EXPECT_EQ(str(*got), "Example of Ed25519 signing");
  } else {
    GTEST_SKIP() << "the library does not have this";
  }
}
TEST(Jwt, Rfc8037) { rfc_example<pk_kind::ed25519>(); }
#endif

TEST(Jwt, TooDeep) {
  // The JSON reader has an end to its depth, which is no lack of room.
  std::string deep = "{\"a\":";
  deep.append(200, '[');
  const string_view json(deep.data(), deep.size());
  std::vector<char> memory(400);
  EXPECT_EQ(jwt_claims::parse(json, room(memory)).error(), error::bad_message);
  EXPECT_EQ(reloco::find_jwk(json, "", room(memory)).error(), error::bad_message);
}

} // namespace
