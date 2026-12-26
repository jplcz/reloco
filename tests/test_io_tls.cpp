// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// io/tls.hpp and io/https.hpp with each TLS library that RELOCO_TEST_TLS_* names, and every pair of them. Built as
// C++17 and as C++20.

#include <gtest/gtest.h>

#include <reloco/io/https.hpp>
#include <reloco/io/memory_stream.hpp>
#include <reloco/io/platform.hpp>
#include <reloco/io/tls.hpp>
#if defined(RELOCO_TEST_TLS_OPENSSL)
#include <reloco/io/tls_openssl.hpp>
#endif
#if defined(RELOCO_TEST_TLS_MBEDTLS)
#include <reloco/io/tls_mbedtls.hpp>
#endif

#if RELOCO_IO_HAS_DEFAULT_PLATFORM

#include <atomic>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

namespace http = reloco::http;
namespace io = reloco::io;
namespace net = reloco::net;
using reloco::duration;
using reloco::error;
using reloco::result;
using reloco::span;
using reloco::string_view;
using reactor = io::reactor;
using shared_reactor = io::basic_reactor<io::default_platform, io::multi_threaded>;
using pipe_end = io::memory_stream<reactor>;

// Made for these tests: a CA, and a certificate for "localhost" and 127.0.0.1.
constexpr const char *ca_pem = R"(-----BEGIN CERTIFICATE-----
MIIBeTCCAR6gAwIBAgIUBUOMUAwwkkF7QED4Q4BS2wavOqcwCgYIKoZIzj0EAwIw
GTEXMBUGA1UEAwwOcmVsb2NvIHRlc3QgQ0EwIBcNMjYxMjI2MTgzNjE3WhgPMjEy
NjEyMDIxODM2MTdaMBkxFzAVBgNVBAMMDnJlbG9jbyB0ZXN0IENBMFkwEwYHKoZI
zj0CAQYIKoZIzj0DAQcDQgAExFdAFFGY2YTVTZVlio4Qkcxx6b1WTIcT4OaS3Ahd
QUrUc3PjhghZxbcEXmrEdXwRvm07XKD8gAg2dWOa+M42ZqNCMEAwHQYDVR0OBBYE
FN2bRsMTTtbUjFgtd/RInpHYqHYMMA8GA1UdEwEB/wQFMAMBAf8wDgYDVR0PAQH/
BAQDAgEGMAoGCCqGSM49BAMCA0kAMEYCIQD+C2FJkr2ErxMGfiq2+WcuN8Xpfjxd
t7wDlti+5GwFKAIhALti404YBGT5H8nyVpv1m173qYYSfX855EIAhoYrzC8u
-----END CERTIFICATE-----
)";
constexpr const char *other_ca_pem = R"(-----BEGIN CERTIFICATE-----
MIIBbzCCARagAwIBAgIUX0JCOgRYNO0mjTctqR9+MmW9FS0wCgYIKoZIzj0EAwIw
FTETMBEGA1UEAwwKYW5vdGhlciBDQTAgFw0yNjEyMjYxODM3NDhaGA8yMTI2MTIw
MjE4Mzc0OFowFTETMBEGA1UEAwwKYW5vdGhlciBDQTBZMBMGByqGSM49AgEGCCqG
SM49AwEHA0IABMDOKQj4u5JycuL4V5Lk6W4ZrH772XorqnV297gWxkrli2aK31/D
+JPzCguopuKe/C43kuuObj7Tp83zoZc/1GSjQjBAMB0GA1UdDgQWBBQl6vE9IHEg
c2m+hG8HD467Sg3DEDAPBgNVHRMBAf8EBTADAQH/MA4GA1UdDwEB/wQEAwICBDAK
BggqhkjOPQQDAgNHADBEAiAvBgn3YntQpi8os6uleZqjGrq2VPLzQT6NCxjCQ6us
zgIgZ32B+tTcteyzRK2o6mKY7BowhPSMpdAq5v1s9tpBLCk=
-----END CERTIFICATE-----
)";
constexpr const char *server_pem = R"(-----BEGIN CERTIFICATE-----
MIIBpzCCAU2gAwIBAgIUa3b0eMcpSmt40GGHTaO3r9GEEKswCgYIKoZIzj0EAwIw
GTEXMBUGA1UEAwwOcmVsb2NvIHRlc3QgQ0EwIBcNMjYxMjI2MTgzNjE3WhgPMjEy
NjEyMDIxODM2MTdaMBQxEjAQBgNVBAMMCWxvY2FsaG9zdDBZMBMGByqGSM49AgEG
CCqGSM49AwEHA0IABMfe6bBelDfMqkPHILJgL+IuV6BP4alP3C+rsDxux1p9KbbH
roZmAqs7pNcOqS1ve2KIsXIsXj311BmaZOuUnEujdjB0MBoGA1UdEQQTMBGCCWxv
Y2FsaG9zdIcEfwAAATAJBgNVHRMEAjAAMAsGA1UdDwQEAwIHgDAdBgNVHSUEFjAU
BggrBgEFBQcDAQYIKwYBBQUHAwIwHwYDVR0jBBgwFoAU3ZtGwxNO1tSMWC139Eie
kdiodgwwCgYIKoZIzj0EAwIDSAAwRQIhANmslXB8oqrHcolfDgemw6vWhZzPuCYb
/nwofVkBd54SAiBO6RwOt+BWIpDheLJEHxFrrvFjyqUP8fpZrvRDrrlr3g==
-----END CERTIFICATE-----
)";
constexpr const char *server_key = R"(-----BEGIN PRIVATE KEY-----
MIGHAgEAMBMGByqGSM49AgEGCCqGSM49AwEHBG0wawIBAQQg402kI+PL0NpLrObg
tqW9FX+kEf5oM1dX6KbhQ8dhPlWhRANCAATH3umwXpQ3zKpDxyCyYC/iLlegT+Gp
T9wvq7A8bsdafSm2x66GZgKrO6TXDqktb3tiiLFyLF499dQZmmTrlJxL
-----END PRIVATE KEY-----
)";

std::string str(string_view v) { return {v.begin(), v.end()}; }
std::string str(const io::tls_text &t) { return str(t.view()); }
span<const std::byte> view(const std::vector<std::byte> &v) { return span<const std::byte>(v.data(), v.size()); }
span<std::byte> room(std::vector<std::byte> &v) { return span<std::byte>(v.data(), v.size()); }
std::vector<std::byte> pattern(std::size_t size, unsigned seed) {
  std::vector<std::byte> v(size);
  for (std::size_t i = 0; i < size; ++i) {
    v[i] = static_cast<std::byte>((i * 31 + (i >> 9U) + seed) & 0xFFU);
  }
  return v;
}
template <typename T> error error_of(const result<T> &r) { return r ? error{} : r.error(); }
template <typename T> T get(result<T> r) {
  EXPECT_TRUE(r) << (r ? "" : reloco::error_name(r.error()));
  T value = std::move(*r);
  return value;
}

template <typename Client, typename Server> struct sides {
  using client = Client;
  using server = Server;
};

template <typename Sides> class IoTlsTest : public ::testing::Test {
protected:
  using client_tls = typename Sides::client;
  using server_tls = typename Sides::server;
  using client_stream = io::tls_stream<pipe_end, typename client_tls::session_type>;
  using server_stream = io::tls_stream<pipe_end, typename server_tls::session_type>;

  void SetUp() override {
    ASSERT_TRUE(r.open());
    ASSERT_TRUE(pair.open(1000));
  }
  client_stream connect(const char *host = "localhost", std::size_t buffer = 17 * 1024) {
    return get(client_stream::try_create(r, pair.first(), get(ct.client_session(host)), {buffer}));
  }
  server_stream accept(std::size_t buffer = 17 * 1024) {
    return get(server_stream::try_create(r, pair.second(), get(st.server_session()), {buffer}));
  }
  /** The outcomes of both handshakes. */
  std::pair<error, error> agree(const client_stream &c, const server_stream &s) {
    std::pair<error, error> out{error::busy, error::busy};
    typename client_stream::handshake_operation a(r);
    typename server_stream::handshake_operation b(r);
    io::async_handshake(a, c, [&out](result<void> v) noexcept { out.first = error_of(v); });
    io::async_handshake(b, s, [&out](result<void> v) noexcept { out.second = error_of(v); });
    EXPECT_TRUE(r.run());
    return out;
  }
  template <typename From, typename To> void carry(const From &from, const To &to, const std::vector<std::byte> &data) {
    io::stream_write_operation<From> write(r);
    io::stream_read_operation<To> read(r);
    std::vector<std::byte> got(data.size());
    std::size_t n = 0;
    io::async_write(write, from, view(data),
                    [&data](result<std::size_t> w) noexcept { EXPECT_TRUE(w && *w == data.size()); });
    io::async_read(read, to, room(got), [&n](result<std::size_t> g) noexcept { n = g ? *g : 0; });
    EXPECT_TRUE(r.run());
    EXPECT_EQ(n, data.size());
    EXPECT_TRUE(got == data);
  }
  template <typename From> result<std::size_t> read_some(const From &from) {
    typename From::read_operation read(r);
    reloco::array<std::byte, 100> buf{};
    result<std::size_t> n = reloco::unexpected(error::busy);
    from.start_read(read, buf, [&n](result<std::size_t> g) noexcept { n = g; }, reloco::nullopt);
    EXPECT_TRUE(r.run());
    return n;
  }
  /** Ends what @p from writes, which @p to reads as the end. */
  template <typename From, typename To> error finish(const From &from, const To &to) {
    typename From::finish_operation op(r);
    typename To::read_operation read(r);
    reloco::array<std::byte, 10> buf{};
    error e = error::busy;
    io::async_finish(op, from, [&e](result<void> v) noexcept { e = error_of(v); });
    to.start_read(read, buf, [](result<std::size_t> n) noexcept { EXPECT_TRUE(n && *n == 0); }, reloco::nullopt);
    EXPECT_TRUE(r.run());
    return e;
  }

  client_tls ct = get(client_tls::client(ca_pem));
  server_tls st = get(server_tls::server(server_pem, server_key));
  reactor r;
  io::memory_stream_pair<reactor> pair{r};
};

using all_sides = ::testing::Types<
#if defined(RELOCO_TEST_TLS_OPENSSL)
    sides<io::openssl_tls, io::openssl_tls>
#if defined(RELOCO_TEST_TLS_MBEDTLS)
    ,
    sides<io::openssl_tls, io::mbedtls_tls>, sides<io::mbedtls_tls, io::openssl_tls>,
#endif
#endif
#if defined(RELOCO_TEST_TLS_MBEDTLS)
    sides<io::mbedtls_tls, io::mbedtls_tls>
#endif
    >;
struct side_names {
  template <typename Sides> static std::string GetName(int) {
    return name<typename Sides::client>() + name<typename Sides::server>();
  }
  template <typename Tls> static std::string name() {
#if defined(RELOCO_TEST_TLS_OPENSSL)
    if (std::is_same_v<Tls, io::openssl_tls>) {
      return "OpenSsl";
    }
#endif
    return "MbedTls";
  }
};
TYPED_TEST_SUITE(IoTlsTest, all_sides, side_names);

TYPED_TEST(IoTlsTest, CarriesBothWays) {
  using client_stream = typename TestFixture::client_stream;
  static_assert(io::is_async_reader_v<client_stream> && io::is_async_writer_v<client_stream>);
  for (const std::size_t buffer : {17U * 1024U, 2048U}) {
    ASSERT_TRUE(this->pair.open(buffer == 2048 ? 7 : 5000));
    const auto c = this->connect("localhost", buffer);
    const auto s = this->accept(buffer);
    // The handshake comes by itself.
    this->carry(c, s, pattern(100'000, 1));
    this->carry(s, c, pattern(100'000, 2));
    this->carry(c, s, pattern(1, 3));
    EXPECT_EQ(str(c.version()).rfind("TLSv1.", 0), 0U) << str(c.version());
    EXPECT_EQ(str(c.application_protocol()), "");
    // One side ends; the other can still write.
    EXPECT_EQ(this->finish(c, s), error{});
    const auto end = this->read_some(s);
    EXPECT_TRUE(end && *end == 0);
    this->carry(s, c, pattern(5000, 4));
    typename client_stream::write_operation write(this->r);
    error e{};
    c.start_write(
        write, string_view("x").as_bytes(), [&e](result<std::size_t> n) noexcept { e = error_of(n); }, reloco::nullopt);
    EXPECT_TRUE(this->r.run());
    EXPECT_EQ(e, error::broken_pipe);
    EXPECT_EQ(this->finish(s, c), error{});
    const auto other_end = this->read_some(c);
    EXPECT_TRUE(other_end && *other_end == 0);
  }
}

TYPED_TEST(IoTlsTest, BothDirectionsAtOnce) {
  using client_stream = typename TestFixture::client_stream;
  using server_stream = typename TestFixture::server_stream;
  auto &r = this->r;
  const auto c = this->connect();
  const auto s = this->accept();
  const auto up = pattern(70'000, 1);
  const auto down = pattern(90'000, 2);
  std::vector<std::byte> got_up(up.size());
  std::vector<std::byte> got_down(down.size());
  io::stream_write_operation<client_stream> w1(r);
  io::stream_write_operation<server_stream> w2(r);
  io::stream_read_operation<client_stream> r1(r);
  io::stream_read_operation<server_stream> r2(r);
  int done = 0;
  const auto count = [&done](result<std::size_t> n) noexcept { done += n ? 1 : 0; };
  io::async_read(r1, c, room(got_down), count);
  io::async_read(r2, s, room(got_up), count);
  io::async_write(w1, c, view(up), count);
  io::async_write(w2, s, view(down), count);
  ASSERT_TRUE(r.run());
  EXPECT_EQ(done, 4);
  EXPECT_TRUE(got_up == up);
  EXPECT_TRUE(got_down == down);
}

TYPED_TEST(IoTlsTest, ChecksTheCertificate) {
  {
    const auto [c, s] = this->agree(this->connect("127.0.0.1"), this->accept());
    EXPECT_EQ(c, error{});
    EXPECT_EQ(s, error{});
  }
  for (const char *host : {"example.org", "127.0.0.2", "localhost.example.org"}) {
    ASSERT_TRUE(this->pair.open(1000));
    const auto c = this->connect(host);
    const auto s = this->accept();
    EXPECT_EQ(this->agree(c, s).first, error::security_violation) << host;
    EXPECT_NE(str(c.failure()), "");
    EXPECT_EQ(this->read_some(c).error(), error::security_violation); // for ever
  }
}

TYPED_TEST(IoTlsTest, RefusesAnUnknownAuthority) {
  ASSERT_TRUE(this->pair.open(1000));
  auto strict = get(TypeParam::client::client(other_ca_pem));
  using client_stream = typename TestFixture::client_stream;
  const auto c = get(client_stream::try_create(this->r, this->pair.first(), get(strict.client_session("localhost"))));
  const auto s = this->accept();
  const auto [ce, se] = this->agree(c, s);
  EXPECT_EQ(ce, error::security_violation);
  // In TLS 1.3 the server is done before the client looks at its certificate; it learns of it when it reads.
  EXPECT_EQ(se == error{} ? this->read_some(s).error() : se, error::protocol_error);
  EXPECT_NE(str(s.failure()), "");
}

TYPED_TEST(IoTlsTest, ClientCertificates) {
  ASSERT_TRUE(this->st.require_client_certificate(ca_pem));
  {
    const auto c = this->connect();
    const auto s = this->accept();
    const auto [ce, se] = this->agree(c, s);
    EXPECT_NE(se, error{});
    EXPECT_EQ(ce == error{} ? this->read_some(c).error() : ce, error::protocol_error);
  }
  ASSERT_TRUE(this->pair.open(1000));
  ASSERT_TRUE(this->ct.set_certificate(server_pem, server_key));
  const auto c = this->connect();
  const auto s = this->accept();
  const auto [ce, se] = this->agree(c, s);
  EXPECT_EQ(ce, error{}) << str(c.failure());
  EXPECT_EQ(se, error{}) << str(s.failure());
}

TYPED_TEST(IoTlsTest, Protocols) {
  const reloco::array<string_view, 2> ours{{"h2", "http/1.1"}};
  const reloco::array<string_view, 1> theirs{{"http/1.1"}};
  ASSERT_TRUE(this->ct.set_protocols(ours.as_span()));
  ASSERT_TRUE(this->st.set_protocols(theirs.as_span()));
  {
    const auto c = this->connect();
    const auto s = this->accept();
    EXPECT_EQ(this->agree(c, s), std::make_pair(error{}, error{}));
    EXPECT_EQ(str(c.application_protocol()), "http/1.1");
    EXPECT_EQ(str(s.application_protocol()), "http/1.1");
  }
  ASSERT_TRUE(this->pair.open(1000));
  auto other = get(TypeParam::server::server(server_pem, server_key));
  const reloco::array<string_view, 1> none{{"smtp"}};
  ASSERT_TRUE(other.set_protocols(none.as_span()));
  using server_stream = typename TestFixture::server_stream;
  const auto c = this->connect();
  const auto s = get(server_stream::try_create(this->r, this->pair.second(), get(other.server_session())));
  EXPECT_EQ(this->agree(c, s), std::make_pair(error::protocol_error, error::protocol_error));
}

TYPED_TEST(IoTlsTest, CutAndGarbage) {
  {
    const auto c = this->connect();
    const auto s = this->accept();
    this->carry(c, s, pattern(10, 1));
    this->pair.first().close(); // no goodbye
    EXPECT_EQ(this->read_some(s).error(), error::connection_reset);
    EXPECT_EQ(this->read_some(s).error(), error::connection_reset);
  }
  ASSERT_TRUE(this->pair.open(1000));
  {
    const auto s = this->accept();
    this->pair.first().close();
    EXPECT_EQ(this->read_some(s).error(), error::connection_reset);
  }
  ASSERT_TRUE(this->pair.open(1000));
  {
    const auto s = this->accept();
    const std::string text = "GET / HTTP/1.1\r\nHost: localhost\r\n\r\n";
    typename pipe_end::write_operation write(this->r);
    this->pair.first().start_write(
        write, string_view(text.data(), text.size()).as_bytes(), [](result<std::size_t> n) noexcept { EXPECT_TRUE(n); },
        reloco::nullopt);
    EXPECT_EQ(this->read_some(s).error(), error::protocol_error);
    EXPECT_NE(str(s.failure()), "");
  }
}

TYPED_TEST(IoTlsTest, CancelsAndDrops) {
  using server_stream = typename TestFixture::server_stream;
  auto &r = this->r;
  const auto c = this->connect();
  const auto s = this->accept();
  this->carry(c, s, pattern(10, 1));
  typename server_stream::read_operation read(r);
  reactor::cancel_signal stop(r);
  reloco::array<std::byte, 100> buf{};
  error e{};
  s.start_read(read, buf, [&e](result<std::size_t> n) noexcept { e = error_of(n); }, stop);
  EXPECT_TRUE(r.run_for(duration::from_millis(5)));
  EXPECT_TRUE(read.busy());
  stop.emit();
  EXPECT_TRUE(r.run()); // returns: nothing goes on reading
  EXPECT_EQ(e, error::operation_canceled);
  this->carry(c, s, pattern(3000, 2)); // and nothing was lost
  {
    typename server_stream::read_operation dropped(r);
    s.start_read(dropped, buf, [](result<std::size_t>) noexcept { ADD_FAILURE(); }, reloco::nullopt);
    EXPECT_TRUE(r.run_for(duration::from_millis(5)));
  }
  EXPECT_TRUE(r.run());
  this->carry(c, s, pattern(3000, 3));
  // A stream may go in the middle of anything.
  ASSERT_TRUE(this->pair.open(10));
  {
    const auto half = this->connect();
    typename TestFixture::client_stream::handshake_operation op(r);
    io::async_handshake(op, half, [](result<void>) noexcept { ADD_FAILURE(); });
    EXPECT_TRUE(r.run_for(duration::from_millis(5)));
  }
  EXPECT_TRUE(r.run());
}

TYPED_TEST(IoTlsTest, Settings) {
  using client = typename TypeParam::client;
  using server = typename TypeParam::server;
  EXPECT_EQ(error_of(client::client("nonsense")), error::invalid_argument);
  EXPECT_EQ(error_of(client::client("")), error::invalid_argument);
#if !defined(LIBWOLFSSL_VERSION_HEX) // it finds that out in the first handshake
  EXPECT_EQ(error_of(server::server(ca_pem, server_key)), error::invalid_argument); // not a pair
#endif
  EXPECT_EQ(error_of(server::server(server_pem, "")), error::invalid_argument);
  EXPECT_EQ(error_of(this->ct.client_session("")), error::invalid_argument);
  EXPECT_EQ(error_of(this->ct.client_session(".")), error::invalid_argument);
  EXPECT_EQ(error_of(this->ct.server_session()), error::invalid_argument);
  EXPECT_EQ(error_of(this->st.client_session("localhost")), error::invalid_argument);
  EXPECT_TRUE(this->ct.client_session("localhost."));
  using client_stream = typename TestFixture::client_stream;
  EXPECT_EQ(
      error_of(client_stream::try_create(this->r, this->pair.first(), get(this->ct.client_session("host")), {100})),
      error::invalid_argument);
}

#if defined(RELOCO_TEST_TLS_OPENSSL) && defined(TLS1_3_VERSION)
using IoTlsOpenSslTest = IoTlsTest<sides<io::openssl_tls, io::openssl_tls>>;
TEST_F(IoTlsOpenSslTest, NewKeysAndOldVersions) {
  {
    auto session = get(ct.client_session("localhost"));
    ::SSL *const ssl = session.native();
    const auto c = get(client_stream::try_create(r, pair.first(), std::move(session)));
    const auto s = accept();
    carry(c, s, pattern(10, 1));
    EXPECT_EQ(str(c.version()), "TLSv1.3");
#if defined(SSL_KEY_UPDATE_REQUESTED)
    ASSERT_EQ(::SSL_key_update(ssl, SSL_KEY_UPDATE_REQUESTED), 1);
#else
    (void)ssl;
#endif
    carry(c, s, pattern(40'000, 2));
    carry(s, c, pattern(40'000, 3));
  }
  ASSERT_TRUE(pair.open(1000));
  ASSERT_EQ(SSL_CTX_set_max_proto_version(ct.native(), TLS1_2_VERSION), 1);
  const auto c = connect();
  const auto s = accept();
  carry(c, s, pattern(40'000, 4));
  EXPECT_EQ(str(c.version()), "TLSv1.2");
  EXPECT_EQ(finish(c, s), error{});
  carry(s, c, pattern(40'000, 5));
}
#endif

#if RELOCO_IO_HAS_SOCKETS && RELOCO_HAS_COROUTINES

template <typename Reactor, typename Sides> void fetch_many(int threads) {
  using client_tls = typename Sides::client;
  using server_tls = typename Sides::server;
  using connection = io::https_connection_of<Reactor, server_tls>;
  using task = reloco::task<void, !io::handlers_cross_threads<Reactor>>;
  Reactor r;
  ASSERT_TRUE(r.open());
  io::blocking_pool pool;
  ASSERT_TRUE(pool.start(1));
  const auto ct = get(client_tls::client(ca_pem));
  const auto st = get(server_tls::server(server_pem, server_key));
  const auto any = net::socket_address(net::ipv4_address::loopback(), 0);
  const auto secure = get(io::tcp_listen(any));
  const auto open = get(io::tcp_listen(any));
  const std::string base = "https://localhost:" + std::to_string(get(secure.local_address()).port());
  const std::string plain = "http://localhost:" + std::to_string(get(open.local_address()).port());

  io::http_router<connection> routes;
  ASSERT_TRUE(routes.add("POST", "/echo", [](connection &c, const http::path_params &) -> task {
    reloco::vector<std::byte> body;
    co_await co_await c.read_all(body);
    co_await co_await c.respond(200, {}, span<const std::byte>(body));
  }));
  ASSERT_TRUE(routes.add("GET", "/hello", [](connection &c, const http::path_params &) -> task {
    co_await co_await c.respond(200, {}, string_view("hello").as_bytes());
  }));
  using plain_connection = io::http_connection_of<Reactor>;
  io::http_router<plain_connection> moved;
  const std::string there = base + "/hello";
  ASSERT_TRUE(moved.add("GET", "/hello", [&there](plain_connection &c, const http::path_params &) -> task {
    const reloco::array<http::header, 1> to{{{"Location", string_view(there.data(), there.size())}}};
    co_await co_await c.respond(302, to.as_span());
  }));

  const io::tcp_dialer<Reactor> tcp(r, pool);
  const io::tls_dialer dialer(tcp, ct);
  const io::http_client client(r, dialer);
  typename Reactor::cancel_signal shutdown(r);
  io::http_server_options options;
  options.idle = duration::from_millis(200);
  std::atomic<int> left{8};
  std::atomic<int> good{0};
  const auto serve_both = [&]() -> task {
    const auto ended = co_await io::serve_https(r, secure, st, options, routes, shutdown);
    EXPECT_TRUE(ended);
  };
  const auto serve_open = [&]() -> task {
    const auto ended = co_await io::serve_http(r, open, options, moved, shutdown);
    EXPECT_TRUE(ended);
  };
  const auto body = pattern(50'000, 1);
  const auto ask = [&](int id) -> task {
    for (int i = 0; i < 6; ++i) {
      const std::string url = i % 3 == 0 ? base + "/echo" : i % 3 == 1 ? base + "/hello" : plain + "/hello";
      io::http_request q;
      q.url = string_view(url.data(), url.size());
      if (i % 3 == 0) {
        q.method = "POST";
        q.body = view(body);
      }
      const auto got = co_await client.fetch(q);
      EXPECT_TRUE(got) << id << " " << url << " " << reloco::error_name(error_of(got));
      if (got && got->ok()) {
        good += i % 3 == 0 ? (got->body().size() == body.size() ? 1 : 0) : (str(got->text()) == "hello" ? 1 : 0);
      }
    }
    if (--left == 0) {
      client.close_idle();
      (void)shutdown.emit();
    }
  };
  ASSERT_TRUE(io::spawn(r, serve_both()));
  ASSERT_TRUE(io::spawn(r, serve_open()));
  for (int i = 0; i < 8; ++i) {
    ASSERT_TRUE(io::spawn(r, ask(i)));
  }
  std::vector<std::thread> more;
  for (int i = 1; i < threads; ++i) {
    more.emplace_back([&r]() noexcept { EXPECT_TRUE(r.run()); });
  }
  EXPECT_TRUE(r.run());
  for (auto &t : more) {
    t.join();
  }
  EXPECT_EQ(good, 48);
}

TYPED_TEST(IoTlsTest, Https) { fetch_many<reactor, TypeParam>(1); }
TYPED_TEST(IoTlsTest, HttpsOnManyThreads) { fetch_many<shared_reactor, TypeParam>(4); }

TYPED_TEST(IoTlsTest, HttpsFailures) {
  io::blocking_pool pool;
  ASSERT_TRUE(pool.start(1));
  auto &r = this->r;
  const auto listener = get(io::tcp_listen(net::socket_address(net::ipv4_address::loopback(), 0)));
  const std::string port = std::to_string(get(listener.local_address()).port());
  const auto strict = get(TypeParam::client::client(other_ca_pem));
  const io::tcp_dialer<reactor> tcp(r, pool);
  const io::tls_dialer dialer(tcp, strict);
  io::http_client_options limits;
  limits.timeout = duration::from_millis(300);
  const io::http_client client(r, dialer, limits);
  reactor::cancel_signal shutdown(r);
  using connection = io::https_connection_of<reactor, typename TypeParam::server>;
  const io::http_router<connection> routes;
  const auto serve = [&]() -> reloco::local_task<void> {
    const auto ended = co_await io::serve_https(r, listener, this->st, {}, routes, shutdown);
    EXPECT_TRUE(ended);
  };
  const auto ask = [&]() -> reloco::local_task<void> {
    const std::string url = "https://127.0.0.1:" + port + "/";
    io::http_request q;
    q.url = string_view(url.data(), url.size());
    EXPECT_EQ(error_of(co_await client.fetch(q)), error::security_violation);
    (void)shutdown.emit();
  };
  ASSERT_TRUE(io::spawn(r, serve()));
  ASSERT_TRUE(io::spawn(r, ask()));
  ASSERT_TRUE(r.run());
  // A server that says nothing.
  const auto wait = [&]() -> reloco::local_task<void> {
    const std::string url = "https://127.0.0.1:" + port + "/";
    io::http_request q;
    q.url = string_view(url.data(), url.size());
    EXPECT_EQ(error_of(co_await client.fetch(q)), error::timed_out);
  };
  ASSERT_TRUE(io::spawn(r, wait()));
  ASSERT_TRUE(r.run());
}

#endif

} // namespace

#endif // RELOCO_IO_HAS_DEFAULT_PLATFORM
