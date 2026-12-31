// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// lwm2m.hpp: several datagrams of a server, and time that passes between them.
//
// Checked: an answer fits and is a CoAP message; nobody but a bootstrap server touches the Security object; a value is
// only set if all values of its message could be; what the client reads out loud it can read itself.

#include "fuzz_common.hpp"

#include <reloco/array.hpp>
#include <reloco/coap.hpp>
#include <reloco/duration.hpp>
#include <reloco/instant.hpp>
#include <reloco/lwm2m.hpp>

#include <cstdint>

namespace coap = reloco::coap;
namespace lwm2m = reloco::lwm2m;
using lwm2m::path;
using lwm2m::value;
using reloco::duration;
using reloco::instant;
using reloco::span;

namespace {
constexpr reloco::array<path, 9> names{{path(0, 0, 0), path(1, 0, 1), path(3, 0, 0), path(3, 0, 4), path(3, 0, 6, 0),
                                        path(3, 0, 6, 1), path(5, 0, 0), path(9, 0, 1), path(3303, 0, 5700)}};
struct device {
  [[nodiscard]] bool next(path &p) const noexcept { return lwm2m::next_of(names.as_span(), p); }
  [[nodiscard]] value get(const path &p) const noexcept {
    return p[0] == 0       ? value::text("secret")
           : p[0] == 1     ? value::integer(number)
           : p[0] == 3303  ? value::decimal(number, 2)
           : p == names[2] ? value::text("a \"pump\"")
           : p == names[4] ? value::boolean(true)
           : p == names[5] ? value::link(3, 0)
                           : value::missing();
  }
  coap::code set(const path &p, const value &v, bool commit) noexcept {
    RELOCO_FUZZ_CHECK(p[0] != 0 || bootstraps);
    const auto n = v.as_integer();
    const auto text = v.as_text();
    seen += v.as_decimal(3).value_or(1) != 0 ? 1U : 0U;
    seen += v.as_real_bits().value_or(1) != 0 ? 1U : 0U;
    seen += v.as_link().has_value() ? 1U : 0U;
    seen += text ? static_cast<unsigned>(text->size()) : 0U;
    const bool good = n.has_value() && *n != 7;
    RELOCO_FUZZ_CHECK(good || !commit);
    if (commit) {
      number = *n;
    }
    return good ? coap::code::changed : coap::code::bad_request;
  }
  coap::code set_part(const path &, std::uint64_t offset, span<const std::byte> part, bool last) noexcept {
    RELOCO_FUZZ_CHECK(offset == 0 || offset == expected);
    expected = last ? 0 : offset + part.size();
    return coap::code::changed;
  }
  coap::code execute(const path &p, reloco::string_view) noexcept {
    RELOCO_FUZZ_CHECK(p[0] != 0);
    return coap::code::changed;
  }
  coap::code create(const path &p) noexcept {
    RELOCO_FUZZ_CHECK(p.depth() == 2 && (p[0] != 0 || bootstraps));
    return coap::code::changed;
  }
  coap::code remove(const path &p) noexcept {
    RELOCO_FUZZ_CHECK(p.depth() == 0 || p[0] != 0 || bootstraps);
    return coap::code::changed;
  }
  std::int64_t number{1};
  std::uint64_t expected{0};
  unsigned seen{0};
  bool bootstraps{false};
};
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  static reloco::array<std::byte, 1200> out{};
  static reloco::array<std::byte, 1024> work{};
  static reloco::array<std::byte, 256> hello{};
  reloco_fuzz::input in(data, size);
  const std::uint8_t how = in.take_byte();
  lwm2m::options o;
  o.endpoint = "pump";
  o.bootstrap = (how & 1U) != 0;
  o.confirm_notifications = (how & 2U) != 0;
  device d;
  d.bootstraps = o.bootstrap;
  lwm2m::client<2, 2> client(o, how, work.as_span());
  instant now = instant() + duration::from_secs(10);
  const auto check = [](std::size_t n) {
    RELOCO_FUZZ_CHECK(n <= out.size());
    RELOCO_FUZZ_CHECK(n == 0 || coap::message::parse(out.as_span().first(n)).has_value());
    return n;
  };
  // The answer that lets it begin.
  const std::size_t n = check(client.poll(out.as_span(), d, now));
  const auto first = coap::message::parse(out.as_span().first(n));
  coap::message_writer w(hello.as_span());
  w.begin(coap::type::acknowledgement, o.bootstrap ? coap::code::changed : coap::code::created, first->id(),
          first->token());
  w.add(coap::option::location_path, reloco::string_view("x"));
  const auto answer = w.finish();
  (void)check(client.handle(*answer, out.as_span(), d, now));
  while (in.size() != 0) {
    const std::uint8_t length = in.take_byte();
    const auto rest = in.bytes();
    const auto datagram = rest.first(length < rest.size() ? length : rest.size());
    (void)check(client.handle(datagram, out.as_span(), d, now));
    for (std::size_t i = 0; i < datagram.size(); ++i) {
      (void)in.take_byte();
    }
    if ((length & 1U) != 0) {
      client.changed(path(3303, 0, 5700));
    }
    if ((length & 2U) != 0) {
      now = now + duration::from_secs(length);
    }
    for (int i = 0; i < 8 && check(client.poll(out.as_span(), d, now)) != 0; ++i) {
    }
    (void)client.wake_at();
  }
  return 0;
}
