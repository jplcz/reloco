// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// quic_packet.hpp: heads of anything. Checked: what a head refers to is inside the datagram, and varints and numbers of
// packets are the same after a round trip.

#include "fuzz_common.hpp"

#include <reloco/array.hpp>
#include <reloco/quic_packet.hpp>

#include <cstdint>

namespace quic = reloco::quic;

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size);
  const std::uint64_t number = in.take_u64() & (quic::max_varint >> 8U);
  const std::uint64_t behind = in.take_u16();
  // A number is found again if less than half of what its bits can say lies between.
  const std::uint64_t expected = number > behind ? number - behind : 0U;
  RELOCO_FUZZ_CHECK(quic::full_number(number & 0xFFFFFFU, 24, expected) == number);
  reloco::array<std::byte, 8> room{};
  quic::writer w(room.as_span());
  w.varint(number);
  const std::size_t n = w.size();
  RELOCO_FUZZ_CHECK(w.good() && n == quic::varint_size(number));
  quic::reader r(room.as_span().first(n));
  RELOCO_FUZZ_CHECK(r.varint() == number && r.empty());

  const std::size_t id_size = in.take_byte() % 24U;
  auto rest = in.bytes();
  for (int i = 0; i < 8 && !rest.empty(); ++i) {
    const auto head = quic::packet_head::parse(rest, id_size);
    if (!head) {
      break;
    }
    RELOCO_FUZZ_CHECK(head->size != 0 && head->size <= rest.size() && head->number_at <= head->size);
    RELOCO_FUZZ_CHECK(head->token.size() < rest.size());
    rest = rest.subspan(head->size);
  }
  return 0;
}
