// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// ml_kem.hpp and ml_dsa.hpp, with a library that has them. What is expected is OpenSSL's.

#include <reloco/array.hpp>
#include <reloco/base64.hpp>
#include <reloco/digest.hpp>
#include <reloco/ml_dsa.hpp>
#include <reloco/ml_kem.hpp>
#include <reloco/string_view.hpp>

#include <cstddef>
#include <gtest/gtest.h>
#include <string>
#include <vector>

namespace {

using reloco::error;
using reloco::span;
using reloco::detail::kem_kind;
using reloco::detail::ml_dsa_kind;
using blob = std::vector<std::byte>;

template <std::size_t N> reloco::array<std::byte, N> counted() {
  reloco::array<std::byte, N> out{};
  for (std::size_t i = 0; i < N; ++i) {
    out[i] = static_cast<std::byte>(i);
  }
  return out;
}
std::string hash(span<const std::byte> data) {
  const auto digest = reloco::sha256(data);
  constexpr reloco::string_view digits = "0123456789abcdef";
  std::string out;
  if (digest) {
    for (const std::byte b : *digest) {
      const auto value = std::to_integer<unsigned>(b);
      out += digits[value >> 4U];
      out += digits[value & 15U];
    }
  }
  return out;
}

[[maybe_unused]] testing::AssertionResult is_hash(span<const std::byte> data, reloco::string_view want) {
  const std::string got = hash(data);
  return reloco::string_view(got.data(), got.size()) == want ? testing::AssertionSuccess()
                                                             : testing::AssertionFailure() << got;
}

struct expected_kem {
  reloco::string_view key;
  reloco::string_view ciphertext;
  reloco::string_view secret;
  reloco::string_view rejected; // what a changed ciphertext gives
};
// A template, so that nothing of it is made for a library without the algorithm.
template <kem_kind Kind> void test_kem(const expected_kem &want) {
  if constexpr (reloco::detail::kem_engine<Kind>::available) {
    using key_type = reloco::detail::kem_key<Kind>;
    const auto seed = counted<key_type::seed_size>();
    reloco::array<std::byte, 32> random{};
    random.fill(std::byte{7});
    key_type me(seed.as_span());
    blob key(key_type::public_key_size);
    blob ciphertext(key_type::ciphertext_size);
    ASSERT_TRUE(me.public_key(key));
    EXPECT_TRUE(is_hash(key, want.key));

    reloco::detail::kem_sender<Kind> other;
    const auto theirs = other.encapsulate(key, random.as_span(), ciphertext);
    ASSERT_TRUE(theirs);
    EXPECT_TRUE(is_hash(ciphertext, want.ciphertext));
    EXPECT_TRUE(is_hash(theirs->expose().as_span(), want.secret));
    const auto ours = me.decapsulate(ciphertext);
    ASSERT_TRUE(ours);
    EXPECT_TRUE(is_hash(ours->expose().as_span(), want.secret));
    ciphertext.at(3) ^= std::byte{1};
    const auto changed = me.decapsulate(ciphertext);
    ASSERT_TRUE(changed);
    EXPECT_TRUE(is_hash(changed->expose().as_span(), want.rejected));

    // wrong sizes, and a key with a number that is too large
    const span<std::byte> room(ciphertext);
    const span<std::byte> key_room(key);
    EXPECT_EQ(me.public_key(key_room.first(key.size() - 1)).error(), error::capacity_exceeded);
    EXPECT_EQ(me.decapsulate(room.first(room.size() - 1)).error(), error::invalid_argument);
    EXPECT_EQ(other.encapsulate(key, random.as_span(), room.first(room.size() - 1)).error(), error::capacity_exceeded);
    EXPECT_EQ(other.encapsulate(key_room.first(key.size() - 1), random.as_span(), room).error(),
              error::invalid_argument);
    EXPECT_EQ(other.encapsulate(key, random.as_span().first(31), room).error(), error::invalid_argument);
    key.at(0) = std::byte{0xFF};
    key.at(1) |= std::byte{0x0F};
    EXPECT_EQ(other.encapsulate(key, random.as_span(), room).error(), error::invalid_argument);
  } else {
    GTEST_SKIP() << "not in this library";
  }
}

TEST(MlKem, Kem512) {
  test_kem<kem_kind::ml_kem_512>({"3ae268dccc5456ac0d0f9b39257dc48fe081383b97c400512d712b739762daee",
                                  "94157cd9d53fd5f94bdf8a4dcaa7fa8121631d7d441cfd6d94ba182a2e57069b",
                                  "15e594104f7542c168bd7273a729b6f2ae40cc7de720c036aede25432e4238e2",
                                  "fc228ce4e10bf77d84ad494549427dc1ebf22632d0107d8f934c3f2df9e95f6f"});
}
TEST(MlKem, Kem768) {
  test_kem<kem_kind::ml_kem_768>({"0b7934c83125c788995e2ba6bd761e33046b3e40571be53e023309a29f398cc9",
                                  "5833ab0fd328b0bbc061f49fa4a9b0e823ef2ba4922af16c3eacd95bd5b427c9",
                                  "9f7e687874b20300b61e5419d3349eb306ebef630ecf99b9089609f82218dce5",
                                  "383cd3fcf6a60c5e4dc334a261e2a0f2f0c4002cfedc5b9338bd2b8d648cc4c7"});
}
TEST(MlKem, Kem1024) {
  test_kem<kem_kind::ml_kem_1024>({"c7b8fa0aa471d5ae18922d6ccad5b31e1d84f92ae723abfd13747018740a8530",
                                   "2712787dc049ad5929a3e280ffde30994cf558de4fb9bd6f735e38e7f8aa06ed",
                                   "5adcc050efbee3dcee2478d09ad144118a61d9091f1776e2915ec514b564d503",
                                   "0eae38b626f67ea14a8a456c5c04e0bf3fb35398374b1db500877d1076318655"});
}

// By OpenSSL, without random bytes, for "hello", with ML-DSA-44 and the seed below.
constexpr reloco::string_view signature_44 =
    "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";

template <ml_dsa_kind Kind> void test_ml_dsa(reloco::string_view key_hash, reloco::string_view given) {
  if constexpr (reloco::detail::ml_dsa_engine<Kind>::available) {
    using signer = reloco::detail::ml_dsa_signer<Kind>;
    const auto seed = counted<signer::seed_size>();
    signer me(seed.as_span());
    blob key(signer::public_key_size);
    blob signature(signer::signature_size);
    ASSERT_TRUE(me.public_key(key));
    EXPECT_TRUE(is_hash(key, key_hash));
    const span<const std::byte> message = reloco::string_view("hello").as_bytes();
    reloco::detail::ml_dsa_verifier<Kind> them;
    if (!given.empty()) {
      ASSERT_TRUE(reloco::base64_decode(given, signature));
      EXPECT_TRUE(them.verify(key, message, signature));
    }
    ASSERT_TRUE(me.sign(message, signature));
    EXPECT_TRUE(them.verify(key, message, signature));
    EXPECT_EQ(them.verify(key, message.first(4), signature).error(), error::security_violation);
    EXPECT_EQ(them.verify(key, message, span<std::byte>(signature).first(signature.size() - 1)).error(),
              error::security_violation);
    for (const std::size_t at : {std::size_t{0}, signature.size() / 2, signature.size() - 1}) {
      signature.at(at) ^= std::byte{1};
      EXPECT_EQ(them.verify(key, message, signature).error(), error::security_violation) << at;
      signature.at(at) ^= std::byte{1};
    }
    key.at(40) ^= std::byte{1};
    EXPECT_EQ(them.verify(key, message, signature).error(), error::security_violation);
    key.at(40) ^= std::byte{1};
    ASSERT_TRUE(me.sign({}, signature)); // nothing at all
    EXPECT_TRUE(them.verify(key, {}, signature));
    EXPECT_FALSE(them.verify(key, message, signature));
    EXPECT_EQ(me.sign(message, span<std::byte>(signature).first(signature.size() - 1)).error(),
              error::capacity_exceeded);
    const span<std::byte> key_room(key);
    EXPECT_EQ(me.public_key(key_room.first(key.size() - 1)).error(), error::capacity_exceeded);
  } else {
    GTEST_SKIP() << "not in this library";
  }
}

TEST(MlDsa, Dsa44) {
  test_ml_dsa<ml_dsa_kind::ml_dsa_44>("9f107644c1084526af3bc8098680b05499a2325a644e388fb4f970e058d19d46", signature_44);
}
TEST(MlDsa, Dsa65) {
  test_ml_dsa<ml_dsa_kind::ml_dsa_65>("d666806e11cee19a7c989f7445f90dd419cf4d2d51db8c0fdb4c0f0a542238c9", {});
}
TEST(MlDsa, Dsa87) {
  test_ml_dsa<ml_dsa_kind::ml_dsa_87>("91dc389cfaa01470b7f66eee45a4ae9026d154817c754dfe22298b3fa241ffcd", {});
}

} // namespace
