// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>

#include <reloco/crc.hpp>
#include <reloco/qr_code.hpp>

#include <cstdint>
#include <string>

namespace {

using reloco::error;
using reloco::qr_code;
using reloco::qr_protection;
using reloco::string_view;

template <unsigned Max> std::string drawn(const qr_code<Max> &code) {
  std::string out;
  for (unsigned y = 0; y < code.size(); ++y) {
    for (unsigned x = 0; x < code.size(); ++x) {
      out += code.is_dark(x, y) ? '#' : '.';
    }
    out += '\n';
  }
  return out;
}
string_view view(const std::string &s RELOCO_LIFETIMEBOUND) { return {s.data(), s.size()}; }
template <unsigned Max> std::uint32_t sum(const qr_code<Max> &code) {
  const std::string d = drawn(code);
  reloco::crc32 c;
  c.update(reloco::span<const char>(d).as_bytes());
  return c.value();
}

// All of these were read back by ZXing.
TEST(QrCode, Smallest) {
  qr_code<1> code;
  ASSERT_TRUE(code.encode("HELLO WORLD", {qr_protection::quartile}));
  EXPECT_EQ(code.version(), 1U);
  EXPECT_EQ(code.protection(), qr_protection::quartile);
  EXPECT_EQ(drawn(code), R"(#######....#..#######
#.....#.##..#.#.....#
#.###.#..#.##.#.###.#
#.###.#.#####.#.###.#
#.###.#.##.#..#.###.#
#.....#..#..#.#.....#
#######.#.#.#.#######
........##.##........
.#.####.##..###.##.#.
#.####.#....####.###.
..#.#.##...#..##.....
#.##.#...#.##...##...
##.########.###.#####
........#...#..#.#...
#######..##..##..####
#.....#.#.#..#..#.###
#.###.#.##.#..#...###
#.###.#.#.###...#.#..
#.###.#..#....#....##
#.....#.###..###..##.
#######..#.#.......#.
)");
  EXPECT_FALSE(code.is_dark(21, 0));
  EXPECT_FALSE(code.is_dark(0, 21));
}

TEST(QrCode, Large) {
  qr_code<40> code;
  std::string text;
  while (text.size() < 1200) {
    text += "Za\xC5\xBC\xC3\xB3\xC5\x82\xC4\x87 g\xC4\x99\xC5\x9Bl\xC4\x85 ja\xC5\xBA\xC5\x84. ";
  }
  ASSERT_TRUE(code.encode(view(text)));
  EXPECT_EQ(code.version(), 29U);
  EXPECT_EQ(sum(code), 3337293853U);
  ASSERT_TRUE(code.encode("8675309", {qr_protection::low, 7}));
  EXPECT_EQ(code.version(), 7U);
  EXPECT_EQ(code.protection(), qr_protection::high); // as there is room
  EXPECT_EQ(sum(code), 2817053275U);
}

TEST(QrCode, Capacity) {
  // ISO/IEC 18004, table 7.
  struct row {
    unsigned version;
    qr_protection protection;
    std::size_t digits, capitals, bytes;
  };
  qr_code<40> code;
  for (const row &r : {row{1, qr_protection::low, 41, 25, 17}, row{1, qr_protection::high, 17, 10, 7},
                       row{9, qr_protection::medium, 432, 262, 180}, row{10, qr_protection::medium, 513, 311, 213},
                       row{26, qr_protection::quartile, 1804, 1094, 751}, row{27, qr_protection::low, 3517, 2132, 1465},
                       row{40, qr_protection::high, 3057, 1852, 1273}, row{40, qr_protection::low, 7089, 4296, 2953}}) {
    for (const auto &[size, c] : {std::pair(r.digits, '7'), std::pair(r.capitals, 'Q'), std::pair(r.bytes, 'q')}) {
      ASSERT_TRUE(code.encode(view(std::string(size, c)), {r.protection}));
      EXPECT_EQ(code.version(), r.version);
      const auto more = code.encode(view(std::string(size + 1, c)), {r.protection});
      EXPECT_EQ(more.has_value(), r.version != 40);
      EXPECT_EQ(code.version(), more ? r.version + 1 : 0);
    }
  }
}

TEST(QrCode, TooLong) {
  qr_code<2> code;
  ASSERT_TRUE(code.encode(""));
  EXPECT_EQ(code.size(), 21U);
  EXPECT_EQ(code.encode(view(std::string(33, 'x')), {qr_protection::low}).error(), error::capacity_exceeded);
  EXPECT_EQ(code.size(), 0U);
  EXPECT_FALSE(code.is_dark(0, 0));
  EXPECT_FALSE(code.encode("x", {qr_protection::low, 3}));
}

} // namespace
