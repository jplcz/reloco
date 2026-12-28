// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// net/mdns.hpp: a responder, a browser and a query that get any messages.
//
// Input: messages, each [kind] [size, 2 bytes] [bytes]. kind bits 0-1: who sends it; bits 2-7: how much later.
// Checked: what they write is a message that can be read again; they do not write without end; found services make
// sense.

#include "fuzz_common.hpp"

#include <reloco/net/mdns.hpp>

namespace {

namespace mdns = reloco::net::mdns;
using reloco::duration;
using reloco::instant;
using reloco::span;

/** Whether all of it can be read. */
void check(span<const std::byte> m) {
  mdns::detail::reader r(m);
  RELOCO_FUZZ_CHECK(r.is_query() || r.is_response());
  std::size_t at = 12;
  const auto count = [&m](std::size_t i) { return reloco::net::dns::detail::load_u16(m, i); };
  for (std::size_t i = 0; i < count(4); ++i) {
    const auto end = reloco::net::dns::detail::after_name(m, at);
    RELOCO_FUZZ_CHECK(end.has_value());
    at = *end + 4;
  }
  for (std::size_t i = 0; i < std::size_t{count(6)} + count(8) + count(10); ++i) {
    RELOCO_FUZZ_CHECK(reloco::net::dns::detail::next_record(m, at).has_value());
  }
  RELOCO_FUZZ_CHECK(at == m.size());
}

template <typename Node>
void step(Node &node, span<const std::byte> message, const reloco::net::socket_address &sender, instant now) {
  std::byte out[mdns::max_message];
  if (const std::size_t n = node.receive(message, sender, now, span<std::byte>(out)); n != 0) {
    check(span<const std::byte>(out).first(n));
  }
  int left = 100;
  for (std::size_t n = node.poll(now, span<std::byte>(out)); n != 0; n = node.poll(now, span<std::byte>(out))) {
    check(span<const std::byte>(out).first(n));
    RELOCO_FUZZ_CHECK(--left != 0);
  }
  const auto next = node.deadline();
  RELOCO_FUZZ_CHECK(!next.has_value() || *next > now);
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size);
  const reloco::array<reloco::net::socket_address, 1> addresses{
      reloco::net::socket_address(reloco::net::ipv4_address(192, 0, 2, 7), 0)};
  const reloco::array<reloco::string_view, 1> text{"a=b"};
  const reloco::array<mdns::service, 2> services{mdns::service{"L", "_x._tcp", 1, text.as_span()},
                                                 mdns::service{"M", "_x._tcp", 2}};
  instant now = instant() + duration::from_secs(1000);
  mdns::responder offer({"h", addresses.as_span()}, services.as_span());
  reloco::array<mdns::found_service, 3> room{};
  mdns::browser find("_x._tcp", room.as_span());
  mdns::host_query ask("h");
  RELOCO_FUZZ_CHECK_OK(offer.start(now, size));
  RELOCO_FUZZ_CHECK_OK(find.start(now, size));
  RELOCO_FUZZ_CHECK_OK(ask.start(now, size));
  while (in.size() >= 3) {
    const unsigned kind = in.take_byte();
    std::size_t n = in.take_byte();
    n = std::min(n << 8U | in.take_byte(), in.size());
    std::byte message[1500];
    n = std::min(n, sizeof(message));
    for (std::size_t i = 0; i < n; ++i) {
      message[i] = static_cast<std::byte>(in.take_byte());
    }
    const reloco::net::socket_address sender(reloco::net::ipv4_address(192, 0, 2, 9),
                                             (kind & 3U) == 0 ? std::uint16_t{999} : mdns::port);
    now = now + duration::from_millis(std::uint64_t{1} << (kind >> 2U & 31U) >> 4U);
    step(offer, span<const std::byte>(message).first(n), sender, now);
    step(find, span<const std::byte>(message).first(n), sender, now);
    step(ask, span<const std::byte>(message).first(n), sender, now);
    for (const mdns::found_service &s : find.services()) {
      RELOCO_FUZZ_CHECK(!s.instance().empty() && s.is_ready() == (s.is_ready() && s.addresses() != 0));
      for (std::size_t i = 0; i < s.addresses(); ++i) {
        (void)s.address(i);
      }
      (void)s.text("a");
    }
  }
  return 0;
}
