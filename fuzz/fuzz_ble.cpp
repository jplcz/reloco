// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// ble_host.hpp: a controller and another device that say anything at any time, and a program that asks for anything.
//
// Checked: the host never gives the controller more packets than it has room for, nor longer ones, nor a command before
// the last one was answered or given up; the application is asked only for connections that it knows, and for protected
// values only after the controller said that a connection is encrypted. With security and without.

#include "../tests/ble_toy_crypto.hpp"
#include "fuzz_common.hpp"

#include <reloco/ble_host.hpp>

#include <cstdint>

namespace ble = reloco::ble;
using reloco::array;
using reloco::duration;
using reloco::instant;
using reloco::span;

namespace {

constexpr array<ble::characteristic, 4> values{{
    {1, 0x2A37, ble::notify | ble::indicate | ble::read, "text"},
    {2, 0x2A39, ble::write | ble::write_without_response},
    {3, ble::uuid(reloco::uuid::literal("6e400002-b5a3-f393-e0a9-e50e24dcca9e")), ble::read | ble::write},
    {4, 0x2A38, ble::read | ble::write | ble::notify, {}, ble::protection::authenticated},
}};
constexpr array<ble::service, 1> services{{{0x180D, values}}};

struct app_t : ble::secure_application {
  array<bool, 0x1000> known{};
  array<bool, 0x1000> trusted{};
  array<ble::bond, 2> remembered{};
  std::uint8_t numbers{0};
  array<std::byte, 90> value_of{};

  void connected(ble::link_id link, const ble::link_info &) noexcept {
    RELOCO_FUZZ_CHECK(!known[link & 0xFFFU]);
    known[link & 0xFFFU] = true;
    trusted[link & 0xFFFU] = false;
  }
  void disconnected(ble::link_id link, std::uint8_t) noexcept {
    RELOCO_FUZZ_CHECK(known[link & 0xFFFU]);
    known[link & 0xFFFU] = false;
  }
  ble::read_result read(ble::link_id link, std::uint16_t id, std::size_t offset, span<std::byte> out) noexcept {
    RELOCO_FUZZ_CHECK(known[link & 0xFFFU] && (id == 1 || id == 3 || (id == 4 && trusted[link & 0xFFFU])));
    return ble::give(span<const std::byte>(value_of), offset, out);
  }
  ble::att_error write(ble::link_id link, std::uint16_t id, span<const std::byte> v) noexcept {
    RELOCO_FUZZ_CHECK(known[link & 0xFFFU] && (id == 2 || id == 3 || (id == 4 && trusted[link & 0xFFFU])) &&
                      v.size() <= 80U);
    return ble::att_error::none;
  }
  void subscribed(ble::link_id link, std::uint16_t, unsigned) noexcept { RELOCO_FUZZ_CHECK(known[link & 0xFFFU]); }
  void notified(ble::link_id link, std::uint16_t, span<const std::byte>) noexcept {
    RELOCO_FUZZ_CHECK(known[link & 0xFFFU]);
  }
  bool random(span<std::byte> out) noexcept {
    for (std::byte &b : out) {
      b = static_cast<std::byte>(++numbers);
    }
    return numbers < 250U;
  }
  bool may_pair(ble::link_id link) noexcept {
    RELOCO_FUZZ_CHECK(known[link & 0xFFFU]);
    return true;
  }
  span<const ble::bond> bonds() noexcept RELOCO_LIFETIMEBOUND { return remembered; }
  void paired(ble::link_id link, const ble::bond &b) noexcept {
    RELOCO_FUZZ_CHECK(known[link & 0xFFFU]);
    remembered[0] = b;
  }
  void secured(ble::link_id link, ble::protection now) noexcept {
    RELOCO_FUZZ_CHECK(known[link & 0xFFFU] && now != ble::protection::none);
    trusted[link & 0xFFFU] = now == ble::protection::authenticated;
  }
  void done(ble::link_id link, ble::att_error) noexcept { RELOCO_FUZZ_CHECK(known[link & 0xFFFU]); }
};

template <typename Security> int run(reloco_fuzz::input &in) {
  array<std::byte, 80> long_write{};
  ble::options o;
  o.long_write = long_write.as_span();
  o.pairing.io = static_cast<ble::io_capability>(in.take_byte() % 5U);
  ble::host<2, Security::on ? 70 : 60, 2, 2, Security> host(o, services);
  static app_t app;
  app = app_t{};
  instant now;
  const std::uint16_t part = static_cast<std::uint16_t>(27U + in.take_byte() % 64U);
  std::uint32_t room = 1U + in.take_byte() % 4U;
  const std::uint8_t buffers = static_cast<std::uint8_t>(room);
  std::uint16_t command = 0; // that waits for its answer
  std::uint16_t link = 1;
  array<std::byte, 120> m{};
  array<std::uint8_t, 0x1000> sent{}; // packets of each connection that the controller has
  const auto event = [&](std::initializer_list<unsigned> bytes) {
    std::size_t n = 0;
    for (const unsigned b : bytes) {
      m[n++] = static_cast<std::byte>(b);
    }
    host.received({ble::hci_type::event, span<const std::byte>(m).first(n)}, app);
  };
  const auto pull = [&](unsigned most) {
    for (unsigned i = 0; i < most; ++i) {
      const auto p = host.poll(app, now);
      if (!p) {
        return true;
      }
      if (p->type == ble::hci_type::command) {
        // A reset may come at any time: when there was no answer.
        RELOCO_FUZZ_CHECK(p->bytes.size() >= 3U && (command == 0 || ble::detail::get16(p->bytes, 0) == 0x0C03U) &&
                          p->bytes.size() == 3U + std::to_integer<std::size_t>(p->bytes[2]));
        command = ble::detail::get16(p->bytes, 0);
      } else {
        RELOCO_FUZZ_CHECK(room != 0 && p->bytes.size() > 4U && p->bytes.size() <= 4U + part);
        --room;
        ++sent[ble::detail::get16(p->bytes, 0) & 0xFFFU];
      }
    }
    return false;
  };
  const auto answer = [&](unsigned status) {
    const unsigned c = std::exchange(command, std::uint16_t{0});
    if (c == 0x0C03) {
      room = buffers;
      sent = {};
    }
    if (c == 0x2002) {
      event({0x0E, 7, 1, 2, 0x20, status, part, 0, buffers});
    } else if (c == 0x200D || c == 0x0406 || c == 0x2022 || c == 0x2013) {
      event({0x0F, 4, status, 1, c & 255U, c >> 8U});
    } else {
      event({0x0E, 10, 1, c & 255U, c >> 8U, status, 1, 2, 3, 4, 5, 6});
    }
  };
  for (unsigned i = 0; i < 12 && !host.is_ready(); ++i) {
    (void)pull(1);
    answer(0);
  }
  while (in.size() > 0) {
    const std::uint8_t what = in.take_byte();
    switch (what & 15U) {
    case 0: // anything from the controller, but for what it says of its room
    case 1: {
      const std::size_t n = 2U + in.take_byte() % 60U;
      for (std::size_t i = 0; i < n; ++i) {
        m[i] = static_cast<std::byte>(in.take_byte());
      }
      const auto code = std::to_integer<unsigned>(m[0]);
      if ((code == 0x3EU && m[2] != std::byte{1}) || code == 0x08U || code == 0x30U) {
        host.received({ble::hci_type::event, span<const std::byte>(m).first(n)}, app);
      }
      break;
    }
    case 2: // a connection
      link = static_cast<std::uint16_t>((what & 0x20U) != 0 ? 1U : link % 0xE00U + 1U);
      room += sent[link];
      sent[link] = 0;
      event({0x3E, 19,  1, 0, link & 255U, unsigned{link} >> 8U, what >> 4U & 1U, 0, 1, 2, 3, 4, 5, 6, 24, 0, 0,
             0,    200, 0, 0});
      break;
    case 3:
    case 4:
    case 5:
    case 6: { // a message, in up to two packets, mostly for values
      const std::size_t n = 1U + in.take_byte() % 65U;
      const bool well = (what & 0x10U) != 0;
      m[4] = static_cast<std::byte>(n);
      m[5] = std::byte{0};
      m[6] = static_cast<std::byte>(well ? 4U : 4U + in.take_byte() % 3U);
      m[7] = std::byte{0};
      for (std::size_t i = 0; i < n; ++i) {
        m[8U + i] = static_cast<std::byte>(in.take_byte());
      }
      ble::detail::put16(m, 0, static_cast<std::uint16_t>(link | 0x2000U));
      const std::size_t first = (what & 0x20U) != 0 ? 4U + n : 1U + n / 2U;
      ble::detail::put16(m, 2, static_cast<std::uint16_t>(first));
      host.received({ble::hci_type::acl, span<const std::byte>(m).first(4U + first)}, app);
      if (first < 4U + n) {
        const std::size_t rest = 4U + n - first;
        ble::detail::put16(m, first, static_cast<std::uint16_t>(link | 0x1000U));
        ble::detail::put16(m, first + 2U, static_cast<std::uint16_t>(rest));
        host.received({ble::hci_type::acl, span<const std::byte>(m).subspan(first, 4U + rest)}, app);
      }
      break;
    }
    case 7:
      answer((what & 0xF0U) == 0xF0U ? 12U : 0U);
      break;
    case 8: // a packet was sent
      if (sent[link] != 0) {
        --sent[link];
        ++room;
      }
      event({0x13, 5, 1, link & 255U, unsigned{link} >> 8U, 1, 0}); // or none was: then it must not count
      break;
    case 9:
      room += sent[link];
      sent[link] = 0;
      event({5, 4, 0, link & 255U, unsigned{link} >> 8U, 0x13});
      break;
    case 10:
      (void)host.advertise(ble::advertisement().flags());
      break;
    case 11:
      (what & 0x10U) != 0 ? (void)host.scan() : host.stop_scanning();
      (what & 0x20U) != 0 ? (void)host.connect({}) : host.cancel_connect();
      break;
    case 12:
      (void)host.notify(link, 1, span<const std::byte>(app.value_of).first(what >> 2U));
      (void)host.indicate(link, 1, span<const std::byte>(app.value_of).first(what >> 4U));
      break;
    case 13:
      (void)((what & 0x10U) != 0   ? host.find_services(link)
             : (what & 0x20U) != 0 ? host.find_characteristics(link, 1, 0xFFFF)
             : (what & 0x40U) != 0 ? host.find_descriptors(link, 1, 0xFFFF)
                                   : host.read(link, 3));
      break;
    case 14:
      (void)((what & 0x10U) != 0   ? host.write(link, 3, span<const std::byte>(app.value_of).first(what >> 3U))
             : (what & 0x20U) != 0 ? host.write_without_response(link, 3, span<const std::byte>(app.value_of).first(9))
             : (what & 0x40U) != 0 ? host.set_parameters(link, {})
                                   : host.disconnect(link));
      break;
    default:
      if constexpr (Security::on) {
        if ((what & 0x10U) != 0) {
          (void)host.secure(link);
        }
        if ((what & 0x20U) != 0) {
          (void)host.same_number(link, true);
          (void)host.enter_number(link, 1);
        }
      }
      now = now + duration::from_millis(std::uint64_t{in.take_byte()} * 20U);
      break;
    }
    if ((what & 0x80U) != 0) {
      (void)pull(2);
    }
  }
  return 0;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size);
  return in.take_byte() % 2U != 0 ? run<ble::security<ble_test::toy_crypto>>(in) : run<ble::no_security>(in);
}
