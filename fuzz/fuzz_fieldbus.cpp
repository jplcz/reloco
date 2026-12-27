// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// modbus.hpp, isotp.hpp and uds.hpp: what comes over a field bus.
//
// Checked: a device answers every request with a PDU that `check_answer` takes, and touches only what `check` allowed;
// a frame reads the same whether it comes whole or in pieces; ISO-TP survives any frames, and between two ends with
// any block size and separation a message arrives as it was sent; an answer of UDS to any request is one to it.

#include "fuzz_common.hpp"

#include <reloco/isotp.hpp>
#include <reloco/modbus.hpp>
#include <reloco/uds.hpp>

#include <cstdint>
#include <vector>

namespace {

namespace modbus = reloco::modbus;
using reloco::duration;
using reloco::instant;
using reloco::span;

struct device {
  reloco::array<std::uint16_t, 100> values{};
  mutable std::uint32_t first{0};
  mutable std::uint32_t end{0};
  modbus::exception check(modbus::table, std::uint16_t at, std::uint16_t count, bool) const noexcept {
    if (at + count > 100) {
      return modbus::exception::illegal_address;
    }
    first = at < first || end == 0 ? at : first;
    end = at + std::uint32_t{count} > end ? at + std::uint32_t{count} : end;
    return modbus::exception::none;
  }
  std::uint16_t read(modbus::table, std::uint16_t at) const noexcept {
    RELOCO_FUZZ_CHECK(at >= first && at < end);
    return values[at];
  }
  void write(modbus::table, std::uint16_t at, std::uint16_t v) noexcept {
    RELOCO_FUZZ_CHECK(at >= first && at < end);
    values[at] = v;
  }
};

template <typename Framing> void framed(span<const std::byte> in, bool answer) {
  const auto f = Framing::read(in, answer);
  if (!f || !f->has_value()) {
    return;
  }
  RELOCO_FUZZ_CHECK((*f)->consumed <= in.size() && (*f)->pdu.size() <= modbus::max_pdu);
  for (std::size_t n = 0; n < (*f)->consumed; ++n) {
    const auto part = Framing::read(in.first(n), answer);
    RELOCO_FUZZ_CHECK(part && !part->has_value());
  }
  reloco::array<std::byte, modbus::max_frame> out{};
  const auto again = Framing::write(out.as_span(), (*f)->unit, (*f)->pdu, (*f)->transaction);
  RELOCO_FUZZ_CHECK_OK(again);
  RELOCO_FUZZ_CHECK(again->size() == (*f)->consumed);
}

void serve(span<const std::byte> in) {
  device d;
  reloco::array<std::byte, modbus::max_pdu> out{};
  const auto answer =
      modbus::serve(in.first(in.size() < modbus::max_pdu ? in.size() : modbus::max_pdu), d, out.as_span());
  if (!answer) {
    RELOCO_FUZZ_CHECK(in.empty());
    return;
  }
  if (std::to_integer<unsigned>(in[0]) >= 0x80) { // no function has such a number
    RELOCO_FUZZ_CHECK((*answer)[1] == static_cast<std::byte>(modbus::exception::illegal_function));
    return;
  }
  const auto good = modbus::check_answer(in, *answer);
  RELOCO_FUZZ_CHECK(good || good.error() == reloco::error::permission_denied);
}

void nonsense(reloco_fuzz::input &in) {
  reloco::isotp_options o;
  o.block_size = in.take_byte();
  reloco::isotp_link<64> link(o);
  instant now{};
  const std::vector<std::byte> message(40);
  (void)link.send({message.data(), message.size()});
  for (int i = 0; i < 200 && in.size() != 0; ++i) {
    reloco::can_frame f;
    f.size = static_cast<std::uint8_t>(in.take_byte() % 9U);
    for (std::size_t k = 0; k < f.size; ++k) {
      f.data[k] = static_cast<std::byte>(in.take_byte());
    }
    now = now + duration::from_millis(in.take_byte());
    const auto got = link.receive(f, now);
    if (got && got->has_value()) {
      RELOCO_FUZZ_CHECK(!(*got)->empty() && (*got)->size() <= 64);
    }
    (void)link.transmit(now);
  }
}

void talk(reloco_fuzz::input &in) {
  reloco::isotp_options here;
  here.send_id = 1;
  here.receive_id = 2;
  reloco::isotp_options there;
  there.send_id = 2;
  there.receive_id = 1;
  there.block_size = in.take_byte();
  there.separation = duration::from_micros(in.take_u16() * 2U);
  reloco::isotp_link<4095> a(here);
  reloco::isotp_link<4095> b(there);
  std::vector<std::byte> message(1U + in.take_u16() % 4095U);
  for (std::size_t i = 0; i < message.size(); ++i) {
    message[i] = static_cast<std::byte>(i * 31U >> 3U & 0xFFU);
  }
  RELOCO_FUZZ_CHECK_OK(a.send({message.data(), message.size()}));
  instant now{};
  for (int i = 0; i < 3000; ++i) {
    const auto f = a.transmit(now);
    if (f.has_value()) {
      const auto got = b.receive(*f, now);
      RELOCO_FUZZ_CHECK_OK(got);
      if (got->has_value()) {
        RELOCO_FUZZ_CHECK((*got)->size() == message.size());
        for (std::size_t k = 0; k < message.size(); ++k) {
          RELOCO_FUZZ_CHECK((**got)[k] == message[k]);
        }
        RELOCO_FUZZ_CHECK_OK(a.status());
        return;
      }
    }
    const auto back = b.transmit(now);
    if (back.has_value()) {
      RELOCO_FUZZ_CHECK_OK(a.receive(*back, now));
    } else if (!f.has_value()) {
      const auto next = a.next_timeout();
      RELOCO_FUZZ_CHECK(next.has_value());
      now = *next;
    }
  }
  RELOCO_FUZZ_CHECK(false); // it never came
}

/** @brief 0x40 is what tells an answer, so no service has it; and the answer to 0x3F would seem to refuse. */
bool is_service(std::byte b) { return (b & std::byte{0x40}) == std::byte{0} && b != std::byte{0x3F}; }

void diagnose(reloco_fuzz::input &in) {
  namespace uds = reloco::uds;
  const std::size_t size = in.take_byte() % 32U;
  const span<const std::byte> all = in.bytes();
  const span<const std::byte> request = all.first(size < all.size() ? size : all.size());
  const span<const std::byte> rest = all.subspan(request.size());

  if (const auto content = uds::check_answer(request, rest); content) {
    (void)uds::block_size_in(*content);
    const uds::trouble_codes codes(*content);
    for (std::size_t i = 0; i < codes.size(); ++i) {
      (void)codes[i].text();
    }
  }
  std::vector<std::byte> room(rest.size() + 4U);
  const uds::answer_writer w({room.data(), room.size()}, request);
  (void)w.id();
  RELOCO_FUZZ_CHECK(w.data().size() <= request.size());
  const auto no = w.refuse(uds::refusal::out_of_range);
  RELOCO_FUZZ_CHECK_OK(no);
  if (!request.empty()) {
    RELOCO_FUZZ_CHECK(uds::check_answer(request, *no).error() == reloco::error::permission_denied);
  }
  const auto yes = w.finish(rest);
  RELOCO_FUZZ_CHECK_OK(yes);
  if (yes->empty()) {
    RELOCO_FUZZ_CHECK(!uds::wants_answer(request));
  } else if (uds::refusal_in(*yes) == uds::refusal::none && is_service(request[0])) {
    const auto content = uds::check_answer(request, *yes);
    RELOCO_FUZZ_CHECK_OK(content);
    RELOCO_FUZZ_CHECK(content->equals(rest));
  }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  if (size > 1024) {
    return 0;
  }
  reloco_fuzz::input in(data, size);
  switch (in.take_byte() % 7U) {
  case 0:
    framed<modbus::rtu>(in.bytes(), true);
    break;
  case 1:
    framed<modbus::rtu>(in.bytes(), false);
    break;
  case 2:
    framed<modbus::tcp>(in.bytes(), true);
    break;
  case 3:
    serve(in.bytes());
    break;
  case 4:
    nonsense(in);
    break;
  case 5:
    diagnose(in);
    break;
  default:
    talk(in);
  }
  return 0;
}
