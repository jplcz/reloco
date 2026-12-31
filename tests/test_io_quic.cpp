// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// io/quic.hpp: clients and a server on UDP sockets of this machine, with a handshake that only looks like TLS.

#include <reloco/io/platform.hpp>
#include <reloco/io/reactor.hpp>

#if RELOCO_IO_HAS_DEFAULT_PLATFORM

#include "quic_network.hpp"
#include "run_ready.hpp"
#include "test_cell.hpp"

#include <reloco/array.hpp>
#include <reloco/duration.hpp>
#include <reloco/error.hpp>
#include <reloco/io/coroutine.hpp>
#include <reloco/io/quic.hpp>
#include <reloco/io/sockets.hpp>
#include <reloco/optional.hpp>
#include <reloco/quic.hpp>
#include <reloco/span.hpp>
#include <reloco/unique_ptr.hpp>

#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>
#include <list>
#include <map>
#include <string>
#include <vector>

namespace {

namespace io = reloco::io;
namespace net = reloco::net;
namespace quic = reloco::quic;
using quic::event_kind;
using quic_tests::toy_tls;
using reloco::duration;
using reloco::error;
using reloco::span;
using reactor = io::reactor;
using endpoint = io::quic_endpoint<reactor>;
using bytes = std::vector<std::byte>;

[[maybe_unused]] net::udp_socket udp() { return io::udp_bind({net::ipv4_address::loopback(), 0}).value(); }

/** @brief The first bytes are the names of a connection, which must differ on one socket. */
[[maybe_unused]] reloco::array<std::byte, 32> seed_of(std::uint8_t v) {
  reloco::array<std::byte, 32> seed = quic_tests::seed_of(v);
  seed[0] = static_cast<std::byte>(v);
  seed[8] = static_cast<std::byte>(v + 128U);
  return seed;
}

/** @brief A connection of either side. A server sends back what comes; a client asks for `body` on each stream. */
template <typename Block> class talk {
public:
  using connection = quic::connection<toy_tls, Block>;
  using memory = quic::storage<8, 16 * 1024>;

  template <typename Who>
  talk(const endpoint &udp RELOCO_LIFETIMEBOUND, quic::side side, std::uint8_t seed, const Who &who,
       std::size_t streams = 0, std::size_t size = 0)
      : quic_(side, toy_tls(), memory_->rooms(), settings(side), seed_of(seed)), peer_(udp, *quic_, who),
        streams_(streams) {
    for (std::size_t i = 0; i < size; ++i) {
      body_->push_back(static_cast<std::byte>((i * 7U + seed) & 0xFFU));
    }
    listen();
  }
  talk(const talk &) = delete;
  talk &operator=(const talk &) = delete;
  ~talk() = default;

  void close() const noexcept { peer_->close(7); }

  const test_cell<std::size_t> good{0}; // streams that gave back what they got
  const test_cell<reloco::optional<quic::event>> closed{};
  const test_cell<reloco::optional<error>> failed{};

private:
  static quic::settings settings(quic::side side) {
    quic::settings s;
    s.their_one_way = 0;
    s.their_streams = side == quic::side::server ? 8 : 0;
    return s;
  }
  struct one {
    bytes got{};
    std::size_t sent{0};
    bool whole{false};
  };
  void listen() const noexcept {
    peer_->start_next([this](const reloco::result<quic::event> &e) noexcept { on(e); });
  }
  void on(const reloco::result<quic::event> &e) const noexcept {
    if (!e) {
      *failed = e.error();
      return;
    }
    switch (e->kind) {
    case event_kind::ready:
      for (std::size_t i = 0; i < streams_; ++i) {
        const auto id = peer_->open(quic::direction::both);
        ASSERT_TRUE(id);
        send(*id);
      }
      break;
    case event_kind::readable: {
      one &s = (*all_)[e->stream];
      const auto part = peer_->read(e->stream);
      for (const std::byte b : part.data) {
        s.got.push_back(b);
      }
      s.whole = part.end;
      const std::size_t n = part.data.size();
      peer_->consume(e->stream, n);
      if (streams_ == 0) {
        send(e->stream);
      } else if (s.whole && s.got == *body_) {
        ++*good;
      }
      break;
    }
    case event_kind::writable:
      send(e->stream);
      break;
    case event_kind::closed:
      *closed = *e;
      break;
    default:
      break;
    }
    listen();
  }
  void send(quic::stream_id id) const noexcept {
    one &s = (*all_)[id];
    const bytes &from = streams_ == 0 ? s.got : *body_;
    const auto n = peer_->write(id, span<const std::byte>(from).subspan(s.sent), streams_ != 0 || s.whole);
    s.sent += n ? *n : 0;
  }

  const test_cell<memory> memory_{};
  const test_cell<connection> quic_;
  const test_cell<io::quic_peer<connection, reactor>> peer_;
  std::size_t streams_;
  const test_cell<bytes> body_{};
  const test_cell<std::map<quic::stream_id, one>> all_{};
};

/** @brief Has a `talk` for each client. */
template <typename Block> class server {
public:
  explicit server(const reactor &r RELOCO_LIFETIMEBOUND) : udp_(r, socket_) { listen(); }
  server(const server &) = delete;
  server &operator=(const server &) = delete;
  ~server() = default;
  [[nodiscard]] net::socket_address address() const { return socket_.local_address().value(); }

  const test_cell<bool> refuses{false};
  const test_cell<int> refused{0};

private:
  void listen() const noexcept {
    udp_.start_accept([this](const reloco::result<io::quic_incoming> &first) noexcept {
      ASSERT_TRUE(first);
      if (*refuses) {
        ++*refused;
      } else {
        all->emplace_back(udp_, quic::side::server, static_cast<std::uint8_t>(100 + all->size()), *first);
      }
      listen();
    });
  }

  net::udp_socket socket_ = udp();
  const endpoint udp_;

public:
  const test_cell<std::list<talk<Block>>> all{}; // goes before the socket
};

template <typename Done> void run_until(const reactor &r, Done done, int most = 5000) {
  for (int i = 0; i < most && !done(); ++i) {
    ASSERT_TRUE(run_ready(r, duration::from_millis(1)));
  }
  EXPECT_TRUE(done());
}

QUIC_TEST(IoQuic, ManyClientsOnOneSocket) {
  reactor r;
  ASSERT_TRUE(r.open());
  const server<Block> there(r);
  const net::udp_socket socket = udp();
  const endpoint here(r, socket);
  std::list<talk<Block>> clients;
  for (std::uint8_t i = 0; i < 12; ++i) { // more than wait for `accept` at once
    clients.emplace_back(here, quic::side::client, static_cast<std::uint8_t>(1 + i), there.address(), 1U + i % 4U,
                         1000U + 20'000U * i);
  }
  run_until(r, [&clients] {
    std::size_t i = 0;
    bool all = true;
    for (const talk<Block> &c : clients) {
      all = all && *c.good == 1 + i++ % 4;
    }
    return all;
  });
  EXPECT_EQ(there.all->size(), 12U);

  RELOCO_UNSAFE("there are twelve") { clients.front().close(); }
  RELOCO_UNSAFE("there are twelve") { clients.pop_back(); } // it says goodbye, too
  run_until(r, [&there] {
    int gone = 0;
    for (const talk<Block> &s : *there.all) {
      gone += s.failed->has_value() ? 1 : 0;
    }
    return gone == 2;
  });
  RELOCO_UNSAFE("there are eleven") { EXPECT_TRUE(clients.front().failed->has_value()); }
  int sevens = 0;
  for (const talk<Block> &s : *there.all) {
    if (s.closed->has_value()) {
      EXPECT_TRUE((*s.closed)->by_application && (*s.closed)->by_them);
      sevens += (*s.closed)->code == 7 ? 1 : 0;
      EXPECT_EQ(**s.failed, error::connection_reset);
    }
  }
  EXPECT_EQ(sevens, 1);
}

QUIC_TEST(IoQuic, NobodyThereOrRefused) {
  reactor r;
  ASSERT_TRUE(r.open());
  const server<Block> there(r);
  *there.refuses = true;
  const net::udp_socket socket = udp();
  const endpoint here(r, socket);
  net::socket_address nobody = there.address();
  {
    const net::udp_socket gone = udp();
    nobody = gone.local_address().value();
  }
  const talk<Block> lost(here, quic::side::client, 1, nobody, 1, 10);
  const talk<Block> refused(here, quic::side::client, 3, there.address(), 1, 10);
  run_until(r, [&there] { return *there.refused >= 2; }); // it asks again
  EXPECT_FALSE(lost.closed->has_value() || lost.failed->has_value());
  *there.refuses = false;
  run_until(r, [&refused] { return *refused.good == 1; });
  EXPECT_EQ(*lost.good, 0U);
}

QUIC_TEST(IoQuic, Garbage) {
  reactor r;
  ASSERT_TRUE(r.open());
  const server<Block> there(r);
  const net::udp_socket socket = udp();
  const endpoint here(r, socket);
  const net::udp_socket other = udp();
  reloco::array<std::byte, 1300> junk{};
  for (unsigned i = 0; i < 200; ++i) {
    junk[0] = static_cast<std::byte>(i * 5U);
    junk[4] = std::byte{1};
    junk[5] = std::byte{8};
    junk[6] = static_cast<std::byte>(i);
    EXPECT_TRUE(other.send_to(junk.as_span().first(1 + i * 6), there.address()));
  }
  const talk<Block> c(here, quic::side::client, 1, there.address(), 1, 100);
  run_until(r, [&c] { return *c.good == 1; });
}

#if RELOCO_HAS_COROUTINES
template <typename Connection>
reloco::task<void> ask(const endpoint &udp, Connection &quic, net::socket_address server, std::string &got) {
  io::quic_peer peer(udp, quic, server);
  while (const auto e = co_await peer.next()) {
    if (e->kind == event_kind::ready) {
      const auto id = peer.open(quic::direction::both);
      if (id) {
        (void)peer.write(*id, reloco::string_view("hello").as_bytes(), true);
      }
    } else if (e->kind == event_kind::readable) {
      const auto part = peer.read(e->stream);
      for (const std::byte b : part.data) {
        got.push_back(std::to_integer<char>(b));
      }
      const bool end = part.end;
      const std::size_t n = part.data.size();
      peer.consume(e->stream, n);
      if (end) {
        co_return;
      }
    }
  }
}
template <typename Block>
reloco::task<void> serve_one(const endpoint &udp RELOCO_LIFETIME_CAPTURE_BY(room),
                             reloco::optional<talk<Block>> &room) {
  const auto first = co_await udp.accept();
  if (first) {
    room.emplace(udp, quic::side::server, std::uint8_t{100}, *first);
  }
}
QUIC_TEST(IoQuic, WithCoroutines) {
  reactor r;
  ASSERT_TRUE(r.open());
  const net::udp_socket a = udp();
  const net::udp_socket b = udp();
  const endpoint here(r, a);
  const endpoint there(r, b);
  auto memory = reloco::unique_ptr<typename talk<Block>::memory>::try_create().value();
  typename talk<Block>::connection quic(quic::side::client, toy_tls(), memory->rooms(), {}, seed_of(1));
  reloco::optional<talk<Block>> server;
  std::string got;
  ASSERT_TRUE(io::spawn(r, serve_one<Block>(there, server)));
  ASSERT_TRUE(io::spawn(r, ask(here, quic, b.local_address().value(), got)));
  run_until(r, [&got, &server] { return got == "hello" && server && server->failed->has_value(); });
}
#endif

} // namespace

#endif
