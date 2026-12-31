// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// tpm2.hpp with a TPM that answers whatever the input has.
//
// Checked: a command says its own size and fits; a secret is only taken from an answer that proves itself, which these
// cannot; what a statement refers to is inside it.

#include "fuzz_common.hpp"

#include <reloco/array.hpp>
#include <reloco/tpm2.hpp>

#include <cstdint>

namespace tpm2 = reloco::tpm2;
using bytes = reloco::span<const std::byte>;

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  static reloco::array<std::byte, 1024> work{};
  static reloco::array<std::byte, 512> out{};
  reloco_fuzz::input in(data, size);
  const reloco::array<std::byte, 32> seed{};
  tpm2::client tpm(
      [&in](bytes c, reloco::span<std::byte> r) noexcept -> reloco::result<std::size_t> {
        RELOCO_FUZZ_CHECK(c.size() >= 10 && c.size() <= work.size() / 2);
        RELOCO_FUZZ_CHECK((std::to_integer<std::size_t>(c[4]) << 8U | std::to_integer<std::size_t>(c[5])) == c.size());
        // The frame is mostly right, so that what is inside gets read.
        const std::uint8_t how = in.take_byte();
        std::size_t n = 10U + in.take_byte();
        n = n < r.size() ? n : r.size();
        for (std::size_t i = 0; i < n; ++i) {
          r[i] = std::byte{0};
        }
        r[0] = std::byte{0x80};
        r[1] = c[1];
        r[4] = static_cast<std::byte>(n >> 8U);
        r[5] = static_cast<std::byte>(n & 0xFFU);
        for (std::size_t i = (how & 7U) == 0 ? 0 : 10; i < n; ++i) {
          r[i] = static_cast<std::byte>(in.take_byte());
        }
        return n;
      },
      work.as_span(), seed);
  const auto nothing = tpm2::auth::password({});
  const bytes pin = reloco::string_view("1234").as_bytes();
  const tpm2::entity something = tpm2::entity::of_digest(0x80000000U, reloco::sha256_digest{});
  for (int i = 0; i < 6 && in.size() != 0; ++i) {
    switch (in.take_byte() % 14U) {
    case 0:
      (void)tpm.property(0x100);
      break;
    case 1:
      (void)tpm.pcr_read(3);
      break;
    case 2:
      (void)tpm.random(out.as_span().first(64));
      break;
    case 3:
      (void)tpm.create_primary(tpm2::owner, nothing, tpm2::key_template::storage());
      break;
    case 4: {
      const auto blob = tpm.create(something, nothing, tpm2::key_template::sealed(), pin, pin, out.as_span());
      RELOCO_FUZZ_CHECK(!blob || blob->size() <= out.size());
      break;
    }
    case 5:
      (void)tpm.load(something, nothing, out.as_span().first(100));
      break;
    case 6:
      (void)tpm.find_key(0x81000001U);
      break;
    case 7: {
      const auto secret = tpm.unseal(something, nothing, out.as_span());
      RELOCO_FUZZ_CHECK(!secret || secret->size() <= out.size());
      break;
    }
    case 8:
      (void)tpm.sign(something, nothing, reloco::sha256_digest{});
      break;
    case 9: {
      const auto q = tpm.quote(something, nothing, pin, tpm2::pcr_set{0, 7}, out.as_span());
      RELOCO_FUZZ_CHECK(!q || q->said.size() <= out.size());
      break;
    }
    case 10:
      (void)tpm.nv_find(0x01800010U);
      break;
    case 11: {
      auto s = tpm.start_session(something, pin);
      if (s) {
        RELOCO_FUZZ_CHECK(s->hide().has_value());
        RELOCO_FUZZ_CHECK(!tpm.unseal(something, tpm2::auth::by(*s, pin), out.as_span()));
        RELOCO_FUZZ_CHECK(!tpm.nv_read(something, tpm2::auth::by(*s, pin), 0, out.as_span().first(8)));
      }
      break;
    }
    case 12:
      (void)tpm.nv_counter(something, nothing);
      break;
    default: {
      const auto s = tpm2::statement::parse(in.bytes());
      if (s) {
        RELOCO_FUZZ_CHECK(s->nonce.size() + s->signer.size() < in.size());
      }
      break;
    }
    }
  }
  return 0;
}
