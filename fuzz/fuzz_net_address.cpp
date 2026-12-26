// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// net/address.hpp on untrusted text.
//
// Input: [mode] text. mode bit 0: the first bytes of the text are an address in binary, to be formatted.
// Checked: what parses is written in a form that parses to the same address, and is then written the same way again; on
// POSIX systems, `inet_pton` accepts the same IPv4 and IPv6 addresses and reads the same bytes, and `inet_ntop` writes
// the same text.

#include "fuzz_common.hpp"

#include <reloco/net/address.hpp>

#include <algorithm>
#include <string>

#if defined(__unix__) || defined(__APPLE__)
#include <arpa/inet.h>
#include <sys/socket.h>
#define RELOCO_FUZZ_HAVE_INET 1
#else
#define RELOCO_FUZZ_HAVE_INET 0
#endif

namespace {

using reloco::string_view;
namespace net = reloco::net;

template <typename Address> void round_trip(const Address &a) {
  const auto text = a.try_to_string();
  RELOCO_FUZZ_CHECK_OK(text);
  const auto back = Address::parse(text->view());
  RELOCO_FUZZ_CHECK_OK(back);
  RELOCO_FUZZ_CHECK(*back == a);
}

template <typename Address, std::size_t N> void compare(string_view text, int family) {
  const auto ours = Address::parse(text);
  if (ours) {
    round_trip(*ours);
  } else {
    RELOCO_FUZZ_CHECK(ours.error() == reloco::error::invalid_argument);
  }
#if RELOCO_FUZZ_HAVE_INET
  if (text.contains('\0')) {
    return; // inet_pton would stop there
  }
  const std::string c(text.begin(), text.end());
  unsigned char theirs[N] = {};
  const bool ok = ::inet_pton(family, c.c_str(), theirs) == 1;
  RELOCO_FUZZ_CHECK(ok == ours.has_value());
  if (ok) {
    RELOCO_FUZZ_CHECK(reloco_fuzz::same(ours->octets().data(), theirs, N));
    char written[64] = {};
    RELOCO_FUZZ_CHECK(::inet_ntop(family, theirs, written, sizeof written) != nullptr);
    const auto text_of_ours = ours->try_to_string();
    RELOCO_FUZZ_CHECK_OK(text_of_ours);
    RELOCO_FUZZ_CHECK(text_of_ours->view() == string_view(written));
  }
#else
  static_cast<void>(family);
#endif
}

#if !RELOCO_FUZZ_HAVE_INET
constexpr int AF_INET = 0;
constexpr int AF_INET6 = 0;
#endif

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size);
  if ((in.take_byte() & 1U) != 0) {
    reloco::array<std::uint8_t, 16> v6{};
    std::copy_n(in.data(), std::min<std::size_t>(in.size(), 16), v6.begin());
    const net::ipv6_address a(v6);
    round_trip(a);
    round_trip(net::ipv4_address(v6[0], v6[1], v6[2], v6[3]));
    const auto text = a.try_to_string();
    RELOCO_FUZZ_CHECK_OK(text);
    compare<net::ipv6_address, 16>(text->view(), AF_INET6);
    return 0;
  }
  compare<net::ipv4_address, 4>(in.text(), AF_INET);
  compare<net::ipv6_address, 16>(in.text(), AF_INET6);
  if (const auto s = net::socket_address::parse(in.text())) {
    std::string again = std::to_string(s->port());
    if (s->is_ipv4()) {
      const auto ip = s->ipv4()->try_to_string();
      RELOCO_FUZZ_CHECK_OK(ip);
      again = std::string(ip->view().begin(), ip->view().end()) + ":" + again;
    } else {
      const auto ip = s->ipv6()->try_to_string();
      RELOCO_FUZZ_CHECK_OK(ip);
      again = "[" + std::string(ip->view().begin(), ip->view().end()) + "]:" + again;
    }
    const auto back = net::socket_address::parse(string_view(again.data(), again.size()));
    RELOCO_FUZZ_CHECK_OK(back);
    RELOCO_FUZZ_CHECK(*back == *s);
  }
  return 0;
}
