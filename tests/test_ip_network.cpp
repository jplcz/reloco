// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>

#include <reloco/net/ip_network.hpp>

#include <string>
#include <vector>

namespace {

using reloco::error;
using reloco::string_view;
using reloco::net::ipv4_address;
using reloco::net::ipv4_network;
using reloco::net::ipv6_address;
using reloco::net::ipv6_network;

template <typename T> std::string str(const T &v) {
  std::string out;
  const auto s = v.try_to_string();
  EXPECT_TRUE(s);
  if (s) {
    for (const char c : *s) {
      out += c;
    }
  }
  return out;
}
template <typename Network> std::string parsed(string_view text) {
  const auto n = Network::parse(text);
  EXPECT_TRUE(n || n.error() == error::invalid_argument);
  return n ? str(*n) : "refused";
}

TEST(IpNetwork, Text) {
  EXPECT_EQ(parsed<ipv4_network>("10.1.0.0/16"), "10.1.0.0/16");
  EXPECT_EQ(parsed<ipv4_network>("0.0.0.0/0"), "0.0.0.0/0");
  EXPECT_EQ(parsed<ipv4_network>("10.1.2.3"), "10.1.2.3/32");
  EXPECT_EQ(parsed<ipv6_network>("2001:db8::/32"), "2001:db8::/32");
  EXPECT_EQ(parsed<ipv6_network>("::1/128"), "::1/128");
  EXPECT_EQ(parsed<ipv6_network>("::1"), "::1/128");
  for (const string_view text : {"10.1.2.3/16", "10.1.0.0/33", "10.1.0.0/", "10.1.0.0/016", "10.1.0.0/x", "10.1.0/16",
                                 "/8", "", "10.1.0.0/4294967312", "10.1.0.0/-1", "10.1.0.0/16/1"}) {
    EXPECT_EQ(parsed<ipv4_network>(text), "refused");
  }
  const auto inside = ipv4_network::parse_around("10.1.2.3/16");
  ASSERT_TRUE(inside);
  EXPECT_EQ(str(*inside), "10.1.0.0/16");
}

TEST(IpNetwork, Contains) {
  constexpr auto n = ipv4_network::around({10, 1, 128, 7}, 17);
  static_assert(n.address() == ipv4_address(10, 1, 128, 0));
  static_assert(n.last() == ipv4_address(10, 1, 255, 255));
  static_assert(n.mask() == ipv4_address(255, 255, 128, 0));
  static_assert(n.contains(ipv4_address(10, 1, 200, 0)) && !n.contains(ipv4_address(10, 1, 127, 255)));
  constexpr auto all = ipv4_network::around({1, 2, 3, 4}, 0);
  static_assert(all.contains(n) && !n.contains(all) && n.overlaps(all) && all.overlaps(n));
  static_assert(all.last() == ipv4_address(255, 255, 255, 255) && all.mask() == ipv4_address(0, 0, 0, 0));
  static_assert(!n.overlaps(ipv4_network::around({10, 1, 0, 0}, 17)));
  constexpr auto one = ipv4_network::around({1, 2, 3, 4});
  static_assert(one.last() == one.address() && one.mask() == ipv4_address(255, 255, 255, 255));
  EXPECT_EQ(n.parent(), ipv4_network::around({10, 1, 0, 0}, 16));
  EXPECT_FALSE(all.parent().has_value());
}

TEST(IpNetwork, Masks) {
  for (unsigned p = 0; p <= 32; ++p) {
    const auto n = ipv4_network::around({10, 1, 2, 3}, p);
    const auto again = ipv4_network::with_mask({10, 1, 2, 3}, n.mask());
    ASSERT_TRUE(again);
    EXPECT_EQ(*again, n);
  }
  EXPECT_EQ(ipv4_network::with_mask({10, 0, 0, 0}, {255, 0, 255, 0}).error(), error::invalid_argument);
}

TEST(IpNetwork, Split) {
  std::vector<std::string> got;
  for (const auto &part : ipv4_network::around({10, 1, 0, 0}, 16).split(18)) {
    got.push_back(str(part));
  }
  EXPECT_EQ(got, (std::vector<std::string>{"10.1.0.0/18", "10.1.64.0/18", "10.1.128.0/18", "10.1.192.0/18"}));
  got.clear();
  for (const auto &part : ipv4_network::around({255, 255, 255, 254}, 31).split(32)) {
    got.push_back(str(part));
  }
  EXPECT_EQ(got, (std::vector<std::string>{"255.255.255.254/32", "255.255.255.255/32"}));
  got.clear();
  for (const auto &part : ipv4_network::around({1, 2, 3, 4}, 0).split(0)) {
    got.push_back(str(part));
  }
  EXPECT_EQ(got, (std::vector<std::string>{"0.0.0.0/0"}));
  for (const unsigned p : {15U, 33U}) {
    const auto none = ipv4_network::around({10, 1, 0, 0}, 16).split(p);
    EXPECT_TRUE(none.begin() == none.end());
  }
  EXPECT_EQ(ipv4_network::around({10, 255, 0, 0}, 16).next(), ipv4_network::around({11, 0, 0, 0}, 16));
}

TEST(IpNetwork, Kinds) {
  const auto v4 = [](string_view text) {
    const auto a = ipv4_address::parse(text);
    return a ? *a : ipv4_address::any();
  };
  const auto v6 = [](string_view text) {
    const auto a = ipv6_address::parse(text);
    return a ? *a : ipv6_address::any();
  };
  using namespace reloco::net;
  EXPECT_TRUE(is_loopback(v4("127.3.0.1")) && is_loopback(v6("::1")) && !is_loopback(v6("::2")));
  EXPECT_TRUE(is_private(v4("10.0.0.1")) && is_private(v4("172.31.0.1")) && is_private(v4("192.168.9.9")));
  EXPECT_FALSE(is_private(v4("172.32.0.1")) || is_private(v4("8.8.8.8")) || is_private(v6("2001:db8::1")));
  EXPECT_TRUE(is_private(v6("fd00::1")) && is_link_local(v6("fe80::1")) && is_link_local(v4("169.254.1.1")));
  EXPECT_FALSE(is_link_local(v6("fec0::1")));
  EXPECT_TRUE(is_multicast(v4("239.1.1.1")) && is_multicast(v6("ff02::1")) && !is_multicast(v4("240.0.0.1")));
}

} // namespace
