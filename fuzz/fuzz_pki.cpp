// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// pem.hpp, x509_request.hpp, x509_revocation.hpp and ocsp.hpp.
//
// Checked: what a message gives lies in its bytes, all lists end, and PEM that was read is written and read as the
// same.

#include "fuzz_common.hpp"

#include <reloco/ocsp.hpp>
#include <reloco/pem.hpp>
#include <reloco/string_view.hpp>
#include <reloco/x509_request.hpp>
#include <reloco/x509_revocation.hpp>

#include <cstdint>
#include <vector>

namespace der = reloco::der;
using reloco::span;
using reloco::string_view;

namespace {
void within(span<const std::byte> part, span<const std::byte> all) {
  RELOCO_FUZZ_CHECK(part.empty() ||
                    (part.data() >= all.data() && part.data() + part.size() <= all.data() + all.size()));
}
void pem(span<const std::byte> all) {
  reloco::pem_reader file(string_view::from_bytes(all));
  for (;;) {
    const auto block = file.next();
    if (!block || !block->has_value()) {
      return;
    }
    const string_view label = (*block)->label;
    std::vector<std::byte> room((*block)->max_size());
    const auto bytes = (*block)->decode(span<std::byte>(room));
    if (!bytes) {
      RELOCO_FUZZ_CHECK(bytes.error() == reloco::error::invalid_argument);
      continue;
    }
    std::vector<char> text(reloco::pem_size(label, bytes->size()));
    const auto n = reloco::pem_write(label, *bytes, span<char>(text));
    RELOCO_FUZZ_CHECK(n && *n == text.size());
    const auto again = reloco::pem_reader(string_view(text.data(), text.size())).next();
    RELOCO_FUZZ_CHECK(again && again->has_value());
    std::vector<std::byte> other(room.size());
    const auto same = (*again)->decode(span<std::byte>(other));
    RELOCO_FUZZ_CHECK(same && same->equals(*bytes));
  }
}
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  const reloco_fuzz::input in(data, size);
  const span<const std::byte> all = in.bytes();
  pem(all);
  if (const auto r = reloco::x509_request::parse(all); r) {
    within(r->signed_part(), all);
    within(r->signature(), all);
    within(r->subject().whole(), all);
    (void)r->public_key().ed25519();
    for (der::reader names = r->alternative_names(); !names.at_end();) {
      RELOCO_FUZZ_CHECK_OK(names.next());
    }
  }
  if (const auto l = reloco::x509_revocation_list::parse(all); l) {
    within(l->signed_part(), all);
    within(l->signature(), all);
    within(l->issuer().whole(), all);
    (void)l->find({});
  }
  if (const auto r = reloco::ocsp_response::parse(all); r) {
    within(r->signed_part(), all);
    within(r->signature(), all);
    within(r->nonce(), all);
    within(r->signer_key(), all);
    (void)r->find([&all](const reloco::ocsp_answer &a) noexcept {
      within(a.serial, all);
      within(a.issuer_key, all);
      return false;
    });
  }
  return 0;
}
