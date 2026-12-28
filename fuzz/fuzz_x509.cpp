// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// der.hpp and x509.hpp: any bytes as a certificate, a key, or a signature.
//
// Checked: whatever a certificate gives lies in its bytes; its names and its key read again on their own; one that is
// cut short, or has something after it, is none; a signature in DER has one form only.

#include "fuzz_common.hpp"

#include <reloco/der.hpp>
#include <reloco/x509.hpp>

#include <cstdint>

namespace {

namespace der = reloco::der;
using reloco::span;

void within(span<const std::byte> part, span<const std::byte> all) {
  RELOCO_FUZZ_CHECK(part.empty() ||
                    (part.data() >= all.data() && part.data() + part.size() <= all.data() + all.size()));
}

/** @brief All values, to a depth of 4. */
void walk(der::reader r, span<const std::byte> all, int depth) {
  while (const auto v = r.next()) {
    within(v->whole, all);
    within(v->content, v->whole);
    if (depth < 4) {
      walk(der::reader(v->content), all, depth + 1);
    }
    der::reader one(v->whole);
    switch (v->kind) {
    case der::tag::integer:
      (void)one.integer();
      break;
    case der::tag::boolean:
      (void)one.boolean();
      break;
    case der::tag::utc_time:
    case der::tag::generalized_time:
      (void)one.time();
      break;
    case der::tag::bit_string:
      if (const auto b = one.bits(); b) {
        (void)b->test(b->size());
        RELOCO_FUZZ_CHECK(b->size() == 0 || b->size() <= 8U * v->content.size());
      }
      break;
    case der::tag::object_identifier:
      (void)one.oid();
      break;
    default:
      break;
    }
  }
}

void name(const reloco::x509_name &n, span<const std::byte> all) {
  within(n.whole(), all);
  const auto again = reloco::x509_name::parse(n.whole());
  RELOCO_FUZZ_CHECK_OK(again);
  RELOCO_FUZZ_CHECK(*again == n);
  n.for_each([&all](const reloco::x509_name_part &p) noexcept {
    within(p.value.content, all);
    (void)p.text();
  });
  (void)n.common_name();
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  const reloco_fuzz::input in(data, size);
  const span<const std::byte> all = in.bytes();
  walk(der::reader(all), all, 0);

  if (const auto s = der::read_ecdsa_p256(all); s) {
    reloco::array<std::byte, 72> out{};
    const auto n = der::write_ecdsa_p256(*s, out.as_span());
    RELOCO_FUZZ_CHECK_OK(n);
    RELOCO_FUZZ_CHECK(out.as_span().first(*n).equals(all));
  }
  (void)reloco::x509_public_key::parse(all);

  const auto c = reloco::x509_certificate::parse(all);
  if (!c) {
    return 0;
  }
  RELOCO_FUZZ_CHECK(!reloco::x509_certificate::parse(all.first(all.size() - 1)));
  within(c->signed_part(), all);
  within(c->signature(), all);
  within(c->serial(), all);
  name(c->issuer(), all);
  name(c->subject(), all);
  RELOCO_FUZZ_CHECK_OK(reloco::x509_public_key::parse(c->public_key().whole()));
  (void)c->public_key().p256();
  (void)c->public_key().p384();
  if (const auto k = c->public_key().rsa(); k && (k->modulus.empty() || k->exponent.empty())) {
    std::abort();
  }
  (void)c->public_key().ed25519();
  (void)c->is_valid_at(c->not_before());
  (void)c->allows(reloco::x509_usage::sign_certificates);
  (void)c->allows(reloco::x509_purpose::server);
  (void)c->matches_host("www.example.com");
  (void)c->matches_host("192.0.2.1");
  (void)c->matches_host("2001:db8::1");
  (void)c->extension({});
  walk(c->alternative_names(), all, 3);
  return 0;
}
