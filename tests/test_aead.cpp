// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// aead.hpp and hkdf.hpp, with the crypto library that RELOCO_CRYPTO_* names, if any, and the built-in cipher beside it.

#include "system_crypto.hpp"

#include <gtest/gtest.h>

#include <reloco/aead.hpp>
#include <reloco/detail/crypto/soft_aead.hpp>
#include <reloco/hkdf.hpp>
#include <reloco/lifetime.hpp>

#include <random>
#include <string>
#include <vector>

namespace {

using reloco::error;
using reloco::span;
using reloco::string_view;
using bytes = std::vector<std::byte>;

span<std::byte> room(bytes &v RELOCO_LIFETIMEBOUND) { return {v.data(), v.size()}; }
span<const std::byte> view(const bytes &v RELOCO_LIFETIMEBOUND) { return {v.data(), v.size()}; }

bytes unhex(const std::string &s) {
  bytes out;
  for (std::size_t i = 0; i < s.size(); i += 2) {
    out.push_back(static_cast<std::byte>(std::stoul(s.substr(i, 2), nullptr, 16)));
  }
  return out;
}
template <std::size_t N> reloco::array<std::byte, N> as_array(const bytes &v) {
  reloco::array<std::byte, N> out{};
  out.as_span().copy_from(view(v));
  return out;
}
bytes copy(span<const std::byte> v) {
  bytes out;
  for (const std::byte b : v) {
    out.push_back(b);
  }
  return out;
}

struct example {
  std::string key, nonce, header, plain, sealed, tag;
};

template <typename Cipher> void check(const example &e) {
  const bytes key = unhex(e.key);
  Cipher box(view(key));
  const auto nonce = as_array<12>(unhex(e.nonce));
  const bytes header = unhex(e.header);
  for (int again = 0; again < 2; ++again) { // a key is good for many messages
    bytes data = unhex(e.plain);
    const auto tag = box.seal(nonce, room(data), view(header));
    ASSERT_TRUE(tag);
    EXPECT_EQ(data, unhex(e.sealed));
    EXPECT_EQ(copy(tag->as_span()), unhex(e.tag));
    ASSERT_TRUE(box.open(nonce, room(data), view(header), *tag));
    EXPECT_EQ(data, unhex(e.plain));
  }
}

const example rfc8439{
    // section 2.8.2
    "808182838485868788898a8b8c8d8e8f909192939495969798999a9b9c9d9e9f",
    "070000004041424344454647",
    "50515253c0c1c2c3c4c5c6c7",
    "4c616469657320616e642047656e746c656d656e206f662074686520636c617373206f66202739393a204966204920636f756c64206f666665"
    "72"
    "20796f75206f6e6c79206f6e652074697020666f7220746865206675747572652c2073756e73637265656e20776f756c642062652069742e",
    "d31a8d34648e60db7b86afbc53ef7ec2a4aded51296e08fea9e2b5a736ee62d63dbea45e8ca9671282fafb69da92728b1a71de0a9e060b2905"
    "d6"
    "a5b67ecd3b3692ddbd7f2d778b8c9803aee328091b58fab324e4fad675945585808b4831d7bc3ff4def08e4b7a9de576d26586cec64b6116",
    "1ae10b594f09e26a7e902ecbd0600691"};

TEST(AeadTest, ChaCha20Poly1305) {
  if (!system_has_chacha20()) {
    GTEST_SKIP() << "this system has no ChaCha20-Poly1305";
  }
  check<reloco::chacha20_poly1305>(rfc8439);
}

/** Every way to change a message, its header, nonce or tag. */
template <typename Cipher> void check_tampering() {
  std::mt19937 random(3);
  bytes key;
  for (std::size_t i = 0; i < Cipher::key_size; ++i) {
    key.push_back(static_cast<std::byte>(random()));
  }
  Cipher box(view(key));
  const bytes plain = unhex("00112233445566778899aabbccddeeff0123");
  const bytes header = unhex("a1b2c3");
  const reloco::aead_nonce nonce{};
  bytes sealed = plain;
  const auto tag = box.seal(nonce, room(sealed), view(header));
  ASSERT_TRUE(tag);
  EXPECT_NE(sealed, plain);
  const auto refused = [&box](const reloco::aead_nonce &n, bytes data, const bytes &h, const reloco::aead_tag &t) {
    const auto r = box.open(n, room(data), view(h), t);
    return !r && r.error() == error::security_violation && data == bytes(data.size());
  };
  auto open = refused;
  for (std::size_t bit = 0; bit < 8 * sealed.size(); ++bit) {
    bytes data = sealed;
    data.at(bit / 8U) ^= std::byte{1} << (bit % 8U);
    EXPECT_TRUE(open(nonce, data, header, *tag));
  }
  for (std::size_t bit = 0; bit < 128; ++bit) {
    reloco::aead_tag other = *tag;
    other[bit / 8U] ^= std::byte{1} << (bit % 8U);
    EXPECT_TRUE(open(nonce, sealed, header, other));
  }
  EXPECT_TRUE(open(nonce, sealed, unhex("a1b2c2"), *tag));
  EXPECT_TRUE(open(nonce, sealed, {}, *tag));
  EXPECT_TRUE(open(nonce, unhex(""), header, *tag));
  reloco::aead_nonce other{};
  other[11] = std::byte{1};
  EXPECT_TRUE(open(other, sealed, header, *tag));
  ASSERT_TRUE(box.open(nonce, room(sealed), view(header), *tag)); // and nothing of that broke it
  EXPECT_EQ(sealed, plain);
}

TEST(AeadTest, NoticesChanges) {
  if (!system_has_chacha20()) {
    GTEST_SKIP() << "this system has no ChaCha20-Poly1305";
  }
  check_tampering<reloco::chacha20_poly1305>();
}

TEST(AeadTest, AllSizes) { // against the built-in cipher, which is the one tested if no library is chosen
  if (!system_has_chacha20()) {
    GTEST_SKIP() << "this system has no ChaCha20-Poly1305";
  }
  std::mt19937 random(7);
  bytes key;
  for (int i = 0; i < 32; ++i) {
    key.push_back(static_cast<std::byte>(random()));
  }
  reloco::chacha20_poly1305 box(view(key));
  reloco::detail::soft_aead_engine soft;
  ASSERT_TRUE(soft.begin(reloco::detail::aead_kind::chacha20_poly1305, view(key)));
  reloco::nonce_sequence nonces(reloco::aead_nonce{});
  for (std::size_t size = 0; size < 700; ++size) {
    bytes data;
    for (std::size_t i = 0; i < (size == 699 ? 100'000U : size); ++i) {
      data.push_back(size % 50U == 0 ? std::byte{0xFF} : static_cast<std::byte>(random()));
    }
    const bytes header(size * 7U % 40U, std::byte{0xFF});
    const auto nonce = nonces.next();
    ASSERT_TRUE(nonce);
    bytes ours = data;
    bytes theirs = data;
    reloco::aead_tag expected{};
    ASSERT_TRUE(soft.seal(nonce->as_span(), view(header), room(ours), expected.as_span()));
    const auto tag = box.seal(*nonce, room(theirs), view(header));
    ASSERT_TRUE(tag);
    ASSERT_EQ(*tag, expected) << size;
    ASSERT_EQ(ours, theirs) << size;
    ASSERT_TRUE(box.open(*nonce, room(theirs), view(header), *tag));
    ASSERT_EQ(theirs, data);
  }
}

#if defined(RELOCO_TEST_CRYPTO_LIBRARY) && !defined(RELOCO_CRYPTO_COMMONCRYPTO)
const std::string gcm_plain =
    "d9313225f88406e5a55909c5aff5269a86a7a9531534f7da2e4c303d8a318a721c3c0c95956809532fcf0e2449a6"
    "b525b16aedf5aa0de657ba637b39";
const std::string gcm_header = "feedfacedeadbeeffeedfacedeadbeefabaddad2";

TEST(AeadTest, AesGcm) { // test cases 1, 4, 13 and 16 of the GCM specification
  const std::string none(64, '0');
  check<reloco::aes_128_gcm>({none.substr(32), none.substr(40), "", "", "", "58e2fccefa7e3061367f1d57a4e7455a"});
  check<reloco::aes_128_gcm>(
      {"feffe9928665731c6d6a8f9467308308", "cafebabefacedbaddecaf888", gcm_header, gcm_plain,
       "42831ec2217774244b7221b784d0d49ce3aa212f2c02a4e035c17e2329aca12e21d514b25466931c7d8f6a5aac84"
       "aa051ba30b396a0aac973d58e091",
       "5bc94fbc3221a5db94fae95ae7121a47"});
  check<reloco::aes_256_gcm>({none, none.substr(40), "", "", "", "530f8afbc74536b9a963b4f1c4cb738b"});
  check<reloco::aes_256_gcm>(
      {"feffe9928665731c6d6a8f9467308308feffe9928665731c6d6a8f9467308308", "cafebabefacedbaddecaf888", gcm_header,
       gcm_plain,
       "522dc1f099567d07f47f37a32a84427d643a8cdcbfe5c0c97598a2bd2555d1aa8cb08e48590dbb3da7b08b105682"
       "8838c5f61e6393ba7a0abcc9f662",
       "76fc6ece0f4e1768cddf8853bb2d551b"});
  check_tampering<reloco::aes_128_gcm>();
  check_tampering<reloco::aes_256_gcm>();
}
#endif

TEST(AeadTest, NonceSequence) {
  reloco::aead_nonce first{};
  first[11] = std::byte{0xF0};
  first[0] = std::byte{9};
  reloco::nonce_sequence s(first, 255);
  auto a = s.next();
  ASSERT_TRUE(a);
  EXPECT_EQ((*a)[11], std::byte{0x0F});
  EXPECT_EQ((*a)[0], std::byte{9});
  a = s.next();
  ASSERT_TRUE(a);
  EXPECT_EQ((*a)[11], std::byte{0xF0});
  EXPECT_EQ((*a)[10], std::byte{1});
  EXPECT_EQ(*a, s.at(256));
  EXPECT_EQ(s.count(), 257U);
  reloco::nonce_sequence last(first, ~std::uint64_t{0} - 1U);
  EXPECT_TRUE(last.next());
  EXPECT_EQ(last.next().error(), error::integer_overflow);
}

std::string purpose_of(int from, int to) {
  std::string out;
  for (int i = from; i <= to; ++i) {
    out += static_cast<char>(i);
  }
  return out;
}

TEST(HkdfTest, Rfc5869) { // test cases 1 to 3
  const auto derived = [](const bytes &salt, const bytes &secret, const std::string &purpose, std::size_t size) {
    bytes out(size);
    EXPECT_TRUE(reloco::hkdf_sha256(view(salt), view(secret), string_view(purpose.data(), purpose.size()).as_bytes(),
                                    room(out)));
    return out;
  };
  const bytes secret(22, std::byte{0x0B});
  const bytes salt = unhex("000102030405060708090a0b0c");
  const auto prk = reloco::hkdf_extract(view(salt), view(secret));
  ASSERT_TRUE(prk);
  EXPECT_EQ(copy(prk->as_span()), unhex("077709362c2e32df0ddc3f0dc47bba6390b6c73bb50f9c3122ec844ad7c2b3e5"));
  EXPECT_EQ(derived(salt, secret, purpose_of(0xF0, 0xF9), 42),
            unhex("3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b887185865"));
  bytes long_secret;
  bytes long_salt;
  for (int i = 0; i < 80; ++i) {
    long_secret.push_back(static_cast<std::byte>(i));
    long_salt.push_back(static_cast<std::byte>(0x60 + i));
  }
  EXPECT_EQ(
      derived(long_salt, long_secret, purpose_of(0xB0, 0xFF), 82),
      unhex("b11e398dc80327a1c8e7f78c596a49344f012eda2d4efad8a050cc4c19afa97c59045a99cac7827271cb41c65e590e09da3275600c"
            "2f09b8367793a9aca3db71cc30c58179ec3e87c14c01d5c1f3434f1d87"));
  EXPECT_EQ(derived({}, secret, "", 42),
            unhex("8da4e775a563c18f715f802a063c5a31b8a11f5c5ee1879ec3454e5f3c738d2d9d201395faa4b61a96c8"));
}

TEST(HkdfTest, Limits) {
  const auto prk = reloco::hkdf_extract({}, {});
  ASSERT_TRUE(prk);
  bytes out(8161);
  EXPECT_EQ(reloco::hkdf_expand(*prk, "x", room(out)).error(), error::invalid_argument);
  EXPECT_TRUE(reloco::hkdf_expand(*prk, "x", room(out).first(8160)));
  EXPECT_TRUE(reloco::hkdf_expand(*prk, "x", {}));
}

} // namespace
