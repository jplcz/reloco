// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// hpke.hpp, with the crypto library that RELOCO_CRYPTO_* names, if any.

// CommonCrypto and CNG have no X25519, so there is nothing to test with these.
#if !defined(RELOCO_CRYPTO_COMMONCRYPTO) && !defined(RELOCO_CRYPTO_CNG)

#include <gtest/gtest.h>

#include <reloco/hex.hpp>
#include <reloco/hpke.hpp>

#include <cstdint>
#include <vector>

namespace {

using reloco::error;
using reloco::hpke_options;
using reloco::hpke_receiver;
using reloco::hpke_sender;
using reloco::span;
using reloco::string_view;
using reloco::x25519;
using bytes = std::vector<std::byte>;

span<const std::byte> view(const bytes &v RELOCO_LIFETIMEBOUND) { return {v.data(), v.size()}; }
span<std::byte> room(bytes &v RELOCO_LIFETIMEBOUND) { return {v.data(), v.size()}; }
bytes unhex(string_view text) {
  bytes out(text.size() / 2);
  EXPECT_TRUE(reloco::hex_decode(text, room(out)));
  return out;
}
template <std::size_t N> reloco::array<std::byte, N> fixed(string_view text) {
  reloco::array<std::byte, N> out{};
  EXPECT_TRUE(reloco::hex_decode(text, out.as_span()));
  return out;
}

/** The vectors of RFC 9180 (github.com/cfrg/draft-irtf-cfrg-hpke, test-vectors.json). */
struct RELOCO_POINTER sample {
  string_view info, receiver_secret, receiver_key, once_secret, start, sender_secret, sender_key, psk, psk_id;
  string_view text, header0, sealed0, header1, sealed1, purpose1, derived1, purpose2, derived2;
};
constexpr sample aes_128_gcm_mode_0{
    "4f6465206f6e2061204772656369616e2055726e",
    "4612c550263fc8ad58375df3f557aac531d26850903e55a9f23f21d8534e8ac8",
    "3948cfe0ad1ddb695d780e59077195da6c56506b027329794ab02bca80815c4d",
    "52c4a758a802cd8b936eceea314432798d5baf2d7e9235dc084ab1b9cfa2f736",
    "37fda3567bdbd628e88668c3c8d7e97d1d1253b6d4ea6d44c150f741f1bf4431",
    "",
    "",
    "",
    "",
    "4265617574792069732074727574682c20747275746820626561757479",
    "436f756e742d30",
    "f938558b5d72f1a23810b4be2ab4f84331acc02fc97babc53a52ae8218a355a96d8770ac83d07bea87e13c512a",
    "436f756e742d31",
    "af2d7e9ac9ae7e270f46ba1f975be53c09f8d875bdc8535458c2494e8a6eab251c03d0c22a56b8ca42c2063b84",
    "00",
    "2e8f0b54673c7029649d4eb9d5e33bf1872cf76d623ff164ac185da9e88c21a5",
    "54657374436f6e74657874",
    "e9e43065102c3836401bed8c3c3c75ae46be1639869391d62c61f1ec7af54931"};
constexpr sample aes_128_gcm_mode_1{
    "4f6465206f6e2061204772656369616e2055726e",
    "c5eb01eb457fe6c6f57577c5413b931550a162c71a03ac8d196babbd4e5ce0fd",
    "9fed7e8c17387560e92cc6462a68049657246a09bfa8ade7aefe589672016366",
    "463426a9ffb42bb17dbe6044b9abd1d4e4d95f9041cef0e99d7824eef2b6f588",
    "0ad0950d9fb9588e59690b74f1237ecdf1d775cd60be2eca57af5a4b0471c91b",
    "",
    "",
    "0247fd33b913760fa1fa51e1892d9f307fbe65eb171e8132c2af18555a738b82",
    "456e6e796e20447572696e206172616e204d6f726961",
    "4265617574792069732074727574682c20747275746820626561757479",
    "436f756e742d30",
    "e52c6fed7f758d0cf7145689f21bc1be6ec9ea097fef4e959440012f4feb73fb611b946199e681f4cfc34db8ea",
    "436f756e742d31",
    "49f3b19b28a9ea9f43e8c71204c00d4a490ee7f61387b6719db765e948123b45b61633ef059ba22cd62437c8ba",
    "00",
    "6a847261d8207fe596befb52928463881ab493da345b10e1dcc645e3b94e2d95",
    "54657374436f6e74657874",
    "8aff52b45a1be3a734bc7a41e20b4e055ad4c4d22104b0c20285a7c4302401cd"};
constexpr sample aes_128_gcm_mode_2{
    "4f6465206f6e2061204772656369616e2055726e",
    "fdea67cf831f1ca98d8e27b1f6abeb5b7745e9d35348b80fa407ff6958f9137e",
    "1632d5c2f71c2b38d0a8fcc359355200caa8b1ffdf28618080466c909cb69b2e",
    "ff4442ef24fbc3c1ff86375b0be1e77e88a0de1e79b30896d73411c5ff4c3518",
    "23fb952571a14a25e3d678140cd0e5eb47a0961bb18afcf85896e5453c312e76",
    "dc4a146313cce60a278a5323d321f051c5707e9c45ba21a3479fecdf76fc69dd",
    "8b0c70873dc5aecb7f9ee4e62406a397b350e57012be45cf53b7105ae731790b",
    "",
    "",
    "4265617574792069732074727574682c20747275746820626561757479",
    "436f756e742d30",
    "5fd92cc9d46dbf8943e72a07e42f363ed5f721212cd90bcfd072bfd9f44e06b80fd17824947496e21b680c141b",
    "436f756e742d31",
    "d3736bb256c19bfa93d79e8f80b7971262cb7c887e35c26370cfed62254369a1b52e3d505b79dd699f002bc8ed",
    "00",
    "25dfc004b0892be1888c3914977aa9c9bbaf2c7471708a49e1195af48a6f29ce",
    "54657374436f6e74657874",
    "5a0131813abc9a522cad678eb6bafaabc43389934adb8097d23c5ff68059eb64"};
constexpr sample aes_128_gcm_mode_3{
    "4f6465206f6e2061204772656369616e2055726e",
    "cb29a95649dc5656c2d054c1aa0d3df0493155e9d5da6d7e344ed8b6a64a9423",
    "1d11a3cd247ae48e901939659bd4d79b6b959e1f3e7d66663fbc9412dd4e0976",
    "14de82a5897b613616a00c39b87429df35bc2b426bcfd73febcb45e903490768",
    "820818d3c23993492cc5623ab437a48a0a7ca3e9639c140fe1e33811eb844b7c",
    "fc1c87d2f3832adb178b431fce2ac77c7ca2fd680f3406c77b5ecdf818b119f4",
    "2bfb2eb18fcad1af0e4f99142a1c474ae74e21b9425fc5c589382c69b50cc57e",
    "0247fd33b913760fa1fa51e1892d9f307fbe65eb171e8132c2af18555a738b82",
    "456e6e796e20447572696e206172616e204d6f726961",
    "4265617574792069732074727574682c20747275746820626561757479",
    "436f756e742d30",
    "a84c64df1e11d8fd11450039d4fe64ff0c8a99fca0bd72c2d4c3e0400bc14a40f27e45e141a24001697737533e",
    "436f756e742d31",
    "4d19303b848f424fc3c3beca249b2c6de0a34083b8e909b6aa4c3688505c05ffe0c8f57a0a4c5ab9da127435d9",
    "00",
    "52e51ff7d436557ced5265ff8b94ce69cf7583f49cdb374e6aad801fc063b010",
    "54657374436f6e74657874",
    "a30c20370c026bbea4dca51cb63761695132d342bae33a6a11527d3e7679436d"};
constexpr sample aes_256_gcm_mode_0{
    "4f6465206f6e2061204772656369616e2055726e",
    "497b4502664cfea5d5af0b39934dac72242a74f8480451e1aee7d6a53320333d",
    "430f4b9859665145a6b1ba274024487bd66f03a2dd577d7753c68d7d7d00c00c",
    "179d4b53b6365c45b600c4163b61d95cbc2f4d9e36f1695558dce265ab8bab11",
    "6c93e09869df3402d7bf231bf540fadd35cd56be14f97178f0954db94b7fc256",
    "",
    "",
    "",
    "",
    "4265617574792069732074727574682c20747275746820626561757479",
    "436f756e742d30",
    "e5d84cd531cfb583096e7cfa9641bd3079cf3a91cda813c52deb5f512be9931980a41de125a925cdad859d5b7a",
    "436f756e742d31",
    "2c43aff25343fdbff864506f0818b9d87df84ea01b1a2144d23b4d40c26bf655fdf197fe40297a8aebeed5cc2d",
    "00",
    "04d3cb6cc116b28ffd22ad5bc276c60d31fec71ceb87ae24db811c64b7507339",
    "54657374436f6e74657874",
    "7c5ded445732c14fe09727d29b4251c0fd38455fe8440571e687f0886aac94d2"};
constexpr sample chacha20_poly1305_mode_3{
    "4f6465206f6e2061204772656369616e2055726e",
    "7b36a42822e75bf3362dfabbe474b3016236408becb83b859a6909e22803cb0c",
    "a5099431c35c491ec62ca91df1525d6349cb8aa170c51f9581f8627be6334851",
    "5e6dd73e82b856339572b7245d3cbb073a7561c0bee52873490e305cbb710410",
    "656a2e00dc9990fd189e6e473459392df556e9a2758754a09db3f51179a3fc02",
    "90761c5b0a7ef0985ed66687ad708b921d9803d51637c8d1cb72d03ed0f64418",
    "3ac5bd4dd66ff9f2740bef0d6ccb66daa77bff7849d7895182b07fb74d087c45",
    "0247fd33b913760fa1fa51e1892d9f307fbe65eb171e8132c2af18555a738b82",
    "456e6e796e20447572696e206172616e204d6f726961",
    "4265617574792069732074727574682c20747275746820626561757479",
    "436f756e742d30",
    "9aa52e29274fc6172e38a4461361d2342585d3aeec67fb3b721ecd63f059577c7fe886be0ede01456ebc67d597",
    "436f756e742d31",
    "59460bacdbe7a920ef2806a74937d5a691d6d5062d7daafcad7db7e4d8c649adffe575c1889c5c2e3a49af8e3e",
    "00",
    "ed7ff5ca40a3d84561067ebc8e01702bc36cf1eb99d42a92004642b9dfaadd37",
    "54657374436f6e74657874",
    "d3bae066aa8da27d527d85c040f7dd6ccb60221c902ee36a82f70bcd62a60ee4"};

/** Encrypts in place; the text and its tag behind it. */
template <typename Aead> bytes seal(hpke_sender<Aead> &s, string_view text, string_view header) {
  bytes data = unhex(text);
  const auto tag = s.seal(room(data), view(unhex(header)));
  EXPECT_TRUE(tag);
  if (tag) {
    for (const std::byte b : *tag) {
      data.push_back(b);
    }
  }
  return data;
}
template <typename Aead> reloco::result<bytes> open(hpke_receiver<Aead> &r, string_view sealed, string_view header) {
  bytes data = unhex(sealed.substr(0, sealed.size() - 32));
  const auto done = r.open(room(data), view(unhex(header)), fixed<16>(sealed.substr(sealed.size() - 32)));
  if (!done) {
    return reloco::unexpected(done.error());
  }
  return data;
}

template <typename Aead> void check(const sample &v) {
  const bytes info = unhex(v.info);
  const bytes psk = unhex(v.psk);
  const bytes psk_id = unhex(v.psk_id);
  const hpke_options options{view(info), view(psk), view(psk_id)};
  const auto start = fixed<32>(v.start);

  hpke_sender<Aead> sender;
  if (v.sender_secret.empty()) {
    EXPECT_EQ(sender.begin(fixed<32>(v.receiver_key), view(unhex(v.once_secret)), options).value(), start);
  } else {
    x25519 me(view(unhex(v.sender_secret)));
    EXPECT_EQ(sender.begin(fixed<32>(v.receiver_key), view(unhex(v.once_secret)), options, me).value(), start);
  }
  EXPECT_EQ(seal(sender, v.text, v.header0), unhex(v.sealed0));
  EXPECT_EQ(seal(sender, v.text, v.header1), unhex(v.sealed1));
  EXPECT_EQ(sender.count(), 2U);

  x25519 me(view(unhex(v.receiver_secret)));
  hpke_receiver<Aead> receiver;
  if (v.sender_key.empty()) {
    ASSERT_TRUE(receiver.begin(me, start, options));
  } else {
    const auto from = fixed<32>(v.sender_key);
    ASSERT_TRUE(receiver.begin(me, start, options, from));
  }
  // What is out of order fails, and does not count.
  EXPECT_EQ(open(receiver, v.sealed1, v.header1).error(), error::security_violation);
  EXPECT_EQ(open(receiver, v.sealed0, v.header1).error(), error::security_violation);
  EXPECT_EQ(open(receiver, v.sealed0, v.header0).value(), unhex(v.text));
  EXPECT_EQ(open(receiver, v.sealed1, v.header1).value(), unhex(v.text));

  bytes derived(32);
  EXPECT_TRUE(sender.derive(view(unhex(v.purpose1)), room(derived)));
  EXPECT_EQ(derived, unhex(v.derived1));
  EXPECT_TRUE(receiver.derive(view(unhex(v.purpose2)), room(derived)));
  EXPECT_EQ(derived, unhex(v.derived2));
}

/** Without a crypto library, there is only ChaCha20-Poly1305. */
template <reloco::detail::aead_kind Kind> void check_if(const sample &v) {
  if constexpr (reloco::detail::aead_engine::supports(Kind)) {
    check<reloco::detail::aead<Kind>>(v);
  } else {
    GTEST_SKIP() << "no such cipher";
  }
}

TEST(Hpke, Aes128Mode0) { check_if<reloco::detail::aead_kind::aes_128_gcm>(aes_128_gcm_mode_0); }
TEST(Hpke, Aes128Mode1) { check_if<reloco::detail::aead_kind::aes_128_gcm>(aes_128_gcm_mode_1); }
TEST(Hpke, Aes128Mode2) { check_if<reloco::detail::aead_kind::aes_128_gcm>(aes_128_gcm_mode_2); }
TEST(Hpke, Aes128Mode3) { check_if<reloco::detail::aead_kind::aes_128_gcm>(aes_128_gcm_mode_3); }
TEST(Hpke, Aes256Mode0) { check_if<reloco::detail::aead_kind::aes_256_gcm>(aes_256_gcm_mode_0); }
TEST(Hpke, ChaCha20Mode3) { check_if<reloco::detail::aead_kind::chacha20_poly1305>(chacha20_poly1305_mode_3); }

TEST(Hpke, WhatIsWrong) {
  using aead = reloco::chacha20_poly1305;
  const sample &v = chacha20_poly1305_mode_3;
  const auto key = fixed<32>(v.receiver_key);
  const bytes random = unhex(v.once_secret);
  bytes data(5);
  hpke_sender<aead> s;
  EXPECT_EQ(s.seal(room(data)).error(), error::not_initialized);
  EXPECT_EQ(s.derive({}, room(data)).error(), error::not_initialized);
  EXPECT_EQ(s.begin(key, view(random).first(31)).error(), error::invalid_argument);
  EXPECT_EQ(s.begin(reloco::x25519_public_key{}, view(random)).error(), error::security_violation);
  EXPECT_EQ(s.begin(key, view(random), {{}, view(random), {}}).error(), error::invalid_argument);
  EXPECT_EQ(s.begin(key, view(random), {{}, {}, view(random)}).error(), error::invalid_argument);
  EXPECT_EQ(s.begin(key, view(random), {{}, view(random).first(31), view(random)}).error(), error::invalid_argument);
  EXPECT_EQ(s.seal(room(data)).error(), error::not_initialized);

  const auto start = s.begin(key, view(random));
  ASSERT_TRUE(start);
  bytes large(8161);
  EXPECT_EQ(s.derive({}, room(large)).error(), error::invalid_argument);
  EXPECT_TRUE(s.derive({}, room(large).first(8160)));
  const auto tag = s.seal(room(data));
  ASSERT_TRUE(tag);

  x25519 me(view(unhex(v.receiver_secret)));
  hpke_receiver<aead> r;
  EXPECT_EQ(r.open(room(data), {}, *tag).error(), error::not_initialized);
  EXPECT_EQ(r.begin(me, reloco::x25519_public_key{}).error(), error::security_violation);
  // Another purpose, another sender, another receiver.
  bytes copy = data;
  ASSERT_TRUE(r.begin(me, *start, {view(random), {}, {}}));
  EXPECT_EQ(r.open(room(copy), {}, *tag).error(), error::security_violation);
  copy = data;
  ASSERT_TRUE(r.begin(me, *start, {}, key));
  EXPECT_EQ(r.open(room(copy), {}, *tag).error(), error::security_violation);
  copy = data;
  x25519 other(view(random));
  ASSERT_TRUE(r.begin(other, *start));
  EXPECT_EQ(r.open(room(copy), {}, *tag).error(), error::security_violation);
  copy = data;
  ASSERT_TRUE(r.begin(me, *start));
  EXPECT_TRUE(r.open(room(copy), {}, *tag));
  EXPECT_EQ(copy, bytes(5));
}

} // namespace

#endif
