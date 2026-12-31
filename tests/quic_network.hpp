// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause
#pragma once

// For the tests and the fuzzer of quic.hpp: a handshake that protects nothing, and a network that loses things.

#include <reloco/array.hpp>
#include <reloco/detail/crypto/block_engine.hpp>
#include <reloco/digest.hpp>
#include <reloco/duration.hpp>
#include <reloco/instant.hpp>
#include <reloco/quic.hpp>
#include <reloco/random.hpp>
#include <reloco/span.hpp>
#include <reloco/string_view.hpp>

#include <cstddef>
#include <cstdint>

/** @brief A test that is a template with the parameter `Block`; without a crypto library it is skipped. */
#define QUIC_TEST(suite, name)                                                                                         \
  template <typename Block> struct suite##name {                                                                       \
    static void run();                                                                                                 \
  };                                                                                                                   \
  template <typename Block, bool = reloco::quic::has_ciphers<Block>> struct Run##suite##name {                         \
    static void run() { suite##name<Block>::run(); }                                                                   \
  };                                                                                                                   \
  template <typename Block> struct Run##suite##name<Block, false> {                                                    \
    static void run() { GTEST_SKIP() << "no AES-GCM here"; }                                                           \
  };                                                                                                                   \
  TEST(suite, name) { Run##suite##name<reloco::detail::block_engine>::run(); }                                         \
  template <typename Block> void suite##name<Block>::run()

namespace quic_tests {

namespace quic = reloco::quic;
using reloco::duration;
using reloco::instant;
using reloco::span;
using reloco::string_view;
using bytes = span<const std::byte>;

/** @brief The messages of TLS 1.3 without their meaning: hello, hello, (parameters, certificates, end), end. */
class toy_tls {
public:
  explicit toy_tls(std::size_t certificates = 3000, bool fails = false, std::size_t hello = 0)
      : certificates_(certificates), hello_(hello), fails_(fails) {}

  reloco::result<void> begin(quic::handshake_link &link) noexcept {
    if (link.side() == quic::side::client) {
      send_parameters(link, 1);
    }
    return {};
  }
  reloco::result<bool> advance(quic::handshake_link &link) noexcept {
    for (;;) {
      const bytes in = link.received();
      if (in.size() < 3) {
        return done_;
      }
      const std::size_t size = std::to_integer<std::size_t>(in[1]) << 8U | std::to_integer<std::size_t>(in[2]);
      if (in.size() < 3 + size) {
        return done_;
      }
      const bytes body = in.subspan(3).first(size);
      const auto type = std::to_integer<int>(in[0]);
      if (link.side() == quic::side::server && type == 1 && step_ == 0) {
        take_parameters(link, body.size());
        link.release(3 + size);
        const reloco::array<std::byte, 1200> part{};
        message(link, 2, part.as_span().first(hello_));
        link.secret(quic::level::handshake, true, named("server handshake"));
        link.secret(quic::level::handshake, false, named("client handshake"));
        send_parameters(link, 3);
        for (std::size_t left = certificates_; left != 0;) {
          const std::size_t n = left < part.size() ? left : part.size();
          message(link, 4, part.as_span().first(n));
          left -= n;
        }
        message(link, 5, {});
        link.secret(quic::level::application, true, named("server data"));
      } else if (link.side() == quic::side::server && type == 5 && step_ == 1) {
        link.release(3 + size);
        link.secret(quic::level::application, false, named("client data"));
        done_ = true;
        message(link, 6, {}); // as a ticket for another time
      } else if (link.side() == quic::side::client && type == 2 && step_ == 0) {
        link.release(3 + size);
        link.secret(quic::level::handshake, false, named("server handshake"));
        link.secret(quic::level::handshake, true, named("client handshake"));
      } else if (link.side() == quic::side::client && type == 3 && step_ == 1) {
        take_parameters(link, body.size());
        link.release(3 + size);
      } else if (link.side() == quic::side::client && type == 4 && step_ > 1) {
        link.release(3 + size);
        if (fails_) {
          link.alert(42);
          return reloco::unexpected(reloco::error::security_violation);
        }
      } else if (link.side() == quic::side::client && type == 5 && step_ > 1) {
        link.release(3 + size);
        message(link, 5, {});
        link.secret(quic::level::application, false, named("server data"));
        link.secret(quic::level::application, true, named("client data"));
        done_ = true;
      } else if (type == 6 && done_) {
        link.release(3 + size);
        continue;
      } else {
        link.alert(10);
        return reloco::unexpected(reloco::error::bad_message);
      }
      ++step_;
    }
  }

private:
  static reloco::sha256_digest named(string_view what) noexcept {
    return reloco::sha256(what.as_bytes()).value_or(reloco::sha256_digest{});
  }
  static void send_parameters(quic::handshake_link &link, int type) noexcept {
    reloco::array<std::byte, 256> room{};
    const std::size_t size = link.own_parameters().size();
    room.as_span().first(size).copy_from(link.own_parameters());
    message(link, type, room.as_span().first(size));
  }
  static void take_parameters(quic::handshake_link &link, std::size_t size) noexcept {
    reloco::array<std::byte, 1200> room{};
    size = size < room.size() ? size : room.size();
    room.as_span().first(size).copy_from(link.received().subspan(3).first(size));
    link.peer_parameters(room.as_span().first(size));
  }
  static void message(quic::handshake_link &link, int type, bytes body) noexcept {
    const reloco::array<std::byte, 3> head{static_cast<std::byte>(type), static_cast<std::byte>(body.size() >> 8U),
                                           static_cast<std::byte>(body.size() & 0xFFU)};
    (void)link.send(head.as_span());
    (void)link.send(body);
  }

  std::size_t certificates_;
  std::size_t hello_;
  int step_{0};
  bool done_{false};
  bool fails_;
};

/** @brief One direction of a network, for so many datagrams at once; more are lost. */
template <std::size_t Room> class basic_wire {
public:
  struct conditions {
    std::uint64_t lost{0}; // of 100
    std::uint64_t doubled{0};
    std::uint64_t slowest{0}; // milliseconds more than `delay`
    std::uint64_t delay{10};
  };

  template <typename Random> void send(bytes datagram, std::uint64_t now, const conditions &c, Random &random) {
    ++count;
    if (reloco::uniform_below(random, 100) < c.lost) {
      return;
    }
    const std::uint64_t copies = reloco::uniform_below(random, 100) < c.doubled ? 2 : 1;
    for (std::uint64_t i = 0; i < copies; ++i) {
      for (one &o : room_) {
        if (o.size == 0) {
          o.at = now + c.delay + (c.slowest == 0 ? 0 : reloco::uniform_below(random, c.slowest));
          o.order = ++order_;
          o.size = datagram.size();
          o.data.as_span().first(o.size).copy_from(datagram);
          break;
        }
      }
    }
  }
  [[nodiscard]] std::uint64_t next() const {
    std::uint64_t t = ~std::uint64_t{0};
    for (const one &o : room_) {
      t = o.size != 0 && o.at < t ? o.at : t;
    }
    return t;
  }
  /** @brief What has arrived by now, in @p out; 0 if nothing. */
  std::size_t receive(std::uint64_t now, span<std::byte> out) {
    std::size_t best = room_.size();
    for (std::size_t i = 0; i < room_.size(); ++i) {
      if (room_[i].size != 0 && room_[i].at <= now &&
          (best == room_.size() || room_[i].at < room_[best].at ||
           (room_[i].at == room_[best].at && room_[i].order < room_[best].order))) {
        best = i;
      }
    }
    if (best == room_.size()) {
      return 0;
    }
    const std::size_t size = room_[best].size;
    out.first(size).copy_from(room_[best].data.as_span().first(size));
    room_[best].size = 0;
    return size;
  }
  std::uint64_t count{0};

private:
  struct one {
    std::uint64_t at{0};
    std::uint64_t order{0};
    std::size_t size{0};
    reloco::array<std::byte, 1200> data{};
  };
  reloco::array<one, Room> room_{};
  std::uint64_t order_{0};
};
using wire = basic_wire<256>;

[[nodiscard]] inline instant at_millis(std::uint64_t ms) {
  return instant() + duration::from_secs(1) + duration::from_millis(ms);
}
[[nodiscard]] inline reloco::array<std::byte, 32> seed_of(std::uint8_t v) {
  reloco::array<std::byte, 32> s{};
  for (std::size_t i = 0; i < s.size(); ++i) {
    s[i] = static_cast<std::byte>(v + i);
  }
  return s;
}

} // namespace quic_tests
