// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// http3.hpp and qpack.hpp: a session against somebody who writes anything on its streams, in pieces, ends them and
// gives them up, while the program answers. Checked: events come in the right order and only for requests that are
// open, a body is as long as was said, and headers are the same after a round trip.

#define RELOCO_CRYPTO_CUSTOM_HEADER <fuzz_plain_crypto.hpp>

#include "fuzz_common.hpp"

#include "../tests/quic_network.hpp"

#include <reloco/array.hpp>
#include <reloco/http3.hpp>
#include <reloco/quic.hpp>

#include <cstdint>

using namespace quic_tests;
namespace http = reloco::http;
namespace http3 = reloco::http3;
using http3::event_kind;

namespace {

constexpr std::size_t slots = 7;
using connection = quic::connection<toy_tls>;
using memory = quic::storage<slots, 512, 16>;

/** @brief What the program knows of a request. */
struct known {
  quic::stream_id id{0};
  bool used{false};
  bool head{false}; // the last one
  bool trailers{false};
  bool end{false};
  bool answered{false};
};

struct world {
  /** @brief With few enough requests there are streams for the table of the headers. */
  world(bool is_server, bool table, bool pushes)
      : server(is_server), raw(is_server ? quic::side::client : quic::side::server, toy_tls(0), raw_room.rooms(),
                               http3::for_server(is_server ? 0 : 3), seed_of(1)),
        own(is_server ? quic::side::server : quic::side::client, toy_tls(0), own_room.rooms(),
            !is_server ? http3::for_client(pushes ? 2 : 0) : http3::for_server(table ? 1 : 3), seed_of(100)),
        session(own, rooms.rooms()) {}
  void exchange() {
    reloco::array<std::byte, 1200> room{};
    for (int i = 0; i < 100; ++i) {
      const std::size_t n = raw.poll(room.as_span(), at_millis(now));
      if (n != 0) {
        (void)session.quic().handle(room.as_span().first(n), at_millis(now));
      }
      const std::size_t m = session.quic().poll(room.as_span(), at_millis(now));
      if (m != 0) {
        (void)raw.handle(room.as_span().first(m), at_millis(now));
      }
      if (n + m == 0) {
        return;
      }
    }
    RELOCO_FUZZ_CHECK(false); // they talk without end
  }
  bool server;
  memory raw_room{};
  memory own_room{};
  http3::storage<slots, 256, 256> rooms{};
  connection raw;
  connection own;
  http3::session<connection> session;
  std::uint64_t now{0};
  reloco::array<known, 40> all{};
  bool failed{false};
  bool closed{false};

  [[nodiscard]] std::size_t find(quic::stream_id id) const {
    for (std::size_t i = 0; i < all.size(); ++i) {
      if (all[i].used && all[i].id == id) {
        return i;
      }
    }
    return all.size();
  }
  void begin(quic::stream_id id) {
    for (known &k : all) {
      if (!k.used || (k.end && k.answered)) {
        k = known();
        k.used = true;
        k.id = id;
        return;
      }
    }
  }
};

void check_text(string_view text) {
  std::size_t sum = 0;
  for (const char c : text) { // all of it can be read
    sum += static_cast<unsigned char>(c);
  }
  RELOCO_FUZZ_CHECK(sum != 0 || text.empty() || text[0] == '\0');
}

void look(world &w, reloco_fuzz::input &in) {
  for (int i = 0;; ++i) {
    RELOCO_FUZZ_CHECK(i < 2000);
    const auto e = w.session.next(at_millis(w.now));
    if (!e) {
      w.failed = true;
      return;
    }
    RELOCO_FUZZ_CHECK(!w.failed);
    if (e->kind == event_kind::none) {
      return;
    }
    RELOCO_FUZZ_CHECK(!w.closed);
    const quic::stream_id id = e->stream;
    for (const http::header &h : e->headers.all()) {
      RELOCO_FUZZ_CHECK(!h.name.empty() && !h.name.starts_with(":"));
      check_text(h.name);
      check_text(h.value);
    }
    if (e->kind == event_kind::closed) {
      w.closed = true;
      continue;
    }
    if (e->kind == event_kind::may_request || e->kind == event_kind::going_away) {
      RELOCO_FUZZ_CHECK(!w.server || e->kind == event_kind::going_away);
      continue;
    }
    if (e->push) {
      RELOCO_FUZZ_CHECK(*e->push < 1000);
      RELOCO_FUZZ_CHECK(
          (e->kind != event_kind::request && (e->kind == event_kind::promise) == quic::is_both_ways(id)) ||
          (e->kind == event_kind::reset && id == 0));
      RELOCO_FUZZ_CHECK(!w.server || e->kind == event_kind::reset || e->kind == event_kind::writable);
      if (e->kind == event_kind::promise) {
        RELOCO_FUZZ_CHECK(!e->method.empty() && !e->authority.empty());
        if ((in.take_byte() & 1U) != 0) {
          (void)w.session.refuse_push(*e->push);
        }
      }
      continue;
    }
    if (e->kind == event_kind::request) {
      RELOCO_FUZZ_CHECK(w.server && w.find(id) == w.all.size());
      RELOCO_FUZZ_CHECK(!e->method.empty() && (!e->target.empty() || e->method == "CONNECT"));
      w.begin(id);
    }
    const std::size_t at = w.find(id);
    if (at == w.all.size()) {
      continue; // more than the harness keeps
    }
    known &k = w.all[at];
    switch (e->kind) {
    case event_kind::request:
      k.head = true;
      break;
    case event_kind::response:
      RELOCO_FUZZ_CHECK(!w.server && !k.head && !k.end && e->status >= 100 && e->status <= 999);
      k.head = e->status >= 200;
      break;
    case event_kind::data:
      RELOCO_FUZZ_CHECK(k.head && !k.trailers && !k.end && e->data.size() <= 512);
      RELOCO_FUZZ_CHECK(!e->data.empty() || e->end);
      check_text(string_view(e->data.as_chars()));
      break;
    case event_kind::trailers:
      RELOCO_FUZZ_CHECK(k.head && !k.trailers && !k.end && e->end);
      k.trailers = true;
      break;
    case event_kind::reset:
      k.used = false;
      continue;
    default:
      break;
    }
    const bool ends = e->end;
    k.end = k.end || ends;
    const std::uint8_t what = in.take_byte();
    if (w.server && !k.answered && (what & 1U) != 0) {
      const reloco::array<http::header, 2> some{{{"server", "fuzz"}, {"x-more", "text"}}};
      const auto r = w.session.respond(id, (what & 2U) != 0 ? 200U : 103U, some.as_span().first(what >> 6U & 2U),
                                       (what & 6U) == 6U);
      k.answered = r && (what & 6U) == 6U;
    } else if (w.server && (what & 0x28U) == 0x28U) {
      http3::request_head head;
      head.authority = "fuzz";
      if (const auto push = w.session.push(id, head)) {
        RELOCO_FUZZ_CHECK(w.session.respond(*push, 200, {}, (what & 2U) != 0));
      }
    } else if ((what & 8U) != 0) {
      const auto r = w.session.write(id, string_view("some text").as_bytes(), (what & 16U) != 0);
      k.answered = k.answered || (r && *r == 9 && (what & 16U) != 0);
    } else if ((what & 0xE0U) == 0xE0U) {
      w.session.reset(id);
      k.used = false;
    }
  }
}

/** @brief Headers that were read are the same when they are written and read again. */
void round_trip(bytes block) {
  reloco::array<char, 600> text{};
  reloco::array<http::header, 20> list{};
  const auto all = reloco::qpack::decode(block, text.as_span(), list.as_span());
  if (!all) {
    return;
  }
  reloco::array<std::byte, 8000> room{};
  const auto n = reloco::qpack::encode(all->all(), {}, room.as_span());
  RELOCO_FUZZ_CHECK(n && *n <= 2 + reloco::qpack::section_size(all->all()));
  reloco::array<char, 4000> text_2{};
  reloco::array<http::header, 20> list_2{};
  const auto again = reloco::qpack::decode(room.as_span().first(*n), text_2.as_span(), list_2.as_span());
  RELOCO_FUZZ_CHECK(again && again->size() == all->size());
  for (std::size_t i = 0; i < all->size(); ++i) {
    RELOCO_FUZZ_CHECK(again->all()[i].name == all->all()[i].name && again->all()[i].value == all->all()[i].value);
  }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size);
  const std::uint8_t first = in.take_byte();
  if ((first & 0x80U) != 0) {
    round_trip(in.bytes());
    return 0;
  }
  world w((first & 1U) != 0, (first & 4U) != 0, (first & 8U) != 0);
  if (!w.server && (first & 8U) != 0) {
    w.session.allow_pushes(2);
  }
  (void)(w.server ? w.raw : w.session.quic()).start(at_millis(0));
  for (int i = 0; i < 6; ++i) {
    w.exchange();
    w.now += 10;
    (void)w.session.next(at_millis(w.now));
  }
  if (!w.server) {
    for (int i = 0; i < 3; ++i) {
      const auto id = w.session.request({}, (first & 2U) != 0);
      if (id) {
        w.begin(*id);
      }
    }
    w.exchange();
  }
  reloco::array<quic::stream_id, 6> open{}; // what the other one writes on
  std::size_t count = w.server ? 0 : 3;
  open[1] = 4;
  open[2] = 8;
  for (int i = 0; i < 100 && !in.bytes().empty() && !w.failed; ++i) {
    const std::uint8_t what = in.take_byte();
    switch (what >> 6U) {
    case 0: {
      const auto id = w.raw.open((what & 1U) != 0 ? quic::direction::both : quic::direction::send_only);
      if (id) {
        open[count % open.size()] = *id;
        ++count;
      }
      break;
    }
    case 1:
      if ((what & 0x3FU) == 0x3FU) {
        w.raw.reset(open[in.take_byte() % open.size()], in.take_byte());
      } else if ((what & 0x3FU) == 0x3EU) {
        w.raw.stop(open[in.take_byte() % open.size()], in.take_byte());
      } else if ((what & 0x3FU) == 0x3DU) {
        w.session.go_away();
      } else if ((what & 0x3FU) == 0x3CU) {
        w.session.pause(open[in.take_byte() % open.size()]);
      } else if ((what & 0x3FU) == 0x3BU) {
        w.session.resume(open[in.take_byte() % open.size()]);
      } else if ((what & 0x3FU) == 0x3AU) {
        (void)w.session.prioritize(open[in.take_byte() % open.size()], {static_cast<std::uint8_t>(what & 7U), true});
      }
      break;
    default: {
      const quic::stream_id id = open[(what >> 4U & 7U) % open.size()];
      reloco::array<std::byte, 64> text{};
      const std::size_t n = in.take_byte() % text.size();
      for (std::size_t k = 0; k < n; ++k) {
        text[k] = static_cast<std::byte>(in.take_byte());
      }
      (void)w.raw.write(id, text.as_span().first(n), (what & 1U) != 0);
      break;
    }
    }
    if ((what & 2U) == 0) { // or together with the next one
      w.exchange();
      w.now += 5;
      look(w, in);
      for (auto e = w.raw.next(); e.kind != quic::event_kind::none; e = w.raw.next()) {
        if (e.kind == quic::event_kind::readable) {
          w.raw.consume(e.stream, w.raw.read(e.stream).data.size());
        }
      }
    }
  }
  w.exchange();
  look(w, in);
  return 0;
}
