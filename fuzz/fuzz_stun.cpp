// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// net/stun.hpp: any datagram, and any message that is written.
//
// Checked: a message that is parsed can be read in every way; what is written is parsed again and says the same, is
// signed by its password and by no other, and never takes more room than there is.

#include "fuzz_common.hpp"

#include <reloco/net/stun.hpp>

#include <cstdint>
#include <vector>

namespace net = reloco::net;
namespace stun = reloco::net::stun;
using reloco::error;
using reloco::span;

namespace {
void read(span<const std::byte> datagram) {
  const auto m = stun::message::parse(datagram);
  if (!m) {
    RELOCO_FUZZ_CHECK(m.error() == error::bad_message);
    return;
  }
  RELOCO_FUZZ_CHECK(stun::is_message(datagram));
  stun::transaction_id id{};
  id.as_span().copy_from(m->id());
  (void)stun::read_response(datagram, id);
  for (const auto a : {stun::attribute::username, stun::attribute::fingerprint, stun::attribute::xor_mapped_address}) {
    if (const auto v = m->find(a)) {
      RELOCO_FUZZ_CHECK(v->size() <= datagram.size() - stun::header_size - 4);
    }
    (void)m->address(a);
  }
  RELOCO_FUZZ_CHECK(m->error_code() < 1000);
  (void)m->is_signed_by(datagram);
}
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size);
  const unsigned how = in.take_byte();
  if (how % 4 == 0) {
    read(in.bytes());
    return 0;
  }
  // As written, but with a header that is right.
  std::vector<std::byte> room(in.take_byte());
  stun::transaction_id id{};
  id[0] = std::byte{9};
  stun::writer w(span<std::byte>(room), static_cast<stun::message_type>(in.take_u16() & 0x3FFU), id.as_span());
  std::vector<std::byte> value(in.take_byte() % 64);
  for (std::byte &b : value) {
    b = static_cast<std::byte>(in.take_byte());
  }
  const std::uint16_t port = in.take_u16();
  const net::socket_address address(net::ipv4_address(in.take_byte(), 1, 2, 3), port);
  w.add(static_cast<stun::attribute>(in.take_u16() | 0x4000U), span<const std::byte>(value));
  w.add(stun::attribute::xor_mapped_address, address);
  if (how % 4 > 1) {
    w.sign(span<const std::byte>(value));
  }
  if (how % 4 > 2) {
    w.add_fingerprint();
  }
  const auto written = w.finish();
  if (!written) {
    RELOCO_FUZZ_CHECK(written.error() == error::capacity_exceeded && room.size() < 140 + value.size());
    return 0;
  }
  RELOCO_FUZZ_CHECK(written->size() <= room.size());
  const auto m = stun::message::parse(*written);
  RELOCO_FUZZ_CHECK_OK(m);
  const auto a = m->address(stun::attribute::xor_mapped_address);
  RELOCO_FUZZ_CHECK(a && *a == address);
  RELOCO_FUZZ_CHECK(m->is_signed_by(span<const std::byte>(value)) == (how % 4 > 1));
  value.push_back(std::byte{1});
  RELOCO_FUZZ_CHECK(!m->is_signed_by(span<const std::byte>(value)));
  const std::size_t written_size = written->size();
  room[in.take_byte() % written_size] ^= static_cast<std::byte>(in.take_byte());
  read(span<const std::byte>(room).first(written_size));
  return 0;
}
