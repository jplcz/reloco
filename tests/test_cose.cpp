// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// cbor_item.hpp, cose.hpp and cwt.hpp, with the crypto library that RELOCO_CRYPTO_* names, if any. The messages are
// from RFC 8392, or made with Python's `cryptography`.

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/cbor_item.hpp>
#include <reloco/lifetime.hpp>
#if !defined(RELOCO_CRYPTO_COMMONCRYPTO)
#include <reloco/cose.hpp>
#include <reloco/cwt.hpp>

#include "system_crypto.hpp"
#endif

#include <string>
#include <vector>

namespace cose_tests {

using reloco::cbor_item_reader;
using reloco::cbor_item_writer;
using reloco::cbor_kind;
using reloco::error;
using reloco::span;
using reloco::string_view;
using bytes = std::vector<std::byte>;

span<std::byte> room(bytes &v RELOCO_LIFETIMEBOUND) { return {v.data(), v.size()}; }
span<const std::byte> view(const bytes &v RELOCO_LIFETIMEBOUND) { return {v.data(), v.size()}; }
bytes copy(span<const std::byte> v) {
  bytes out;
  for (const std::byte b : v) {
    out.push_back(b);
  }
  return out;
}
unsigned digit(char c) { return static_cast<unsigned>(c <= '9' ? c - '0' : c - 'a' + 10); }
bytes unhex(string_view s) {
  bytes out;
  for (std::size_t i = 0; i + 1 < s.size(); i += 2) {
    out.push_back(static_cast<std::byte>(digit(s[i]) << 4U | digit(s[i + 1])));
  }
  return out;
}
bytes counted(std::size_t size) {
  bytes out;
  for (std::size_t i = 0; i < size; ++i) {
    out.push_back(static_cast<std::byte>(i));
  }
  return out;
}

error problem(string_view hex) {
  const bytes in = unhex(hex);
  cbor_item_reader r(view(in));
  const auto i = r.next();
  EXPECT_FALSE(i.has_value());
  EXPECT_EQ(r.rest().size(), in.size());
  error e = error::not_found;
  if (!i) {
    e = i.error();
  }
  return e;
}

TEST(CborItem, ReadsWhatItWrote) {
  reloco::array<std::byte, 128> out{};
  const bytes two = unhex("0102");
  cbor_item_writer w(out.as_span());
  w.map(3).integer(1).integer(-500).text("k").array(2).bytes(view(two)).boolean(true).integer(-3).tag(300).null();
  w.integer(~std::uint64_t{0}).integer(std::int8_t{-1});
  const auto written = w.finish();
  ASSERT_TRUE(written.has_value());
  EXPECT_EQ(copy(*written), unhex("a3013901f3616b82420102f522d9012cf61bffffffffffffffff20"));

  cbor_item_reader all(*written);
  auto map = all.map();
  ASSERT_TRUE(map.has_value());
  EXPECT_EQ(map->unsigned_integer().value_or(0), 1U);
  EXPECT_EQ(map->text().error(), error::bad_message);
  EXPECT_EQ(map->integer().value_or(0), -500);
  EXPECT_EQ(map->text().value_or(""), "k");
  auto list = map->array();
  ASSERT_TRUE(list.has_value());
  EXPECT_EQ(copy(list->bytes().value_or({})), two);
  EXPECT_TRUE(list->boolean().value_or(false));
  EXPECT_TRUE(list->finish().has_value());
  EXPECT_EQ(map->integer().value_or(0), -3);
  EXPECT_EQ(map->tag().value_or(0), 300U);
  EXPECT_TRUE(map->next_is_null());
  EXPECT_FALSE(map->finish().has_value());
  EXPECT_TRUE(map->next().has_value());
  EXPECT_TRUE(map->finish().has_value());
  EXPECT_EQ(all.integer().error(), error::out_of_range);
  EXPECT_EQ(all.unsigned_integer().value_or(0), ~std::uint64_t{0});
  EXPECT_EQ(all.integer().value_or(0), -1);
  EXPECT_TRUE(all.at_end());
  EXPECT_EQ(all.next().error(), error::bad_message);
}

TEST(CborItem, WrapsAndRunsOutOfRoom) {
  reloco::array<std::byte, 40> out{};
  cbor_item_writer w(out.as_span());
  const std::size_t from = w.array(1).size();
  const bytes long_one = counted(30);
  w.bytes(view(long_one)).wrap(from);
  const auto written = w.finish();
  ASSERT_TRUE(written.has_value());
  EXPECT_EQ(written->size(), 35U);
  cbor_item_reader r(*written);
  auto inner = r.array();
  ASSERT_TRUE(inner.has_value());
  auto wrapped = inner->wrapped();
  ASSERT_TRUE(wrapped.has_value());
  EXPECT_EQ(copy(wrapped->bytes().value_or({})), long_one);
  EXPECT_EQ(w.bytes(view(long_one)).finish().error(), error::capacity_exceeded);
  EXPECT_EQ(w.integer(1).finish().error(), error::capacity_exceeded); // and it stays so
}

TEST(CborItem, RefusesWhatIsNone) {
  EXPECT_EQ(problem(""), error::bad_message);
  EXPECT_EQ(problem("18"), error::bad_message);
  EXPECT_EQ(problem("1c"), error::bad_message);
  EXPECT_EQ(problem("4201"), error::bad_message);
  EXPECT_EQ(problem("8201"), error::bad_message);
  EXPECT_EQ(problem("a101"), error::bad_message);
  EXPECT_EQ(problem("a20102"), error::bad_message);
  EXPECT_EQ(problem("c1"), error::bad_message);
  EXPECT_EQ(problem("f814"), error::bad_message);
  EXPECT_EQ(problem("ff"), error::bad_message);
  EXPECT_EQ(problem("1f"), error::bad_message);
  EXPECT_EQ(problem("9fff"), error::unsupported_operation);
  EXPECT_EQ(problem("825f4100ff01"), error::unsupported_operation);
  EXPECT_EQ(problem("bbffffffffffffffff0102"), error::bad_message); // twice the count is more than 64 bits
  EXPECT_EQ(problem("9bffffffffffffffff0102"), error::bad_message);
  EXPECT_EQ(problem("5bffffffffffffffff0102"), error::bad_message);
  bytes deep(100'000, std::byte{0x81}); // no recursion
  EXPECT_FALSE(cbor_item_reader(view(deep)).next().has_value());
  deep.push_back(std::byte{1});
  EXPECT_TRUE(cbor_item_reader(view(deep)).next().has_value());

  const bytes not_utf8 = unhex("61ff");
  cbor_item_reader r(view(not_utf8));
  EXPECT_EQ(r.text().error(), error::bad_message);
  EXPECT_TRUE(r.next().has_value());

  const bytes fraction = unhex("fb3ff0000000000000");
  const auto f = cbor_item_reader(view(fraction)).next();
  ASSERT_TRUE(f.has_value());
  EXPECT_EQ(f->kind, cbor_kind::floating);
  EXPECT_EQ(f->value, 0x3FF0000000000000U);
  EXPECT_EQ(f->content.size(), 8U);
}

#if !defined(RELOCO_CRYPTO_COMMONCRYPTO)

using reloco::cose_algorithm;
using reloco::cose_kind;
using reloco::cose_message;
using reloco::cose_options;
using reloco::detail::aead_kind;
using reloco::detail::pk_kind;

const bytes content = unhex("546869732069732074686520636f6e74656e742e"); // "This is the content."
const bytes aad = unhex("112233");
const bytes secret = counted(32);

constexpr string_view signed_plain = "d28443a10127a10442313154546869732069732074686520636f6e74656e742e58400b497547d7a31"
                                     "db87246c70e380b31b3f1d76f4ffa640a76"
                                     "c92baf6bb610091fd2845cecd1a9f1aca90dcf7c98a7be5b19543235328a8f9e6503559c8060920e";
constexpr string_view signed_detached = "d83dd28446a2012703183ca0f658400aa832e59d86cac21a2b33cde15ebb15f0c3beca9ca9996b"
                                        "33906c325b4c0bb8a02f6e65d1fbfbc11eb637"
                                        "87f0e6f06ad0d76cef04b3110240f09ec65718890f";

template <pk_kind Kind> void ed25519_messages() {
  if constexpr (reloco::detail::pk_engine<Kind>::signs) {
    reloco::detail::signer<Kind> me(view(secret));
    bytes out(200);
    bytes work(reloco::cose_work_size(content.size(), aad.size()));
    const bytes id = unhex("3131");
    cose_options options;
    options.key_id = view(id);
    const auto sent = reloco::cose_sign1(me, view(content), room(out), room(work), options);
    ASSERT_TRUE(sent.has_value());
    EXPECT_EQ(copy(*sent), unhex(signed_plain));
    const std::size_t sent_size = sent->size();

    const auto m = cose_message::parse(*sent);
    ASSERT_TRUE(m.has_value());
    EXPECT_EQ(m->kind(), cose_kind::sign1);
    EXPECT_EQ(m->algorithm(), cose_algorithm::eddsa);
    EXPECT_EQ(copy(m->key_id()), id);
    EXPECT_FALSE(m->is_cwt());
    const auto key = me.public_key();
    ASSERT_TRUE(key.has_value());
    reloco::detail::verifier<Kind> them(*key);
    const auto got = reloco::cose_verify1(*m, them, room(work));
    ASSERT_TRUE(got.has_value());
    EXPECT_EQ(copy(*got), content);
    EXPECT_EQ(reloco::cose_verify1(*m, them, room(work), view(aad)).error(), error::security_violation);
    EXPECT_EQ(reloco::cose_verify1(*m, them, room(work), {}, view(content)).error(), error::invalid_argument);
    EXPECT_EQ(reloco::cose_verify1(*m, them, room(work).first(20)).error(), error::capacity_exceeded);
    EXPECT_EQ(reloco::cose_verify_mac0(*m, view(secret)).error(), error::invalid_argument);

    bytes other(200);
    options = {};
    options.aad = view(aad);
    options.content_type = 60;
    options.detached = true;
    options.cwt = true;
    const auto alone = reloco::cose_sign1(me, view(content), room(other), room(work), options);
    ASSERT_TRUE(alone.has_value());
    EXPECT_EQ(copy(*alone), unhex(signed_detached));
    const auto d = cose_message::parse(*alone);
    ASSERT_TRUE(d.has_value());
    EXPECT_TRUE(d->is_cwt() && d->is_detached());
    EXPECT_EQ(d->content_type(), 60);
    EXPECT_EQ(copy(reloco::cose_verify1(*d, them, room(work), view(aad), view(content)).value_or({})), content);
    EXPECT_EQ(reloco::cose_verify1(*d, them, room(work), view(aad)).error(), error::security_violation);

    // every byte counts
    const bytes good = unhex(signed_plain);
    for (std::size_t i = 0; i < good.size(); ++i) {
      if (i >= 7 && i < 13) {
        continue; // the key id and what is around it, which is not protected
      }
      bytes bad = good;
      bad.at(i) ^= std::byte{1};
      const auto b = cose_message::parse(view(bad));
      EXPECT_FALSE(b.has_value() && reloco::cose_verify1(*b, them, room(work)).has_value()) << i;
    }
    for (std::size_t size = 0; size < sent_size; ++size) {
      reloco::array<std::byte, 128> small{};
      EXPECT_FALSE(cose_message::parse(view(good).first(size)).has_value());
      EXPECT_FALSE(reloco::cose_sign1(me, view(content), small.as_span().first(size), room(work)).has_value() &&
                   size < sent_size - 4);
    }
  } else {
    GTEST_SKIP() << "the library has no Ed25519";
  }
}
TEST(Cose, Ed25519) { ed25519_messages<pk_kind::ed25519>(); }

constexpr string_view token = "d28443a10126a104524173796d6d657472696345434453413235365850a70175636f61703a2f2f61732e6578"
                              "616d706c652e636f6d02656572696b"
                              "77037818636f61703a2f2f6c696768742e6578616d706c652e636f6d041a5612aeb0051a5610d9f0061a5610"
                              "d9f007420b7158405427c1ff28d23f"
                              "bad1f29c4c7c6a555e601d6fa29f9179bc3d7438bacaca5acd08c8d4d4f96131680c429a01f85951ecee743a"
                              "52b9b63632c57209120e1c9e30";
template <pk_kind Kind> void p256_messages() {
  if constexpr (reloco::detail::pk_engine<Kind>::verifies) {
    // RFC 8392, A.3 with the key of A.2.3
    reloco::detail::pk_public_key<Kind> key{};
    key[0] = std::byte{4};
    key.as_span().subspan(1).copy_from(view(unhex("143329cce7868e416927599cf65a34f3ce2ffda55a7eca69ed8919a394d42f0f"
                                                  "60f7f1a780d8a783bfb7a2dd6b2796e8128dbbcef9d3d168db9529971a36e7b9")));
    reloco::detail::verifier<Kind> authority(key);
    const bytes all = unhex(token);
    const auto m = cose_message::parse(view(all));
    ASSERT_TRUE(m.has_value());
    EXPECT_EQ(m->algorithm(), cose_algorithm::es256);
    const auto got = reloco::cose_verify1(*m, authority);
    ASSERT_TRUE(got.has_value());
    const auto claims = reloco::cwt_claims::parse(*got);
    ASSERT_TRUE(claims.has_value());
    EXPECT_EQ(claims->subject, "erikw");

    bytes bad = all;
    bad.at(bad.size() - 1) ^= std::byte{1};
    const auto b = cose_message::parse(view(bad));
    ASSERT_TRUE(b.has_value());
    EXPECT_EQ(reloco::cose_verify1(*b, authority).error(), error::security_violation);
  } else {
    GTEST_SKIP() << "the library has no ECDSA";
  }
  if constexpr (reloco::detail::pk_engine<Kind>::signs) {
    reloco::detail::signer<Kind> me(view(secret));
    const auto key = me.public_key();
    ASSERT_TRUE(key.has_value());
    bytes out(200);
    const auto sent = reloco::cose_sign1(me, view(content), room(out));
    ASSERT_TRUE(sent.has_value());
    const auto m = cose_message::parse(*sent);
    ASSERT_TRUE(m.has_value());
    reloco::detail::verifier<Kind> them(*key);
    EXPECT_EQ(copy(reloco::cose_verify1(*m, them).value_or({})), content);
  }
}
template <pk_kind Kind> void p384_messages() {
  if constexpr (reloco::detail::pk_engine<Kind>::signs) {
    bytes long_secret = secret;
    long_secret.resize(48, std::byte{7});
    reloco::detail::signer<Kind> me(view(long_secret));
    const auto key = me.public_key();
    ASSERT_TRUE(key.has_value());
    bytes out(content.size() + reloco::cose_overhead());
    const auto sent = reloco::cose_sign1(me, view(content), room(out));
    ASSERT_TRUE(sent.has_value());
    const auto m = cose_message::parse(*sent);
    ASSERT_TRUE(m.has_value());
    EXPECT_EQ(m->algorithm(), cose_algorithm::es384);
    EXPECT_EQ(m->signature().size(), 96U);
    reloco::detail::verifier<Kind> them(*key);
    EXPECT_EQ(copy(reloco::cose_verify1(*m, them).value_or({})), content);
    bytes changed = copy(*sent);
    changed.at(changed.size() - 1) ^= std::byte{1};
    const auto bad = cose_message::parse(view(changed));
    ASSERT_TRUE(bad.has_value());
    EXPECT_EQ(reloco::cose_verify1(*bad, them).error(), error::security_violation);
  } else {
    GTEST_SKIP() << "the library cannot sign with P-384";
  }
}
TEST(Cose, EcdsaP384) { p384_messages<pk_kind::ecdsa_p384>(); }
TEST(Cose, EcdsaP256) { p256_messages<pk_kind::ecdsa_p256>(); }

TEST(Cose, Mac) {
  const auto want = unhex(
      "d18443a10105a054546869732069732074686520636f6e74656e742e58208820b2c26853c628014c398d3b12a52c630ef18593f95b9f5b"
      "ad9451d0b7c8e9");
  bytes out(100);
  cose_options options;
  options.aad = view(aad);
  const auto sent = reloco::cose_mac0(view(secret), view(content), room(out), options);
  ASSERT_TRUE(sent.has_value());
  EXPECT_EQ(copy(*sent), want);
  auto m = cose_message::parse(*sent);
  ASSERT_TRUE(m.has_value());
  EXPECT_EQ(copy(reloco::cose_verify_mac0(*m, view(secret), view(aad)).value_or({})), content);
  EXPECT_EQ(reloco::cose_verify_mac0(*m, view(secret)).error(), error::security_violation);
  EXPECT_EQ(reloco::cose_verify_mac0(*m, view(content), view(aad)).error(), error::security_violation);
  EXPECT_EQ(reloco::cose_verify_mac0(*m, {}, view(aad)).error(), error::invalid_argument);
  // a short tag has to be asked for
  EXPECT_EQ(reloco::cose_verify_mac0(*m, view(secret), view(aad), {}, cose_algorithm::hmac_256_64).error(),
            error::security_violation);

  // RFC 8392, A.4
  const bytes key = unhex("403697de87af64611c1d32a05dab0fe1fcb715a86ab435f1ec99192d79569388");
  const bytes signed_token = unhex(token);
  const auto t = cose_message::parse(view(signed_token));
  ASSERT_TRUE(t.has_value());
  bytes short_out(200);
  const auto short_one =
      reloco::cose_mac0(view(key), t->unchecked_payload(), room(short_out), {}, cose_algorithm::hmac_256_64);
  ASSERT_TRUE(short_one.has_value());
  m = cose_message::parse(*short_one);
  ASSERT_TRUE(m.has_value());
  EXPECT_EQ(copy(m->signature()), unhex("093101ef6d789200"));
  EXPECT_TRUE(reloco::cose_verify_mac0(*m, view(key), {}, {}, cose_algorithm::hmac_256_64).has_value());
  EXPECT_EQ(reloco::cose_verify_mac0(*m, view(key)).error(), error::security_violation);
}

template <aead_kind Kind> void encrypted(const bytes &want, const cose_options &options) {
  if constexpr (reloco::detail::aead_engine::supports(Kind)) {
    using cipher = reloco::detail::aead<Kind>;
    cipher box(view(secret).first(cipher::key_size));
    reloco::aead_nonce nonce{};
    nonce.as_span().copy_from(view(counted(12)));
    bytes out(100);
    bytes work(reloco::cose_work_size(0, aad.size()));
    const auto sent = reloco::cose_encrypt0(box, nonce, view(content), room(out), room(work), options);
    ASSERT_TRUE(sent.has_value());
    EXPECT_EQ(copy(*sent), want);
    const auto m = cose_message::parse(*sent);
    ASSERT_TRUE(m.has_value());
    bytes plain(content.size());
    const auto got = reloco::cose_decrypt0(*m, box, room(plain), room(work), options.aad);
    ASSERT_TRUE(got.has_value());
    EXPECT_EQ(plain, content);
    EXPECT_EQ(reloco::cose_decrypt0(*m, box, room(plain).first(5), room(work), options.aad).error(),
              error::capacity_exceeded);
    EXPECT_EQ(reloco::cose_decrypt0(*m, box, room(plain), room(work), view(content)).error(),
              error::security_violation);
    EXPECT_EQ(plain, bytes(content.size()));
    EXPECT_EQ(reloco::cose_encrypt0(box, nonce, view(content), room(out).first(50), room(work)).error(),
              error::capacity_exceeded);
    bytes tiny(5);
    EXPECT_EQ(reloco::cose_encrypt0(box, nonce, view(content), room(out), room(tiny)).error(),
              error::capacity_exceeded);
  } else {
    GTEST_SKIP() << "the library has not this cipher";
  }
}
TEST(Cose, ChaCha20) {
  if (!system_has_chacha20()) {
    GTEST_SKIP() << "this system has no ChaCha20-Poly1305";
  }
  const bytes id = unhex("3131");
  cose_options options;
  options.key_id = view(id);
  options.aad = view(aad);
  encrypted<aead_kind::chacha20_poly1305>(
      unhex("d08344a1011818a204423131054c000102030405060708090a0b5824dd936173097ed660c3"
            "eb5ad3fb726017ac1ec6c926de6db0ba3fd64c053fe62373f96ac4"),
      options);
}
TEST(Cose, AesGcm) {
  encrypted<aead_kind::aes_128_gcm>(
      unhex("d08343a10101a1054c000102030405060708090a0b5824c704cebd467284743fba04aa55cc1e7cd64"
            "86ec806a07d7f01167effa1c95a2774bcbe68"),
      {});
}

error refused(string_view hex) {
  const bytes in = unhex(hex);
  const auto m = cose_message::parse(view(in));
  error e = error::not_found;
  if (!m) {
    e = m.error();
  }
  return e;
}
TEST(Cose, RefusesWrongMessages) {
  EXPECT_EQ(refused("d28443a10126a0410040"), error::not_found);               // a good one
  EXPECT_EQ(refused("8443a10126a0410040"), error::bad_message);               // no tag
  EXPECT_EQ(refused("d8628443a10126a0410040"), error::unsupported_operation); // several signers
  EXPECT_EQ(refused("d28443a10126a041004000"), error::bad_message);           // more after it
  EXPECT_EQ(refused("d28543a10126a041004000"), error::bad_message);
  EXPECT_EQ(refused("d28343a10126a04100"), error::bad_message);
  EXPECT_EQ(refused("d28444a1012600a0410040"), error::bad_message); // more in the header
  EXPECT_EQ(refused("d2844101a0410040"), error::bad_message);
  EXPECT_EQ(refused("d28445a201260126a0410040"), error::bad_message); // alg twice
  EXPECT_EQ(refused("d28443a10126a10127410040"), error::bad_message); // here and there
  EXPECT_EQ(refused("d28443a10126a2616101616102410040"), error::bad_message);
  EXPECT_EQ(refused("d28443a10126a1410101410040"), error::bad_message);
  EXPECT_EQ(refused("d28443a10126a10401410040"), error::bad_message);   // a key id that is a number
  EXPECT_EQ(refused("d28443a10126a1028101410040"), error::bad_message); // crit has to be protected
  EXPECT_EQ(refused("d28445a201260280a0410040"), error::bad_message);   // and not empty
  EXPECT_EQ(refused("d28446a20126028107a0410040"), error::bad_message); // and name what is there

  bytes in = unhex("8443a10126a0410040");
  EXPECT_TRUE(cose_message::parse(view(in), cose_kind::sign1).has_value());
  in = unhex("d28443a10126a0410040");
  EXPECT_EQ(cose_message::parse(view(in), cose_kind::mac0).error(), error::bad_message);

  in = unhex("d28440a10126410040"); // the algorithm is not protected
  auto m = cose_message::parse(view(in));
  ASSERT_TRUE(m.has_value());
  EXPECT_EQ(m->algorithm(), cose_algorithm::none);
  in = unhex("d1844aa3010502811864186400a0410040");
  m = cose_message::parse(view(in));
  ASSERT_TRUE(m.has_value());
  EXPECT_TRUE(m->has_unknown_critical());
  EXPECT_EQ(reloco::cose_verify_mac0(*m, view(secret)).error(), error::unsupported_operation);
}

TEST(Cose, Keys) {
  reloco::array<std::byte, 100> out{};
  const bytes id = unhex("0102");
  reloco::ed25519_public_key ed{};
  ed.as_span().copy_from(view(secret));
  auto written = reloco::write_cose_key(ed, out.as_span(), view(id));
  ASSERT_TRUE(written.has_value());
  auto k = reloco::cose_key::parse(*written);
  ASSERT_TRUE(k.has_value());
  EXPECT_EQ(copy(k->key_id()), id);
  EXPECT_EQ(k->ed25519().value_or({}), ed);
  EXPECT_EQ(k->p256().error(), error::unsupported_operation);

  reloco::ecdsa_p256_public_key ec{};
  ec[0] = std::byte{4};
  ec.as_span().subspan(1, 32).copy_from(view(secret));
  written = reloco::write_cose_key(ec, out.as_span());
  ASSERT_TRUE(written.has_value());
  k = reloco::cose_key::parse(*written);
  ASSERT_TRUE(k.has_value());
  EXPECT_EQ(k->p256().value_or({}), ec);
  EXPECT_EQ(reloco::write_cose_key(ec, out.as_span().first(70)).error(), error::capacity_exceeded);

  reloco::array<std::byte, 120> longer{};
  reloco::ecdsa_p384_public_key large{};
  large[0] = std::byte{4};
  large[48] = std::byte{1};
  large[96] = std::byte{2};
  written = reloco::write_cose_key(large, longer.as_span());
  ASSERT_TRUE(written.has_value());
  k = reloco::cose_key::parse(*written);
  ASSERT_TRUE(k.has_value());
  EXPECT_EQ(k->p384().value_or({}), large);
  EXPECT_EQ(k->p256().error(), error::unsupported_operation);
}

TEST(Cwt, Claims) {
  const bytes all = unhex(token);
  const auto m = cose_message::parse(view(all));
  ASSERT_TRUE(m.has_value());
  const auto claims = reloco::cwt_claims::parse(m->unchecked_payload());
  ASSERT_TRUE(claims.has_value());
  EXPECT_EQ(claims->issuer, "coap://as.example.com");
  EXPECT_EQ(claims->audience, "coap://light.example.com");
  EXPECT_EQ(claims->expires.value_or(0), 1444064944);
  EXPECT_EQ(claims->not_before.value_or(0), 1443944944);
  EXPECT_EQ(copy(claims->id), unhex("0b71"));
  EXPECT_TRUE(claims->is_for("coap://light.example.com"));
  EXPECT_FALSE(claims->is_for("coap://light"));
  const auto at = [&claims](std::int64_t t, std::uint32_t leeway) {
    const auto now = reloco::civil_time::from_unix(t);
    return claims->is_valid_at(*now, leeway);
  };
  EXPECT_FALSE(at(1443944943, 0));
  EXPECT_TRUE(at(1443944943, 1));
  EXPECT_TRUE(at(1443944944, 0));
  EXPECT_TRUE(at(1444064943, 0));
  EXPECT_FALSE(at(1444064944, 0));
  EXPECT_TRUE(at(1444064944, 1));

  bytes out(100);
  reloco::cwt_claims again = *claims;
  again.more = {};
  const auto written = reloco::write_cwt_claims(again, room(out));
  ASSERT_TRUE(written.has_value());
  EXPECT_EQ(copy(*written), copy(m->unchecked_payload()));

  const bytes more = unhex("190100f5");
  reloco::cwt_claims own;
  own.more = view(more);
  EXPECT_EQ(copy(reloco::write_cwt_claims(own, room(out)).value_or({})), unhex("a1190100f5"));
  own.more = view(more).first(3);
  EXPECT_EQ(reloco::write_cwt_claims(own, room(out)).error(), error::invalid_argument);
}

TEST(Cwt, AudiencesAndWrongClaims) {
  const bytes two = unhex("a203826161616219010007");
  const auto c = reloco::cwt_claims::parse(view(two));
  ASSERT_TRUE(c.has_value());
  EXPECT_TRUE(c->is_for("a") && c->is_for("b"));
  EXPECT_FALSE(c->is_for("c") || c->is_for(""));
  EXPECT_EQ(c->audience, "a");
  const auto more = reloco::cbor_find(c->more, 256);
  ASSERT_TRUE(more.has_value());
  EXPECT_EQ(more->value, 7U);
  EXPECT_FALSE(reloco::cbor_find(c->more, 257).has_value());

  const auto wrong = [](string_view hex) {
    const bytes in = unhex(hex);
    const auto got = reloco::cwt_claims::parse(view(in));
    error e = error::not_found;
    if (!got) {
      e = got.error();
    }
    return e;
  };
  EXPECT_EQ(wrong("a0"), error::not_found);
  EXPECT_EQ(wrong("a10261ff"), error::bad_message);
  EXPECT_EQ(wrong("a10201"), error::bad_message);
  EXPECT_EQ(wrong("a104f93c00"), error::unsupported_operation);
  EXPECT_EQ(wrong("a1046161"), error::bad_message);
  EXPECT_EQ(wrong("a204010402"), error::bad_message);
  EXPECT_EQ(wrong("a1038101"), error::bad_message);
  EXPECT_EQ(wrong("80"), error::bad_message);
  EXPECT_EQ(wrong("a000"), error::bad_message);
  const reloco::cwt_claims nothing;
  EXPECT_FALSE(nothing.is_for(""));
  EXPECT_TRUE(nothing.is_valid_at({}));
}

#endif

} // namespace cose_tests
