// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// digest.hpp, with the crypto library that RELOCO_CRYPTO_* names, if any, and the built-in engine beside it.

#include <gtest/gtest.h>

#include <reloco/detail/crypto/soft_hash.hpp>
#include <reloco/digest.hpp>

#include <string>
#include <type_traits>
#include <vector>

namespace {

using reloco::span;
using reloco::string_view;
using reloco::detail::hash_kind;

span<const std::byte> bytes(const std::string &s) { return string_view(s.data(), s.size()).as_bytes(); }

std::string hex(span<const std::byte> b) {
  std::string out;
  for (const std::byte v : b) {
    constexpr string_view digits("0123456789abcdef");
    out += digits[std::to_integer<unsigned>(v) >> 4U];
    out += digits[std::to_integer<unsigned>(v) & 15U];
  }
  return out;
}
template <typename R> std::string hex_of(const R &r) { return r ? hex(r->as_span()) : "failed"; }

std::string soft(hash_kind kind, const std::string &data) {
  reloco::detail::soft_engine e;
  reloco::detail::soft_engine_512 large;
  reloco::array<std::byte, 64> out{};
  const span<std::byte> used = out.as_span().first(reloco::detail::hash_size(kind));
  if (used.size() > 32) {
    EXPECT_TRUE(large.begin(kind) && large.update(bytes(data)) && large.finish(used));
    return hex(used);
  }
  EXPECT_TRUE(e.begin(kind) && e.update(bytes(data)) && e.finish(used));
  return hex(used);
}
std::string soft_hmac(hash_kind kind, const std::string &key, const std::string &data) {
  reloco::detail::soft_engine e;
  reloco::detail::soft_engine_512 large;
  reloco::array<std::byte, 64> out{};
  const span<std::byte> used = out.as_span().first(reloco::detail::hash_size(kind));
  if (used.size() > 32) {
    EXPECT_TRUE(large.begin_keyed(kind, bytes(key)) && large.update(bytes(data)) && large.finish(used));
    return hex(used);
  }
  EXPECT_TRUE(e.begin_keyed(kind, bytes(key)) && e.update(bytes(data)) && e.finish(used));
  return hex(used);
}

static_assert(!std::is_copy_constructible_v<reloco::sha256_hasher> &&
              !std::is_move_constructible_v<reloco::sha256_hasher>);
static_assert(!std::is_default_constructible_v<reloco::hmac_sha256_hasher>); // a key is needed
static_assert(!std::is_constructible_v<reloco::sha256_hasher, span<const std::byte>>);

TEST(DigestTest, Library) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    RecordProperty("library", std::string(reloco::crypto_library().begin(), reloco::crypto_library().end()));
#ifdef RELOCO_TEST_CRYPTO_LIBRARY
  EXPECT_EQ(reloco::crypto_library(), string_view(RELOCO_TEST_CRYPTO_LIBRARY));
#else
  EXPECT_EQ(reloco::crypto_library(), string_view("built-in")); // nothing is chosen for the user
#endif
  }
}

struct known {
  std::string data, sha1, sha256;
};

TEST(DigestTest, KnownHashes) { // FIPS 180-4 and its examples
  const std::vector<known> all = {{"", "da39a3ee5e6b4b0d3255bfef95601890afd80709",
                                   "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"},
                                  {"abc", "a9993e364706816aba3e25717850c26c9cd0d89d",
                                   "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"},
                                  {"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
                                   "84983e441c3bd26ebaae4aa1f95129e5e54670f1",
                                   "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"},
                                  {std::string(1'000'000, 'a'), "34aa973cd4c4daa4f61eeb2bdbad27316534016f",
                                   "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"}};
  for (const known &k : all) {
    EXPECT_EQ(hex_of(reloco::sha1(bytes(k.data))), k.sha1);
    EXPECT_EQ(hex_of(reloco::sha256(bytes(k.data))), k.sha256);
    EXPECT_EQ(soft(hash_kind::sha1, k.data), k.sha1);
    EXPECT_EQ(soft(hash_kind::sha256, k.data), k.sha256);
  }
}

TEST(DigestTest, KnownTags) { // RFC 4231 and RFC 2202
  struct tag {
    std::string key, data, sha1, sha256;
  };
  const std::vector<tag> all = {{std::string(20, '\x0b'), "Hi There", "b617318655057264e28bc0b6fb378c8ef146be00",
                                 "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"},
                                {"Jefe", "what do ya want for nothing?", "effcdf6ae5eb2fa2d27416d5f184df9c259a7c79",
                                 "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"},
                                {std::string(131, '\xaa'), "Test Using Larger Than Block-Size Key - Hash Key First", "",
                                 "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54"},
                                {"", "", "fbdb1d1b18aa6c08324b7d64b71fb76370690e1d",
                                 "b613679a0814d9ec772f95d778c35fc5ff1697c493715653c6c712144292c5ad"}};
  for (const tag &t : all) {
    if (!t.sha1.empty()) {
      EXPECT_EQ(hex_of(reloco::hmac_sha1(bytes(t.key), bytes(t.data))), t.sha1);
      EXPECT_EQ(soft_hmac(hash_kind::sha1, t.key, t.data), t.sha1);
    }
    EXPECT_EQ(hex_of(reloco::hmac_sha256(bytes(t.key), bytes(t.data))), t.sha256);
    EXPECT_EQ(soft_hmac(hash_kind::sha256, t.key, t.data), t.sha256);
  }
}

TEST(DigestTest, KnownLargeHashes) { // FIPS 180-4
  struct large {
    std::string data, sha384, sha512;
  };
  const std::vector<large> all = {{"",
                                   "38b060a751ac96384cd9327eb1b1e36a21fdb71114be07434c0cc7bf63f6e1da"
                                   "274edebfe76f65fbd51ad2f14898b95b",
                                   "cf83e1357eefb8bdf1542850d66d8007d620e4050b5715dc83f4a921d36ce9ce"
                                   "47d0d13c5d85f2b0ff8318d2877eec2f63b931bd47417a81a538327af927da3e"},
                                  {"abc",
                                   "cb00753f45a35e8bb5a03d699ac65007272c32ab0eded1631a8b605a43ff5bed"
                                   "8086072ba1e7cc2358baeca134c825a7",
                                   "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
                                   "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f"},
                                  {std::string(1'000'000, 'a'),
                                   "9d0e1809716474cb086e834e310a4a1ced149e9c00f248527972cec5704c2a5b"
                                   "07b8b3dc38ecc4ebae97ddd87f3d8985",
                                   "e718483d0ce769644e2e42c7bc15b4638e1f98b13b2044285632a803afa973eb"
                                   "de0ff244877ea60a4cb0432ce577c31beb009c5c2c49aa2e4eadb217ad8cc09b"}};
  for (const large &k : all) {
    EXPECT_EQ(hex_of(reloco::sha384(bytes(k.data))), k.sha384);
    EXPECT_EQ(hex_of(reloco::sha512(bytes(k.data))), k.sha512);
    EXPECT_EQ(soft(hash_kind::sha384, k.data), k.sha384);
    EXPECT_EQ(soft(hash_kind::sha512, k.data), k.sha512);
  }
}

TEST(DigestTest, KnownLargeTags) { // RFC 4231
  struct tag {
    std::string key, data, sha384, sha512;
  };
  const std::vector<tag> all = {{std::string(20, '\x0b'), "Hi There",
                                 "afd03944d84895626b0825f4ab46907f15f9dadbe4101ec682aa034c7cebc59c"
                                 "faea9ea9076ede7f4af152e8b2fa9cb6",
                                 "87aa7cdea5ef619d4ff0b4241a1d6cb02379f4e2ce4ec2787ad0b30545e17cde"
                                 "daa833b7d6b8a702038b274eaea3f4e4be9d914eeb61f1702e696c203a126854"},
                                {"Jefe", "what do ya want for nothing?",
                                 "af45d2e376484031617f78d2b58a6b1b9c7ef464f5a01b47e42ec3736322445e"
                                 "8e2240ca5e69e2c78b3239ecfab21649",
                                 "164b7a7bfcf819e2e395fbe73b56e0a387bd64222e831fd610270cd7ea250554"
                                 "9758bf75c05a994a6d034f65f8f0e6fdcaeab1a34d4a6b4b636e070a38bce737"},
                                {std::string(131, '\xaa'), "Test Using Larger Than Block-Size Key - Hash Key First",
                                 "4ece084485813e9088d2c63a041bc5b44f9ef1012a2b588f3cd11f05033ac4c6"
                                 "0c2ef6ab4030fe8296248df163f44952",
                                 "80b24263c7c1a3ebb71493c1dd7be8b49b46d1f41b4aeec1121b013783f8f352"
                                 "6b56d037e05f2598bd0fd2215d6a1e5295e64f73f63f0aec8b915a985d786598"}};
  for (const tag &t : all) {
    EXPECT_EQ(hex_of(reloco::hmac_sha384(bytes(t.key), bytes(t.data))), t.sha384);
    EXPECT_EQ(hex_of(reloco::hmac_sha512(bytes(t.key), bytes(t.data))), t.sha512);
    EXPECT_EQ(soft_hmac(hash_kind::sha384, t.key, t.data), t.sha384);
    EXPECT_EQ(soft_hmac(hash_kind::sha512, t.key, t.data), t.sha512);
  }
}

TEST(DigestTest, EveryLengthAndSplit) { // around the ends of blocks, and against the built-in code
  std::string data;
  for (std::size_t n = 0; n < 300; ++n) {
    const std::string first = data.substr(0, n / 3);
    const std::string second = data.substr(n / 3);
    reloco::sha256_hasher h;
    EXPECT_EQ(hex_of(h.update(bytes(first)).update(string_view()).update(bytes(second)).finish()),
              soft(hash_kind::sha256, data));
    reloco::sha1_hasher h1;
    EXPECT_EQ(hex_of(h1.update(bytes(first)).update(bytes(second)).finish()), soft(hash_kind::sha1, data));
    reloco::hmac_sha256_hasher tag(bytes(data)); // the key in every length too
    EXPECT_EQ(hex_of(tag.update(bytes(first)).update(bytes(second)).finish()),
              soft_hmac(hash_kind::sha256, data, data));
    reloco::sha384_hasher h3;
    EXPECT_EQ(hex_of(h3.update(bytes(first)).update(bytes(second)).finish()), soft(hash_kind::sha384, data));
    reloco::hmac_sha512_hasher tag5(bytes(data));
    EXPECT_EQ(hex_of(tag5.update(bytes(first)).update(bytes(second)).finish()),
              soft_hmac(hash_kind::sha512, data, data));
    data += static_cast<char>(n * 7U);
  }
}

TEST(DigestTest, Unfinished) { // nothing leaks (LeakSanitizer)
  reloco::sha256_hasher nothing;
  reloco::sha256_hasher some;
  some.update(string_view("abc"));
  reloco::hmac_sha256_hasher tag(string_view("key").as_bytes());
  tag.update(string_view("abc"));
}

TEST(DigestDeathTest, OutOfOrder) {
  reloco::sha256_hasher h;
  ASSERT_TRUE(h.finish());
  EXPECT_DEATH((void)h.finish(), "");
  EXPECT_DEATH(h.update(string_view("x")), "");
}

} // namespace
