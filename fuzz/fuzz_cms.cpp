// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// cms.hpp and der::writer.
//
// Checked: what a message gives lies in its bytes; its signers and certificates read; and a value that is read as DER
// is written as the same bytes.

#include "fuzz_common.hpp"

#include <reloco/cms.hpp>
#include <reloco/der.hpp>

#include <cstdint>

namespace der = reloco::der;
using reloco::span;

namespace {
void within(span<const std::byte> part, span<const std::byte> all) {
  RELOCO_FUZZ_CHECK(part.empty() ||
                    (part.data() >= all.data() && part.data() + part.size() <= all.data() + all.size()));
}
void write_again(span<const std::byte> all) {
  der::reader in(all);
  const auto v = in.next();
  if (!v) {
    return;
  }
  reloco::array<std::byte, 600> room{};
  der::writer w(room.as_span());
  const auto n = der::reader(v->whole).integer();
  const auto t = der::reader(v->whole).time();
  const auto p = der::reader(v->whole).positive();
  if (n) {
    w.integer(*n);
  } else if (p) {
    w.positive(*p);
  } else if (t && v->content.size() == (t->year() >= 1950 && t->year() < 2050 ? 13U : 15U)) {
    w.time(*t);
  } else {
    w.value(v->kind, v->content);
  }
  const auto out = w.finish();
  RELOCO_FUZZ_CHECK(out ? out->equals(v->whole) : v->whole.size() > room.size());
}
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  const reloco_fuzz::input in(data, size);
  const span<const std::byte> all = in.bytes();
  write_again(all);
  const auto m = reloco::cms_signed_data::parse(all);
  if (!m) {
    return 0;
  }
  within(m->content_type(), all);
  if (m->content()) {
    within(*m->content(), all);
  }
  der::reader signers = m->signers();
  for (;;) {
    const auto next = m->next_signer(signers);
    if (!next || !*next) {
      break;
    }
    const reloco::cms_signer &s = **next;
    within(s.serial(), all);
    within(s.key_identifier(), all);
    within(s.signature(), all);
    within(s.signed_part(), all);
    if (const auto d = s.message_digest()) {
      within(*d, all);
    }
    (void)s.signing_time();
    (void)s.has_content_type();
    if (const auto c = m->find_certificate(s)) {
      within(c->whole(), all);
      RELOCO_FUZZ_CHECK(s.has_certificate(*c));
    }
  }
  return 0;
}
