// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// j1939.hpp and canopen.hpp: devices on a CAN bus.
//
// Input: [mode] then for mode bits 0-1: 0, frames for a J1939 node; 1, frames for a CANopen node; 2, frames for an SDO
// client; 3, a transfer between two CANopen ends or two J1939 nodes, with a frame that may be lost.
// Checked: any frames do no harm; messages are no larger than they may be; without a loss, what was sent arrives; with
// one, both ends come to an end.

#include "fuzz_common.hpp"

#include <reloco/canopen.hpp>
#include <reloco/j1939.hpp>

#include <algorithm>
#include <vector>

namespace {

namespace co = reloco::canopen;
namespace j1939 = reloco::j1939;
using reloco::can_frame;
using reloco::duration;
using reloco::instant;
using reloco::span;
using bytes = std::vector<std::byte>;

struct memory {
  bytes data;
  reloco::result<std::size_t> read(std::uint16_t index, std::uint8_t, span<std::byte> out) noexcept {
    if (index != 0x3000) {
      return reloco::unexpected(reloco::error::not_found);
    }
    if (data.size() > out.size()) {
      return reloco::unexpected(reloco::error::message_too_large);
    }
    std::copy(data.begin(), data.end(), out.begin());
    return data.size();
  }
  reloco::result<void> write(std::uint16_t, std::uint8_t, span<const std::byte> in) noexcept {
    data.assign(in.begin(), in.end());
    return {};
  }
};

can_frame frame(reloco_fuzz::input &in, bool extended) {
  can_frame f;
  f.id = extended ? (std::uint32_t{in.take_u16()} << 16U | in.take_u16()) & 0x1FFFFFFFU : in.take_u16() & 0x7FFU;
  f.extended = extended;
  f.size = static_cast<std::uint8_t>(in.take_byte() % 9U);
  for (std::size_t k = 0; k < f.size; ++k) {
    f.data[k] = static_cast<std::byte>(in.take_byte());
  }
  return f;
}
bytes some(std::size_t n) {
  bytes out(n);
  for (std::size_t i = 0; i < n; ++i) {
    out[i] = static_cast<std::byte>(i * 7U + i / 256U);
  }
  return out;
}

void to_j1939(reloco_fuzz::input &in) {
  j1939::node_options o;
  o.name = in.take_u64();
  o.address = 0x80;
  o.can_change = (o.name >> 63U) != 0;
  j1939::node<100> n(o);
  instant now{};
  n.start(now);
  const bytes data = some(60);
  while (in.size() != 0) {
    now = now + duration::from_millis(in.take_byte() * 5U);
    while (n.transmit(now).has_value()) {
    }
    j1939::header h;
    h.pgn = 0xFE00;
    (void)n.send(h, {data.data(), data.size()});
    const auto m = n.receive(frame(in, true), now);
    RELOCO_FUZZ_CHECK(!m || !m->has_value() || (*m)->data.size() <= 100);
  }
}
void to_canopen(reloco_fuzz::input &in) {
  memory m{some(20)};
  co::node_options o;
  o.id = 5;
  co::node<memory, 32> n(m, o);
  instant now{};
  n.start(now);
  while (in.size() != 0) {
    now = now + duration::from_millis(in.take_byte() * 5U);
    for (int i = 0; i < 10 && n.transmit(now).has_value(); ++i) {
    }
    (void)n.receive(frame(in, false), now);
    RELOCO_FUZZ_CHECK(m.data.size() <= 32);
  }
}
void to_client(reloco_fuzz::input &in, bool writing) {
  bytes back(40);
  const bytes data = some(40);
  co::sdo_client c;
  if (writing) {
    RELOCO_FUZZ_CHECK_OK(c.write(5, 0x3000, 0, {data.data(), data.size()}));
  } else {
    RELOCO_FUZZ_CHECK_OK(c.read(5, 0x3000, 0, {back.data(), back.size()}));
  }
  instant now{};
  while (in.size() != 0) {
    (void)c.transmit(now);
    can_frame f = frame(in, false);
    f.id = 0x585;
    c.receive(f, now);
    RELOCO_FUZZ_CHECK(c.status().value_or(0) <= 40);
  }
}

void sdo(std::size_t size, bool writing, std::size_t lost) {
  const bytes data = some(size);
  bytes back(300);
  memory m{writing ? bytes() : data};
  co::node_options o;
  o.id = 5;
  co::node<memory, 300> n(m, o);
  co::sdo_client c;
  if (writing) {
    RELOCO_FUZZ_CHECK_OK(c.write(5, 0x3000, 0, {data.data(), data.size()}));
  } else {
    RELOCO_FUZZ_CHECK_OK(c.read(5, 0x3000, 0, {back.data(), back.size()}));
  }
  instant now{};
  n.start(now);
  std::size_t frames = 0;
  for (std::size_t i = 0; i < 2000 && !c.status() && c.status().error() == reloco::error::busy; ++i) {
    while (const auto f = c.transmit(now)) {
      if (++frames != lost) {
        (void)n.receive(*f, now);
      }
    }
    bool any = false;
    while (const auto f = n.transmit(now)) {
      any = true;
      if (++frames != lost) {
        c.receive(*f, now);
      }
    }
    if (!any) {
      now = now + duration::from_millis(100);
    }
  }
  if (lost == 0 || lost > frames) {
    RELOCO_FUZZ_CHECK_OK(c.status());
    RELOCO_FUZZ_CHECK(c.status().value_or(~std::size_t{0}) == size);
    back.resize(size);
    RELOCO_FUZZ_CHECK((writing ? m.data : back) == data);
  } else {
    RELOCO_FUZZ_CHECK(c.status() || c.status().error() != reloco::error::busy);
  }
}
void transport(std::size_t size, bool to_all, std::size_t lost) {
  j1939::node_options o;
  o.name = 1;
  o.address = 0x81;
  j1939::node<1785> a(o);
  o.name = 2;
  o.address = 0x82;
  j1939::node<1785> b(o);
  instant now{};
  a.start(now);
  b.start(now);
  const bytes data = some(size);
  bool sent = false;
  std::size_t arrived = 0;
  std::size_t frames = 0;
  for (int i = 0; i < 4000; ++i) {
    if (!sent && a.address() == 0x81 && b.address() == 0x82) {
      j1939::header h;
      h.pgn = to_all ? 0xFE00 : 0xEF00;
      h.destination = to_all ? j1939::everybody : 0x82;
      RELOCO_FUZZ_CHECK_OK(a.send(h, {data.data(), data.size()}));
      sent = true;
      frames = 0;
    }
    bool any = false;
    if (const auto f = a.transmit(now); f.has_value()) {
      any = true;
      if (++frames != lost || !sent) {
        const auto m = b.receive(*f, now);
        if (m && m->has_value() && (*m)->pgn != j1939::pgn_address_claim) {
          RELOCO_FUZZ_CHECK((*m)->data.size() == size && reloco_fuzz::same((*m)->data.data(), data.data(), size));
          ++arrived;
        }
      }
    }
    if (const auto f = b.transmit(now); f.has_value()) {
      any = true;
      if (++frames != lost || !sent) {
        (void)a.receive(*f, now);
      }
    }
    if (!any) {
      if (sent && !a.next_timeout().has_value() && !b.next_timeout().has_value()) {
        break;
      }
      now = now + duration::from_millis(10);
    }
  }
  RELOCO_FUZZ_CHECK(sent && !a.next_timeout().has_value() && !b.next_timeout().has_value());
  RELOCO_FUZZ_CHECK(arrived <= 1 && (arrived == 1 || (lost != 0 && lost <= frames)));
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  if (size > 2048) {
    return 0;
  }
  reloco_fuzz::input in(data, size);
  const unsigned mode = in.take_byte();
  switch (mode & 3U) {
  case 0:
    to_j1939(in);
    break;
  case 1:
    to_canopen(in);
    break;
  case 2:
    to_client(in, (mode & 4U) != 0);
    break;
  default: {
    const std::size_t n = in.take_u16();
    const std::size_t lost = in.take_byte();
    if ((mode & 4U) != 0) {
      sdo(n % 300U, (mode & 8U) != 0, lost);
    } else {
      transport(n % 1786U, (mode & 8U) != 0, lost);
    }
  }
  }
  return 0;
}
