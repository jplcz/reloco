// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// net/address.hpp, compared with the system's inet_pton and inet_ntop where there are any.

#include <gtest/gtest.h>

#include <reloco/lifetime.hpp>
#include <reloco/net/address.hpp>
#include <reloco/net/socket.hpp>

#include <cstdint>
#include <random>
#include <string>
#include <vector>

#if RELOCO_HAS_POSIX_OS
#include <arpa/inet.h>
#endif

namespace {

using reloco::string_view;
using reloco::net::ipv4_address;
using reloco::net::ipv6_address;
using reloco::net::socket_address;

string_view view(const std::string &s RELOCO_LIFETIMEBOUND) { return string_view(s.data(), s.size()); }

template <typename Address> std::string round_trip(const std::string &text) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    const auto a = Address::parse(view(text));
    if (!a) {
      return "error";
    }
    const auto out = a->try_to_string();
    return out ? std::string(out->view().begin(), out->view().end()) : "no memory";
  }
}

TEST(NetAddressTest, Ipv4) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    EXPECT_EQ(round_trip<ipv4_address>("192.0.2.1"), "192.0.2.1");
    EXPECT_EQ(round_trip<ipv4_address>("0.10.100.255"), "0.10.100.255");
    for (const char *bad : {"", "1", "1.2.3", "1.2.3.", "1.2.3.4.", "1.2.3.4.5", "1.2.3.256", "01.2.3.4", "1..3.4",
                            " 1.2.3.4", "1.2.3.4 ", "1.2.3.-4", "a.b.c.d", "1.2.3.99999999999999999999"}) {
      EXPECT_EQ(round_trip<ipv4_address>(bad), "error") << bad;
    }
  }
}

TEST(NetAddressTest, Ipv6) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    const std::vector<std::pair<const char *, const char *>> good = {
        {"::", "::"},
        {"::1", "::1"},
        {"1::", "1::"},
        {"2001:DB8:0:0:0:0:0:1", "2001:db8::1"},
        {"1:0:0:2:0:0:0:3", "1:0:0:2::3"},
        {"1:0:0:2:3:0:0:4", "1::2:3:0:0:4"},
        {"1:0:2:3:4:5:6:7", "1:0:2:3:4:5:6:7"},
        {"1:2:3:4:5:6:7::", "1:2:3:4:5:6:7:0"},
        {"::ffff:192.0.2.1", "::ffff:192.0.2.1"},
        {"64:ff9b::192.0.2.33", "64:ff9b::c000:221"},
        {"ffff:ffff:ffff:ffff:ffff:ffff:ffff:ffff", "ffff:ffff:ffff:ffff:ffff:ffff:ffff:ffff"}};
    for (const auto &[in, out] : good) {
      EXPECT_EQ(round_trip<ipv6_address>(in), out);
    }
    for (const char *bad : {"",
                            ":",
                            ":::",
                            "1",
                            "1:2",
                            "1:2:3:4:5:6:7",
                            "1:2:3:4:5:6:7:8:9",
                            "1::2::3",
                            "12345::",
                            "g::",
                            "1:2:3:4:5:6:7:8::",
                            "::1:2:3:4:5:6:7:8",
                            ":1::2",
                            "1::2:",
                            "1.2.3.4",
                            "::1.2.3",
                            "::1.2.3.4:5",
                            "1:2:3:4:5:6:7:1.2.3.4",
                            "::1%eth0",
                            "[::1]"}) {
      EXPECT_EQ(round_trip<ipv6_address>(bad), "error") << bad;
    }
  }
}

TEST(NetAddressTest, SocketAddresses) {
  const auto a = socket_address::parse("[2001:db8::1]:443");
  ASSERT_TRUE(a);
  EXPECT_TRUE(a->is_ipv6());
  EXPECT_EQ(a->port(), 443);
  const auto b = socket_address::parse("127.0.0.1:80");
  ASSERT_TRUE(b);
  EXPECT_EQ(*b, socket_address(ipv4_address::loopback(), 80));
  for (const char *bad : {"", "127.0.0.1", "127.0.0.1:", "127.0.0.1:65536", "::1:80", "[::1]", "[::1:80", "[]:80"}) {
    EXPECT_FALSE(socket_address::parse(bad)) << bad;
  }
}

#if RELOCO_HAS_POSIX_OS
/** Whether a number has zeros before it. The inet_pton of macOS and OpenBSD takes those, macOS even beyond four digits
 * of a group; ours does not, because some programs read them as octal. */
[[maybe_unused]] bool has_leading_zero(const std::string &text) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    const auto digit = [&text](std::size_t i) {
      return i < text.size() && std::string("0123456789abcdefABCDEF").find(text[i]) != std::string::npos;
    };
    for (std::size_t i = 0; i < text.size(); ++i) {
      if (text[i] == '0' && digit(i + 1) && (i == 0 || !digit(i - 1))) {
        return true;
      }
    }
    return false;
  }
}

template <typename Address, std::size_t Size> void compare(int family, const std::string &text) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    std::uint8_t octets[Size] = {};
    const bool valid = ::inet_pton(family, text.c_str(), octets) == 1;
    const auto mine = Address::parse(view(text));
#if defined(__OpenBSD__) || defined(__APPLE__)
  if (valid && !mine && has_leading_zero(text)) {
    return;
  }
#endif
  ASSERT_EQ(mine.has_value(), valid) << text;
  if (valid) {
    ASSERT_TRUE(std::equal(mine->octets().begin(), mine->octets().end(), octets)) << text;
  }
  }
}

TEST(NetAddressTest, ParsesAsTheSystemDoes) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    std::mt19937 random(1);
    const std::string six = "0123456789abcF::::..";
    const std::string four = "0123456789....";
    const std::vector<std::string> pieces = {"::", ":",  "1",     "ffff", "0",   "1.2.3.4",
                                             ".",  "00", "12345", "255",  "a:b", "1:2:3"};
    for (int i = 0; i < 200000; ++i) {
      std::string a;
      std::string b;
      for (auto n = random() % 12; n != 0; --n) {
        a += six[random() % six.size()];
        b += four[random() % four.size()];
      }
      std::string c;
      for (auto n = random() % 9; n != 0; --n) {
        c += pieces[random() % pieces.size()];
        c += random() % 3 == 0 ? "" : ":";
      }
      compare<ipv6_address, 16>(AF_INET6, a);
      compare<ipv6_address, 16>(AF_INET6, c);
      compare<ipv4_address, 4>(AF_INET, b);
    }
  }
}

#if defined(__linux__) // others differ in how they write addresses that hold an IPv4 one
TEST(NetAddressTest, FormatsAsTheSystemDoes) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    std::mt19937 random(2);
    for (int i = 0; i < 100000; ++i) {
      reloco::array<std::uint8_t, 16> octets{};
      for (std::size_t g = 0; g < 8; ++g) {
        const auto kind = random() % 4;
        const auto value = kind < 2 ? 0 : kind == 2 ? 0xFFFF : random() >> (random() % 16);
        octets[2 * g] = static_cast<std::uint8_t>(value >> 8U);
        octets[2 * g + 1] = static_cast<std::uint8_t>(value);
      }
      char text[INET6_ADDRSTRLEN] = {};
      ASSERT_NE(::inet_ntop(AF_INET6, octets.data(), text, sizeof(text)), nullptr);
      const auto mine = ipv6_address(octets).try_to_string();
      ASSERT_TRUE(mine);
      ASSERT_EQ(mine->view(), string_view(text));
    }
  }
}
#endif
#endif

} // namespace
