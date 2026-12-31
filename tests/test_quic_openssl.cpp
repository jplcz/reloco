// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// quic.hpp with the handshake of OpenSSL (io/quic_openssl.hpp), against the QUIC of OpenSSL itself, as client and as
// server. The datagrams go through memory. And HTTP/3 with it on UDP sockets, by io/http3.hpp.

#include <gtest/gtest.h>

#include "run_ready.hpp"
#include "test_cell.hpp"
#include "tls_test_certificates.hpp"

#include <reloco/array.hpp>
#include <reloco/duration.hpp>
#include <reloco/http3.hpp>
#include <reloco/instant.hpp>
#include <reloco/io/http3.hpp>
#include <reloco/io/platform.hpp>
#include <reloco/io/quic.hpp>
#include <reloco/io/quic_openssl.hpp>
#include <reloco/io/reactor.hpp>
#include <reloco/io/sockets.hpp>
#include <reloco/optional.hpp>
#include <reloco/quic.hpp>
#include <reloco/span.hpp>
#include <reloco/string_view.hpp>
#include <reloco/unique_ptr.hpp>

#include <openssl/bio.h>
#include <openssl/quic.h>
#include <openssl/rand.h>
#include <openssl/ssl.h>

#include <netinet/in.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>

namespace {

namespace io = reloco::io;
namespace quic = reloco::quic;
using quic::event_kind;
using reloco::instant;
using reloco::span;
using reloco::string_view;

using connection = quic::connection<io::openssl_quic>;
using memory = quic::storage<8, 16 * 1024>;

template <auto F> struct with {
  template <typename T> void operator()(T *p) const {
    RELOCO_UNSAFE("what OpenSSL made, freed once") { F(p); }
  }
};
using ssl_ptr = std::unique_ptr<::SSL, with<&::SSL_free>>;
using context_ptr = std::unique_ptr<::SSL_CTX, with<&::SSL_CTX_free>>;
using bio_ptr = std::unique_ptr<::BIO, with<&::BIO_free_all>>;
using address_ptr = std::unique_ptr<::BIO_ADDR, with<&::BIO_ADDR_free>>;

reloco::array<std::byte, 32> seed() {
  reloco::array<std::byte, 32> s{};
  RELOCO_UNSAFE("fills the array") { EXPECT_EQ(::RAND_bytes(reinterpret_cast<unsigned char *>(s.data()), 32), 1); }
  return s;
}
address_ptr address(unsigned short port) {
  RELOCO_UNSAFE("OpenSSL copies the address") {
    address_ptr a(::BIO_ADDR_new());
    ::in_addr here{};
    here.s_addr = htonl(INADDR_LOOPBACK);
    EXPECT_EQ(::BIO_ADDR_rawmake(a.get(), AF_INET, &here, sizeof here, htons(port)), 1);
    return a;
  }
}

/** @brief Two ends of a network in memory: one for OpenSSL, and one that gives datagrams to a connection. */
struct link {
  link() {
    RELOCO_UNSAFE("OpenSSL makes two objects, which this then owns") {
      ::BIO *a = nullptr;
      ::BIO *b = nullptr;
      EXPECT_EQ(::BIO_new_bio_dgram_pair(&a, 0, &b, 0), 1);
      for (::BIO *one : {a, b}) {
        const auto all = BIO_DGRAM_CAP_HANDLES_SRC_ADDR | BIO_DGRAM_CAP_HANDLES_DST_ADDR |
                         BIO_DGRAM_CAP_PROVIDES_SRC_ADDR | BIO_DGRAM_CAP_PROVIDES_DST_ADDR;
        EXPECT_EQ(BIO_dgram_set_caps(one, static_cast<std::uint32_t>(all)), 1);
      }
      EXPECT_EQ(BIO_dgram_set_local_addr_enable(b, 1), 1); // so that a datagram says where it is from
      theirs.reset(a);
      ours.reset(b);
    }
  }
  void pump(connection &c) const {
    RELOCO_UNSAFE("the C API of OpenSSL, with memory of this function") {
      reloco::array<std::byte, 2048> room{};
      for (;;) {
        ::BIO_MSG m{};
        m.data = room.data();
        m.data_len = room.size();
        std::size_t n = 0;
        if (::BIO_recvmmsg(ours.get(), &m, sizeof m, 1, 0, &n) != 1 || n == 0) {
          ::ERR_clear_error();
          break;
        }
        (void)c.handle(room.as_span().first(m.data_len), instant::now());
      }
      while (const std::size_t size = c.poll(room.as_span(), instant::now())) {
        ::BIO_MSG m{};
        m.data = room.data();
        m.data_len = size;
        m.peer = to.get();
        m.local = from.get();
        std::size_t n = 0;
        const int r = ::BIO_sendmmsg(ours.get(), &m, sizeof m, 1, 0, &n);
        ASSERT_EQ(r, 1) << ::ERR_reason_error_string(::ERR_peek_last_error());
      }
    }
  }
  bio_ptr theirs;
  bio_ptr ours;
  address_ptr to = address(1000);
  address_ptr from = address(2000);
};

reloco::result<io::openssl_session> session(io::openssl_tls &context RELOCO_LIFETIMEBOUND, bool client) {
  const reloco::array<string_view, 1> names{string_view("echo")};
  RELOCO_RETURN_IF_ERROR(context.set_protocols(names.as_span()));
  return client ? context.client_session("localhost") : context.server_session();
}
int choose(::SSL *, const unsigned char **out, unsigned char *size, const unsigned char *in, unsigned n, void *) {
  RELOCO_UNSAFE("OpenSSL's own variables, and a name that is constant") {
    static const unsigned char want[] = {4, 'e', 'c', 'h', 'o'};
    unsigned char *found = nullptr;
    const int r = ::SSL_select_next_proto(&found, size, want, sizeof want, in, n);
    *out = found;
    return r == OPENSSL_NPN_NEGOTIATED ? SSL_TLSEXT_ERR_OK : SSL_TLSEXT_ERR_ALERT_FATAL;
  }
}
std::string text(std::size_t size) {
  std::string s;
  for (std::size_t i = 0; i < size; ++i) {
    s.push_back(static_cast<char>('a' + (i * 7 + i / 1000) % 26));
  }
  return s;
}
constexpr std::size_t total = 300'000;

TEST(QuicOpenSsl, ClientOfItsServer) {
  RELOCO_UNSAFE("the C API of OpenSSL, with objects that live until the end of the test") {
    const context_ptr context(::SSL_CTX_new(::OSSL_QUIC_server_method()));
    ASSERT_TRUE(context);
    const bio_ptr chain(::BIO_new_mem_buf(server_pem, -1));
    const bio_ptr key(::BIO_new_mem_buf(server_key, -1));
    ::X509 *cert = ::PEM_read_bio_X509(chain.get(), nullptr, nullptr, nullptr);
    ::EVP_PKEY *private_key = ::PEM_read_bio_PrivateKey(key.get(), nullptr, nullptr, nullptr);
    ASSERT_EQ(::SSL_CTX_use_certificate(context.get(), cert), 1);
    ASSERT_EQ(::SSL_CTX_use_PrivateKey(context.get(), private_key), 1);
    ::X509_free(cert);
    ::EVP_PKEY_free(private_key);
    ::SSL_CTX_set_alpn_select_cb(context.get(), &choose, nullptr);
    link wire;
    const ssl_ptr listener(::SSL_new_listener(context.get(), 0));
    ASSERT_TRUE(listener);
    ::BIO *const bio = wire.theirs.release();
    ::SSL_set_bio(listener.get(), bio, bio);
    ASSERT_EQ(::SSL_set_blocking_mode(listener.get(), 0), 1);
    ASSERT_EQ(::SSL_listen(listener.get()), 1);

    auto trust = io::openssl_tls::client(ca_pem);
    ASSERT_TRUE(trust);
    auto tls = session(*trust, true);
    ASSERT_TRUE(tls);
    auto room = reloco::unique_ptr<memory>::try_create();
    ASSERT_TRUE(room);
    connection c(quic::side::client, io::openssl_quic(std::move(*tls)), (*room)->rooms(), {}, seed());
    ASSERT_TRUE(c.start(instant::now()));

    const std::string sent = text(total);
    std::string got;
    ssl_ptr peer;
    ssl_ptr stream;
    std::string back;
    quic::stream_id id = 0;
    bool open = false;
    bool ended = false;
    std::size_t written = 0;
    std::size_t returned = 0;
    bool all_in = false;
    bool concluded = false;
    const instant begun = instant::now();
    while (!peer && begun.elapsed() < reloco::duration::from_secs(10)) {
      wire.pump(c);
      (void)::SSL_handle_events(listener.get());
      peer.reset(::SSL_accept_connection(listener.get(), SSL_ACCEPT_CONNECTION_NO_BLOCK));
    }
    ASSERT_TRUE(peer);
    while (!ended && begun.elapsed() < reloco::duration::from_secs(10)) {
      wire.pump(c);
      (void)::SSL_handle_events(peer.get());
      if (!stream) {
        stream.reset(::SSL_accept_stream(peer.get(), SSL_ACCEPT_STREAM_NO_BLOCK));
        if (stream) { // `back` grows and moves between the attempts
          (void)SSL_set_mode(stream.get(), SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);
        }
      }
      if (stream) { // it sends everything back
        reloco::array<char, 4096> part{};
        std::size_t n = 0;
        while (!all_in && ::SSL_read_ex(stream.get(), part.data(), part.size(), &n) == 1) {
          back.append(part.data(), n);
        }
        all_in = ::SSL_get_stream_read_state(stream.get()) == SSL_STREAM_STATE_FINISHED;
        while (returned < back.size() &&
               ::SSL_write_ex(stream.get(), back.data() + returned, back.size() - returned, &n) == 1) {
          returned += n;
        }
        if (all_in && returned == back.size() && !concluded) {
          concluded = ::SSL_stream_conclude(stream.get(), 0) == 1;
        }
      }
      ::ERR_clear_error();
      for (auto e = c.next(); e.kind != event_kind::none; e = c.next()) {
        ASSERT_NE(e.kind, event_kind::closed) << std::hex << e.code << ' ' << e.by_them;
        if (e.kind == event_kind::ready) {
          const auto s = c.open(quic::direction::both);
          ASSERT_TRUE(s);
          id = *s;
          open = true;
        }
      }
      if (open) {
        if (written < sent.size()) {
          const auto n = c.write(id, string_view(sent.data() + written, sent.size() - written).as_bytes(), true);
          ASSERT_TRUE(n);
          written += *n;
        }
        const auto r = c.read(id);
        got.append(r.data.as_chars().data(), r.data.size());
        ended = r.end;
        c.consume(id, r.data.size());
      }
    }
    EXPECT_TRUE(ended) << written << ' ' << back.size() << ' ' << got.size();
    EXPECT_TRUE(got == sent);
    EXPECT_EQ(c.tls().session().application_protocol(), string_view("echo"));
    EXPECT_EQ(c.tls().session().version(), string_view("TLSv1.3"));
  }
}

TEST(QuicOpenSsl, ServerOfItsClient) {
  RELOCO_UNSAFE("the C API of OpenSSL, with objects that live until the end of the test") {
    const context_ptr context(::SSL_CTX_new(::OSSL_QUIC_client_method()));
    ASSERT_TRUE(context);
    const bio_ptr ca(::BIO_new_mem_buf(ca_pem, -1));
    ::X509 *cert = ::PEM_read_bio_X509(ca.get(), nullptr, nullptr, nullptr);
    ASSERT_EQ(::X509_STORE_add_cert(::SSL_CTX_get_cert_store(context.get()), cert), 1);
    ::X509_free(cert);
    ::SSL_CTX_set_verify(context.get(), SSL_VERIFY_PEER, nullptr);
    link wire;
    const ssl_ptr peer(::SSL_new(context.get()));
    ASSERT_TRUE(peer);
    ::BIO *const bio = wire.theirs.release();
    ::SSL_set_bio(peer.get(), bio, bio);
    (void)SSL_set_mode(peer.get(), SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);
    ASSERT_EQ(::SSL_set_blocking_mode(peer.get(), 0), 1);
    ASSERT_EQ(::X509_VERIFY_PARAM_set1_host(::SSL_get0_param(peer.get()), "localhost", 0), 1);
    static const unsigned char protocols[] = {4, 'e', 'c', 'h', 'o'};
    ASSERT_EQ(::SSL_set_alpn_protos(peer.get(), protocols, sizeof protocols), 0);
    const address_ptr there = address(2000);
    ASSERT_EQ(::SSL_set1_initial_peer_addr(peer.get(), there.get()), 1);

    auto own = io::openssl_tls::server(server_pem, server_key);
    ASSERT_TRUE(own);
    auto tls = session(*own, false);
    ASSERT_TRUE(tls);
    auto room = reloco::unique_ptr<memory>::try_create();
    ASSERT_TRUE(room);
    connection c(quic::side::server, io::openssl_quic(std::move(*tls)), (*room)->rooms(), {}, seed());

    const std::string sent = text(total);
    std::string got;
    std::size_t written = 0;
    bool connected = false;
    bool concluded = false;
    bool ended = false;
    const instant begun = instant::now();
    while (!ended && begun.elapsed() < reloco::duration::from_secs(10)) {
      if (!connected) {
        const int r = ::SSL_connect(peer.get());
        connected = r == 1;
        const int why = r == 1 ? 0 : ::SSL_get_error(peer.get(), r);
        ASSERT_TRUE(connected || why == SSL_ERROR_WANT_READ || why == SSL_ERROR_WANT_WRITE)
            << why << ' ' << ::ERR_reason_error_string(::ERR_peek_last_error());
      } else {
        std::size_t n = 0;
        while (written < sent.size() &&
               ::SSL_write_ex(peer.get(), sent.data() + written, sent.size() - written, &n) == 1) {
          written += n;
        }
        if (written == sent.size() && !concluded) {
          concluded = ::SSL_stream_conclude(peer.get(), 0) == 1;
        }
        reloco::array<char, 4096> part{};
        while (::SSL_read_ex(peer.get(), part.data(), part.size(), &n) == 1) {
          got.append(part.data(), n);
        }
        ended = ::SSL_get_stream_read_state(peer.get()) == SSL_STREAM_STATE_FINISHED;
      }
      (void)::SSL_handle_events(peer.get());
      ::ERR_clear_error();
      wire.pump(c);
      for (auto e = c.next(); e.kind != event_kind::none; e = c.next()) {
        ASSERT_NE(e.kind, event_kind::closed) << std::hex << e.code << ' ' << e.by_them;
      }
      const auto r = c.read(0);
      if (!r.data.empty() || r.end) {
        reloco::array<std::byte, 4096> part{};
        const std::size_t size = std::min(part.size(), r.data.size());
        const bool end = r.end && size == r.data.size();
        part.as_span().first(size).copy_from(r.data.first(size));
        const auto n = c.write(0, part.as_span().first(size), end);
        if (n) {
          c.consume(0, *n);
        }
      }
      wire.pump(c);
    }
    EXPECT_TRUE(ended) << connected << ' ' << written << ' ' << got.size();
    EXPECT_TRUE(got == sent);
  }
}

TEST(QuicOpenSsl, TrustsNobodyElse) {
  auto trust = io::openssl_tls::client(other_ca_pem);
  auto own = io::openssl_tls::server(server_pem, server_key);
  ASSERT_TRUE(trust && own);
  auto a = session(*trust, true);
  auto b = session(*own, false);
  ASSERT_TRUE(a && b);
  auto one = reloco::unique_ptr<memory>::try_create();
  auto two = reloco::unique_ptr<memory>::try_create();
  ASSERT_TRUE(one && two);
  connection c(quic::side::client, io::openssl_quic(std::move(*a)), (*one)->rooms(), {}, seed());
  connection s(quic::side::server, io::openssl_quic(std::move(*b)), (*two)->rooms(), {}, seed());
  ASSERT_TRUE(c.start(instant::now()));
  reloco::array<std::byte, 1200> room{};
  for (int i = 0; i < 20; ++i) {
    while (const std::size_t n = c.poll(room.as_span(), instant::now())) {
      (void)s.handle(room.as_span().first(n), instant::now());
    }
    while (const std::size_t n = s.poll(room.as_span(), instant::now())) {
      (void)c.handle(room.as_span().first(n), instant::now());
    }
  }
  EXPECT_FALSE(c.ready() || s.ready());
  const auto e = c.next();
  EXPECT_EQ(e.kind, event_kind::closed);
  EXPECT_EQ(e.code & 0xFF00U, 0x100U); // an alert of TLS
  const auto f = s.next();
  EXPECT_EQ(f.kind, event_kind::closed);
  EXPECT_EQ(f.code, e.code);
  EXPECT_TRUE(f.by_them);
  EXPECT_FALSE(c.tls().session().failure().empty());
}

/** @brief Either side of HTTP/3 on a UDP socket. A server answers every request with its target. */
class h3_side {
public:
  using reactor = io::reactor;
  using session_type = reloco::http3::session<connection>;
  using h3_connection = io::http3_connection<session_type, reactor>;

  template <typename Who>
  h3_side(const io::quic_endpoint<reactor> &udp RELOCO_LIFETIMEBOUND, quic::side side, io::openssl_session tls,
          std::uint8_t seed, const Who &who)
      : streams_(), rooms_(), quic_(side, io::openssl_quic(std::move(tls)), streams_->rooms(),
                                    reloco::http3::for_server(side == quic::side::server ? 4 : 0), seed_of(seed)),
        session_(*quic_, rooms_->rooms()), h3(udp, *session_, who) {
    if (side == quic::side::server) {
      listen();
    }
  }
  h3_side(const h3_side &) = delete;
  h3_side &operator=(const h3_side &) = delete;
  ~h3_side() = default;

private:
  static reloco::array<std::byte, 32> seed_of(std::uint8_t v) {
    reloco::array<std::byte, 32> seed{};
    std::uint8_t next = v;
    for (std::byte &b : seed) {
      b = static_cast<std::byte>(next++);
    }
    return seed;
  }
  void listen() const noexcept {
    h3->start_next([this](const reloco::result<reloco::http3::event> &e) noexcept {
      if (!e) {
        return;
      }
      if (e->kind == reloco::http3::event_kind::request) {
        EXPECT_TRUE(h3->respond(e->stream, 200, {}, false));
        EXPECT_EQ(h3->write(e->stream, e->target.as_bytes(), true).value_or(0), e->target.size());
      }
      listen();
    });
  }
  const test_cell<memory> streams_{};
  const test_cell<reloco::http3::storage<8>> rooms_{};
  const test_cell<connection> quic_;
  const test_cell<session_type> session_;

public:
  const test_cell<h3_connection> h3;
};

/** @brief Has one client. */
class h3_server {
public:
  h3_server(const io::reactor &r RELOCO_LIFETIMEBOUND, io::openssl_session tls)
      : udp_(r, socket_), tls_(std::move(tls)) {
    udp_.start_accept([this](const reloco::result<io::quic_incoming> &first) noexcept {
      ASSERT_TRUE(first && tls_->has_value());
      one_->emplace(udp_, quic::side::server, std::move(**tls_), std::uint8_t{100}, *first);
    });
  }
  h3_server(const h3_server &) = delete;
  h3_server &operator=(const h3_server &) = delete;
  ~h3_server() = default;
  [[nodiscard]] reloco::net::socket_address address() const { return socket_.local_address().value(); }

private:
  reloco::net::udp_socket socket_ = io::udp_bind({reloco::net::ipv4_address::loopback(), 0}).value();
  const io::quic_endpoint<io::reactor> udp_;
  const test_cell<reloco::optional<io::openssl_session>> tls_;
  const test_cell<reloco::optional<h3_side>> one_{};
};

TEST(QuicOpenSsl, Http3OnUdp) {
  io::reactor r;
  ASSERT_TRUE(r.open());
  auto trust = io::openssl_tls::client(ca_pem);
  auto own = io::openssl_tls::server(server_pem, server_key);
  ASSERT_TRUE(trust && own);
  const reloco::array<string_view, 1> names{string_view("h3")};
  ASSERT_TRUE(trust->set_protocols(names.as_span()) && own->set_protocols(names.as_span()));
  auto tls = trust->client_session("localhost");
  auto server_tls = own->server_session();
  ASSERT_TRUE(tls && server_tls);
  const h3_server server(r, std::move(*server_tls));
  const auto socket = io::udp_bind({reloco::net::ipv4_address::loopback(), 0});
  ASSERT_TRUE(socket);
  const io::quic_endpoint<io::reactor> here(r, *socket);
  const h3_side one(here, quic::side::client, std::move(*tls), std::uint8_t{1}, server.address());

  reloco::array<std::byte, 20> room{};
  reloco::http3::request_head head;
  head.target = "/hello";
  head.authority = "localhost";
  const test_cell<reloco::optional<reloco::result<io::http3_response>>> got;
  {
    io::http3_fetch<h3_side::h3_connection> op(r);
    io::http3_client client(*one.h3);
    client.start_fetch(op, head, {}, room.as_span(),
                       [&got](const reloco::result<io::http3_response> &e) noexcept { *got = e; });
    for (int i = 0; i < 5000 && !got->has_value(); ++i) {
      ASSERT_TRUE(run_ready(r, reloco::duration::from_millis(1)));
    }
  }
  ASSERT_TRUE(got->has_value() && **got);
  EXPECT_EQ((**got)->status, 200U);
  const auto text = string_view::from_bytes(room.as_span().first((**got)->size));
  EXPECT_EQ(text, "/hello");
}

} // namespace
