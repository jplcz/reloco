// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "test_cell.hpp"

#include <gtest/gtest.h>

#include <reloco/zstd.hpp>

#include <string>
#include <vector>

namespace zstd_tests {

using reloco::error;
using reloco::span;
using reloco::string_view;
using bytes = std::vector<std::byte>;

// Made with libzstd 1.5 from words(600), at level 3 with a checksum, and words(3000), at level 19 with a window of 1
// KiB and without a size.
constexpr string_view small =
    "28b52ffd6458014d0700e2c61518a0a73960f4df69b0ae3389dda9aae65b6f933b79d1ffac0155b9ce51fd30b39d7f94"
    "6717e52f282e9e0411063c0c8a8b334a94c600ae3f3376a0b4703219288bc72accc5647c3591840449a85ce7a8fabee9"
    "0a1792023d20200282949375d204b4ba207201669f230fe10288559f8caa01186312c53595872c06fc1f406401380b3d"
    "0b18b061fe00ad401c811af7ea4b4033405aa01d814a808cc15863e49549548079809c01cd5049807fe0ed0084093c1c"
    "f0845ce20bb76cf23b38a5aa3e9ddba625c934e23b034004fd623511ce670809d803083d501d001ae15fc6b128f802bb"
    "a284016952acc6";
constexpr string_view blocks =
    "28b52ffd0400bc0800b2c71611907d402cb268b3d6ff44ba4f3033762207e69013d0170f3f888b13fef870ef0f61b8bb"
    "fdc3bfff086fa624c3945924dc0c6fb3cd52c0e81fa1b813d150cd98da64ee3673d7046f16d3dfce73c997ebbcea59ed"
    "efeff895dd17035fa8e1921553ad610c208428c5901d114010c2228d2403a598034b5c76088ac77b3f2253e4f4ac6052"
    "32e3cdd0c178c4d63ae912966a334a699febe68692d5836060dc16707b5c564c69876622bb106c6d1ff8ddedd1b99104"
    "af345180fea1987a338c756e154ba83a7159029ea426d69bdf47c0a935df3c6931fed40ec54bb58796cc0105f53e0572"
    "3421362551af25c7ae374cd1de6115a5bedf7f82b5366345ca7e0cd389ce8a8c6324210c61656de8d1177464552f570d"
    "bc0600b3030973c9971d85820629221804c687e0ff47f41f63da0c043d08fe5fca2844f83900789b2e0258f821104300"
    "114e09c42952e872ee2d923422534b25c8783263f179f006b5206410bad86045f2ad28bc18c588a841fae59e55e5200f"
    "f14e1ddbee787d35e9cdd40af02d393afe775dc0dde8b14bb2e5a9264c8ed4cefcbd2ac8f8053ea63dc1287cb813ef79"
    "dbb04d2eada0e9f2bcde6feebf5c8f0e367fbe522ea748e86632cc54b2617050038ac5fb89449e66553d12454daddc50"
    "54819dfd36dcbeaeb5107052d61a8bbac672b69475d8cec0e5871d0600b303092f9703fc5fa0504c2024b80b449be205"
    "7ae3dedfe6404fca21211c044ef017c007f1ce014db870b73a1124084c8029020a0e49ee1ded2e466a73cfc04c646de8"
    "7915f34bd27d4357325f520a5f5e882d4bd23ad79382d7f4b6ce3ce1585a4e195bb94fc72cca93b03faaa5d1f6cab885"
    "e808520b97cf701c4b00d09bf949cfdd11fc24c984718b958b02ec1900daee1a946e657e7a081c2d46f77d37ea134a73"
    "50957ce31da33f403bf1d1c4b89762d79d747afcb9febaad422237481d249b025e42fa53";

// A dictionary that `zstd --train` could have made, with 512 bytes and the number 77, and three messages with it and
// with two other messages in its place. Made with libzstd 1.5, at level 19.
constexpr string_view trained =
    "37a430ec4d0000001610e80ad3010000005122001ab794524a29c38be0849013040000000022284d0000000400001384"
    "058203008081050b01110000000083100200000183bb1a770d000000000000000000a48814a0c0b8b111000000000000"
    "0000000000000100000004000000080000006365223a2270756d70222c2222626f696c6572222c2274696d65223a3137"
    "30303837333533342c227374617465223a226f6b222c2274656d7065726174757265223a3434387d7b22646576696365"
    "223a2267617465776179222c2274696d65223a313730303039343337312c227374613333352c227374617465223a226f"
    "6b222c2274656d7065726174757265223a3536357d7b22646576696365223a226d65746572222c2274696d65223a3137"
    "30303739373734382c227374617465223a226f6b222c2274656d7065726174757265223a31376365223a2270756d7022"
    "2c2274696d65223a313730303239313730362c227374617465223a226f6b222c2274656d7065726174757265223a3830"
    "327d7b22646576696365223a226d65746572222c2274696d65223a313730303536313131392c22737461617475726522"
    "3a3732387d7b22646576696365223a2276616c7665222c2274696d65223a313730303939353038332c22737461746522"
    "3a226f6b222c2274656d7065726174757265223a3333357d7b22646576696365";
constexpr string_view with_trained =
    "28b52ffd214dcb7d0100d07b3236393431353435333838323831363130383234313636377d08fc40d1421c4d133e1108"
    "14fa0f414bd06f1507";
constexpr string_view with_raw =
    "28b52ffd20cbed010064027b676174657761793639343135353570756d703533383832383136317d3830383234363637"
    "7d0800706b882512c014f720e0c0c06885492be07005";

/** A message of a device, as in the dictionary. */
std::string message(std::uint32_t n) {
  const std::vector<std::string> names{"boiler", "pump", "valve", "gateway", "meter"};
  const std::uint32_t x = n * 1103515245U + 12345U;
  return "{\"device\":\"" + names.at((x >> 16U) % 5U) + "\",\"time\":" + std::to_string(1700000000U + (x >> 12U)) +
         ((x >> 20U) % 3U == 0 ? ",\"state\":\"no answer\"" : ",\"state\":\"ok\"") +
         ",\"temperature\":" + std::to_string((x >> 8U) % 900U) + "}";
}
/** The same text as the program that made the frames had. */
std::string words(std::size_t size) {
  const std::vector<std::string> all{"reactor ", "window ", "the ",      "block ",  "of ",
                                     "table ",   "a ",      "sequence ", "literal "};
  std::string s;
  std::uint32_t x = 1;
  while (s.size() < size) {
    x = x * 1103515245U + 12345U;
    s += all.at((x >> 16U) % 9U);
    if ((x >> 20U) % 7U == 0) {
      s += std::to_string(x >> 24U);
    }
  }
  s.resize(size);
  return s;
}
unsigned digit(char c) { return static_cast<unsigned>(c <= '9' ? c - '0' : c - 'a' + 10); }
bytes from_hex(string_view s) {
  bytes out;
  for (std::size_t i = 0; i + 1 < s.size(); i += 2) {
    out.push_back(static_cast<std::byte>(digit(s[i]) << 4U | digit(s[i + 1])));
  }
  return out;
}
span<const std::byte> view(const bytes &v RELOCO_LIFETIMEBOUND) { return {v.data(), v.size()}; }
span<std::byte> room(bytes &v RELOCO_LIFETIMEBOUND) { return {v.data(), v.size()}; }
void append(std::string &to, span<const std::byte> from) {
  for (const std::byte b : from) {
    to += static_cast<char>(b);
  }
}

class Zstd : public ::testing::Test {
protected:
  std::string whole(const bytes &in, std::size_t size, error &why, const bytes &dictionary = {}) const {
    bytes out(size);
    const auto r = decoder->decompress(view(in), room(out), view(dictionary));
    why = r ? error{} : r.error();
    std::string got;
    if (r) {
      append(got, view(out).first(r->produced));
    }
    return got;
  }
  error refused(const bytes &in, std::size_t size = 4000, const bytes &dictionary = {}) const {
    error e{};
    (void)whole(in, size, e, dictionary);
    return e;
  }
  const test_cell<reloco::zstd_decoder> decoder{};
};

TEST_F(Zstd, WholeFrames) {
  error e{};
  EXPECT_EQ(whole(from_hex(small), 600, e), words(600));
  EXPECT_EQ(e, error{});
  EXPECT_EQ(whole(from_hex(blocks), 3000, e), words(3000));
  EXPECT_EQ(e, error{});
  // An empty one; a raw block, then 5 times the same byte; and one that is to be skipped before that.
  EXPECT_EQ(whole(from_hex("28b52ffd2000010000"), 0, e), "");
  EXPECT_EQ(e, error{});
  EXPECT_EQ(whole(from_hex("28b52ffd2008180000616263"
                           "2b000078"),
                  8, e),
            "abcxxxxx");
  EXPECT_EQ(whole(from_hex("502a4d1802000000ffff"
                           "28b52ffd2008180000616263"
                           "2b000078"),
                  8, e),
            "abcxxxxx");
}

TEST_F(Zstd, Heads) {
  const auto a = reloco::zstd_read_header(view(from_hex(small)));
  ASSERT_TRUE(a && a->has_value());
  EXPECT_EQ((*a)->content_size.value_or(0), 600U);
  EXPECT_TRUE((*a)->checksum);
  const auto b = reloco::zstd_read_header(view(from_hex(blocks)));
  ASSERT_TRUE(b && b->has_value());
  EXPECT_FALSE((*b)->content_size.has_value());
  EXPECT_EQ((*b)->window, 1024U);
  EXPECT_EQ(reloco::zstd_window_size(**b), 2048U);
  const auto part = reloco::zstd_read_header(view(from_hex("28b52ffd")));
  EXPECT_TRUE(part && !part->has_value());
  EXPECT_EQ(reloco::zstd_read_header(view(from_hex("28b52ffe20"))).error(), error::bad_message);
}

TEST_F(Zstd, InSteps) {
  for (const std::size_t window : {2048U, 2500U, 3000U}) {
    for (const std::size_t piece : {1U, 100U, 5000U}) {
      const bytes in = from_hex(blocks);
      bytes memory(window);
      decoder->begin();
      std::string got;
      std::size_t at = 0;
      std::size_t have = 0;
      bool done = false;
      while (!done) {
        const auto s = decoder->next(view(in).subspan(at, have - at), room(memory));
        ASSERT_TRUE(s);
        if (s->consumed == 0) {
          ASSERT_LT(have, in.size());
          have = std::min(in.size(), have + piece);
        }
        append(got, s->output);
        at += s->consumed;
        done = s->done;
      }
      EXPECT_EQ(at, in.size());
      EXPECT_EQ(got, words(3000)) << window << " " << piece;
    }
  }
}

TEST_F(Zstd, Refuses) {
  const bytes good = from_hex(small);
  EXPECT_EQ(refused(good, 599), error::capacity_exceeded);
  EXPECT_EQ(refused(from_hex(blocks), 2999), error::capacity_exceeded);
  for (std::size_t n = 0; n < good.size(); ++n) {
    bytes part = good;
    part.resize(n);
    EXPECT_EQ(refused(part), error::bad_message) << n;
  }
  bytes sum = good;
  sum.at(sum.size() - 1) ^= std::byte{1};
  EXPECT_EQ(refused(sum), error::bad_message);
  EXPECT_EQ(refused(from_hex("28b52ffd2103010000")), error::unsupported_operation); // a dictionary
  EXPECT_EQ(refused(from_hex("28b52ffd2001010000")), error::bad_message);           // one byte was promised
  EXPECT_EQ(refused(from_hex("28b52ffd2000070000")), error::bad_message);           // no such kind of block
  // Whatever is changed, nothing outside of the output is touched (the sanitizers watch).
  for (std::size_t i = 0; i < good.size(); ++i) {
    for (const unsigned x : {1U, 0x80U, 0xFFU}) {
      bytes bad = good;
      bad.at(i) ^= static_cast<std::byte>(x);
      (void)refused(bad, 700);
    }
  }
}

TEST_F(Zstd, Dictionaries) {
  const std::string three = message(1) + message(2) + message(3);
  const bytes with = from_hex(trained);
  const std::string text = message(5) + message(6);
  bytes raw;
  for (const char c : text) {
    raw.push_back(static_cast<std::byte>(c));
  }
  error e{};
  EXPECT_EQ(whole(from_hex(with_trained), 203, e, with), three);
  EXPECT_EQ(e, error{});
  EXPECT_EQ(whole(from_hex(with_raw), 203, e, raw), three);
  EXPECT_EQ(e, error{});
  EXPECT_EQ(whole(from_hex(small), 600, e, with), words(600)); // needs none
  EXPECT_EQ(e, error{});

  EXPECT_EQ(reloco::zstd_dictionary_id(view(with)).value_or(0), 77U);
  EXPECT_FALSE(reloco::zstd_dictionary_id(view(raw)).has_value());
  const auto head = reloco::zstd_read_header(view(from_hex(with_trained)));
  ASSERT_TRUE(head && head->has_value());
  EXPECT_EQ((*head)->dictionary, 77U);

  // None, another kind, or another number.
  EXPECT_EQ(refused(from_hex(with_trained)), error::unsupported_operation);
  EXPECT_EQ(refused(from_hex(with_trained), 203, raw), error::unsupported_operation);
  bytes other = with;
  other.at(4) ^= std::byte{1};
  EXPECT_EQ(refused(from_hex(with_trained), 203, other), error::unsupported_operation);
  EXPECT_EQ(refused(from_hex(with_raw)), error::bad_message); // it does not say that it needs one
  EXPECT_EQ(refused(from_hex(with_trained), 202, with), error::capacity_exceeded);
  // One that ends too early, and any change: never outside of the memory.
  for (std::size_t n = 8; n < 170; ++n) {
    bytes part = with;
    part.resize(n);
    EXPECT_NE(refused(from_hex(with_trained), 203, part), error{}) << n;
  }
  for (std::size_t i = 8; i < with.size(); ++i) {
    bytes bad = with;
    bad.at(i) ^= std::byte{0xFF};
    (void)refused(from_hex(with_trained), 203, bad);
  }
}

TEST_F(Zstd, DictionaryInSteps) {
  const std::string three = message(1) + message(2) + message(3);
  const bytes with = from_hex(trained);
  const bytes in = from_hex(with_trained);
  bytes memory(203);
  decoder->begin();
  std::string got;
  std::size_t at = 0;
  for (bool done = false; !done;) {
    // The head needs it as well as the blocks.
    const auto s = decoder->next(view(in).subspan(at), room(memory), view(with));
    ASSERT_TRUE(s && s->consumed != 0);
    if (got.empty() && s->output.empty()) {
      bytes other(203);
      EXPECT_EQ(decoder->next(view(in).subspan(s->consumed), room(other)).error(), error::invalid_argument);
    }
    append(got, s->output);
    at += s->consumed;
    done = s->done;
  }
  EXPECT_EQ(got, three);
}

} // namespace zstd_tests
