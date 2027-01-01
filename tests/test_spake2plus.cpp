// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// spake2plus.hpp: the vectors of RFC 9383 and of the draft that Matter has, two sides that agree, and every way in
// which they must not.

#include <reloco/hex.hpp>
#include <reloco/spake2plus.hpp>

#include <gtest/gtest.h>

#include <cstddef>

using reloco::array;
using reloco::error;
using reloco::spake2plus_names;
using reloco::spake2plus_record;
using reloco::spake2plus_schedule;
using reloco::span;
using reloco::string_view;

namespace {

struct vector {
  string_view context;
  string_view w0;
  string_view w1;
  string_view l;
  string_view x;
  string_view share_p;
  string_view y;
  string_view share_v;
  string_view proof_p;
  string_view proof_v;
  string_view key;
};
constexpr array<vector, 2> vectors{{
    {"SPAKE2+-P256-SHA256-HKDF-SHA256-HMAC-SHA256 Test Vectors",
     "bb8e1bbcf3c48f62c08db243652ae55d3e5586053fca77102994f23ad95491b3",
     "7e945f34d78785b8a3ef44d0df5a1a97d6b3b460409a345ca7830387a74b1dba",
     "04eb7c9db3d9a9eb1f8adab81b5794c1f13ae3e225efbe91ea487425854c7fc00f00bfedcbd09b2400142d40a14f2064ef31dfaa903b91d1f"
     "aea7093d835966efd",
     "d1232c8e8693d02368976c174e2088851b8365d0d79a9eee709c6a05a2fad539",
     "04ef3bd051bf78a2234ec0df197f7828060fe9856503579bb1733009042c15c0c1de127727f418b5966afadfdd95a6e4591d171056b333dab"
     "97a79c7193e341727",
     "717a72348a182085109c8d3917d6c43d59b224dc6a7fc4f0483232fa6516d8b3",
     "04c0f65da0d11927bdf5d560c69e1d7d939a05b0e88291887d679fcadea75810fb5cc1ca7494db39e82ff2f50665255d76173e09986ab4674"
     "2c798a9a68437b048",
     "926cc713504b9b4d76c9162ded04b5493e89109f6d89462cd33adc46fda27527",
     "9747bcc4f8fe9f63defee53ac9b07876d907d55047e6ff2def2e7529089d3e68",
     "0c5f8ccd1413423a54f6c1fb26ff01534a87f893779c6e68666d772bfd91f3e7"},
    {"SPAKE2+-P256-SHA256-HKDF draft-01", "e6887cf9bdfb7579c69bf47928a84514b5e355ac034863f7ffaf4390e67d798c",
     "24b5ae4abda868ec9336ffc3b78ee31c5755bef1759227ef5372ca139b94e512",
     "0495645cfb74df6e58f9748bb83a86620bab7c82e107f57d6870da8cbcb2ff9f7063a14b6402c62f99afcb9706a4d1a143273259fe76f1c60"
     "5a3639745a92154b9",
     "8b0f3f383905cf3a3bb955ef8fb62e24849dd349a05ca79aafb18041d30cbdb6",
     "04af09987a593d3bac8694b123839422c3cc87e37d6b41c1d630f000dd64980e537ae704bcede04ea3bec9b7475b32fa2ca3b684be14d1164"
     "5e38ea6609eb39e7e",
     "2e0895b0e763d6d5a9564433e64ac3cac74ff897f6c3445247ba1bab40082a91",
     "04417592620aebf9fd203616bbb9f121b730c258b286f890c5f19fea833a9c900cbe9057bc549a3e19975be9927f0e7614f08d1f0a108eede"
     "5fd7eb5624584a4f4",
     "d4376f2da9c72226dd151b77c2919071155fc22a2068d90b5faa6c78c11e77dd",
     "0660a680663e8c5695956fb22dff298b1d07a526cf3cc591adfecd1f6ef6e02e", "801db297654816eb4f02868129b9dc89"},
}};

template <std::size_t N> array<std::byte, N> bytes(string_view hex) {
  array<std::byte, N> out{};
  const auto n = reloco::hex_decode(hex, out.as_span());
  EXPECT_TRUE(n);
  return out;
}
bool same(span<const std::byte> a, span<const std::byte> b) { return reloco::ct_eq(a, b).declassify(); }
/** @brief A number of 32 bytes as one of 40. */
[[maybe_unused]] array<std::byte, 40> wide(string_view hex) {
  array<std::byte, 40> out{};
  out.as_span().subspan(8).copy_from(bytes<32>(hex).as_span());
  return out;
}
[[maybe_unused]] array<std::byte, 40> random(unsigned seed) {
  array<std::byte, 40> out{};
  unsigned v = seed * 2654435761U + 1U;
  for (std::byte &b : out) {
    v = v * 1664525U + 1013904223U;
    b = static_cast<std::byte>(v >> 24U);
  }
  return out;
}

// Templates, so that they compile with a library that cannot do this.
template <typename Engine> void known_answers() {
  if constexpr (Engine::available) {
    for (const vector &v : vectors) {
      SCOPED_TRACE(v.context.data());
      array<std::byte, 80> material{};
      material.as_span().first(40).copy_from(wide(v.w0).as_span());
      material.as_span().subspan(40).copy_from(wide(v.w1).as_span());
      const auto key = reloco::detail::spake2plus_key_of<Engine>::from_material(material.as_span());
      ASSERT_TRUE(key);
      const auto record = key->record();
      ASSERT_TRUE(record);
      EXPECT_TRUE(same(record->expose().as_span().first(32), bytes<32>(v.w0).as_span()));
      EXPECT_TRUE(same(record->expose().as_span().subspan(32), bytes<65>(v.l).as_span()));

      const string_view client("client");
      const string_view server("server");
      const spake2plus_names names{v.context.as_bytes(), client.as_bytes(), server.as_bytes(),
                                   v.key.size() == 32 ? spake2plus_schedule::matter : spake2plus_schedule::rfc9383};
      const auto x = wide(v.x);
      const auto y = wide(v.y);
      reloco::detail::spake2plus_prover_of<Engine> p(*key, names, x.as_span());
      reloco::detail::spake2plus_verifier_of<Engine> d(*record, names, y.as_span());
      const auto first = p.begin();
      ASSERT_TRUE(first);
      EXPECT_EQ(*first, bytes<65>(v.share_p));
      const auto second = d.answer(*first);
      ASSERT_TRUE(second);
      EXPECT_EQ(second->share, bytes<65>(v.share_v));
      EXPECT_EQ(second->proof, bytes<32>(v.proof_v));
      EXPECT_TRUE(p.shared_key().empty());
      const auto third = p.finish(second->share, second->proof);
      ASSERT_TRUE(third);
      EXPECT_EQ(*third, bytes<32>(v.proof_p));
      EXPECT_TRUE(d.shared_key().empty());
      ASSERT_TRUE(d.finish(*third));
      EXPECT_EQ(p.shared_key().size(), v.key.size() / 2U);
      EXPECT_TRUE(same(p.shared_key(), bytes<32>(v.key).as_span().first(v.key.size() / 2U)));
      EXPECT_TRUE(same(d.shared_key(), p.shared_key()));
      EXPECT_EQ(p.begin().error(), error::invalid_state);
      EXPECT_EQ(p.finish(second->share, second->proof).error(), error::invalid_state);
      EXPECT_EQ(d.answer(*first).error(), error::invalid_state);
      EXPECT_EQ(d.finish(*third).error(), error::invalid_state);
    }
  } else {
    GTEST_SKIP() << "the library has no points";
  }
}
TEST(Spake2Plus, KnownAnswers) { known_answers<reloco::detail::ec_engine>(); }

/** @brief Runs both sides, with a change at one place: 0 is none. */
template <typename Engine> void run(unsigned change, unsigned seed) {
  const string_view salt("SPAKE2P Key Salt");
  const string_view code("20202021");
  const string_view wrong("20202022");
  const auto key = reloco::detail::spake2plus_key_of<Engine>::from_password(code.as_bytes(), salt.as_bytes(), 10);
  const auto other = reloco::detail::spake2plus_key_of<Engine>::from_password(wrong.as_bytes(), salt.as_bytes(), 10);
  ASSERT_TRUE(key);
  ASSERT_TRUE(other);
  const auto record = key->record();
  ASSERT_TRUE(record);
  const string_view context("lock v1");
  const string_view another("lock v2");
  const string_view phone("phone");
  const string_view lock("lock");
  spake2plus_names names{context.as_bytes(), phone.as_bytes(), lock.as_bytes()};
  const auto x = random(seed);
  const auto y = random(seed + 1000U);
  reloco::detail::spake2plus_prover_of<Engine> p(change == 1 ? *other : *key, names, x.as_span());
  if (change == 2) {
    names.context = another.as_bytes();
  } else if (change == 3) {
    names.prover = lock.as_bytes();
    names.verifier = phone.as_bytes();
  } else if (change == 4) {
    names.schedule = spake2plus_schedule::matter;
  }
  reloco::detail::spake2plus_verifier_of<Engine> v(*record, names, y.as_span());
  auto first = p.begin();
  ASSERT_TRUE(first);
  const auto sent = *first;
  if (change == 5) {
    *first = bytes<65>(vectors[0].share_p); // another point
  } else if (change == 6) {
    (*first)[1 + seed % 64U] ^= static_cast<std::byte>(1U << (seed % 8U)); // no point
  } else if (change == 7) {
    first->fill(std::byte{0});
  }
  auto second = v.answer(*first);
  if (change == 6 || change == 7) {
    ASSERT_FALSE(second);
    EXPECT_EQ(second.error(), error::security_violation);
    EXPECT_TRUE(v.shared_key().empty());
    EXPECT_EQ(v.finish({}).error(), error::invalid_state);
    return;
  }
  ASSERT_TRUE(second);
  if (change == 8) {
    second->share = bytes<65>(vectors[0].share_v);
  } else if (change == 9) {
    second->share[1 + seed % 64U] ^= static_cast<std::byte>(1U << (seed % 8U));
  } else if (change == 10) {
    second->proof[seed % 32U] ^= static_cast<std::byte>(1U << (seed % 8U));
  } else if (change == 11) {
    second->share = sent; // what it said itself
  }
  auto third = p.finish(second->share, second->proof);
  if (change != 0 && change != 12) {
    ASSERT_FALSE(third);
    EXPECT_EQ(third.error(), error::security_violation);
    EXPECT_TRUE(p.shared_key().empty());
    EXPECT_EQ(p.finish(second->share, second->proof).error(), error::invalid_state);
    return;
  }
  ASSERT_TRUE(third);
  if (change == 12) {
    (*third)[seed % 32U] ^= static_cast<std::byte>(1U << (seed % 8U));
    EXPECT_EQ(v.finish(*third).error(), error::security_violation);
    EXPECT_TRUE(v.shared_key().empty());
    return;
  }
  ASSERT_TRUE(v.finish(*third));
  EXPECT_EQ(v.shared_key().size(), 32U);
  EXPECT_TRUE(same(v.shared_key(), p.shared_key()));
}
template <typename Engine> void all_changes() {
  if constexpr (Engine::available) {
    for (unsigned change = 0; change <= 12; ++change) {
      for (unsigned seed = 0; seed < 8; ++seed) {
        SCOPED_TRACE(change * 100 + seed);
        run<Engine>(change, seed);
      }
    }
  } else {
    GTEST_SKIP() << "the library has no points";
  }
}
TEST(Spake2Plus, AgreesOnlyIfNothingIsWrong) { all_changes<reloco::detail::ec_engine>(); }

template <typename Engine> void refuses() {
  if constexpr (Engine::available) {
    using key_type = reloco::detail::spake2plus_key_of<Engine>;
    array<std::byte, 80> material{};
    EXPECT_EQ(key_type::from_material(material.as_span()).error(), error::invalid_argument); // both are 0
    EXPECT_EQ(key_type::from_material(material.as_span().first(79)).error(), error::invalid_argument);
    material[39] = std::byte{1};
    EXPECT_EQ(key_type::from_material(material.as_span()).error(), error::invalid_argument);
    material[79] = std::byte{1};
    const auto key = key_type::from_material(material.as_span());
    ASSERT_TRUE(key);
    const auto record = key->record();
    ASSERT_TRUE(record);
    for (std::size_t i = 0; i < 65; ++i) { // once the generator
      EXPECT_EQ(std::to_integer<unsigned>(record->expose()[32 + i]), reloco::detail::p256_generator[i]);
    }

    spake2plus_record none; // all zeros
    const auto y = random(5);
    reloco::detail::spake2plus_verifier_of<Engine> v(none, {}, y.as_span());
    EXPECT_EQ(v.answer(bytes<65>(vectors[0].share_p)).error(), error::invalid_argument);
    spake2plus_record changed = record->clone();
    changed.expose_mut()[50] ^= std::byte{1};
    reloco::detail::spake2plus_verifier_of<Engine> w(changed, {}, y.as_span());
    EXPECT_EQ(w.answer(bytes<65>(vectors[0].share_p)).error(), error::invalid_argument);
    const array<std::byte, 40> zeros{};
    reloco::detail::spake2plus_prover_of<Engine> p(*key, {}, zeros.as_span());
    EXPECT_EQ(p.finish({}, {}).error(), error::invalid_state);
    EXPECT_EQ(p.begin().error(), error::invalid_argument); // a generator that gives only zeros
  } else {
    GTEST_SKIP() << "the library has no points";
  }
}
TEST(Spake2Plus, Refuses) { refuses<reloco::detail::ec_engine>(); }

/** @brief Multiplying and adding must fit together: a G + b G = (a + b) G, and G + (n - 1) G is no point. */
template <typename Engine> void points() {
  if constexpr (Engine::available) {
    const auto g = span<const std::uint8_t>(reloco::detail::p256_generator).as_bytes();
    Engine e;
    for (unsigned i = 1; i < 40; ++i) {
      SCOPED_TRACE(i);
      reloco::detail::ec_scalar a{};
      reloco::detail::ec_scalar b{};
      reloco::detail::ec_scalar sum{};
      for (std::size_t at = 1; at < 32; ++at) { // without carries
        const unsigned v = (i * 7919U + static_cast<unsigned>(at) * 104729U) >> 3U;
        a[at] = static_cast<std::byte>(v & 0x55U);
        b[at] = static_cast<std::byte>(v & 0xAAU);
        sum[at] = static_cast<std::byte>(v & 0xFFU);
      }
      reloco::detail::ec_point p{};
      reloco::detail::ec_point q{};
      reloco::detail::ec_point r{};
      reloco::detail::ec_point s{};
      ASSERT_TRUE(e.multiply(a.as_span(), g, p.as_span()));
      ASSERT_TRUE(e.multiply(b.as_span(), g, q.as_span()));
      ASSERT_TRUE(e.add(p.as_span(), q.as_span(), r.as_span()));
      ASSERT_TRUE(e.multiply(sum.as_span(), g, s.as_span()));
      EXPECT_EQ(r, s);
      reloco::detail::ec_scalar minus{};
      reloco::detail::p256_negate(a.as_span(), minus);
      ASSERT_TRUE(e.multiply(minus.as_span(), g, q.as_span()));
      EXPECT_FALSE(e.add(p.as_span(), q.as_span(), r.as_span()));
      p[40] ^= std::byte{1};
      EXPECT_FALSE(e.add(q.as_span(), p.as_span(), r.as_span()));
      EXPECT_FALSE(e.multiply(a.as_span(), p.as_span(), r.as_span()));
    }
  } else {
    GTEST_SKIP() << "the library has no points";
  }
}
TEST(Spake2Plus, Points) { points<reloco::detail::ec_engine>(); }

TEST(Spake2Plus, Remainders) {
  reloco::detail::ec_scalar out{};
  array<std::byte, 40> in{};
  const auto order = span<const std::uint8_t>(reloco::detail::p256_order).as_bytes();
  in.as_span().subspan(8).copy_from(order);
  reloco::detail::p256_reduce(in.as_span(), out);
  EXPECT_EQ(out, reloco::detail::ec_scalar{});
  in[39] ^= std::byte{1}; // one less
  reloco::detail::p256_reduce(in.as_span(), out);
  EXPECT_TRUE(same(out.as_span(), in.as_span().subspan(8)));
  in.fill(std::byte{0xFF});
  reloco::detail::p256_reduce(in.as_span(), out);
  EXPECT_EQ(out, bytes<32>("fffffffe00000001431905529c0166cd22159165b6faae70f756a571fc632550"));
  for (std::size_t i = 0; i < in.size(); ++i) {
    in[i] = static_cast<std::byte>(i * 37U + 200U);
  }
  reloco::detail::p256_reduce(in.as_span(), out);
  EXPECT_EQ(out, bytes<32>("4c96e12a5f3b15f04ce711a0692c68ac78f617360d326d18f949c774a3324d78"));
}

} // namespace
