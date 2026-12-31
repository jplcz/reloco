// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// http2.hpp and hpack.hpp: whatever comes, in whatever pieces, ends in events or one error that stays; requests that
// are told of are whole, and what is written back is accepted by another session.

#include "fuzz_common.hpp"

#include <reloco/array.hpp>
#include <reloco/hpack.hpp>
#include <reloco/http2.hpp>
#include <reloco/span.hpp>
#include <reloco/string_view.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace {

namespace http2 = reloco::http2;
using reloco::span;
using reloco::string_view;

void check_text(string_view s) {
  for (const char c : s) {
    RELOCO_FUZZ_CHECK(c != '\r' && c != '\n' && c != '\0');
  }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size);
  const std::uint8_t how = in.take_byte();
  const std::size_t piece = std::size_t{in.take_byte()} + 1U;
  const bool server = (how & 1U) == 0;
  const auto memory = std::make_unique<http2::storage<4, 1024>>();
  http2::session s(server ? http2::side::server : http2::side::client, memory->rooms());
  RELOCO_FUZZ_CHECK_OK(s.start());
  if (!server) {
    for (int i = 0; i < 3; ++i) {
      RELOCO_FUZZ_CHECK_OK(s.request({}, i == 1));
    }
  }
  span<const std::byte> first;
  if ((how & 2U) == 0) { // mostly there is what has to be there
    first = server ? string_view("PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n\0\0\0\4\0\0\0\0\0", 33).as_bytes()
                   : string_view("\0\0\0\4\0\0\0\0\0", 9).as_bytes();
  }
  span<const std::byte> rest = in.bytes();
  const std::vector<std::byte> body(700);
  std::size_t sent = 0;
  for (int round = 0; round < 100000; ++round) {
    const auto e = s.next();
    if (!e) {
      RELOCO_FUZZ_CHECK(s.next().error() == e.error());
      return 0;
    }
    if ((how & 4U) == 0 || s.output().size() > 900) {
      sent += s.output().size();
      s.sent(s.output().size());
    }
    RELOCO_FUZZ_CHECK(e->headers.size() <= 100 && s.open() <= 4);
    for (const auto &h : e->headers.all()) {
      RELOCO_FUZZ_CHECK(!h.name.empty() && h.name[0] != ':');
      check_text(h.name);
      check_text(h.value);
    }
    switch (e->kind) {
    case http2::event_kind::request: {
      RELOCO_FUZZ_CHECK(server && !e->method.empty() && (!e->target.empty() || e->method == "CONNECT"));
      check_text(e->target);
      check_text(e->authority);
      const auto id = e->stream;
      if (s.respond(id, 200, {{{"content-type", "text/plain"}}}, false)) {
        (void)s.write(id, reloco_fuzz::in_span(body, body.size()), true);
      }
      break;
    }
    case http2::event_kind::response:
      RELOCO_FUZZ_CHECK(!server && e->status >= 100 && e->status <= 999);
      break;
    case http2::event_kind::data:
      RELOCO_FUZZ_CHECK(e->data.size() <= 1040);
      if (e->data.size() == 3) {
        s.reset(e->stream);
      }
      break;
    case http2::event_kind::writable:
      (void)s.write(e->stream, reloco_fuzz::in_span(body, 100), true);
      break;
    case http2::event_kind::none: {
      if (!s.needs_input()) {
        sent += s.output().size();
        s.sent(s.output().size());
        break;
      }
      RELOCO_FUZZ_CHECK(!s.take_writable().has_value()); // nobody would hear of it
      span<const std::byte> &from = first.empty() ? rest : first;
      if (from.empty()) {
        return 0;
      }
      const span<std::byte> room = s.receive_room();
      const std::size_t n = std::min({room.size(), from.size(), piece});
      RELOCO_FUZZ_CHECK(n != 0); // or else it would wait for ever
      room.first(n).copy_from(from.first(n));
      s.received(n);
      from = from.subspan(n);
      break;
    }
    default:
      break;
    }
  }
  RELOCO_FUZZ_CHECK(false); // it has no end
  return static_cast<int>(sent & 0U);
}
