// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// serial_link.hpp: two ends over a line that loses, damages and invents bytes.
//
// Input: steps of two bytes each: what happens, and how much or to which byte.
// Checked: nothing that comes is made up or comes twice or out of order; no part of the input is left over without
// need; once the line is good, everything arrives, and both ends come to rest.

#include "fuzz_common.hpp"

#include <reloco/serial_link.hpp>

#include <deque>
#include <vector>

namespace {

using reloco::duration;
using reloco::instant;
using reloco::span;
using link = reloco::serial_link<16, 3>;
using bytes = std::vector<std::byte>;

struct end {
  link l;
  bytes line{}; // to the other end
  unsigned sent{0};
  unsigned seen{0};
};

void check_deadline(const end &e) { (void)e.l.next_timeout(); }

void transmit(end &e, instant now) {
  reloco::array<std::byte, link::max_frame> frame{};
  for (int i = 0; i < 20; ++i) {
    const std::size_t n = e.l.transmit(frame.as_span(), now);
    RELOCO_FUZZ_CHECK(n <= frame.size());
    if (n == 0) {
      return;
    }
    e.line.insert(e.line.end(), frame.begin(), frame.begin() + static_cast<std::ptrdiff_t>(n));
  }
  RELOCO_FUZZ_CHECK(false); // at one moment there is an end to it
}
void deliver(end &from, end &to, std::size_t n, instant now) {
  n = std::min(n, from.line.size());
  span<const std::byte> left(from.line.data(), n);
  while (!left.empty()) {
    const auto got = to.l.receive(left, now);
    RELOCO_FUZZ_CHECK(got.consumed != 0 && got.consumed <= left.size());
    if (got.packet.has_value()) {
      RELOCO_FUZZ_CHECK(got.packet->size() == 2);
      const unsigned number =
          std::to_integer<unsigned>((*got.packet)[0]) << 8U | std::to_integer<unsigned>((*got.packet)[1]);
      RELOCO_FUZZ_CHECK(number == to.seen && number < from.sent);
      ++to.seen;
    }
    left = left.subspan(got.consumed);
  }
  from.line.erase(from.line.begin(), from.line.begin() + static_cast<std::ptrdiff_t>(n));
}
void say(end &e) {
  const reloco::array<std::byte, 2> packet{static_cast<std::byte>(e.sent >> 8U), static_cast<std::byte>(e.sent)};
  const auto r = e.l.send(packet.as_span());
  RELOCO_FUZZ_CHECK(r || r.error() == reloco::error::try_again);
  e.sent += r ? 1U : 0U;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  if (size > 2048) {
    return 0;
  }
  const duration timeout = duration::from_millis(10);
  end a{link(1, timeout)};
  end b{link(2, timeout)};
  instant now{};
  for (std::size_t i = 0; i + 1 < size; i += 2) {
    end &from = (data[i] & 1U) != 0 ? a : b;
    end &to = (data[i] & 1U) != 0 ? b : a;
    const std::size_t v = data[i + 1];
    switch (data[i] >> 1U & 7U) {
    case 0:
      say(from);
      break;
    case 1:
    case 2:
      transmit(from, now);
      break;
    case 3:
    case 4:
      deliver(from, to, v, now);
      break;
    case 5:
      if (!from.line.empty()) {
        from.line[v % from.line.size()] ^= static_cast<std::byte>(1U << (data[i] >> 4U & 7U));
      }
      break;
    case 6:
      if (!from.line.empty()) {
        from.line.erase(from.line.begin() + static_cast<std::ptrdiff_t>(v % from.line.size()));
      }
      break;
    default:
      now = now + duration::from_millis(v);
    }
    check_deadline(from);
  }
  for (int i = 0; i < 200; ++i) {
    transmit(a, now);
    transmit(b, now);
    deliver(a, b, a.line.size(), now);
    deliver(b, a, b.line.size(), now);
    now = now + duration::from_millis(100);
  }
  RELOCO_FUZZ_CHECK(a.seen == b.sent && b.seen == a.sent && a.l.idle() && b.l.idle());
  return 0;
}
