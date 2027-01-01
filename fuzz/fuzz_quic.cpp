// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// quic.hpp: a client and a server that talk while the input decides what the network loses, doubles and delays, what
// the two programs do, and which packets a third one, who knows all keys, puts between. Checked: without that third
// one, what is read is what was written; a stream does not go on after its end; a server does not send more than three
// times what it got before it knows the client; and what is lost comes again, so that all arrives in the end.

#define RELOCO_CRYPTO_CUSTOM_HEADER <fuzz_plain_crypto.hpp>

#include "fuzz_common.hpp"

#include "../tests/quic_network.hpp"

#include <reloco/array.hpp>
#include <reloco/quic.hpp>

#include <cstdint>

using namespace quic_tests;
using quic::event_kind;

namespace {

constexpr std::size_t slots = 4;
constexpr std::size_t window = 512;
using connection = quic::connection<toy_tls>;
using memory = quic::storage<slots, window, 16>;
constexpr reloco::network_sim::node at_client = 0;
constexpr reloco::network_sim::node at_server = 1;

std::byte pattern(quic::stream_id id, std::uint64_t i) {
  return static_cast<std::byte>((i * 31 + i / 251 + id * 17) & 0xFF);
}

struct known {
  quic::stream_id id{0};
  bool used{false};
  bool mine{false};  // may be written
  bool ended{false}; // by the writer
  bool read_end{false};
  bool given_up{false};
  std::uint64_t written{0};
  std::uint64_t got{0};
};

struct end {
  end(quic::side s, std::size_t certificates, std::size_t hello, quic::settings how)
      : c(s, toy_tls(certificates, false, hello), room.rooms(), how, seed_of(s == quic::side::client ? 1 : 100)) {}
  memory room{};
  connection c;
  reloco::array<known, 32> streams{};
  std::uint64_t sent{0};
  std::uint64_t came{0};
  bool closed{false};

  [[nodiscard]] std::size_t seen(quic::stream_id id) const {
    for (std::size_t i = 0; i < streams.size(); ++i) {
      if (streams[i].used && streams[i].id == id) {
        return i;
      }
    }
    return streams.size();
  }
  std::size_t find(quic::stream_id id) {
    for (std::size_t i = 0; i < streams.size(); ++i) {
      if (streams[i].used && streams[i].id == id) {
        return i;
      }
    }
    for (std::size_t i = 0; i < streams.size(); ++i) {
      if (!streams[i].used) {
        streams[i].used = true;
        streams[i].id = id;
        streams[i].mine = quic::is_both_ways(id);
        return i;
      }
    }
    return streams.size();
  }
};

struct world {
  world(reloco_fuzz::input &in, quic::settings how)
      : client(quic::side::client, 0, 0, how),
        server(quic::side::server, in.take_byte() * 8U, in.take_byte() * 4U, how), net(in.take_byte()) {
    RELOCO_FUZZ_CHECK(net.open(2, reloco::default_allocator(), 40, 1200));
  }
  end client;
  end server;
  reloco::network_sim net;
  std::uint64_t now{0};
  bool honest{true};
};

void pump(world &w) {
  reloco::array<std::byte, 1200> room{};
  for (int i = 0;; ++i) {
    RELOCO_FUZZ_CHECK(i < 500); // it comes to an end
    const std::size_t n = w.client.c.poll(room.as_span(), at_millis(w.now));
    const std::size_t m = n != 0 ? 0 : w.server.c.poll(room.as_span(), at_millis(w.now));
    if (n + m == 0) {
      return;
    }
    RELOCO_FUZZ_CHECK(n + m <= 1200);
    if (n != 0) {
      RELOCO_FUZZ_CHECK(w.net.send(at_client, at_server, room.as_span().first(n), at_millis(w.now)));
    } else {
      w.server.sent += m;
      RELOCO_FUZZ_CHECK(!w.honest || w.server.c.ready() || w.server.came > 1200 || w.server.sent <= 3 * w.server.came);
      RELOCO_FUZZ_CHECK(w.net.send(at_server, at_client, room.as_span().first(m), at_millis(w.now)));
    }
  }
}
void deliver(world &w) {
  reloco::array<std::byte, 1200> room{};
  for (int i = 0; i < 40; ++i) {
    if (const auto n = w.net.receive(at_server, at_millis(w.now), room.as_span())) {
      w.server.came += n->size;
      (void)w.server.c.handle(room.as_span().first(n->size), at_millis(w.now));
    } else if (const auto m = w.net.receive(at_client, at_millis(w.now), room.as_span())) {
      (void)w.client.c.handle(room.as_span().first(m->size), at_millis(w.now));
    } else {
      return;
    }
  }
}
void look(end &e) {
  for (int i = 0; i < 100; ++i) {
    const quic::event v = e.c.next();
    if (v.kind == event_kind::none) {
      break;
    }
    RELOCO_FUZZ_CHECK(!e.closed); // it is the last one
    if (v.kind == event_kind::closed) {
      e.closed = true;
    } else if (v.kind != event_kind::ready) {
      (void)e.find(v.stream);
    }
    RELOCO_FUZZ_CHECK(i < 99);
  }
}
void read(world &w, end &e, end &other, known &k, std::size_t most) {
  const auto r = e.c.read(k.id);
  RELOCO_FUZZ_CHECK(r.data.size() <= window);
  const std::size_t n = r.data.size() < most ? r.data.size() : most;
  if (w.honest) {
    for (std::size_t i = 0; i < n; ++i) {
      RELOCO_FUZZ_CHECK(r.data[i] == pattern(k.id, k.got + i));
    }
    RELOCO_FUZZ_CHECK(!k.read_end || r.data.empty());
    if (r.end) {
      const std::size_t o = other.seen(k.id);
      RELOCO_FUZZ_CHECK(o == other.streams.size() || k.read_end || other.streams[o].given_up ||
                        (other.streams[o].ended && other.streams[o].written == k.got + r.data.size()));
    }
  }
  k.read_end = k.read_end || (r.end && n == r.data.size());
  k.got += n;
  e.c.consume(k.id, n);
}
void write(end &e, known &k, std::size_t n, bool finish) {
  if (k.ended || k.given_up || !k.mine) {
    return;
  }
  reloco::array<std::byte, 600> text{};
  for (std::size_t i = 0; i < n; ++i) {
    text[i] = pattern(k.id, k.written + i);
  }
  const auto r = e.c.write(k.id, text.as_span().first(n), finish);
  if (r) {
    RELOCO_FUZZ_CHECK(*r <= n);
    k.written += *r;
    k.ended = finish && *r == n;
  }
}
/** @brief A packet of the third one: @p content is its frames. */
void inject(world &w, bool to_server, unsigned kind, std::uint64_t number, bytes content) {
  reloco::array<std::byte, 1200> room{};
  quic::writer out(room.as_span());
  end &to = to_server ? w.server : w.client;
  end &from = to_server ? w.client : w.server;
  if (kind == 2) {
    out.u8(0x43);
    out.raw(to.c.id().bytes());
  } else {
    out.u8(kind == 0 ? 0xC3 : 0xE3);
    out.number(1, 4);
    out.u8(static_cast<std::uint8_t>(to.c.id().size()));
    out.raw(to.c.id().bytes());
    out.u8(static_cast<std::uint8_t>(from.c.id().size()));
    out.raw(from.c.id().bytes());
    if (kind == 0) {
      out.u8(0);
    }
    out.varint_2(4 + content.size() + 16);
  }
  out.number(number & 0xFFFFFFFFU, 4);
  out.raw(content);
  const reloco::array<std::byte, 16> tag{};
  out.raw(tag.as_span());
  if (out.good()) {
    w.honest = false;
    const std::size_t n = out.size();
    (void)to.c.handle(room.as_span().first(n), at_millis(w.now));
  }
}

/** @brief Whether both are ready, and have read all that the other one wrote. */
bool complete(world &w) {
  if (!w.client.c.ready() || !w.server.c.ready()) {
    return false;
  }
  for (int turn = 0; turn < 2; ++turn) {
    end &e = turn == 0 ? w.client : w.server;
    end &other = turn == 0 ? w.server : w.client;
    for (const known &k : e.streams) {
      if (!k.used || !k.mine || k.given_up || (k.written == 0 && !k.ended)) {
        continue;
      }
      const std::size_t o = other.seen(k.id);
      if (o == other.streams.size()) {
        return false; // it has not even heard of it
      }
      if (!other.streams[o].read_end && (k.ended || other.streams[o].got != k.written)) {
        return false;
      }
    }
  }
  return true;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size);
  quic::settings how;
  how.their_streams = 1;
  how.their_one_way = 1;
  world w(in, how);
  reloco::network_conditions c;
  (void)w.client.c.start(at_millis(0));
  if ((in.take_byte() & 1U) != 0) { // begin after the handshake
    for (int i = 0; i < 12; ++i) {
      pump(w);
      w.now += c.delay.as_millis();
      deliver(w);
    }
    RELOCO_FUZZ_CHECK(w.client.c.ready() && w.server.c.ready());
  }
  for (int i = 0; i < 200 && !in.bytes().empty(); ++i) {
    const std::uint8_t what = in.take_byte();
    end &e = (what & 0x80U) != 0 ? w.server : w.client;
    end &other = (what & 0x80U) != 0 ? w.client : w.server;
    known &k = e.streams[in.take_byte() % 4U];
    switch (what & 0x0FU) {
    case 0: {
      const auto id = e.c.open((what & 0x10U) != 0 ? quic::direction::both : quic::direction::send_only);
      if (id) {
        const std::size_t at = e.find(*id);
        if (at < e.streams.size()) {
          e.streams[at].mine = true;
        }
      }
      break;
    }
    case 1:
    case 2:
      if (k.used) {
        write(e, k, in.take_u16() % 600U, (what & 0x10U) != 0);
      }
      break;
    case 3:
      if (k.used) {
        read(w, e, other, k, in.take_u16());
      }
      break;
    case 4:
      if (k.used) {
        e.c.reset(k.id, 5);
        k.given_up = true;
      }
      break;
    case 5:
      if (k.used) {
        e.c.stop(k.id, 6);
        const std::size_t o = other.seen(k.id);
        if (o < other.streams.size()) {
          other.streams[o].given_up = true; // which it will hear
        }
        k.read_end = true;
      }
      break;
    case 6:
      (void)e.c.update_keys();
      break;
    case 7:
      c.lost = in.take_byte() % 60U * 10U;
      c.doubled = in.take_byte() % 50U * 10U;
      c.jitter = duration::from_millis(in.take_byte());
      w.net.set_conditions(c);
      break;
    case 8: {
      const unsigned kind = (what >> 4U) & 3U;
      const std::uint64_t number = in.take_byte() + 20U;
      reloco::array<std::byte, 200> frames{};
      const std::size_t n = in.take_byte() % 200U;
      for (std::size_t b = 0; b < n; ++b) {
        frames[b] = static_cast<std::byte>(in.take_byte());
      }
      inject(w, (what & 0x80U) != 0, kind < 3 ? kind : 2U, number, frames.as_span().first(n));
      break;
    }
    case 9:
      if ((what & 0x70U) == 0x70U) {
        e.c.close(9, at_millis(w.now));
      }
      break;
    default:
      pump(w);
      w.now += 1U + in.take_byte();
      deliver(w);
      break;
    }
    look(w.client);
    look(w.server);
  }
  if (!w.honest || w.client.closed || w.server.closed) {
    return 0;
  }
  // The network is good from now on: what was written arrives.
  w.net.set_conditions({});
  for (int i = 0; i < 4000; ++i) {
    if (complete(w)) {
      return 0;
    }
    pump(w);
    w.now += 25;
    deliver(w);
    look(w.client);
    look(w.server);
    if (w.client.closed || w.server.closed) {
      return 0;
    }
    for (std::size_t k = 0; k < w.client.streams.size(); ++k) {
      if (w.client.streams[k].used) {
        read(w, w.client, w.server, w.client.streams[k], window);
      }
      if (w.server.streams[k].used) {
        read(w, w.server, w.client, w.server.streams[k], window);
      }
    }
  }
  RELOCO_FUZZ_CHECK(false); // it has not
  return 0;
}
