// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// signature.hpp and key_exchange.hpp, with the crypto library that RELOCO_CRYPTO_* names, if any, and reloco's own code
// beside it.

#include <gtest/gtest.h>

#include <reloco/detail/crypto/pk_soft.hpp>
#include <reloco/digest.hpp>
#include <reloco/lifetime.hpp>
#if !defined(RELOCO_CRYPTO_COMMONCRYPTO)
#if !defined(RELOCO_CRYPTO_CNG)
#include <reloco/key_exchange.hpp>
#endif
#include <reloco/signature.hpp>
#endif

#include <random>
#include <string>
#include <type_traits>
#include <vector>

namespace signature_tests {

using reloco::error;
using reloco::span;
using reloco::string_view;
using reloco::detail::pk_kind;
using reloco::detail::soft_pk_engine;
using bytes = std::vector<std::byte>;

span<std::byte> room(bytes &v RELOCO_LIFETIMEBOUND) { return {v.data(), v.size()}; }
span<const std::byte> view(const bytes &v RELOCO_LIFETIMEBOUND) { return {v.data(), v.size()}; }

unsigned digit(char c) { return static_cast<unsigned>(c <= '9' ? c - '0' : c - 'a' + 10); }
std::string shown(string_view s) {
  std::string out;
  for (const char c : s) {
    out += c;
  }
  return out;
}
bytes unhex(string_view s) {
  bytes out;
  for (std::size_t i = 0; i + 1 < s.size(); i += 2) {
    out.push_back(static_cast<std::byte>(digit(s[i]) << 4U | digit(s[i + 1])));
  }
  return out;
}
template <std::size_t N> reloco::array<std::byte, N> fixed(const bytes &v) {
  reloco::array<std::byte, N> out{};
  out.as_span().copy_from(view(v));
  return out;
}
template <std::size_t N> bytes copy(const reloco::array<std::byte, N> &v) {
  bytes out;
  for (const std::byte b : v) {
    out.push_back(b);
  }
  return out;
}
bytes noise(std::mt19937 &random, std::size_t size) {
  bytes out(size);
  for (std::byte &b : out) {
    b = static_cast<std::byte>(random() & 0xFFU);
  }
  return out;
}

struct RELOCO_POINTER ed25519_example {
  string_view secret;
  string_view key;
  string_view message;
  string_view signature;
};
// RFC 8032, section 7.1
constexpr reloco::array<ed25519_example, 3> rfc8032{
    ed25519_example{"9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60",
                    "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a", "",
                    "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46bd2"
                    "5bf5f0595bbe246"
                    "551"
                    "41438e7a100b"},
    ed25519_example{"4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb",
                    "3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c", "72",
                    "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da085ac1e43e15996e458f3613d0f11d8c38"
                    "7b2eaeb4302aeeb"
                    "00d"
                    "291612bb0c00"},
    ed25519_example{"c5aa8df43f9f837bedb7442f31dcb7b166d38535076f094b85ce3a2e0b4458f7",
                    "fc51cd8e6218a1a38da47ed00230f0580816ed13ba3303ac5deb911548908025", "af82",
                    "6291d657deec24024827e69c3abe01a30ce548a284743a445e3680d7db5ac3ac18ff9b538d16f290ae67f760984dc6594a"
                    "7c15e9716ed28dc"
                    "027"
                    "beceea1ec40a"},
};
// RFC 7748, sections 5.2 and 6.1
constexpr string_view x25519_scalar = "a546e36bf0527c9d3b16154b82465edd62144c0ac1fc5a18506a2244ba449ac4";
constexpr string_view x25519_point = "e6db6867583030db3594c1a424b15f7c726624ec26b3353b10a903a6d0ab1c4c";
constexpr string_view x25519_product = "c3da55379de9c6908e94ea4df28d084f32eccf03491c71f754b4075577a28552";

TEST(SoftPk, Ed25519Examples) {
  for (const ed25519_example &e : rfc8032) {
    soft_pk_engine<pk_kind::ed25519> engine;
    const bytes secret = unhex(e.secret);
    const bytes message = unhex(e.message);
    bytes key(32);
    bytes signature(64);
    ASSERT_TRUE(engine.public_key(view(secret), room(key)));
    EXPECT_EQ(key, unhex(e.key));
    ASSERT_TRUE(engine.sign(view(secret), view(key), view(message), room(signature)));
    EXPECT_EQ(signature, unhex(e.signature));
    EXPECT_TRUE(engine.verify(view(key), view(message), view(signature)));
  }
}

TEST(SoftPk, Ed25519RefusesWhatIsNotReduced) {
  soft_pk_engine<pk_kind::ed25519> engine;
  const bytes message = unhex(rfc8032[1].message);
  const bytes key = unhex(rfc8032[1].key);
  bytes signature = unhex(rfc8032[1].signature);
  // s + order: the same number, written otherwise
  const bytes order = unhex("edd3f55c1a631258d69cf7a2def9de1400000000000000000000000000000010");
  unsigned carry = 0;
  for (std::size_t i = 0; i < 32; ++i) {
    carry += std::to_integer<unsigned>(signature.at(32 + i)) + std::to_integer<unsigned>(order.at(i));
    signature.at(32 + i) = static_cast<std::byte>(carry & 0xFFU);
    carry >>= 8U;
  }
  EXPECT_FALSE(engine.verify(view(key), view(message), view(signature)));
  // no points: y = 2, y = 2^255 - 19 (which is 0), and x = 0 with an odd sign
  for (const string_view none : {"0200000000000000000000000000000000000000000000000000000000000000",
                                 "edffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f",
                                 "0100000000000000000000000000000000000000000000000000000000000080"}) {
    EXPECT_FALSE(engine.verify(view(unhex(none)), view(message), view(unhex(rfc8032[1].signature)))) << shown(none);
  }
}

TEST(SoftPk, X25519Example) {
  soft_pk_engine<pk_kind::x25519> engine;
  bytes out(32);
  ASSERT_TRUE(engine.agree(view(unhex(x25519_scalar)), view(unhex(x25519_point)), room(out)));
  EXPECT_EQ(out, unhex(x25519_product));
}

TEST(SoftPk, X25519ManyTimes) {
  soft_pk_engine<pk_kind::x25519> engine;
  bytes k = unhex("0900000000000000000000000000000000000000000000000000000000000000");
  bytes u = k;
  for (int i = 0; i < 1000; ++i) {
    bytes out(32);
    ASSERT_TRUE(engine.agree(view(k), view(u), room(out)));
    u = k;
    k = out;
  }
  EXPECT_EQ(k, unhex("684cf59ba83309552800ef566f2f4d3c1c3887c49360e3875f2eb94d99532c51"));
}

#if !defined(RELOCO_CRYPTO_COMMONCRYPTO)

// What the chosen library has not does not compile, so these are templates.
template <pk_kind Kind> void ed25519_examples() {
  if constexpr (reloco::detail::pk_engine<Kind>::signs) {
    for (const ed25519_example &e : rfc8032) {
      const bytes message = unhex(e.message);
      reloco::detail::signer<Kind> me(view(unhex(e.secret)));
      const auto key = me.public_key();
      ASSERT_TRUE(key);
      EXPECT_EQ(copy(*key), unhex(e.key));
      const auto signature = me.sign(view(message));
      ASSERT_TRUE(signature);
      EXPECT_EQ(copy(*signature), unhex(e.signature));
      reloco::detail::verifier<Kind> them(*key);
      EXPECT_TRUE(them.verify(view(message), *signature));
      EXPECT_TRUE(them.verify(view(message), *signature)); // again
    }
  } else {
    GTEST_SKIP() << "the library has no Ed25519";
  }
}
TEST(Signature, Ed25519Examples) { ed25519_examples<pk_kind::ed25519>(); }

template <pk_kind Kind> void refuses_changes() {
  if constexpr (reloco::detail::pk_engine<Kind>::signs) {
    std::mt19937 random(7);
    for (std::size_t round = 0; round < 12; ++round) {
      bytes message = noise(random, 1 + round * 9);
      reloco::detail::signer<Kind> me(view(noise(random, reloco::detail::signer<Kind>::secret_size)));
      const auto key = me.public_key();
      ASSERT_TRUE(key);
      const auto signature = me.sign(view(message));
      ASSERT_TRUE(signature);
      reloco::detail::verifier<Kind> them(*key);
      ASSERT_TRUE(them.verify(view(message), *signature));

      auto other = *signature;
      other[random() % other.size()] ^= static_cast<std::byte>(1U << random() % 8U);
      const auto wrong = them.verify(view(message), other);
      ASSERT_FALSE(wrong);
      EXPECT_EQ(wrong.error(), error::security_violation);
      EXPECT_FALSE(them.verify(view(message), {}));

      auto stranger = *key;
      stranger[1 + random() % (stranger.size() - 1U)] ^= static_cast<std::byte>(1U << random() % 8U);
      reloco::detail::verifier<Kind> nobody(stranger);
      EXPECT_FALSE(nobody.verify(view(message), *signature));

      message.at(random() % message.size()) ^= std::byte{4};
      EXPECT_FALSE(them.verify(view(message), *signature));
      EXPECT_TRUE(me.sign(view(message)));
    }
  } else {
    GTEST_SKIP() << "the library cannot sign with this";
  }
}
TEST(Signature, Ed25519RefusesChanges) { refuses_changes<pk_kind::ed25519>(); }
TEST(Signature, EcdsaRefusesChanges) { refuses_changes<pk_kind::ecdsa_p256>(); }
TEST(Signature, EcdsaP384RefusesChanges) { refuses_changes<pk_kind::ecdsa_p384>(); }

// RFC 6979, A.2.5: P-256 with SHA-256, "sample"
constexpr string_view p256_secret = "c9afa9d845ba75166b5c215767b1d6934e50c3db36e89b127b8a622b120f6721";
constexpr string_view p256_key = "0460fed4ba255a9d31c961eb74c6356d68c049b8923b61fa6ce669622e60f29fb6"
                                 "7903fe1008b8bc99a41ae9e95628bc64f2f1b20c2d7e9f5177a3c294d4462299";
constexpr string_view p256_signature = "efd48b2aacb6a8fd1140dd9cd45e81d69d2c877b56aaf991c34d0ea84eaf3716"
                                       "f7cb1c942d657c41d436c7a1b6e29f65f3e900dbb9aff4064dc4ab2f843acda8";

// A.2.6: P-384 with SHA-384, and with the digest of another size
constexpr string_view p384_secret =
    "6b9d3dad2e1b8c1c05b19875b6659f4de23c3b667bf297ba9aa47740787137d896d5724e4c70a825f872c9ea60d2edf5";
constexpr string_view p384_key =
    "04ec3a4e415b4e19a4568618029f427fa5da9a8bc4ae92e02e06aae5286b300c64def8f0ea9055866064a254515480bc13"
    "8015d9b72d7d57244ea8ef9ac0c621896708a59367f9dfb9f54ca84b3f1c9db1288b231c3ae0d4fe7344fd2533264720";
constexpr string_view p384_signature =
    "94edbb92a5ecb8aad4736e56c691916b3f88140666ce9fa73d64c4ea95ad133c81a648152e44acf96e36dd1e80fabe46"
    "99ef4aeb15f178cea1fe40db2603138f130e740a19624526203b6351d0a3a94fa329c145786e679e7b82c71a38628ac8";
constexpr string_view p384_signature_256 =
    "21b13d1e013c7fa1392d03c5f99af8b30c570c6f98d4ea8e354b63a21d3daa33bde1e888e63355d92fa2b3c36d8fb2cd"
    "f3aa443fb107745bf4bd77cb3891674632068a10ca67e3d45db2266fa7d1feebefdc63eccd1ac42ec0cb8668a4fa0ab0";
constexpr string_view p256_signature_384 = "0eafea039b20e9b42309fb1d89e213057cbf973dc0cfc8f129edddc800ef7719"
                                           "4861f0491e6998b9455193e34e7b0d284ddd7149a74b95b9261f13abde940954";

template <pk_kind Kind> void ecdsa_p384() {
  if constexpr (reloco::detail::pk_engine<Kind>::verifies) {
    const bytes message = unhex("73616d706c65");
    reloco::detail::verifier<Kind> them(fixed<97>(unhex(p384_key)));
    auto good = fixed<96>(unhex(p384_signature));
    EXPECT_TRUE(them.verify(view(message), good));
    const auto digest = reloco::sha384(view(message));
    ASSERT_TRUE(digest);
    EXPECT_TRUE(them.verify_digest(*digest, good));
    good[50] ^= std::byte{1};
    EXPECT_FALSE(them.verify_digest(*digest, good));
  } else {
    GTEST_SKIP() << "the library has no P-384";
  }
  if constexpr (reloco::detail::pk_engine<Kind>::signs) {
    const bytes message = unhex("73616d706c65");
    reloco::detail::signer<Kind> me(view(unhex(p384_secret)));
    const auto key = me.public_key();
    ASSERT_TRUE(key);
    EXPECT_EQ(copy(*key), unhex(p384_key));
    reloco::detail::verifier<Kind> them(*key);
    const auto made = me.sign(view(message));
    ASSERT_TRUE(made);
    EXPECT_TRUE(them.verify(view(message), *made));
    for (const string_view bad : {"000000000000000000000000000000000000000000000000"
                                  "000000000000000000000000000000000000000000000000",
                                  "ffffffffffffffffffffffffffffffffffffffffffffffff"
                                  "c7634d81f4372ddf581a0db248b0a77aecec196accc52973"}) {
      reloco::detail::signer<Kind> none(view(unhex(bad)));
      EXPECT_FALSE(none.public_key());
    }
  }
}
TEST(Signature, EcdsaP384) { ecdsa_p384<pk_kind::ecdsa_p384>(); }

template <pk_kind P256, pk_kind P384> void ecdsa_digests() {
  const bytes message = unhex("73616d706c65");
  const auto short_one = reloco::sha256(view(message));
  const auto long_one = reloco::sha384(view(message));
  ASSERT_TRUE(short_one && long_one);
  if constexpr (reloco::detail::pk_engine<P256>::verifies) {
    reloco::detail::verifier<P256> them(fixed<65>(unhex(p256_key)));
    EXPECT_TRUE(them.verify_digest(*long_one, fixed<64>(unhex(p256_signature_384))));
    EXPECT_FALSE(them.verify_digest(*short_one, fixed<64>(unhex(p256_signature_384))));
  }
  if constexpr (reloco::detail::pk_engine<P384>::verifies) {
    reloco::detail::verifier<P384> them(fixed<97>(unhex(p384_key)));
    EXPECT_TRUE(them.verify_digest(*short_one, fixed<96>(unhex(p384_signature_256))));
    EXPECT_FALSE(them.verify_digest(*long_one, fixed<96>(unhex(p384_signature_256))));
  }
}
TEST(Signature, EcdsaWithOtherDigests) { ecdsa_digests<pk_kind::ecdsa_p256, pk_kind::ecdsa_p384>(); }

template <pk_kind Kind> void ecdsa_verifies() {
  if constexpr (reloco::detail::pk_engine<Kind>::verifies) {
    const bytes message = unhex("73616d706c65");
    reloco::detail::verifier<Kind> them(fixed<65>(unhex(p256_key)));
    const auto good = fixed<64>(unhex(p256_signature));
    EXPECT_TRUE(them.verify(view(message), good));
    const auto digest = reloco::sha256(view(message));
    ASSERT_TRUE(digest);
    EXPECT_TRUE(them.verify_digest(*digest, good));
    EXPECT_FALSE(them.verify_digest(reloco::sha256_digest{}, good));

    auto zero_s = good;
    zero_s.as_span().subspan(32).fill(std::byte{0});
    EXPECT_FALSE(them.verify(view(message), zero_s));
    auto large_r = good;
    large_r.as_span().first(32).fill(std::byte{0xFF});
    EXPECT_FALSE(them.verify(view(message), large_r));

    // not on the curve, no point, and another form
    for (const std::size_t at : {std::size_t{64}, std::size_t{0}}) {
      auto bad = fixed<65>(unhex(p256_key));
      bad[at] ^= std::byte{1};
      reloco::detail::verifier<Kind> none(bad);
      EXPECT_FALSE(none.verify(view(message), good)) << at;
    }
    reloco::detail::verifier<Kind> nothing({});
    EXPECT_FALSE(nothing.verify(view(message), good));
  } else {
    GTEST_SKIP() << "ECDSA needs a crypto library";
  }
}
TEST(Signature, EcdsaVerifies) { ecdsa_verifies<pk_kind::ecdsa_p256>(); }

template <pk_kind Kind> void ecdsa_signs() {
  if constexpr (reloco::detail::pk_engine<Kind>::signs) {
    const bytes message = unhex("73616d706c65");
    reloco::detail::signer<Kind> me(view(unhex(p256_secret)));
    const auto key = me.public_key();
    ASSERT_TRUE(key);
    EXPECT_EQ(copy(*key), unhex(p256_key));
    const auto digest = reloco::sha256(view(message));
    ASSERT_TRUE(digest);
    reloco::detail::verifier<Kind> them(*key);
    for (int i = 0; i < 40; ++i) { // some have numbers that begin with zeros
      const auto signature = i % 2 == 0 ? me.sign(view(message)) : me.sign_digest(*digest);
      ASSERT_TRUE(signature);
      EXPECT_TRUE(them.verify(view(message), *signature));
    }
    for (const string_view bad : {"0000000000000000000000000000000000000000000000000000000000000000",
                                  "ffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632551",
                                  "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"}) {
      reloco::detail::signer<Kind> none(view(unhex(bad)));
      const auto no_key = none.public_key();
      ASSERT_FALSE(no_key);
      EXPECT_EQ(no_key.error(), error::invalid_argument);
      EXPECT_FALSE(none.sign(view(message)));
    }
    reloco::detail::signer<Kind> last(view(unhex("ffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632550")));
    EXPECT_TRUE(last.public_key());
    // the public key for this one has x < 2^248
    std::mt19937 random(11);
    for (int i = 0; i < 300; ++i) {
      reloco::detail::signer<Kind> some(view(noise(random, 32)));
      const auto k = some.public_key();
      ASSERT_TRUE(k);
      if ((*k)[1] == std::byte{0} || (*k)[33] == std::byte{0}) {
        const auto s = some.sign(view(message));
        ASSERT_TRUE(s);
        reloco::detail::verifier<Kind> check(*k);
        EXPECT_TRUE(check.verify(view(message), *s));
      }
    }
  } else {
    GTEST_SKIP() << "the library cannot sign with ECDSA";
  }
}
TEST(Signature, EcdsaSigns) { ecdsa_signs<pk_kind::ecdsa_p256>(); }

#if !defined(RELOCO_CRYPTO_CNG)
TEST(KeyExchange, Example) {
  reloco::x25519 one(view(unhex(x25519_scalar)));
  const auto product = one.agree(fixed<32>(unhex(x25519_point)));
  ASSERT_TRUE(product);
  EXPECT_EQ(copy(product->expose()), unhex(x25519_product));

  // section 6.1, from Bob's side
  const auto alice = fixed<32>(unhex("8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a"));
  reloco::x25519 bob(view(unhex("5dab087e624a8a4b79e17f8b83800ee66f3bb1292618b6fd1c2f8b27ff88e0eb")));
  const auto from_bob = bob.public_key();
  ASSERT_TRUE(from_bob);
  EXPECT_EQ(copy(*from_bob), unhex("de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f"));
  const auto shared = bob.agree(alice);
  ASSERT_TRUE(shared);
  EXPECT_EQ(copy(shared->expose()), unhex("4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742"));
}

TEST(KeyExchange, BothSidesGetTheSame) {
  std::mt19937 random(9);
  reloco::x25519 one(view(noise(random, 32)));
  reloco::x25519 two(view(noise(random, 32)));
  const auto from_one = one.public_key();
  const auto from_two = two.public_key();
  ASSERT_TRUE(from_one);
  ASSERT_TRUE(from_two);
  const auto a = one.agree(*from_two);
  const auto b = two.agree(*from_one);
  ASSERT_TRUE(a);
  ASSERT_TRUE(b);
  EXPECT_EQ(copy(a->expose()), copy(b->expose()));
}

template <pk_kind Kind> void ecdh_agrees(string_view secret, string_view mine, string_view theirs, string_view shared) {
  if constexpr (reloco::detail::pk_engine<Kind>::signs) {
    using exchange = reloco::detail::ecdh<Kind>;
    constexpr std::size_t size = exchange::secret_size;
    exchange me(view(unhex(secret)));
    const auto key = me.public_key();
    ASSERT_TRUE(key);
    EXPECT_EQ(copy(*key), unhex(mine));
    const auto got = me.agree(fixed<1 + 2 * size>(unhex(theirs)));
    ASSERT_TRUE(got);
    EXPECT_EQ(copy(got->expose()), unhex(shared));

    std::mt19937 random(4);
    for (int i = 0; i < 300; ++i) { // some begin with zeros
      exchange one(view(noise(random, size)));
      exchange two(view(noise(random, size)));
      const auto from_one = one.public_key();
      const auto from_two = two.public_key();
      ASSERT_TRUE(from_one);
      ASSERT_TRUE(from_two);
      const auto a = one.agree(*from_two);
      const auto b = two.agree(*from_one);
      ASSERT_TRUE(a);
      ASSERT_TRUE(b);
      ASSERT_EQ(copy(a->expose()), copy(b->expose()));
    }
    for (const std::size_t at : {std::size_t{0}, std::size_t{1}, size, 2 * size}) { // not on the curve
      bytes bad = unhex(theirs);
      bad.at(at) ^= std::byte{1};
      const auto none = me.agree(fixed<1 + 2 * size>(bad));
      ASSERT_FALSE(none) << at;
      EXPECT_EQ(none.error(), error::security_violation);
    }
    EXPECT_EQ(me.agree({}).error(), error::security_violation);
    exchange zero(view(bytes(size)));
    EXPECT_EQ(zero.public_key().error(), error::invalid_argument);
    EXPECT_EQ(zero.agree(*key).error(), error::invalid_argument);
  } else {
    GTEST_SKIP() << "the library has no ECDH with this curve";
  }
}
// NIST CAVS 14.1, the first of each curve
TEST(KeyExchange, P256) {
  ecdh_agrees<pk_kind::ecdsa_p256>("7d7dc5f71eb29ddaf80d6214632eeae03d9058af1fb6d22ed80badb62bc1a534",
                                   "04ead218590119e8876b29146ff89ca61770c4edbbf97d38ce385ed281d8a6b230"
                                   "28af61281fd35e2fa7002523acc85a429cb06ee6648325389f59edfce1405141",
                                   "04700c48f77f56584c5cc632ca65640db91b6bacce3a4df6b42ce7cc838833d287"
                                   "db71e509e3fd9b060ddb20ba5c51dcc5948d46fbf640dfe0441782cab85fa4ac",
                                   "46fc62106420ff012e54a434fbdd2d25ccc5852060561e68040dd7778997bd7b");
}
TEST(KeyExchange, P384) {
  ecdh_agrees<pk_kind::ecdsa_p384>(
      "3cc3122a68f0d95027ad38c067916ba0eb8c38894d22e1b15618b6818a661774ad463b205da88cf699ab4d43c9cf98a1",
      "049803807f2f6d2fd966cdd0290bd410c0190352fbec7ff6247de1302df86f25d34fe4a97bef60cff548355c015dbb3e5f"
      "ba26ca69ec2f5b5d9dad20cc9da711383a9dbe34ea3fa5a2af75b46502629ad54dd8b7d73a8abb06a3a3be47d650cc99",
      "04a7c76b970c3b5fe8b05d2838ae04ab47697b9eaf52e764592efda27fe7513272734466b400091adbf2d68c58e0c50066"
      "ac68f19f2e1cb879aed43a9969b91a0839c4c38a49749b661efedf243451915ed0905a32b060992b468c64766fc8437a",
      "5f9d29dc5e31a163060356213669c8ce132e22f57c9a04f40ba7fcead493b457e5621e766c40a2e3d4d6a04b25e533f1");
}

TEST(KeyExchange, RefusesKeysThatGiveNothing) {
  std::mt19937 random(3);
  reloco::x25519 me(view(noise(random, 32)));
  for (const string_view bad : {"0000000000000000000000000000000000000000000000000000000000000000",
                                "0100000000000000000000000000000000000000000000000000000000000000",
                                "e0eb7a7c3b41b8ae1656e3faf19fc46ada098deb9c32b1fd866205165f49b800",
                                "ecffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f"}) {
    const auto none = me.agree(fixed<32>(unhex(bad)));
    ASSERT_FALSE(none) << shown(bad);
    EXPECT_EQ(none.error(), error::security_violation);
  }
}

TEST(KeyExchange, SameAsOwnCode) {
  std::mt19937 random(5);
  for (int i = 0; i < 40; ++i) {
    const bytes secret = noise(random, 32);
    const bytes theirs = noise(random, 32); // the highest bit is ignored
    soft_pk_engine<pk_kind::x25519> engine;
    bytes expected(32);
    ASSERT_TRUE(engine.agree(view(secret), view(theirs), room(expected)));
    reloco::x25519 me(view(secret));
    const auto shared = me.agree(fixed<32>(theirs));
    ASSERT_TRUE(shared);
    EXPECT_EQ(copy(shared->expose()), expected);
  }
}
#endif
#endif

static_assert(!std::is_copy_constructible_v<soft_pk_engine<pk_kind::ed25519>>);

} // namespace signature_tests
