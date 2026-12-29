// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// The connections of a dtls_socket, with a library that does what the input says: datagrams from a few addresses that
// begin, go on, begin anew, fail and say goodbye, while the program sends, receives, connects and disconnects.

#include "fuzz_common.hpp"

#include <reloco/array.hpp>
#include <reloco/io/dtls.hpp>
#include <reloco/io/platform.hpp>

#include <algorithm>
#include <vector>

#if RELOCO_IO_HAS_DEFAULT_PLATFORM && RELOCO_IO_HAS_SOCKETS

namespace {

namespace io = reloco::io;
namespace net = reloco::net;
using reloco::duration;
using reloco::error;
using reloco::instant;
using reloco::optional;
using reloco::result;
using reloco::span;
using reloco::string_view;

/** The last byte of a datagram says what comes of it. */
class model_session {
public:
  static constexpr bool thread_safe = true;
  explicit model_session(bool server) noexcept : server_(server) {}

  void attach(io::dtls_wire &wire RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept { wire_ = std::addressof(wire); }
  [[nodiscard]] result<void> handshake() noexcept {
    const optional<unsigned> what = next();
    if (!server_ && !begun_) {
      begun_ = true;
      say(80);
    }
    if (!what) {
      return reloco::unexpected(error::try_again);
    }
    RELOCO_UNSAFE("the wire outlives the session") {
      switch (*what % 8) {
      case 0:
        return reloco::unexpected(error::protocol_error);
      case 1:
      case 2:
        wire_->confirm();
        return {};
      case 3:
        wire_->confirm();
        break;
      case 4:
        say(1200);
        say(2000); // too long: it gets lost
        break;
      default:
        say(20);
      }
    }
    return reloco::unexpected(error::try_again);
  }
  [[nodiscard]] result<std::size_t> read(span<std::byte> out) noexcept {
    const optional<unsigned> what = next();
    if (!what) {
      return reloco::unexpected(error::try_again);
    }
    if (*what % 8 == 0) {
      return *what % 16 == 0 ? result<std::size_t>(std::size_t{0}) : reloco::unexpected(error::protocol_error);
    }
    const std::size_t n = std::min<std::size_t>(out.size(), *what);
    std::fill_n(out.begin(), n, std::byte{1});
    return n;
  }
  [[nodiscard]] result<void> write(span<const std::byte> data) noexcept {
    return say(data.size()) ? result<void>() : reloco::unexpected(error::try_again);
  }
  void close() noexcept { (void)say(2); }
  [[nodiscard]] optional<instant> due(instant now) const noexcept {
    return begun_ ? optional<instant>(now) : optional<instant>();
  }
  [[nodiscard]] string_view identity() const noexcept { return "model"; }
  [[nodiscard]] string_view failure() const noexcept { return {}; }

private:
  [[nodiscard]] optional<unsigned> next() noexcept {
    RELOCO_UNSAFE("the wire outlives the session") {
      const std::size_t n = wire_->take(room_.as_span());
      return n == 0 ? optional<unsigned>() : optional<unsigned>(std::to_integer<unsigned>(room_[n - 1]));
    }
  }
  bool say(std::size_t size) noexcept {
    static constexpr reloco::array<std::byte, 2048> zeros{};
    RELOCO_UNSAFE("the wire outlives the session") { return wire_->put(zeros.as_span().first(size)); }
  }
  reloco::value_ptr<io::dtls_wire> wire_{};
  reloco::array<std::byte, 256> room_{};
  bool server_;
  bool begun_{false};
};
struct model_tls {
  using session_type = model_session;
  [[nodiscard]] result<model_session> server_session() const noexcept { return model_session(true); }
};
using secured = io::dtls_socket<io::reactor, model_tls>;

net::udp_socket udp() {
  auto s = io::udp_bind({net::ipv4_address::loopback(), 0});
  RELOCO_FUZZ_CHECK(s);
  return std::move(*s);
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  static io::reactor r;
  static const bool open = r.open().has_value();
  static const net::udp_socket ours = udp();
  static const std::vector<net::udp_socket> others = [] {
    std::vector<net::udp_socket> all;
    for (int i = 0; i < 4; ++i) {
      all.push_back(udp());
    }
    return all;
  }();
  RELOCO_FUZZ_CHECK(open);
  const auto here = ours.local_address();
  RELOCO_FUZZ_CHECK(here);
  reloco_fuzz::input in(data, size);

  const model_tls tls;
  const secured s(r, ours);
  io::dtls_options options;
  options.peers = 1 + in.take_byte() % 4;
  options.queue = 1 + in.take_byte() % 3;
  options.handshake = duration::from_millis(in.take_byte() % 2 == 0 ? 0 : 1000);
  options.idle = duration::from_secs(in.take_byte() % 2 == 0 ? 0 : 1000);
  RELOCO_FUZZ_CHECK(s.open(options));
  s.serve(tls);

  reloco::array<std::byte, 300> room{};
  reloco::array<std::byte, 64> message{};
  int received = 0;
  int sent = 0;
  int shaken = 0;
  secured::receive_operation receive(r);
  secured::send_operation send(r);
  secured::handshake_operation shake(r);
  while (in.size() != 0) {
    const unsigned what = in.take_byte();
    const net::udp_socket &other = others.at(what % others.size());
    const auto to = other.local_address();
    RELOCO_FUZZ_CHECK(to);
    switch (what / 4 % 8) {
    case 0:
    case 1:
    case 2: { // a ClientHello: whose, and what comes of it
      reloco::array<std::byte, 60> hello{};
      hello[0] = std::byte{22};
      hello[1] = std::byte{0xFE};
      hello[13] = std::byte{1};
      hello[30] = std::byte{static_cast<unsigned char>(in.take_byte() % 3)};
      hello[59] = static_cast<std::byte>(in.take_byte());
      (void)other.send_to(hello.as_span(), *here);
      break;
    }
    case 3:
    case 4: {
      const reloco::array<std::byte, 1> rest{static_cast<std::byte>(in.take_byte())};
      (void)other.send_to(rest.as_span(), *here);
      break;
    }
    case 5:
      if (!receive.busy()) {
        io::async_receive_from(receive, s, room.as_span(),
                               [&received](result<net::udp_socket::datagram>) noexcept { ++received; });
      }
      break;
    case 6:
      if (!send.busy()) {
        io::async_send_to(send, s, message.as_span(), *to, [&sent](result<std::size_t>) noexcept { ++sent; });
      } else if (!shake.busy()) {
        io::async_handshake(shake, s, *to, [&shaken](result<void>) noexcept { ++shaken; });
      }
      break;
    default:
      if (in.take_byte() % 4 == 0) {
        s.disconnect(*to);
        const io::tls_text whose = s.identity(*to);
        RELOCO_FUZZ_CHECK(whose.view().empty());
      } else {
        (void)s.connect(*to, model_session(false));
      }
    }
    if (what >= 64) {
      RELOCO_FUZZ_CHECK(r.run_for(duration{}));
    }
    RELOCO_FUZZ_CHECK(s.size() <= options.peers);
  }
  RELOCO_FUZZ_CHECK(r.run_for(duration{}));
  // What waits can always be stopped, and then nothing is left to do.
  receive.cancel();
  send.cancel();
  shake.cancel();
  RELOCO_FUZZ_CHECK(r.run());
  RELOCO_FUZZ_CHECK(!receive.busy() && !send.busy() && !shake.busy());

  reloco::array<std::byte, 2048> rest{};
  while (ours.receive_from(rest.as_span())) {
  }
  for (const net::udp_socket &o : others) {
    while (o.receive_from(rest.as_span())) {
    }
  }
  return 0;
}

#else
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *, std::size_t) { return 0; }
#endif
