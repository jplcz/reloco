// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// cbor_item.hpp, cose.hpp and cwt.hpp: any bytes as an item, a message, a key or claims.
//
// Checked: what they give lies in the input; an item that was read is read again on its own, and has the size that
// cbor.hpp finds; claims come back after writing them; a message that was made here is opened, and a changed one is
// not.

#include "fuzz_common.hpp"

#include <reloco/array.hpp>
#include <reloco/cbor.hpp>
#include <reloco/cbor_item.hpp>
#include <reloco/cose.hpp>
#include <reloco/cwt.hpp>

#include <cstdint>

namespace {

using reloco::cbor_item;
using reloco::cbor_item_reader;
using reloco::cbor_kind;
using reloco::span;

void within(span<const std::byte> part, span<const std::byte> all) {
  RELOCO_FUZZ_CHECK(part.empty() ||
                    (part.data() >= all.data() && part.data() + part.size() <= all.data() + all.size()));
}

/** @brief All items, to a depth of 4. */
void walk(cbor_item_reader r, span<const std::byte> all, int depth) {
  while (!r.at_end()) {
    const auto item = r.next();
    if (!item) {
      return;
    }
    const cbor_item &i = *item;
    within(i.whole, all);
    within(i.content, i.whole);
    cbor_item_reader again(i.whole);
    RELOCO_FUZZ_CHECK(again.next().has_value() && again.at_end());
    if (depth < 4 && (i.kind == cbor_kind::array || i.kind == cbor_kind::map || i.kind == cbor_kind::tag)) {
      walk(cbor_item_reader(i.content), all, depth + 1);
      for (cbor_item_reader inner(i.content); !inner.at_end();) {
        RELOCO_FUZZ_CHECK(inner.next().has_value()); // what is in it was checked with it
      }
    }
  }
}

void compare(span<const std::byte> all) {
  reloco::cbor_reader whole(all);
  for (;;) {
    const auto e = whole.next();
    if (!e) {
      return; // among others text that is not UTF-8, which cbor_item.hpp does not look at
    }
    if (e->encoded ||
        ((e->kind == reloco::data_kind::begin_array || e->kind == reloco::data_kind::begin_object) && !e->sized)) {
      return;
    }
    if (e->kind == reloco::data_kind::end) {
      break;
    }
  }
  cbor_item_reader r(all);
  const auto i = r.next();
  RELOCO_FUZZ_CHECK(i.has_value() && i->whole.size() == whole.consumed());
}

void message(span<const std::byte> all) {
  const auto m = reloco::cose_message::parse(all, reloco::cose_kind::mac0);
  if (m) {
    within(m->unchecked_payload(), all);
    within(m->signature(), all);
    within(m->key_id(), all);
    within(m->iv(), all);
    const reloco::array<std::byte, 1> key{std::byte{7}};
    RELOCO_FUZZ_CHECK(!reloco::cose_verify_mac0(*m, key.as_span()).has_value());
  }
  (void)reloco::cose_message::parse(all);
  (void)reloco::cose_key::parse(all);
}

void claims(span<const std::byte> all) {
  const auto c = reloco::cwt_claims::parse(all);
  if (!c) {
    return;
  }
  (void)c->is_for("a");
  reloco::cwt_claims plain = *c;
  plain.more = {};
  if (!c->audiences.empty()) {
    plain.audience = {};
  }
  reloco::array<std::byte, 4200> out{};
  const auto written = reloco::write_cwt_claims(plain, out.as_span());
  RELOCO_FUZZ_CHECK(written.has_value());
  const auto again = reloco::cwt_claims::parse(*written);
  RELOCO_FUZZ_CHECK(again.has_value() && again->issuer == plain.issuer && again->subject == plain.subject &&
                    again->audience == plain.audience && again->expires == plain.expires &&
                    again->not_before == plain.not_before && again->issued == plain.issued);
}

void made(span<const std::byte> all) {
  if (all.size() < 5) {
    return;
  }
  const span<const std::byte> key = all.first(3);
  const span<const std::byte> payload = all.subspan(3);
  reloco::cose_options options;
  options.key_id = key;
  options.content_type = std::to_integer<std::int32_t>(all[0]);
  reloco::array<std::byte, 4400> out{};
  const auto sent = reloco::cose_mac0(key, payload, out.as_span(), options);
  RELOCO_FUZZ_CHECK(sent.has_value() && sent->size() <= payload.size() + reloco::cose_overhead(3));
  const auto m = reloco::cose_message::parse(*sent);
  RELOCO_FUZZ_CHECK(m.has_value() && reloco::cose_verify_mac0(*m, key).has_value() &&
                    m->content_type() == options.content_type);
  out[sent->size() - 1U - std::to_integer<std::size_t>(all[1]) % (payload.size() + 32U)] ^= std::byte{0x10};
  const auto bad = reloco::cose_message::parse(out.as_span().first(sent->size()));
  RELOCO_FUZZ_CHECK(!bad.has_value() || !reloco::cose_verify_mac0(*bad, key).has_value());
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  const span<const std::byte> all(reinterpret_cast<const std::byte *>(data), size < 4096 ? size : 4096);
  walk(cbor_item_reader(all), all, 0);
  compare(all);
  message(all);
  claims(all);
  made(all);
  return 0;
}
