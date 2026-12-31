// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// webauthn.hpp: client data and an attestation object of anybody.
//
// Checked: what a credential gives lies in the object; nobody is logged in without a key.

#include "fuzz_common.hpp"

#include <reloco/array.hpp>
#include <reloco/webauthn.hpp>

#include <cstdint>

using reloco::span;

namespace {
void within(span<const std::byte> part, span<const std::byte> all) {
  RELOCO_FUZZ_CHECK(part.empty() ||
                    (part.data() >= all.data() && part.data() + part.size() <= all.data() + all.size()));
}
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size);
  const std::size_t want = in.take_u16();
  const span<const std::byte> all = in.bytes();
  const std::size_t json = want < all.size() ? want : all.size();
  const span<const std::byte> object = all.subspan(json);
  reloco::array<std::byte, 32> challenge{};
  for (std::size_t i = 0; i < challenge.size(); ++i) {
    challenge[i] = static_cast<std::byte>(i);
  }
  const reloco::array<reloco::string_view, 1> origins{"https://example.com"};
  reloco::webauthn_expected mine;
  mine.challenge = challenge.as_span();
  mine.origins = origins.as_span();
  mine.rp_id = "example.com";
  RELOCO_FUZZ_CHECK(!reloco::webauthn_check(all.first(json), object, {}, {}, mine));
  const auto c = reloco::webauthn_register(all.first(json), object, mine);
  if (c) {
    within(c->id, object);
    within(c->public_key, object);
    within(c->model, object);
    within(c->statement, object);
    RELOCO_FUZZ_CHECK(c->flags.present && c->flags.verified && !c->id.empty());
  }
  return 0;
}
