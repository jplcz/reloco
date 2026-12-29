// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// io/tls.hpp and io/https.hpp with each TLS library that RELOCO_TEST_TLS_* names, and every pair of them. Built as
// C++17 and as C++20.

#include "test_cell.hpp"

#include "reactor_threads.hpp"

#include <gtest/gtest.h>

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
MIICcjCCAhigAwIBAgIUa3b0eMcpSmt40GGHTaO3r9GEEKwwCgYIKoZIzj0EAwIw
GTEXMBUGA1UEAwwOcmVsb2NvIHRlc3QgQ0EwIBcNMjYxMjI2MTkyOTE3WhgPMjEy
NjEyMDIxOTI5MTdaMBQxEjAQBgNVBAMMCWxvY2FsaG9zdDCCASIwDQYJKoZIhvcN
AQEBBQADggEPADCCAQoCggEBAJIddlWq0r1OiD8zCkB4NOom3P6t3jWS3lQMCX2P
vIGSR1VxnpAiIeh8ZqxFljSMUXpmGQvxkLXDIQ3L8QDv6Kx82ZNTjCcJQ3eu06rz
9qY0gAl+h3+e9g0Vh9AQitUPzmZhHZHtabdi9EvLja8x4eYlD4RDEZ0LfzS9YrIi
6g984pDXjzI1l0hwb1B7WuJgzXdCK484vTVaFdaq5CNrDIAwRaczvlaGIRKMpEQg
tBBzBhfGnDpovMVdeMSFu/R68ZfVMUyVsekv1vw4FRfRmqsLb30AxQGQ/WVDlhsu
ueh7OpRHDZkKbn87c5/kxfydNpO77JTbQIQMpgB9BD9EfhkCAwEAAaN2MHQwGgYD
VR0RBBMwEYIJbG9jYWxob3N0hwR/AAABMAkGA1UdEwQCMAAwCwYDVR0PBAQDAgeA
MB0GA1UdJQQWMBQGCCsGAQUFBwMBBggrBgEFBQcDAjAfBgNVHSMEGDAWgBTdm0bD
E07W1IxYLXf0SJ6R2Kh2DDAKBggqhkjOPQQDAgNIADBFAiEAg5hIKi7rPQr53nCR
vMXMHvnCY9x0xSUVBJNdW9gzI4sCIAF5hpLFCWNJOuv695rxaZnIE6FhqtErgjd0
NG8f2Npg
-----END CERTIFICATE-----
)";
constexpr const char *server_key = R"(-----BEGIN PRIVATE KEY-----
MIIEvgIBADANBgkqhkiG9w0BAQEFAASCBKgwggSkAgEAAoIBAQCSHXZVqtK9Tog/
MwpAeDTqJtz+rd41kt5UDAl9j7yBkkdVcZ6QIiHofGasRZY0jFF6ZhkL8ZC1wyEN
y/EA7+isfNmTU4wnCUN3rtOq8/amNIAJfod/nvYNFYfQEIrVD85mYR2R7Wm3YvRL
y42vMeHmJQ+EQxGdC380vWKyIuoPfOKQ148yNZdIcG9Qe1riYM13QiuPOL01WhXW
quQjawyAMEWnM75WhiESjKREILQQcwYXxpw6aLzFXXjEhbv0evGX1TFMlbHpL9b8
OBUX0ZqrC299AMUBkP1lQ5YbLrnoezqURw2ZCm5/O3Of5MX8nTaTu+yU20CEDKYA
fQQ/RH4ZAgMBAAECggEAC1Qj9OPr93gDicziBlobli0BtPBTmnlC6ibNxJG0pqIq
DDalOd0fnmgoyMITcYsQlSod1oZ59xHEOg7eJnmzY05By1Guu+cUt06ThD1qmfvX
koTgKhWv05dgApKJxRe248qzUXlkGS8frFHBsDvwnRiyAYn2r2OxDuyBHrkkxyME
YAC3DWjkm86tTlMPhpgifAv0ks1M7y3ZoKDbCnbaVEnONut/k/xC6Y1K5XZx+zLR
lyAYTUM8+zWXqfGXSFhTIhxRuDCXBaNLnAot2ivtDyblcXwW5YGFV/rcNHBLRRoy
nbp6nUJfvzoCmMFr8uuJvl1uiQhCjw5tYZnuIgZdBQKBgQDMNqb4fJHwzIA6hykK
uQidXZx854NawOKrMWa+kXwplCULpROPlzEbzwD9AspC8NnwsSIIflX2Ji1bB0Rz
FP/ZuOhTP+yUV9P6kcOBmhIF9QVIEqDlKbebO7ENdWD5TpIV4VR7y50ctDpUYhFv
+ubnTyPAm1Exe0dNIb2a5sB7fQKBgQC3Kx3U3HX3VgZK7c3n8KHanoF28hPjVNNF
fY3SJc7A6FWDgNYo9FDupuzHTCcF975tQZP+InI2AUOYTXVq+/3CHMvADz1aEHRy
fB/qcbsivp3FjktzZIFcvxGS0n3zULIadnXB/iV2fZ5LoGu6pryclTvD0C/CHHu3
z+64aKz3zQKBgQCxXBoCIHbD82i+7FqZ5IB15DKgTJZJwNJcqqg4hLSYjADsry9g
+4f8RfnuxHiUUQiHwd/0Dn1sLlYgBBzP8oIPP0gP3aoEYI9LxUNOkVhr8hTnNr6k
qWm8mcg5DyPtAu9fr3cnmXzXzDQIy6+nWPsoFBTSGFMZLZ+Mfuxk11p/JQKBgHxw
gnfWvx4mB2hoXvcweAV6oiIZHIHZYx9WyT74CJruPQp2QQjZ0xIPvdU4W1qmkWzQ
nKaO6GDgQvf5x8fDIwb5YUM+F0RU4YfV5Cj201grgCxzG7dtlKVZ+apx7rebHyTz
TdVZwEHb3esrNYU9Oe53RH8ntQp/J14dmeUW2EwRAoGBAIyGWm0XJI7OoG3N1ao0
8vntD2t24pl7m5IzXnMpvxzzKs9GeQv3corMnNpez5zNYp3F+DotK5LKAVTOp7KU
QavYiT/+vRRbg3agrj8kDC7oNnyLVCixUoXpt10qdz7bzVIObLfN0p+tLlucg9lj
ymm4E5IDqvnQANenVxsk4KtN
-----END PRIVATE KEY-----
)";

#if defined(RELOCO_TEST_TLS_SCHANNEL)
// The same pair as PKCS #12, with the password "reloco".
constexpr const char *server_pfx = R"(MIIJVwIBAzCCCQUGCSqGSIb3DQEHAaCCCPYEggjyMIII7jCCA1oGCSqGSIb3DQEHBqCCA0swggNH
AgEAMIIDQAYJKoZIhvcNAQcBMF8GCSqGSIb3DQEFDTBSMDEGCSqGSIb3DQEFDDAkBBADqF/FO7js
+BINTwFjd7VdAgIIADAMBggqhkiG9w0CCQUAMB0GCWCGSAFlAwQBKgQQfhqHimDcBl9Hfpu375uH
ToCCAtCJeKeIMDSagP99d7s4wjQIuSn9xDM5q2/mC421gFbFGJ7nEYM2nDK0nzS++gNleS0bir9m
Q0NG22eUYQahjYKEM679dwGgXxCXqKf5CacjHVmyOgETg5OopjlyvDVxuahFyBhKZ4vqqglWuz9m
ZKt0UIL91MPvz4snoClmUdzKWM+t7vWSaxEseckht33Qac/TpAnsr8KwzZH7/5fADSUdplTmOJeV
ey+ENG4OwRypdZ6Vcv/9+I00bWZfHO3H6zQUvBxZkZ7NHRZ6LdgyZt1nuKjVOne15wxezlMnTjSo
H33A1e25wbPszz8mx+d+Na1+ADISfF8nZrZzYWNSq0c1IPx7Zqy5sGl9tCwhzubE/kz708rt0omE
xLa6HAK5dlr/N7PpABrjyFq+3GK9TnFmYC64yxnmOKc0214oehwtAkJYrM8Tb6vbqXtAyRewq9HQ
st1gnfCGYpytopZwzo8GrfE/zFuXSTkFhdSRSyEdibOJ+S0lsUhgmXSbAw/2j35d+fjM7qf7jiyQ
JlJCqosUivH92N7wx7N3GEx8v8hZK/ReSNsK3/7wECwIDO8aEyP5th3LVBsOF2oG0lpNLvLp3gOe
43ff6v+EDKm7PxQjCSrzXhUzF1NGADl5ouc9PH0UK64exqyAwlFuR2xgatQYA0HO+EWMCQ7VCH09
oTIlfQ4P5crwA1lQX2N+5jTdZKAsgg6kDdnNgylcp5nHOaipow+NJ2KNh942YX2SFqptWyVpyVt2
qRJiDk0Jlp6w9U11adLYQxNmc4B+dWGhUCSFbsxnBBnTzUALvzkPBiItqorVR+uU8ZuYWZ+HGq/c
mwo/HEThfV4imUwbv//lQyAGZSFb6Gd4d1J3XCkgIzK1y68Kxs+7IBzhLUThSTrX95hqZ7jGCr8W
tbIlkBm6ilETj+frLeGMPCetAqOSa0Mj4cgI6ALQWyxbQokwKePSN1kwggWMBgkqhkiG9w0BBwGg
ggV9BIIFeTCCBXUwggVxBgsqhkiG9w0BDAoBAqCCBTkwggU1MF8GCSqGSIb3DQEFDTBSMDEGCSqG
SIb3DQEFDDAkBBAUK+pApfAyNjX0aePCfIxaAgIIADAMBggqhkiG9w0CCQUAMB0GCWCGSAFlAwQB
KgQQ9lAMn54DVU+Oy6LTz8Gy/ASCBNCnZm3smTWFjTuMTAeCtUxko1hA9YXKiQoP732iE47sg8eL
W0eGjeqKxhlPgME3AN5TKCFCPYI7K46nJbZY1kLPIUmbQinLEBU49NH1pI/WgjpQf4iwb6ENQP4a
0Kq68r1gMxOAvSPPdwWnVfn1p9gC2YJSFOfQvCGcmWqvkZaYzn+tfZ4daUGzKWVL2RJx+LgmKYE+
I954RKPEdGBcd+1voCdR6HW/S1HFyvLR0U1zDzC4RWomddgBti9BvxAvRNBxLXdKmM8seX/tD4ks
I4f5vRh2OztJsiK9HH5jXJuM8daOSyurnqbre0cEHCs7kgA2rf8D5LM35mrkZ4QWTXHLeuHlE3Mb
HEYV14eW9pabSMBag6RiAIKSkorekJDPee8jOeKJOhU+VrMC9XzG9JLlmOKMLsL0huf5jtT6RhDk
233GuEPnGFwIepcH11hSFEUxKp7jcdSTo1n8MuKTcDTvB7Ds4r5peyULSBEEliOMaDVkCpRZgYMC
XsCiW3Rbve0GXRwodDLeRso7v5mIwN5av6dYoFmYyHCijhTpukjz+Qx9aP2wfCyufMxRbthuvrvn
dmKKU2PSaJ8BA9xXAVHzOB41ZFlXs08IKTIrTmKnBXtVdt5zJftRiMJo/2l3MVe25P6/edqO9Rqd
dtiJ4psLq6UeGICTXlzNd48ihcFvZ1Dv9Y6Cdtf5oEV+xBqArlxWvOojydM7o7sVtbft/UilY4Lv
6uqJ06pSDfRw8jXcdlgdtjCL4mXlC40iMP+4bdnckf9+3pZQLMUR6dlNg4WDHOTr1RcXOA8uiA3K
m8ysKF90jiybIjFlon8CX6kWgN3VH5a5QsP8NRo12Dehi1ywDCcVapaRjBSGv789Xdjc8diIE37R
fKYejbFY8/AfcycwU5rQr4LvGK6e3m5Gw/kJENGJYsJeVp3MwToSooNjRSvCE7n7U/4RlJ1Tr4A3
Oh55xzYQ85XbiZlsr0sh2uAF9SiB+KmapDANrXkOtmqHFlinIXX+JoCwKcySw9n2shi7tMLmOe+j
nLJnV+iPvQEkUturShHvrI17Na0HMJjQT5plZZoTOOxylXW//DVQ4IiVmWIzC4IGHbZmPCk8gN+h
AaxdrRgT3a7s8VA27m4uInXgOIUWqTfvVcniHU2SMNYVusT51qzUOrVnaXAZC3JQ+QDMEyJ8hU+B
OuflkAbmd9DXSlgCai8rdjYO4cysxUKlPDH1WalaVoxqVNeO3oAwruX666boaa6PCg2EFOgBl4Jg
146fsnS8RpqxcKtnO/DqUgWosvtbasmAF/qkPKanvxGnqFTiae7Zz6oVuRDEWd/cCiAWddeBDSKK
/nBFmK2JgsWjhmdzKbxjEdJevgJMgI9lg70xZ+zCd+LByMhEqltCwEQgn1eHtS7jf5iB9YLVb+tn
oaKlGmcByJQyxhg+A2IJKP6kf7DzuioRvi/Nlqcrtt/zF1djXIRMfW5q36OlBm1fbdRsKTZ+5xO4
uVhk+/jbZxgj/In0I6BiNnDx1j7juxNjkWAWU0PbwhW4/B08cMNCmBRhBB2dlWfmuqOCAgTGXaZX
ypq0aJGyre2CKu+pyGjQrhFDBQyphUtWmODHKwKvFG3sU/rrahs8Pu7cFPiAMIVqyEfSlzIBGhcr
eDElMCMGCSqGSIb3DQEJFTEWBBRu41dbPI6JKUV0iqub0YYIzLMn4TBJMDEwDQYJYIZIAWUDBAIB
BQAEICHeIaKGnDpjG749UMMRiVJ77hyD3iBbTqQ7iv/LfpP8BBD91ROLXjlryyy0zwdnUmzFAgII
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
  client_stream connect(const char *host = "localhost", std::size_t buffer = 17 * 1024) const {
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
    EXPECT_TRUE(r.run_for(duration::from_millis(5)));
    EXPECT_TRUE(read.busy());
    stop.emit();
    EXPECT_TRUE(r.run()); // returns: nothing goes on reading
    EXPECT_EQ(*e, error::operation_canceled);
    this->carry(c, s, pattern(3000, 2)); // and nothing was lost
    {
      typename server_stream::read_operation dropped(r);
      s.start_read(dropped, *buf, [](result<std::size_t>) noexcept { ADD_FAILURE(); }, reloco::nullopt);
      EXPECT_TRUE(r.run_for(duration::from_millis(5)));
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
    EXPECT_TRUE(r.run_for(duration::from_millis(5)));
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
  for (const char *host : {"localhost", "127.0.0.1", "example.org"}) {
    ASSERT_TRUE(pair.open(1000));
    const auto c = connect(host);
    const auto s = accept();
    EXPECT_EQ(agree(c, s).first, string_view(host) == "example.org" ? error::security_violation : error{}) << host;
  }
}
#endif

#if RELOCO_IO_HAS_SOCKETS && RELOCO_HAS_COROUTINES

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
  const io::tcp_dialer<Reactor> tcp(r, pool);
  const io::proxy_dialer tunnel(tcp, net::http_proxy{"127.0.0.1", proxy.port});
  const io::tls_dialer dialer(pick<Proxied>(tcp, tunnel), ct);
  const io::http_client client(r, dialer);
  typename Reactor::cancel_signal shutdown(r);
  io::http_server_options options;
  options.idle = duration::from_secs(20); // also for the first request, which takes long on a busy computer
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
  run_on(r, threads);
  EXPECT_EQ(good, 48);
  EXPECT_EQ(proxy.tunnels() != 0, Proxied);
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
