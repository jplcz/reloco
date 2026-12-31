// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <reloco/base64.hpp>
#include <reloco/digest.hpp>

#include <gtest/gtest.h>

#if !defined(RELOCO_CRYPTO_COMMONCRYPTO) // which has no signatures
#include <reloco/array.hpp>
#include <reloco/rsa.hpp>
#include <reloco/x509_request.hpp>

#include <string>
#include <vector>

namespace {

using reloco::array;
using reloco::error;
using reloco::span;
using reloco::string_view;
using reloco::x509_request;
using blob = std::vector<std::byte>;
using reloco::detail::pk_kind;

// Made with OpenSSL.
constexpr string_view ed_request =
    "MIHvMIGiAgEAMCwxCzAJBgNVBAYTAlBMMQ4wDAYDVQQKDAVUZXN0czENMAsGA1UEAwwEcHVtcDAqMAUGAytlcAMhAKh6y6yJDfITtWjQKf52pg"
    "2kqpkdGbcLL7Uisq+9Y3FaoEMwQQYJKoZIhvcNAQkOMTQwMjAwBgNVHREEKTAngg1hLmV4YW1wbGUuY29thwQKAAAHhxAAAAAAAAAAAAAAAAAA"
    "AAABMAUGAytlcANBAA6FjINVlReOSc8pakSTfZJUN7TOyhhy9XIfqRB+4SYHO32v91NlMkQfhFA44x/yQiHc7Z1SGilReMlPLLu43Ac=";
constexpr string_view ed_secret = "kfMMEThwnU151+wFka3kxyy7l7dL1zE4dOfxAUmd65I=";
[[maybe_unused]] constexpr string_view ec_request =
    "MIHSMHsCAQAwGTEKMAgGA1UEAwwBZTELMAkGA1UECgwCxYEwWTATBgcqhkjOPQIBBggqhkjOPQMBBwNCAAQJb+bGOjOBENoO8P12rO2xIKdcF4"
    "XZ6/FYVv4g4QHGDvL2zgN7HrJQqXERcM2Z7uby5iILdgW9yVtBA5NWshBCoAAwCgYIKoZIzj0EAwIDRwAwRAIgLMS5bS4nnx6EaFjOltQ6Ozla"
    "ZBk8TVtzzX0UvCzgyY8CIBs5DaHjn3Bht8BGbFz1iGHb4xio0WyiVmrfbRHa3Wqy";
constexpr string_view rsa_request =
    "MIICUTCCATkCAQAwDDEKMAgGA1UEAwwBcjCCASIwDQYJKoZIhvcNAQEBBQADggEPADCCAQoCggEBAJjOH2npRKuNuOQlw5Yi+moVjuiAWYR6aW"
    "xHBw9HPaDz2ebDRCVoa7tLLIxJGDt/f+TAbmTrYIZAEtDDPyZPs3cn8Q6GYoDPyXBa4UdzBVy7tHrXeJpjzqwz7HW/z2o1DG9cRCSffjvLdn7j"
    "8vGu5npm8sUGHkbkHZAfftLSSMzP0Y/FSNzWdg9DlW1tLlPeMR2RaEfaUk3EoSd9RY5gosgu0feXl12q8lUYg0YydYDYsIlMxLGNUyZDRGjFux"
    "zcmuR+5HZV7st1S+oCG5tLrP/seIhfMcaQ8G6PCHRxWgZZ6DVyIvx9v1M0iomtUdqBMV7InaDJOiHPJhP52pylQjsCAwEAAaAAMA0GCSqGSIb3"
    "DQEBCwUAA4IBAQAYA68Nwr6MFktHnChFLo0yXyOpRKit+LIquK9m8be48lVZc3SwpkZU6ErxnKl/08+0Jl+9GVoprf1ssw6j955nf9lwQkBdtv"
    "RAtoOAtEQqPDMU+ayMJ+kBmhnyabtjCVfA85I9YTEeTNEEBgnJHWoy8Gwf0W9SyOXrUJWtb57sLPBnCc/itvCfi8zBISx8u9SBTYlfuHDivuML"
    "uWukkKorhx16Rd8mCjHcZJ7yd1x+YgPBIgK1AqT2nI+gBQ33EQ5kPgHS54bCyuTNxc2UsTzgYRThLzyZHkGU/P8xfYwgf7KvFY0SYdA2jJwuyM"
    "2NBRidPvistunMArbKfJ0k7ey2";

span<const std::byte> view(const blob &b RELOCO_LIFETIMEBOUND) { return span<const std::byte>(b); }
span<std::byte> all(blob &b RELOCO_LIFETIMEBOUND) { return span<std::byte>(b); }
blob decode(string_view text) {
  blob out(text.size());
  const auto n = reloco::base64_decode(text, all(out));
  EXPECT_TRUE(n);
  out.resize(n.value_or(0));
  return out;
}

TEST(X509Request, Reads) {
  const blob bytes = decode(ed_request);
  const auto r = x509_request::parse(view(bytes));
  ASSERT_TRUE(r);
  EXPECT_TRUE(r->subject().common_name() == string_view("pump"));
  EXPECT_TRUE(r->subject().find(6) == string_view("PL"));
  EXPECT_EQ(r->public_key().kind(), reloco::x509_key_kind::ed25519);
  auto names = r->alternative_names();
  const auto first = names.next();
  ASSERT_TRUE(first);
  EXPECT_TRUE(string_view::from_bytes(first->content) == "a.example.com");
  EXPECT_EQ(names.next().value().content.size(), 4U);
  EXPECT_EQ(names.next().value().content.size(), 16U);
  EXPECT_TRUE(names.at_end());
  for (std::size_t n = 0; n < bytes.size(); ++n) {
    EXPECT_FALSE(x509_request::parse(view(bytes).first(n))) << n;
  }
}

template <pk_kind Kind> void check_with(const blob &bytes) {
  if constexpr (reloco::detail::pk_engine<Kind>::verifies) {
    const auto r = x509_request::parse(view(bytes));
    ASSERT_TRUE(r);
    EXPECT_TRUE(reloco::x509_check_request(*r));
    blob other = bytes;
    other.at(14) ^= std::byte{1}; // in the name
    const auto changed = x509_request::parse(view(other));
    EXPECT_FALSE(changed && reloco::x509_check_request(*changed));
  }
}
TEST(X509Request, Checks) {
  check_with<pk_kind::ed25519>(decode(ed_request));
  check_with<pk_kind::ecdsa_p256>(decode(ec_request));
  const blob bytes = decode(rsa_request);
  const auto r = x509_request::parse(view(bytes));
  ASSERT_TRUE(r);
  EXPECT_EQ(reloco::x509_check_request(*r).error(), error::unsupported_operation);
  reloco::rsa_verifier rsa;
  EXPECT_TRUE(reloco::x509_check_request(*r, rsa));
}

template <pk_kind Kind> void ed_like_openssl() {
  if constexpr (reloco::detail::pk_engine<Kind>::signs) {
    const blob secret = decode(ed_secret);
    reloco::detail::signer<Kind> me(view(secret));
    const array<string_view, 3> hosts{"a.example.com", "10.0.0.7", "::1"};
    reloco::x509_request_options what;
    what.common_name = "pump";
    what.organization = "Tests";
    what.country = "PL";
    what.hosts = hosts;
    blob room(300);
    const auto made = reloco::x509_make_request(me, what, all(room));
    ASSERT_TRUE(made);
    EXPECT_TRUE(made->equals(view(decode(ed_request)))); // Ed25519 always gives the same signature
    EXPECT_EQ(reloco::x509_make_request(me, what, all(room).first(200)).error(), error::capacity_exceeded);

    auto refused = [&](auto &&change) {
      reloco::x509_request_options o = what;
      change(o);
      return reloco::x509_make_request(me, o, all(room)).error() == error::invalid_argument;
    };
    const array<string_view, 1> bad_host{"a b"};
    const std::string long_name(65, 'x');
    EXPECT_TRUE(refused([&](auto &o) { o.country = "POL"; }));
    EXPECT_TRUE(refused([&](auto &o) { o.country = "P_"; }));
    EXPECT_TRUE(refused([&](auto &o) { o.hosts = bad_host; }));
    EXPECT_TRUE(refused([&](auto &o) { o.common_name = string_view(long_name.data(), long_name.size()); }));
    EXPECT_TRUE(refused([&](auto &o) { o.unit = "\xFF"; }));
    EXPECT_TRUE(refused([&](auto &o) { o.serial_number = "a@b"; }));
  }
}
TEST(X509Request, TheSameAsOpenSsl) { ed_like_openssl<pk_kind::ed25519>(); }

template <pk_kind Kind> void make_with() {
  if constexpr (reloco::detail::pk_engine<Kind>::signs) {
    const blob secret(reloco::detail::pk_secret_size(Kind), std::byte{7});
    reloco::detail::signer<Kind> me(view(secret));
    const array<string_view, 1> hosts{"x"};
    const array<reloco::x509_purpose, 2> purposes{reloco::x509_purpose::server, reloco::x509_purpose::client};
    for (unsigned i = 0; i < 4; ++i) {
      reloco::x509_request_options what;
      what.serial_number = "SN-1";
      what.hosts = (i & 1U) != 0 ? hosts.as_span() : span<const string_view>();
      what.purposes = (i & 2U) != 0 ? purposes.as_span() : span<const reloco::x509_purpose>();
      blob room(512);
      const auto made = reloco::x509_make_request(me, what, all(room));
      ASSERT_TRUE(made);
      const auto r = x509_request::parse(*made);
      ASSERT_TRUE(r);
      EXPECT_TRUE(r->subject().find(5) == string_view("SN-1"));
      EXPECT_EQ(r->alternative_names().at_end(), (i & 1U) == 0);
      EXPECT_EQ(r->extensions().at_end(), i == 0);
      EXPECT_TRUE(reloco::x509_check_request(*r));
    }
  }
}
TEST(X509Request, EveryKindOfKey) {
  make_with<pk_kind::ed25519>();
  make_with<pk_kind::ecdsa_p256>();
  make_with<pk_kind::ecdsa_p384>();
}

} // namespace
#endif
