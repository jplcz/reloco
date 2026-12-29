// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// lin.hpp and doip.hpp.
//
// Input: [which] and what comes from the line.
// Checked: every response that a LIN node takes has the right checksum; what either end of a DoIP connection sends is
// one message, and so are the answers to datagrams.

#include "fuzz_common.hpp"

#include <reloco/doip.hpp>
#include <reloco/lin.hpp>

namespace doip = reloco::doip;
namespace lin = reloco::lin;
using reloco::span;

namespace {

void whole(span<const std::byte> sent) {
  if (!sent.empty()) {
    const auto m = doip::read(sent);
    RELOCO_FUZZ_CHECK(m && m->has_value() && (*m)->size == sent.size());
  }
}

void bus(reloco_fuzz::input in) {
  lin::node n;
  while (in.size() != 0) {
    const std::byte b{in.take_byte()};
    if (b == std::byte{0}) {
      (void)n.on_break();
      continue;
    }
    const auto e = n.push(b);
    if (e && e->what == lin::event::header) {
      (void)n.expect(e->id % 8U + 1U);
    }
    if (e && e->what == lin::event::received) {
      RELOCO_FUZZ_CHECK(e->data.size() == e->id % 8U + 1U && lin::checksum(e->id, e->data) == b);
    }
  }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size);
  const unsigned which = in.take_byte();
  if (which % 2 == 0) {
    bus(in);
    return 0;
  }
  doip::tester tester(0x0E80, 0x1000);
  doip::entity entity(0x1000);
  const doip::vehicle self;
  span<const std::byte> rest = in.bytes();
  for (;;) {
    const auto m = doip::read(rest);
    if (!m || !m->has_value()) {
      return 0;
    }
    rest = rest.subspan((*m)->size);
    reloco::array<std::byte, 64> out{};
    if (const auto e = tester.take(**m, out.as_span())) {
      whole(e->send);
    }
    const auto e = entity.take(**m, out.as_span());
    RELOCO_FUZZ_CHECK(e.has_value());
    RELOCO_FUZZ_CHECK(e->what != doip::event::diagnostic || (entity.peer() == e->from && !e->data.empty()));
    whole(e->send);
    const auto a = doip::answer_datagram(**m, self, {}, out.as_span());
    RELOCO_FUZZ_CHECK(a.has_value());
    whole(*a);
    (void)doip::vehicle::read(**m);
  }
}
