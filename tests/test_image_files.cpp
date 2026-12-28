// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// ihex.hpp, srecord.hpp and uf2.hpp.

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/ihex.hpp>
#include <reloco/srecord.hpp>
#include <reloco/uf2.hpp>

#include <cstdint>
#include <map>
#include <string>

namespace {

using reloco::error;
using reloco::ihex_reader;
using reloco::ihex_writer;
using reloco::span;
using reloco::srecord_address;
using reloco::srecord_reader;
using reloco::srecord_writer;
using reloco::string_view;

void add(std::string &text, string_view more) {
  for (const char c : more) {
    text += c;
  }
}

using memory = std::map<std::uint32_t, unsigned>;

/** Reads @p text in parts of @p part bytes. */
template <typename Reader> bool read(Reader &file, const std::string &text, memory &out, std::size_t part = 1000) {
  for (std::size_t at = 0; at < text.size(); at += part) {
    const std::string some = text.substr(at, part);
    span<const std::byte> left = string_view(some).as_bytes();
    while (!left.empty()) {
      const auto step = file.next(left);
      if (!step) {
        EXPECT_EQ(step.error(), error::bad_message);
        EXPECT_FALSE(file.next("\n")) << "goes on after an error";
        EXPECT_FALSE(file.is_done());
        return false;
      }
      left = left.subspan(step->consumed);
      if (step->piece.has_value()) {
        for (std::size_t i = 0; i < step->piece->data.size(); ++i) {
          out[step->piece->address + static_cast<std::uint32_t>(i)] = std::to_integer<unsigned>(step->piece->data[i]);
        }
      }
    }
  }
  return true;
}
template <typename Reader> bool is_file(const std::string &text) {
  Reader file;
  memory m;
  return read(file, text, m) && file.is_done();
}

const std::string hex_file = ":10010000214601360121470136007EFE09D2190140\n"
                             ":100110002146017E17C20001FF5F16002148011928\n"
                             ":00000001FF\n";

TEST(Ihex, Reads) {
  for (const std::size_t part : {1U, 2U, 7U, 1000U}) {
    ihex_reader file;
    memory m;
    ASSERT_TRUE(read(file, hex_file, m, part));
    EXPECT_TRUE(file.is_done());
    EXPECT_EQ(m.size(), 32U);
    EXPECT_EQ(m.at(0x100), 0x21U);
    EXPECT_EQ(m.at(0x11F), 0x19U);
    EXPECT_FALSE(file.start().has_value());
    EXPECT_EQ(file.line(), 4U);
  }
}
TEST(Ihex, HighAddresses) {
  ihex_reader file;
  memory m;
  ASSERT_TRUE(read(file, ":020000040800F2\r\n:0400000512345678E3\r\n:0100100011DE\r\n\r\n:00000001FF", m));
  EXPECT_TRUE(file.is_done());
  EXPECT_EQ(m.at(0x08000010), 0x11U);
  EXPECT_EQ(*file.start(), 0x12345678U);

  ihex_reader old; // with segments, of which the end is followed by the beginning
  m.clear();
  ASSERT_TRUE(read(old, ":020000021000EC\n:04FFFE00AABBCCDDF1\n:0400000312345678E5\n:00000001FF\n", m));
  EXPECT_TRUE(old.is_done());
  EXPECT_EQ(m.at(0x1FFFE), 0xAAU);
  EXPECT_EQ(m.at(0x1FFFF), 0xBBU);
  EXPECT_EQ(m.at(0x10000), 0xCCU);
  EXPECT_EQ(m.at(0x10001), 0xDDU);
  EXPECT_EQ(*old.start(), 0x12340U + 0x5678U);
}
TEST(Ihex, WhatIsNone) {
  EXPECT_TRUE(is_file<ihex_reader>(":00000001ff"));
  EXPECT_FALSE(is_file<ihex_reader>(""));
  EXPECT_FALSE(is_file<ihex_reader>(":0100000011EE\n"));                                 // no end
  EXPECT_FALSE(is_file<ihex_reader>(":00000001FE\n"));                                   // sum
  EXPECT_FALSE(is_file<ihex_reader>(":00000001F\n"));                                    // too short
  EXPECT_FALSE(is_file<ihex_reader>(":00000001FF00\n"));                                 // too long
  EXPECT_FALSE(is_file<ihex_reader>(":00000006FA\n:00000001FF\n"));                      // no such kind
  EXPECT_FALSE(is_file<ihex_reader>(":0100000400FB\n:00000001FF\n"));                    // size
  EXPECT_FALSE(is_file<ihex_reader>(":00000001FF\n:0100000011EE\n"));                    // after the end
  EXPECT_FALSE(is_file<ihex_reader>("S9030000FC\n"));                                    // something else
  EXPECT_FALSE(is_file<ihex_reader>(":02000004FFFFFC\n:02FFFF001122CD\n:00000001FF\n")); // beyond the last address
}
TEST(Ihex, Writes) {
  reloco::array<std::byte, 40> data{};
  for (std::size_t i = 0; i < data.size(); ++i) {
    data[i] = static_cast<std::byte>(i * 7);
  }
  for (const std::size_t per_line : {1U, 16U, 24U, 32U}) {
    ihex_writer out(per_line);
    std::string text;
    std::uint32_t address = 0x0800FFF0U + 3U;
    for (span<const std::byte> left = data.as_span(); !left.empty();) {
      const auto step = out.next(address, left);
      ASSERT_NE(step.consumed, 0U);
      add(text, step.text);
      address += static_cast<std::uint32_t>(step.consumed);
      left = left.subspan(step.consumed);
    }
    add(text, out.end(0x08000101U));
    ihex_reader file;
    memory m;
    ASSERT_TRUE(read(file, text, m)) << text;
    EXPECT_TRUE(file.is_done());
    EXPECT_EQ(*file.start(), 0x08000101U);
    ASSERT_EQ(m.size(), data.size());
    for (std::size_t i = 0; i < data.size(); ++i) {
      EXPECT_EQ(m.at(0x0800FFF3U + static_cast<std::uint32_t>(i)), std::to_integer<unsigned>(data[i]));
    }
  }
  ihex_writer out;
  EXPECT_TRUE(out.next(0, {}).text.empty());
  EXPECT_EQ(out.end(), ":00000001FF\n");
  const reloco::array<std::byte, 1> one{std::byte{0x11}};
  EXPECT_EQ(out.next(0, one.as_span()).text, ":0100000011EE\n");
}

const std::string motorola_file = "S00F000068656C6C6F202020202000003C\n"
                                  "S11F00007C0802A6900100049421FFF07C6C1B787C8C23783C6000003863000026\n"
                                  "S11F001C4BFFFFE5398000007D83637880010014382100107C0803A64E800020E9\n"
                                  "S111003848656C6C6F20776F726C642E0A0042\n"
                                  "S5030003F9\n"
                                  "S9030000FC\n";

TEST(Srecord, Reads) {
  for (const std::size_t part : {1U, 3U, 1000U}) {
    srecord_reader file;
    memory m;
    ASSERT_TRUE(read(file, motorola_file, m, part));
    EXPECT_TRUE(file.is_done());
    EXPECT_EQ(m.size(), 70U);
    EXPECT_EQ(m.at(0), 0x7CU);
    EXPECT_EQ(m.at(0x38), 0x48U);
    EXPECT_EQ(*file.start(), 0U);
  }
}
TEST(Srecord, WhatIsNone) {
  EXPECT_TRUE(is_file<srecord_reader>("s9030000fc"));
  EXPECT_FALSE(is_file<srecord_reader>(""));
  EXPECT_FALSE(is_file<srecord_reader>("S1040000AA51\n")); // no end
  EXPECT_FALSE(is_file<srecord_reader>("S9030000FD\n"));   // sum
  EXPECT_FALSE(is_file<srecord_reader>("S4030000FC\n"));   // no such kind
  EXPECT_FALSE(is_file<srecord_reader>("SX030000FC\n"));
  EXPECT_FALSE(is_file<srecord_reader>("S903000\nFC\n"));
  EXPECT_FALSE(is_file<srecord_reader>("S90100FE\n"));                             // no whole address
  EXPECT_FALSE(is_file<srecord_reader>("S1040000AA51\nS5030002FA\nS9030000FC\n")); // one is missing
  EXPECT_FALSE(is_file<srecord_reader>("S9030000FC\nS1040000AA51\n"));             // after the end
  EXPECT_FALSE(is_file<srecord_reader>("S307FFFFFFFF1122C9\nS70500000000FA\n"));   // beyond the last address
}
TEST(Srecord, Writes) {
  reloco::array<std::byte, 50> data{};
  for (std::size_t i = 0; i < data.size(); ++i) {
    data[i] = static_cast<std::byte>(255 - i);
  }
  for (const auto width : {srecord_address::bits16, srecord_address::bits24, srecord_address::bits32}) {
    srecord_writer out(width);
    std::string text;
    add(text, out.begin("a name that is much longer than what fits into it"));
    std::uint32_t address = 0x1005;
    for (span<const std::byte> left = data.as_span(); !left.empty();) {
      const auto step = out.next(address, left);
      ASSERT_TRUE(step);
      add(text, step->text);
      address += static_cast<std::uint32_t>(step->consumed);
      left = left.subspan(step->consumed);
    }
    add(text, out.end(0x1234));
    srecord_reader file;
    memory m;
    ASSERT_TRUE(read(file, text, m)) << text;
    EXPECT_TRUE(file.is_done());
    EXPECT_EQ(*file.start(), 0x1234U);
    ASSERT_EQ(m.size(), data.size());
    for (std::size_t i = 0; i < data.size(); ++i) {
      EXPECT_EQ(m.at(0x1005U + static_cast<std::uint32_t>(i)), std::to_integer<unsigned>(data[i]));
    }
  }
  srecord_writer low(srecord_address::bits16);
  const auto last = low.next(0xFFFF, data.as_span().first(1));
  ASSERT_TRUE(last);
  EXPECT_EQ(last->text, "S104FFFFFFFE\n");
  EXPECT_EQ(low.next(0x10000, data.as_span().first(1)).error(), error::out_of_range);
  EXPECT_EQ(low.end(), "S5030001FB\nS9030000FC\n");
}

TEST(Uf2, BlocksInAnyOrder) {
  using sector = reloco::array<std::byte, reloco::uf2_block_size>;
  constexpr std::uint32_t family = 0xE48BFF56;
  reloco::array<std::byte, 256> data{};
  data[5] = std::byte{77};
  const auto make = [&data](std::uint32_t number, std::uint32_t count, reloco::optional<std::uint32_t> f) {
    sector s{};
    reloco::uf2_block b;
    b.piece = {0x10000000U + number * 256U, data.as_span()};
    b.number = number;
    b.count = count;
    b.family = f;
    EXPECT_TRUE(reloco::write_uf2(b, s.as_span()));
    return s;
  };
  reloco::array<std::uint32_t, reloco::uf2_words_for(40)> seen{};
  reloco::uf2_receiver file(seen.as_span(), family);
  EXPECT_FALSE(file.is_whole());
  EXPECT_FALSE(file.take(sector{}.as_span()).has_value());
  EXPECT_FALSE(file.take(make(0, 34, 1U).as_span()).has_value()); // for another chip
  EXPECT_FALSE(file.take(make(0, 34, reloco::nullopt).as_span()).has_value());
  EXPECT_FALSE(file.take(make(0, 65, family).as_span()).has_value()); // too large
  EXPECT_EQ(file.count(), 0U);
  for (std::uint32_t i = 34; i != 0; --i) {
    const sector s = make(i - 1, 34, family);
    EXPECT_FALSE(file.is_whole());
    const auto b = file.take(s.as_span());
    ASSERT_TRUE(b.has_value());
    EXPECT_EQ(b->piece.address, 0x10000000U + (i - 1) * 256U);
    EXPECT_EQ(b->piece.data.size(), 256U);
    EXPECT_EQ(b->piece.data[5], std::byte{77});
    EXPECT_FALSE(file.take(s.as_span()).has_value()); // again
    EXPECT_FALSE(file.take(make(0, 35, family).as_span()).has_value());
  }
  EXPECT_TRUE(file.is_whole());
  EXPECT_EQ(file.taken(), 34U);
  file.reset();
  EXPECT_FALSE(file.is_whole());
  EXPECT_TRUE(file.take(make(0, 1, family).as_span()).has_value());
  EXPECT_TRUE(file.is_whole());
}
TEST(Uf2, WhatIsNone) {
  reloco::array<std::byte, reloco::uf2_block_size> s{};
  const reloco::array<std::byte, reloco::uf2_max_data + 1> data{};
  reloco::uf2_block b;
  b.piece = {0x2000, data.as_span()};
  b.count = 1;
  EXPECT_EQ(reloco::write_uf2(b, s.as_span()).error(), error::invalid_argument);
  b.piece.data = data.as_span().first(reloco::uf2_max_data);
  EXPECT_EQ(reloco::write_uf2(b, s.as_span().first(511)).error(), error::capacity_exceeded);
  ASSERT_TRUE(reloco::write_uf2(b, s.as_span()));
  EXPECT_TRUE(reloco::read_uf2(s.as_span()));
  EXPECT_FALSE(reloco::read_uf2(s.as_span()).value().family.has_value());
  EXPECT_EQ(reloco::read_uf2(s.as_span().first(511)).error(), error::bad_message);
  for (const std::size_t at : {0U, 5U, 18U, 20U, 510U}) { // magic numbers, size, number
    auto damaged = s;
    damaged[at] = static_cast<std::byte>(std::to_integer<unsigned>(damaged[at]) ^ 1U);
    EXPECT_EQ(reloco::read_uf2(damaged.as_span()).error(), error::bad_message) << at;
  }
  b.number = 1;
  EXPECT_EQ(reloco::write_uf2(b, s.as_span()).error(), error::invalid_argument);
  b.number = 0;
  b.is_for_flash = false;
  ASSERT_TRUE(reloco::write_uf2(b, s.as_span()));
  EXPECT_FALSE(reloco::read_uf2(s.as_span()).value().is_for_flash);
}

} // namespace
