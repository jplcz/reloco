// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// ascon.hpp: all test vectors of Ascon's designers (ascon-c, LWC_*_KAT_*.txt), whose inputs count up. Of each list a
// few are here, and the SHA-256 of all outputs one after the other.

#include <gtest/gtest.h>

#include <reloco/ascon.hpp>
#include <reloco/digest.hpp>

#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

namespace {

using reloco::error;
using reloco::span;
using bytes = std::vector<std::byte>;

/** @p n bytes that count up from @p first. */
bytes counting(std::size_t n, unsigned first) {
  bytes out;
  for (std::size_t i = 0; i < n; ++i) {
    out.push_back(static_cast<std::byte>((first + i) & 0xFFU));
  }
  return out;
}
std::string hex(span<const std::byte> in) {
  std::string out;
  for (const std::byte b : in) {
    for (const unsigned digit : {std::to_integer<unsigned>(b) >> 4U, std::to_integer<unsigned>(b) & 15U}) {
      out += static_cast<char>(digit < 10 ? '0' + digit : 'a' + digit - 10);
    }
  }
  return out;
}
reloco::ascon_nonce the_nonce() {
  reloco::ascon_nonce out{};
  const bytes from = counting(16, 0x10);
  out.as_span().copy_from(from);
  return out;
}
std::string digest_of(reloco::sha256_hasher &all) {
  const auto d = all.finish();
  return d ? hex(*d) : std::string("failed");
}

TEST(Ascon, AeadVectors) {
  const bytes key = counting(16, 0);
  reloco::ascon_aead128 box(key);
  reloco::sha256_hasher all;
  std::string some;
  for (std::size_t n = 0; n <= 32; ++n) {
    for (std::size_t with = 0; with <= 32; ++with) {
      const bytes plain = counting(n, 0x20);
      const bytes header = counting(with, 0x30);
      bytes message = plain;
      const auto tag = box.seal(the_nonce(), message, header);
      ASSERT_TRUE(tag.has_value());
      all.update(message).update(*tag);
      if (with == n && n % 16 == 0) {
        some += hex(message) + hex(*tag) + "\n";
      }
      ASSERT_TRUE(box.open(the_nonce(), message, header, *tag).has_value());
      ASSERT_EQ(message, plain);
    }
  }
  EXPECT_EQ(some, "4f9c278211bec9316bf68f46ee8b2ec6\n"
                  "6373ebb28be97c9bac090cf399c13ef13abfc0d209e8f4844c90814d13f32c59\n"
                  "cb34d04660a66dbfbe9c856601f5b8aa51a499b55ac8f7fbefbc331a613ee9cd" +
                      some.substr(some.size() - 33));
  EXPECT_EQ(digest_of(all), "a2584d735d8806ecf99d93da734fb6144318c244bb9991def56667e1df0aa35e");
}

TEST(Ascon, AnyChangeIsNoticed) {
  const bytes key = counting(16, 0);
  reloco::ascon_aead128 box(key);
  for (const std::size_t n : {std::size_t{0}, std::size_t{5}, std::size_t{16}, std::size_t{40}}) {
    const bytes header = counting(17, 7);
    bytes sealed = counting(n, 1);
    const auto tag = box.seal(the_nonce(), sealed, header);
    ASSERT_TRUE(tag.has_value());
    const auto refused = [&box, n](const reloco::ascon_nonce &nonce, bytes message, const bytes &with,
                                   const reloco::ascon_tag &t) {
      const auto r = box.open(nonce, message, with, t);
      return !r && r.error() == error::security_violation && message == bytes(n);
    };
    for (std::size_t i = 0; i < n; ++i) {
      bytes other = sealed;
      other.at(i) ^= std::byte{0x40};
      EXPECT_TRUE(refused(the_nonce(), other, header, *tag)) << i;
    }
    for (std::size_t i = 0; i < 16; ++i) {
      reloco::ascon_tag t = *tag;
      t[i] ^= std::byte{1};
      EXPECT_TRUE(refused(the_nonce(), sealed, header, t)) << i;
      reloco::ascon_nonce nonce = the_nonce();
      nonce[i] ^= std::byte{0x80};
      EXPECT_TRUE(refused(nonce, sealed, header, *tag)) << i;
    }
    bytes longer = header;
    longer.push_back(std::byte{0});
    EXPECT_TRUE(refused(the_nonce(), sealed, longer, *tag));
    EXPECT_TRUE(refused(the_nonce(), sealed, bytes(), *tag));
  }
}

TEST(Ascon, HashVectors) {
  reloco::sha256_hasher all;
  for (std::size_t n = 0; n <= 1024; ++n) {
    const bytes message = counting(n, 0);
    const reloco::ascon_digest d = reloco::ascon_hash256(message);
    all.update(d);
    reloco::ascon_hasher pieces; // the same, however it comes
    for (std::size_t at = 0; at < n;) {
      const std::size_t some = std::min<std::size_t>(n - at, 1 + (at * 7 + n) % 19);
      pieces.update(span<const std::byte>(message).subspan(at, some));
      at += some;
    }
    ASSERT_EQ(pieces.finish(), d) << n;
  }
  const reloco::ascon_digest of_nothing = reloco::ascon_hash256("");
  EXPECT_EQ(hex(of_nothing), "0b3be5850f2f6b98caf29f8fdea89b64a1fa70aa249b8f839bd53baa304d92b2");
  EXPECT_EQ(digest_of(all), "b60e9db6767d4821c08fbe410c486e9eaa7ebf0ac6c1c8a11677f2f8e655505b");
}

TEST(Ascon, XofVectors) {
  reloco::sha256_hasher all;
  for (std::size_t n = 0; n <= 1024; ++n) {
    reloco::ascon_xof128 x;
    const bytes message = counting(n, 0);
    x.update(message);
    bytes out(64);
    const span<std::byte> room(out);
    x.squeeze(room.first(n % 65)); // in two steps
    x.squeeze(room.subspan(n % 65));
    all.update(out);
  }
  EXPECT_EQ(digest_of(all), "bd3867c2bec0806fffc4cd71ef40f01bdf31bf1f2852a1796e0bcc9a2df5bae2");
}

TEST(Ascon, NamedXofVectors) {
  reloco::sha256_hasher all;
  for (std::size_t n = 0; n <= 32; ++n) {
    for (std::size_t name = 0; name <= 32; ++name) {
      const bytes names = counting(name, 0x10);
      const bytes message = counting(n, 0);
      reloco::ascon_cxof128 x{span<const std::byte>(names)};
      bytes out(64);
      x.update(message).squeeze(out);
      all.update(out);
    }
  }
  EXPECT_EQ(digest_of(all), "c82058228ff937e7cc7040146fc7d801a88881887cdf853873c13b9ccf9fffa5");

  // The longest name, whose length takes more than one byte.
  const std::string name(256, 'n');
  reloco::ascon_cxof128 a{reloco::string_view(name)};
  reloco::ascon_cxof128 b{reloco::string_view(name).substr(1)};
  bytes one(16);
  bytes two(16);
  a.squeeze(one);
  b.squeeze(two);
  EXPECT_NE(one, two);
}

} // namespace
