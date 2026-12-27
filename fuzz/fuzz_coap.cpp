// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// coap.hpp: any datagram.
//
// Checked: what reads as a message is written again from its parts, and that reads the same; the writer gives whole
// messages or an error, never bytes outside of its room.

#include "fuzz_common.hpp"

#include <reloco/coap.hpp>

#include <cstdint>

namespace coap = reloco::coap;

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  if (size > 2048) {
    return 0;
  }
  reloco_fuzz::input in(data, size);
  const std::size_t room_size = in.take_u16() % 2500U;
  const auto m = coap::message::parse(in.bytes());
  if (!m) {
    RELOCO_FUZZ_CHECK(m.error() == reloco::error::bad_message);
    return 0;
  }
  static reloco::array<std::byte, 2500> room;
  coap::message_writer w(room.as_span().first(room_size));
  w.begin(m->type(), m->code(), m->id(), m->token());
  auto all = m->options();
  std::uint32_t last = 0;
  for (;;) {
    const auto o = all.next();
    RELOCO_FUZZ_CHECK_OK(o);
    if (!o->has_value()) {
      break;
    }
    RELOCO_FUZZ_CHECK(static_cast<std::uint32_t>((*o)->number) >= last);
    last = static_cast<std::uint32_t>((*o)->number);
    RELOCO_FUZZ_CHECK(m->find((*o)->number).has_value());
    (void)(*o)->number_value();
    w.add((*o)->number, (*o)->value);
  }
  (void)m->has_unknown_critical();
  (void)m->path_is("a/b");
  (void)m->find_block(coap::option::block1);
  const auto again = w.finish(m->payload());
  if (!again) {
    RELOCO_FUZZ_CHECK(again.error() == reloco::error::capacity_exceeded);
    return 0;
  }
  const auto n = coap::message::parse(*again);
  RELOCO_FUZZ_CHECK_OK(n);
  RELOCO_FUZZ_CHECK(n->type() == m->type() && n->code() == m->code() && n->id() == m->id() && n->token() == m->token());
  RELOCO_FUZZ_CHECK(n->payload().size() == m->payload().size());
  auto left = m->options();
  auto right = n->options();
  for (;;) {
    const auto a = left.next();
    const auto b = right.next();
    RELOCO_FUZZ_CHECK(a && b && a->has_value() == b->has_value());
    if (!a->has_value()) {
      return 0;
    }
    RELOCO_FUZZ_CHECK((*a)->number == (*b)->number && (*a)->text() == (*b)->text());
  }
}
