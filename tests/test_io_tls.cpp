// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// io/tls.hpp and io/https.hpp with each TLS library that RELOCO_TEST_TLS_* names, and every pair of them. Built as
// C++17 and as C++20.

#include "given_allocator.hpp"
#include "run_ready.hpp"
#include "test_cell.hpp"

#include "reactor_threads.hpp"
#include "tls_test_certificates.hpp"

#include <gtest/gtest.h>

#include <reloco/io/dns_tls.hpp>
#include <reloco/io/https.hpp>
#include <reloco/io/memory_stream.hpp>
#include <reloco/io/platform.hpp>
#include <reloco/io/tls.hpp>
#if defined(RELOCO_TEST_TLS_OPENSSL)
#include <reloco/io/tls_openssl.hpp>
#if defined(__APPLE__) && defined(OPENSSL_VERSION_MAJOR)
#include <reloco/io/tls_keychain.hpp>
#define RELOCO_TEST_TLS_KEYCHAIN 1
#endif
#endif
#if defined(RELOCO_TEST_TLS_MBEDTLS)
#include <reloco/io/tls_mbedtls.hpp>
#endif
#if defined(RELOCO_TEST_TLS_BOTAN)
#include <reloco/io/tls_botan.hpp>
#endif
#if defined(RELOCO_TEST_TLS_SCHANNEL)
#include <reloco/io/tls_schannel.hpp>
#endif

#if RELOCO_IO_HAS_DEFAULT_PLATFORM

#if RELOCO_IO_HAS_SOCKETS && RELOCO_HAS_COROUTINES
#include "proxy_server.hpp"

#include <reloco/io/proxy.hpp>
#endif

#include <atomic>
#include <initializer_list>
#include <string>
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

#if defined(RELOCO_TEST_TLS_SCHANNEL)
// The same pair as PKCS #12, with the password "reloco".
constexpr const char *server_pfx = R"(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
AA==
)";
#endif

std::string str(string_view v) {
  RELOCO_UNSAFE("both iterators are of v") { return {v.begin(), v.end()}; }
}
std::string str(const io::tls_text &t) { return str(t.view()); }
span<const std::byte> view(const std::vector<std::byte> &v RELOCO_LIFETIMEBOUND) {
  return span<const std::byte>(v.data(), v.size());
}
span<std::byte> room(std::vector<std::byte> &v RELOCO_LIFETIMEBOUND) { return span<std::byte>(v.data(), v.size()); }
std::vector<std::byte> pattern(std::size_t size, unsigned seed) {
  std::vector<std::byte> v(size);
  for (std::size_t i = 0; i < size; ++i) {
    v.at(i) = static_cast<std::byte>((i * 31 + (i >> 9U) + seed) & 0xFFU);
  }
  return v;
}
template <typename T> error error_of(const result<T> &r) { return r ? error{} : r.error(); }
template <typename T> T get(result<T> r) {
  EXPECT_TRUE(r) << (r ? "" : reloco::error_name(r.error()));
  T value = std::move(*r);
  return value;
}

template <typename Tls> Tls make_server() { return get(Tls::server(server_pem, server_key)); }
template <typename Tls> result<void> certify(Tls &tls) { return tls.set_certificate(server_pem, server_key); }
#if defined(RELOCO_TEST_TLS_SCHANNEL)
/** Its private key is kept by Windows. */
PCCERT_CONTEXT server_certificate() {
  static const PCCERT_CONTEXT cert = []() -> PCCERT_CONTEXT {
    std::vector<BYTE> der(8192);
    auto size = static_cast<DWORD>(der.size());
    EXPECT_TRUE(::CryptStringToBinaryA(server_pfx, 0, CRYPT_STRING_BASE64, der.data(), &size, nullptr, nullptr));
    CRYPT_DATA_BLOB blob{size, der.data()};
    const HCERTSTORE store = ::PFXImportCertStore(&blob, L"reloco", 0);
    EXPECT_NE(store, nullptr) << ::GetLastError();
    const PCCERT_CONTEXT found = store == nullptr ? nullptr : ::CertEnumCertificatesInStore(store, nullptr);
    EXPECT_NE(found, nullptr);
    return found;
  }();
  return cert;
}
template <> io::schannel_tls make_server<io::schannel_tls>() {
  return get(io::schannel_tls::server(server_certificate()));
}
template <> result<void> certify<io::schannel_tls>(io::schannel_tls &tls) {
  return tls.set_certificate(server_certificate());
}
template <typename Tls> constexpr bool takes_pem = !std::is_same_v<Tls, io::schannel_tls>;
/** Wine's SChannel does not tell of the peer's goodbye. As a server it asks for no certificate, and takes a client that
 * speaks no protocol it does. */
template <typename Tls> bool is_wine() {
  const HMODULE ntdll = ::GetModuleHandleW(L"ntdll.dll");
  return std::is_same_v<Tls, io::schannel_tls> && ntdll != nullptr &&
         ::GetProcAddress(ntdll, "wine_get_version") != nullptr;
}
#else
template <typename> bool is_wine() { return false; }
template <typename> constexpr bool takes_pem = true;
#endif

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
  client_stream connect(reloco::string_view host = "localhost", std::size_t buffer = 17 * 1024) const {
    return get(client_stream::try_create(r, pair.first(), get(ct.client_session(host)), {buffer}));
  }
  server_stream accept(std::size_t buffer = 17 * 1024) const {
    return get(server_stream::try_create(r, pair.second(), get(st.server_session()), {buffer}));
  }
  /** The outcomes of both handshakes. */
  std::pair<error, error> agree(const client_stream &c, const server_stream &s) const {
    const test_cell<std::pair<error, error>> out{error::busy, error::busy};
    typename client_stream::handshake_operation a(r);
    typename server_stream::handshake_operation b(r);
    io::async_handshake(a, c, [&out](result<void> v) noexcept { out->first = error_of(v); });
    io::async_handshake(b, s, [&out](result<void> v) noexcept { out->second = error_of(v); });
    EXPECT_TRUE(r.run());
    return *out;
  }
  template <typename From, typename To>
  void carry(const From &from, const To &to, const std::vector<std::byte> &data) const {
    const test_cell<std::vector<std::byte>> got(data.size());
    const test_cell<std::size_t> n{std::size_t{0}};
    io::stream_write_operation<From> write(r);
    io::stream_read_operation<To> read(r);
    io::async_write(write, from, view(data),
                    [&data](result<std::size_t> w) noexcept { EXPECT_TRUE(w && *w == data.size()); });
    io::async_read(read, to, room(*got), [&n](result<std::size_t> g) noexcept { *n = g ? *g : 0; });
    EXPECT_TRUE(r.run());
    EXPECT_EQ(*n, data.size());
    EXPECT_TRUE(*got == data);
  }
  template <typename From> result<std::size_t> read_some(const From &from) const {
    const test_cell<reloco::array<std::byte, 100>> buf{};
    const test_cell<result<std::size_t>> n(test_pending<std::size_t>());
    typename From::read_operation read(r);
    from.start_read(read, *buf, [&n](result<std::size_t> g) noexcept { *n = g; }, reloco::nullopt);
    EXPECT_TRUE(r.run());
    return *n;
  }
  /** Ends what @p from writes, which @p to reads as the end. */
  template <typename From, typename To> error finish(const From &from, const To &to) const {
    const test_cell<reloco::array<std::byte, 10>> buf{};
    const test_cell<error> e{error::busy};
    typename From::finish_operation op(r);
    typename To::read_operation read(r);
    io::async_finish(op, from, [&e](result<void> v) noexcept { *e = error_of(v); });
    to.start_read(read, *buf, [](result<std::size_t> n) noexcept { EXPECT_TRUE(n && *n == 0); }, reloco::nullopt);
    EXPECT_TRUE(r.run());
    return *e;
  }

  client_tls ct = get(client_tls::client(ca_pem));
  server_tls st = make_server<server_tls>();
  reactor r;
  io::memory_stream_pair<reactor> pair{r};
};

template <typename... Lists> struct join;
template <typename... T> struct join<::testing::Types<T...>> {
  using type = ::testing::Types<T...>;
};
template <typename... A, typename... B, typename... Rest>
struct join<::testing::Types<A...>, ::testing::Types<B...>, Rest...> : join<::testing::Types<A..., B...>, Rest...> {};

/** Every library with itself and with every other. */
template <typename... Tls> struct pairs {
  template <typename One> using with = ::testing::Types<sides<One, Tls>...>;
  using type = typename join<with<Tls>...>::type;
};
template <typename First, typename... Tls> struct libraries : pairs<Tls...> {}; // First: for the comma
using all_sides = typename libraries<void
#if defined(RELOCO_TEST_TLS_OPENSSL)
                                     ,
                                     io::openssl_tls
#endif
#if defined(RELOCO_TEST_TLS_MBEDTLS)
                                     ,
                                     io::mbedtls_tls
#endif
#if defined(RELOCO_TEST_TLS_BOTAN)
                                     ,
                                     io::botan_tls
#endif
#if defined(RELOCO_TEST_TLS_SCHANNEL)
                                     ,
                                     io::schannel_tls
#endif
                                     >::type;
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
#if defined(RELOCO_TEST_TLS_BOTAN)
    if (std::is_same_v<Tls, io::botan_tls>) {
      return "Botan";
    }
#endif
#if defined(RELOCO_TEST_TLS_SCHANNEL)
    if (std::is_same_v<Tls, io::schannel_tls>) {
      return "SChannel";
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
    if (is_wine<typename TypeParam::client>() || is_wine<typename TypeParam::server>()) {
      continue;
    }
    // One side ends; the other can still write.
    EXPECT_EQ(this->finish(c, s), error{});
    const auto end = this->read_some(s);
    EXPECT_TRUE(end && *end == 0);
    this->carry(s, c, pattern(5000, 4));
    const test_cell<error> e{};
    typename client_stream::write_operation write(this->r);
    c.start_write(
        write, string_view("x").as_bytes(), [&e](result<std::size_t> n) noexcept { *e = error_of(n); },
        reloco::nullopt);
    EXPECT_TRUE(this->r.run());
    EXPECT_EQ(*e, error::broken_pipe);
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
  const test_cell<int> done{0};
  io::stream_write_operation<client_stream> w1(r);
  io::stream_write_operation<server_stream> w2(r);
  io::stream_read_operation<client_stream> r1(r);
  io::stream_read_operation<server_stream> r2(r);
  const auto count = [&done](result<std::size_t> n) noexcept { *done += n ? 1 : 0; };
  io::async_read(r1, c, room(got_down), count);
  io::async_read(r2, s, room(got_up), count);
  io::async_write(w1, c, view(up), count);
  io::async_write(w2, s, view(down), count);
  ASSERT_TRUE(r.run());
  EXPECT_EQ(*done, 4);
  EXPECT_TRUE(got_up == up);
  EXPECT_TRUE(got_down == down);
}

TYPED_TEST(IoTlsTest, ChecksTheCertificate) {
  {
    const auto [c, s] = this->agree(this->connect("127.0.0.1"), this->accept());
    EXPECT_EQ(c, error{});
    EXPECT_EQ(s, error{});
  }
  for (reloco::string_view host : {"example.org", "127.0.0.2", "localhost.example.org"}) {
    ASSERT_TRUE(this->pair.open(1000));
    const auto c = this->connect(host);
    const auto s = this->accept();
    EXPECT_EQ(this->agree(c, s).first, error::security_violation) << host.to_std();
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
  if (is_wine<typename TypeParam::server>()) {
    GTEST_SKIP();
  }
  ASSERT_TRUE(this->st.require_client_certificate(ca_pem));
  {
    const auto c = this->connect();
    const auto s = this->accept();
    const auto [ce, se] = this->agree(c, s);
    EXPECT_NE(se, error{});
    this->pair.second().close(); // in TLS 1.2, Mbed TLS says nothing
    const error e = ce == error{} || ce == error::busy ? this->read_some(c).error() : ce;
    EXPECT_TRUE(e == error::protocol_error || e == error::connection_reset) << reloco::error_name(e);
  }
  ASSERT_TRUE(this->pair.open(1000));
  ASSERT_TRUE(certify(this->ct));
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
  if (is_wine<typename TypeParam::server>()) {
    return;
  }
  ASSERT_TRUE(this->pair.open(1000));
  auto other = make_server<typename TypeParam::server>();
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
  ASSERT_TRUE(this->pair.open(1000));
  {
    const auto s = this->accept();
    // A record like that of a client's greeting, with nothing sensible in it. The client is told so.
    const string_view hello("\x16\x03\x01\x00\x08\x01\x00\x00\x04\x09\x09\x09\x09", 13);
    typename pipe_end::write_operation write(this->r);
    this->pair.first().start_write(
        write, hello.as_bytes(), [](result<std::size_t> n) noexcept { EXPECT_TRUE(n); }, reloco::nullopt);
    EXPECT_EQ(this->read_some(s).error(), error::protocol_error);
    reloco::array<std::byte, 100> buf{};
    const test_cell<std::size_t> n{0};
    typename pipe_end::read_operation read(this->r);
    this->pair.first().start_read(
        read, buf, [&n](result<std::size_t> g) noexcept { *n = g ? *g : 0; }, reloco::nullopt);
    EXPECT_TRUE(this->r.run());
#if defined(RELOCO_TEST_TLS_MBEDTLS) && !RELOCO_DETAIL_MBEDTLS_TLS_HAS_PSA
    if (std::is_same_v<typename TypeParam::server, io::mbedtls_tls>) {
      EXPECT_EQ(*n, 0U); // Mbed TLS says nothing here when it goes no further than TLS 1.2
      return;
    }
#endif
    EXPECT_EQ(*n, 7U);
    EXPECT_EQ(buf[0], std::byte{21}); // an alert
  }
}

TYPED_TEST(IoTlsTest, CancelsAndDrops) {
  using server_stream = typename TestFixture::server_stream;
  auto &r = this->r;
  {
    const auto c = this->connect();
    const auto s = this->accept();
    this->carry(c, s, pattern(10, 1));
    const test_cell<error> e{};
    reactor::cancel_signal stop(r);
    typename server_stream::read_operation read(r);
    const test_cell<reloco::array<std::byte, 100>> buf{};
    s.start_read(read, *buf, [&e](result<std::size_t> n) noexcept { *e = error_of(n); }, stop);
    EXPECT_TRUE(run_ready(r, duration::from_millis(5)));
    EXPECT_TRUE(read.busy());
    stop.emit();
    EXPECT_TRUE(r.run()); // returns: nothing goes on reading
    EXPECT_EQ(*e, error::operation_canceled);
    this->carry(c, s, pattern(3000, 2)); // and nothing was lost
    {
      typename server_stream::read_operation dropped(r);
      s.start_read(dropped, *buf, [](result<std::size_t>) noexcept { ADD_FAILURE(); }, reloco::nullopt);
      EXPECT_TRUE(run_ready(r, duration::from_millis(5)));
    }
    EXPECT_TRUE(r.run());
    this->carry(c, s, pattern(3000, 3));
  }
  // A stream may go in the middle of anything.
  ASSERT_TRUE(this->pair.open(10));
  {
    const auto half = this->connect();
    typename TestFixture::client_stream::handshake_operation op(r);
    io::async_handshake(op, half, [](result<void>) noexcept { ADD_FAILURE(); });
    EXPECT_TRUE(run_ready(r, duration::from_millis(5)));
  }
  EXPECT_TRUE(r.run());
}

TYPED_TEST(IoTlsTest, Settings) {
  using client = typename TypeParam::client;
  using server = typename TypeParam::server;
  EXPECT_EQ(error_of(client::client("nonsense")), error::invalid_argument);
  EXPECT_EQ(error_of(client::client("")), error::invalid_argument);
  if constexpr (takes_pem<server>) {
#if !defined(LIBWOLFSSL_VERSION_HEX) // it finds that out in the first handshake
    EXPECT_EQ(error_of(server::server(ca_pem, server_key)), error::invalid_argument); // not a pair
#endif
    EXPECT_EQ(error_of(server::server(server_pem, "")), error::invalid_argument);
  }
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
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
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
}
#endif

#if defined(RELOCO_TEST_TLS_KEYCHAIN)
using IoTlsKeychainTest = IoTlsTest<sides<io::openssl_tls, io::openssl_tls>>;
TEST_F(IoTlsKeychainTest, TrustsWhatTheSystemDoes) {
  ct = get(io::keychain_client());
  {
    const auto c = connect();
    const auto s = accept();
    EXPECT_EQ(agree(c, s).first, error::security_violation); // no system knows the CA of these tests
  }
  ASSERT_TRUE(ct.trust(ca_pem));
  for (reloco::string_view host : {"localhost", "127.0.0.1", "example.org"}) {
    ASSERT_TRUE(pair.open(1000));
    const auto c = connect(host);
    const auto s = accept();
    EXPECT_EQ(agree(c, s).first, string_view(host) == "example.org" ? error::security_violation : error{})
        << host.to_std();
  }
}
#endif

#if RELOCO_IO_HAS_SOCKETS

namespace dns = reloco::net::dns;

struct found_addresses {
  int calls{0};
  error e{};
  std::vector<net::socket_address> all{};
};
template <typename Lookup>
void look_up(Lookup &op, reloco::string_view host,
             const test_cell<found_addresses> &to RELOCO_LIFETIME_CAPTURE_BY(op)) {
  *to = found_addresses();
  op.start(get(reloco::string::try_allocate(given_allocator<6>(), host)), 443,
           [&to](result<reloco::vector<net::socket_address>> v) noexcept {
             ++to->calls;
             if (v) {
               to->all.assign(v->begin(), v->end());
             } else {
               to->e = v.error();
             }
           });
}

TYPED_TEST(IoTlsTest, DnsWithoutAServer) {
  const auto closed = get(io::tcp_listen(net::socket_address(net::ipv4_address::loopback(), 0)));
  const auto port = get(closed.local_address()).port();
  dns::resolver_config config;
  config.timeout = duration::from_millis(100);
  ASSERT_TRUE(config.servers.try_push_back(net::socket_address(net::ipv4_address::loopback(), port)));
  const io::dns_over_tls names(config, "localhost", this->ct);
  const test_cell<found_addresses> got{};
  io::dns_lookup<reactor, io::dns_over_tls<typename TypeParam::client>> op(this->r, names);
  look_up(op, "192.0.2.7", got); // needs none
  ASSERT_TRUE(this->r.run());
  EXPECT_EQ(got->all.size(), 1U);
  look_up(op, "example.org", got); // it takes the connection, but says nothing
  ASSERT_TRUE(this->r.run());
  EXPECT_EQ(got->calls, 1);
  EXPECT_EQ(got->e, error::timed_out);
  look_up(op, "example.org", got);
  op.cancel();
  ASSERT_TRUE(this->r.run());
  EXPECT_EQ(got->e, error::operation_canceled);
  {
    look_up(op, "example.org", got);
    ASSERT_TRUE(run_ready(this->r, duration::from_millis(5)));
    op.cancel(); // in the middle of the handshake
    ASSERT_TRUE(this->r.run());
    EXPECT_EQ(got->e, error::operation_canceled);
  }
}

#endif

#if RELOCO_IO_HAS_SOCKETS && RELOCO_HAS_COROUTINES

/** What a DNS server answers: a name that begins with "no" is unknown, "bad" fails, "cut" ends the connection, "odd" is
 * nonsense. */
struct dns_answers {
  int connections{0};
  int queries{0};
};
void put(std::vector<std::byte> &to, std::initializer_list<int> bytes) {
  for (const int b : bytes) {
    to.push_back(static_cast<std::byte>(b));
  }
}
std::vector<std::byte> dns_answer(span<const std::byte> q) {
  std::size_t end = 12;
  while (q[end] != std::byte{0}) {
    end += std::to_integer<std::size_t>(q[end]) + 1;
  }
  end += 5;
  EXPECT_EQ(q.size() % 128, 0U); // filled up
  EXPECT_EQ(q[11], std::byte{1});
  EXPECT_EQ(q[end + 2], std::byte{41});
  const char first = std::to_integer<char>(q[13]);
  const bool six = q[end - 3] == std::byte{28};
  std::vector<std::byte> m;
  put(m, {0, 0}); // the size, below
  for (const std::byte b : q.first(end)) {
    m.push_back(b);
  }
  m.at(4) = std::byte{0x81};
  m.at(5) = static_cast<std::byte>(0x80 | (first == 'n' ? 3 : first == 'b' ? 2 : 0));
  m.at(13) = std::byte{0};
  if (first == 'o') {
    m.at(2) ^= std::byte{0x55};
  }
  if (first != 'n' && first != 'b') {
    m.at(9) = std::byte{1};
    put(m, {0xC0, 12, 0, six ? 28 : 1, 0, 1, 0, 0, 0, 60, 0, six ? 16 : 4});
    if (six) {
      put(m, {0x20, 1, 0x0D, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0});
    } else {
      put(m, {10, 0, 0});
    }
    put(m, {7});
  }
  m.at(0) = static_cast<std::byte>((m.size() - 2) >> 8U);
  m.at(1) = static_cast<std::byte>((m.size() - 2) & 0xFFU);
  return m;
}

/** Of each two answers, the second goes first. */
template <typename Tls>
reloco::task<void> answer_dns(const reactor &r, net::tcp_stream socket, const Tls &tls,
                              const test_cell<dns_answers> &n) {
  using stream = io::tls_stream<io::tcp_transport<reactor>, typename Tls::session_type>;
  const auto s = get(stream::try_create(r, io::tcp_transport<reactor>(std::move(socket)), get(tls.server_session())));
  const auto agreed = co_await io::async_handshake(r, s);
  std::vector<std::byte> late;
  while (agreed) {
    std::vector<std::byte> in(2);
    const auto size = co_await io::async_read(r, s, room(in));
    if (!size || *size != 2) {
      break;
    }
    in.resize(std::to_integer<std::size_t>(in.at(0)) << 8U | std::to_integer<std::size_t>(in.at(1)));
    const auto rest = co_await io::async_read(r, s, room(in));
    if (!rest || *rest != in.size()) {
      break;
    }
    ++n->queries;
    if (in.at(13) == std::byte{'c'}) {
      break;
    }
    if (late.empty()) {
      late = dns_answer(view(in));
      continue;
    }
    std::vector<std::byte> both = dns_answer(view(in));
    for (const std::byte b : late) {
      both.push_back(b);
    }
    late.clear();
    if (!co_await io::async_write(r, s, view(both))) {
      break;
    }
  }
}
template <typename Tls>
reloco::task<void> serve_dns(const reactor &r, const net::tcp_listener &on, const Tls &tls, int connections,
                             const test_cell<dns_answers> &n) {
  *n = dns_answers();
  for (; n->connections < connections; ++n->connections) {
    auto peer = co_await io::async_accept(r, on);
    if (!peer) {
      break;
    }
    co_await co_await answer_dns(r, std::move(peer->stream), tls, n);
  }
}

TYPED_TEST(IoTlsTest, Dns) {
  const auto l = get(io::tcp_listen(net::socket_address(net::ipv4_address::loopback(), 0)));
  dns::resolver_config config;
  config.attempts = 2;
  config.timeout = duration::from_secs(20);
  ASSERT_TRUE(config.search.try_append("example org"));
  ASSERT_TRUE(config.servers.try_push_back(get(l.local_address())));
  const io::dns_over_tls names(config, "localhost", this->ct);
  using source = io::dns_over_tls<typename TypeParam::client>;
  const test_cell<found_addresses> got{};
  const test_cell<dns_answers> served{};
  io::dns_lookup<reactor, source> op(this->r, names);
  auto ask = [&](reloco::string_view host, int connections, const auto &tls) {
    ASSERT_TRUE(io::spawn(this->r, serve_dns(this->r, l, tls, connections, served)));
    look_up(op, host, got);
    ASSERT_TRUE(this->r.run());
    EXPECT_EQ(got->calls, 1);
    EXPECT_EQ(served->connections, connections);
  };
  ask("www.example.org", 1, this->st);
  EXPECT_EQ(got->all, (std::vector{get(net::socket_address::parse("10.0.0.7:443")),
                                   get(net::socket_address::parse("[2001:db8::7]:443"))}));
  EXPECT_EQ(served->queries, 2);
  ask("nobody", 1, this->st); // all of its names on one connection
  EXPECT_EQ(got->e, error::not_found);
  EXPECT_EQ(served->queries, 6);
  ask("bad.example.org", 2, this->st);
  EXPECT_EQ(got->e, error::try_again);
  ask("odd.example.org", 2, this->st);
  EXPECT_EQ(got->e, error::bad_message);
  ask("cut.example.org", 2, this->st);
  EXPECT_FALSE(got->e == error{});
  EXPECT_TRUE(got->all.empty());

  // Nobody else is asked.
  const io::dns_over_tls others(config, "example.org", this->ct);
  const auto fails = [&](const source &whom) {
    io::dns_lookup<reactor, source> lookup(this->r, whom);
    ASSERT_TRUE(io::spawn(this->r, serve_dns(this->r, l, this->st, 2, served)));
    look_up(lookup, "www.example.org", got);
    ASSERT_TRUE(this->r.run());
    EXPECT_EQ(got->e, error::security_violation);
    EXPECT_EQ(served->queries, 0);
  };
  fails(others);

  // As a coroutine, and to connect.
  const auto connects = [&]() -> reloco::task<void> {
    const auto a = co_await io::resolve(this->r, names, get(reloco::string::try_create("www.example.org")), 80);
    EXPECT_TRUE(a && a->size() == 2);
    const auto s = co_await io::connect_host(this->r, names, get(reloco::string::try_create("127.0.0.1")),
                                             get(l.local_address()).port());
    EXPECT_TRUE(s);
  };
  ASSERT_TRUE(io::spawn(this->r, serve_dns(this->r, l, this->st, 1, served)));
  ASSERT_TRUE(io::spawn(this->r, connects()));
  ASSERT_TRUE(this->r.run());
}

/** One of two dialers. */
template <bool Second, typename A, typename B>
const auto &pick(const A &a RELOCO_LIFETIMEBOUND, const B &b RELOCO_LIFETIMEBOUND) {
  if constexpr (Second) {
    (void)a;
    return b;
  } else {
    (void)b;
    return a;
  }
}

template <typename Reactor, typename Sides, bool Proxied = false> void fetch_many(int threads) {
  using client_tls = typename Sides::client;
  using server_tls = typename Sides::server;
  using connection = io::https_connection_of<Reactor, server_tls>;
  using task = reloco::task<void, !io::handlers_cross_threads<Reactor>>;
  Reactor r;
  ASSERT_TRUE(r.open());
  io::blocking_pool pool;
  ASSERT_TRUE(pool.start(1));
  const auto ct = get(client_tls::client(ca_pem));
  const auto st = make_server<server_tls>();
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
  const std::string there = base + "/hello";
  io::http_router<plain_connection> moved;
  ASSERT_TRUE(moved.add("GET", "/hello", [&there](plain_connection &c, const http::path_params &) -> task {
    const reloco::array<http::header, 1> to{{{"Location", string_view(there.data(), there.size())}}};
    co_await co_await c.respond(302, to.as_span());
  }));

  const proxy_server proxy;
  const io::tcp_dialer<Reactor> tcp(r, pool, given_allocator<1>());
  const io::proxy_dialer tunnel(tcp, net::http_proxy{"127.0.0.1", proxy.port}, given_allocator<2>());
  const io::tls_dialer dialer(pick<Proxied>(tcp, tunnel), ct, given_allocator<3>());
  const auto given = [] {
    return reloco::array<int, 5>{{blocks_given<1>, blocks_given<2>, blocks_given<3>, blocks_given<4>, blocks_given<5>}};
  };
  const auto before = given();
  const io::http_client client(r, dialer);
  typename Reactor::cancel_signal shutdown(r);
  io::http_server_options options;
  options.idle = duration::from_secs(20); // also for the first request, which takes long on a busy computer
  std::atomic<int> left{8};
  std::atomic<int> good{0};
  const auto serve_both = [&]() -> task {
    const auto ended = co_await io::serve_https(r, secure, st, options, routes, shutdown, given_allocator<4>());
    EXPECT_TRUE(ended);
  };
  const auto serve_open = [&]() -> task {
    const auto ended = co_await io::serve_http(r, open, options, moved, shutdown, given_allocator<5>());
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
  run_on(r, threads);
  EXPECT_EQ(good, 48);
  EXPECT_EQ(proxy.tunnels() != 0, Proxied);
  const auto after = given();
  for (std::size_t i = 0; i < before.size(); ++i) {
    EXPECT_EQ(after[i] > before[i], i != 1 || Proxied) << i; // each takes from the allocator that it was given
  }
}

TYPED_TEST(IoTlsTest, Https) { fetch_many<reactor, TypeParam>(1); }
TYPED_TEST(IoTlsTest, HttpsOnManyThreads) {
  if constexpr (TypeParam::client::session_type::thread_safe && TypeParam::server::session_type::thread_safe) {
    fetch_many<shared_reactor, TypeParam>(4);
  } else {
    GTEST_SKIP() << "the library was built without thread support";
  }
}

TYPED_TEST(IoTlsTest, HttpsThroughAProxy) { fetch_many<reactor, TypeParam, true>(1); }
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
