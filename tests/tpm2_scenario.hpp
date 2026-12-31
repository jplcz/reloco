// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause
#pragma once

// What test_tpm2.cpp does with a TPM. It was run once with an emulator, whose answers are in tpm2_transcript.hpp.

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/string_view.hpp>
#include <reloco/tpm2.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace tpm2_tests {

namespace tpm2 = reloco::tpm2;
using reloco::error;
using reloco::sha256_digest;
using reloco::span;
using reloco::string_view;
using bytes = span<const std::byte>;

inline bool same(bytes a, bytes b) { return std::equal(a.begin(), a.end(), b.begin(), b.end()); }

template <typename Transport> void whole_life(const Transport &transport) {
  reloco::array<std::byte, 4096> work{};
  reloco::array<std::byte, 32> seed{};
  seed[0] = std::byte{1};
  tpm2::client tpm([&transport](bytes c, span<std::byte> r) noexcept { return transport(c, r); }, work.as_span(), seed);
  const auto nothing = tpm2::auth::password({});
  const bytes pin = string_view("1234").as_bytes();
  const bytes secret = string_view("the key of the disk").as_bytes();
  reloco::array<std::byte, 1024> room{};
  reloco::array<std::byte, 1024> out{};

  // The chip itself.
  ASSERT_TRUE(tpm.startup());
  ASSERT_TRUE(tpm.startup()); // twice does no harm
  EXPECT_TRUE(tpm.self_test());
  EXPECT_EQ(tpm.property(0x100).value_or(0), 0x322E3000U); // "2.0"
  EXPECT_EQ(tpm.property(0x1FF).error(), error::not_found);
  reloco::array<std::byte, 40> noise{};
  ASSERT_TRUE(tpm.random(noise.as_span()));
  EXPECT_FALSE(std::all_of(noise.begin(), noise.end(), [](std::byte b) { return b == std::byte{0}; }));
  EXPECT_TRUE(tpm.stir(noise.as_span()));

  // Registers: extending is SHA-256(old, new).
  const auto measured = reloco::sha256(string_view("firmware").as_bytes());
  ASSERT_TRUE(measured);
  ASSERT_TRUE(tpm.pcr_reset(16));
  ASSERT_TRUE(tpm.pcr_extend(16, *measured));
  reloco::sha256_hasher expected;
  const sha256_digest zero{};
  expected.update(zero.as_span()).update(measured->as_span());
  const auto after = expected.finish();
  const auto read = tpm.pcr_read(16);
  ASSERT_TRUE(after && read);
  EXPECT_EQ(*read, *after);
  EXPECT_EQ(tpm.pcr_read(24).error(), error::invalid_argument);
  EXPECT_FALSE(tpm.pcr_reset(0)); // not for everybody

  // The storage key is the same every time.
  const auto storage = tpm.create_primary(tpm2::owner, nothing, tpm2::key_template::storage());
  ASSERT_TRUE(storage) << std::hex << tpm.last_code();
  const auto found = tpm.find_key(storage->who.handle);
  ASSERT_TRUE(found);
  EXPECT_EQ(found->point, storage->point);
  ASSERT_TRUE(tpm.persist(nothing, storage->who, 0x81000001));
  ASSERT_TRUE(tpm.flush(storage->who.handle));
  const auto kept = tpm.find(0x81000001);
  ASSERT_TRUE(kept);
  EXPECT_TRUE(same(kept->name_bytes(), storage->who.name_bytes()));

  // A secret that only comes back while the register is as it is.
  const tpm2::pcr_set which{16, 23};
  const auto state = tpm.pcr_digest(which);
  ASSERT_TRUE(state);
  tpm2::policy when;
  ASSERT_TRUE(when.pcr(which, *state));
  {
    const auto blob = tpm.create(*kept, nothing, tpm2::key_template::sealed(when.digest()), {}, secret, room.as_span());
    ASSERT_TRUE(blob) << std::hex << tpm.last_code();
    const auto sealed = tpm.load(*kept, nothing, *blob);
    ASSERT_TRUE(sealed);
    EXPECT_EQ(tpm.unseal(*sealed, nothing, out.as_span()).error(), error::permission_denied); // no password does it
    auto s = tpm.start_policy();
    ASSERT_TRUE(s);
    EXPECT_EQ(s->hide().error(), error::invalid_state); // not bound to anything
    ASSERT_TRUE(tpm.policy_pcr(*s, which));
    const auto met = tpm.policy_digest(*s);
    ASSERT_TRUE(met);
    EXPECT_EQ(*met, when.digest());
    const auto back = tpm.unseal(*sealed, tpm2::auth::by(*s), out.as_span());
    ASSERT_TRUE(back) << std::hex << tpm.last_code();
    EXPECT_TRUE(same(*back, secret));
    EXPECT_FALSE(tpm.unseal(*sealed, tpm2::auth::by(*s), out.as_span())); // once for each time it is met
    ASSERT_TRUE(tpm.pcr_extend(16, *measured));
    ASSERT_TRUE(tpm.policy_restart(*s));
    ASSERT_TRUE(tpm.policy_pcr(*s, which));
    EXPECT_EQ(tpm.unseal(*sealed, tpm2::auth::by(*s), out.as_span()).error(), error::permission_denied);
    ASSERT_TRUE(tpm.flush(s->handle()));
    ASSERT_TRUE(tpm.flush(sealed->handle));
    EXPECT_FALSE(tpm.unseal(*sealed, nothing, out.as_span()));

    const std::size_t size = blob->size();
    room[20] ^= std::byte{1};
    EXPECT_EQ(tpm.load(*kept, nothing, bytes(room.as_span().first(size))).error(), error::security_violation);
  }

  // A secret with a password, which a bound session neither sends nor shows.
  {
    const auto blob = tpm.create(*kept, nothing, tpm2::key_template::sealed(), pin, secret, room.as_span());
    ASSERT_TRUE(blob);
    const auto sealed = tpm.load(*kept, nothing, *blob);
    ASSERT_TRUE(sealed);
    const auto plain = tpm.unseal(*sealed, tpm2::auth::password(pin), out.as_span());
    ASSERT_TRUE(plain);
    EXPECT_TRUE(same(*plain, secret));
    EXPECT_TRUE(transport.saw(pin));
    EXPECT_TRUE(transport.saw(secret));
    transport.forget();
    auto s = tpm.start_session();
    ASSERT_TRUE(s);
    const auto proved = tpm.unseal(*sealed, tpm2::auth::by(*s, pin), out.as_span());
    ASSERT_TRUE(proved) << std::hex << tpm.last_code();
    EXPECT_TRUE(same(*proved, secret));
    ASSERT_TRUE(tpm.flush(s->handle()));
    transport.forget();
    auto bound = tpm.start_session(*sealed, pin);
    ASSERT_TRUE(bound);
    ASSERT_TRUE(bound->hide());
    for (int i = 0; i < 2; ++i) {
      const auto hidden = tpm.unseal(*sealed, tpm2::auth::by(*bound, pin), out.as_span());
      ASSERT_TRUE(hidden) << std::hex << tpm.last_code();
      EXPECT_TRUE(same(*hidden, secret));
    }
    EXPECT_FALSE(transport.saw(pin));
    EXPECT_FALSE(transport.saw(secret));
    EXPECT_EQ(tpm.unseal(*sealed, tpm2::auth::by(*bound, string_view("1235").as_bytes()), out.as_span()).error(),
              error::permission_denied);
    ASSERT_TRUE(tpm.flush(bound->handle()));
    ASSERT_TRUE(tpm.flush(sealed->handle));
  }

  // The password and one of two states, only to unseal.
  {
    reloco::array<tpm2::policy, 2> branch{};
    ASSERT_TRUE(branch[0].pcr(which, *state));
    const auto now = tpm.pcr_digest(which);
    ASSERT_TRUE(now);
    ASSERT_TRUE(branch[1].pcr(which, *now));
    const reloco::array<sha256_digest, 2> either{branch[0].digest(), branch[1].digest()};
    tpm2::policy p;
    ASSERT_TRUE(p.any_of(either.as_span()));
    ASSERT_TRUE(p.auth_value());
    ASSERT_TRUE(p.only(tpm2::command::unseal));
    const auto blob = tpm.create(*kept, nothing, tpm2::key_template::sealed(p.digest()), pin, secret, room.as_span());
    ASSERT_TRUE(blob);
    const auto sealed = tpm.load(*kept, nothing, *blob);
    ASSERT_TRUE(sealed);
    for (const bool sent : {false, true}) {
      auto s = tpm.start_policy();
      ASSERT_TRUE(s);
      ASSERT_TRUE(tpm.policy_pcr(*s, which));
      ASSERT_TRUE(tpm.policy_any_of(*s, either.as_span()));
      ASSERT_TRUE(sent ? tpm.policy_password(*s) : tpm.policy_auth_value(*s));
      ASSERT_TRUE(tpm.policy_command(*s, tpm2::command::unseal));
      transport.forget();
      const auto back = tpm.unseal(*sealed, tpm2::auth::by(*s, pin), out.as_span());
      ASSERT_TRUE(back) << std::hex << tpm.last_code();
      EXPECT_TRUE(same(*back, secret));
      EXPECT_EQ(transport.saw(pin), sent);
      ASSERT_TRUE(tpm.flush(s->handle()));
    }
    ASSERT_TRUE(tpm.flush(sealed->handle));
  }

  // Signatures and quotes.
  {
    const auto blob = tpm.create(*kept, nothing, tpm2::key_template::signing(), pin, {}, room.as_span());
    ASSERT_TRUE(blob);
    const auto signer = tpm.load(*kept, nothing, *blob);
    ASSERT_TRUE(signer);
    const auto who = tpm.find_key(signer->handle);
    ASSERT_TRUE(who);
    auto s = tpm.start_session();
    ASSERT_TRUE(s);
    const auto signature = tpm.sign(*signer, tpm2::auth::by(*s, pin), *measured);
    ASSERT_TRUE(signature) << std::hex << tpm.last_code();
    transport.signature(who->point.as_span(), string_view("firmware").as_bytes(), signature->as_span());
    ASSERT_TRUE(tpm.flush(s->handle()));
    ASSERT_TRUE(tpm.flush(signer->handle));

    const auto witness = tpm.create_primary(tpm2::endorsement, nothing, tpm2::key_template::attestation());
    ASSERT_TRUE(witness) << std::hex << tpm.last_code();
    const auto q = tpm.quote(witness->who, nothing, string_view("nonce").as_bytes(), which, out.as_span());
    ASSERT_TRUE(q) << std::hex << tpm.last_code();
    transport.signature(witness->point.as_span(), q->said, q->signature.as_span());
    const auto says = tpm2::statement::parse(q->said);
    ASSERT_TRUE(says);
    EXPECT_TRUE(same(says->nonce, string_view("nonce").as_bytes()));
    EXPECT_EQ(says->pcrs, which);
    const auto now = tpm.pcr_digest(which);
    ASSERT_TRUE(now);
    EXPECT_EQ(says->pcr_digest, *now);
    EXPECT_FALSE(tpm.sign(witness->who, nothing, *measured)); // only its own statements
    ASSERT_TRUE(tpm.flush(witness->who.handle));
  }

  // Non-volatile memory.
  {
    tpm2::nv_area area;
    area.index = 0x01800010;
    area.size = 16;
    area.owner_reads = true;
    ASSERT_TRUE(tpm.nv_define(nothing, area, pin)) << std::hex << tpm.last_code();
    EXPECT_EQ(tpm.nv_define(nothing, area, pin).error(), error::already_exists);
    auto place = tpm.nv_find(area.index);
    ASSERT_TRUE(place);
    EXPECT_FALSE(place->written);
    reloco::array<std::byte, 16> got{};
    EXPECT_EQ(tpm.nv_read(place->who, tpm2::auth::password(pin), 0, got.as_span()).error(), error::not_initialized);
    ASSERT_TRUE(tpm.nv_write(place->who, tpm2::auth::password(pin), 0, string_view("sixteen bytes!!!").as_bytes()));
    place = tpm.nv_find(area.index);
    ASSERT_TRUE(place);
    EXPECT_TRUE(place->written);
    auto s = tpm.start_session(place->who, pin);
    ASSERT_TRUE(s);
    ASSERT_TRUE(s->hide());
    transport.forget();
    ASSERT_TRUE(tpm.nv_write(place->who, tpm2::auth::by(*s, pin), 4, string_view("BYTE").as_bytes()))
        << std::hex << tpm.last_code();
    ASSERT_TRUE(tpm.nv_read(place->who, tpm2::auth::by(*s, pin), 0, got.as_span()));
    EXPECT_FALSE(transport.saw(string_view("BYTE").as_bytes()));
    EXPECT_EQ(string_view(bytes(got.as_span()).as_chars()), string_view("sixtBYTEbytes!!!"));
    ASSERT_TRUE(tpm.nv_read(place->who, nothing, 4, got.as_span().first(4), tpm2::entity(tpm2::owner)));
    EXPECT_TRUE(same(got.as_span().first(4), string_view("BYTE").as_bytes()));
    EXPECT_EQ(tpm.nv_read(place->who, tpm2::auth::password(pin), 8, got.as_span()).error(), error::out_of_range);
    ASSERT_TRUE(tpm.flush(s->handle()));

    tpm2::nv_area count;
    count.index = 0x01800011;
    count.counter = true;
    ASSERT_TRUE(tpm.nv_define(nothing, count));
    auto counter = tpm.nv_find(count.index);
    ASSERT_TRUE(counter);
    EXPECT_TRUE(counter->counter);
    ASSERT_TRUE(tpm.nv_increment(counter->who, nothing));
    counter = tpm.nv_find(count.index);
    ASSERT_TRUE(counter);
    const auto first = tpm.nv_counter(counter->who, nothing);
    ASSERT_TRUE(tpm.nv_increment(counter->who, nothing));
    const auto second = tpm.nv_counter(counter->who, nothing);
    ASSERT_TRUE(first && second);
    EXPECT_EQ(*second, *first + 1);
    EXPECT_TRUE(tpm.nv_undefine(nothing, counter->who));
    EXPECT_TRUE(tpm.nv_undefine(nothing, place->who));
    EXPECT_EQ(tpm.nv_find(count.index).error(), error::not_found);
  }

  // Passwords of a hierarchy.
  {
    auto s = tpm.start_session();
    ASSERT_TRUE(s);
    ASSERT_TRUE(tpm.change_password(tpm2::owner, tpm2::auth::by(*s), pin)) << std::hex << tpm.last_code();
    EXPECT_EQ(tpm.persist(nothing, *kept, 0x81000001).error(), error::permission_denied);
    ASSERT_TRUE(tpm.persist(tpm2::auth::by(*s, pin), *kept, 0x81000001)); // gone
    ASSERT_TRUE(tpm.change_password(tpm2::owner, tpm2::auth::by(*s, pin), {}));
    ASSERT_TRUE(tpm.flush(s->handle()));
    EXPECT_TRUE(tpm.reset_lockout(nothing));
    EXPECT_FALSE(tpm.find(0x81000001));
    EXPECT_TRUE(tpm.shutdown());
  }
}

/** @brief Unseals through a session that hides it: the last answer is the one with the secret. */
template <typename Transport>
reloco::result<reloco::array<std::byte, 18>> hidden_secret(const Transport &transport, span<std::byte> work) {
  reloco::array<std::byte, 32> seed{};
  seed[0] = std::byte{2};
  tpm2::client tpm([&transport](bytes c, span<std::byte> r) noexcept { return transport(c, r); }, work, seed);
  const auto nothing = tpm2::auth::password({});
  const bytes pin = string_view("1234").as_bytes();
  reloco::array<std::byte, 512> room{};
  RELOCO_RETURN_IF_ERROR(tpm.startup());
  RELOCO_ASSIGN_OR_RETURN(const tpm2::key storage,
                          tpm.create_primary(tpm2::owner, nothing, tpm2::key_template::storage()));
  RELOCO_ASSIGN_OR_RETURN(const bytes blob,
                          tpm.create(storage.who, nothing, tpm2::key_template::sealed(), pin,
                                     string_view("the key of the disk").as_bytes().first(18), room.as_span()));
  RELOCO_ASSIGN_OR_RETURN(const tpm2::entity sealed, tpm.load(storage.who, nothing, blob));
  RELOCO_ASSIGN_OR_RETURN(tpm2::session s, tpm.start_session(sealed, pin));
  RELOCO_RETURN_IF_ERROR(s.hide());
  reloco::array<std::byte, 18> out{};
  RELOCO_ASSIGN_OR_RETURN(const bytes got, tpm.unseal(sealed, tpm2::auth::by(s, pin), out.as_span()));
  if (got.size() != out.size()) {
    return reloco::unexpected(error::bad_message);
  }
  return out;
}

} // namespace tpm2_tests
