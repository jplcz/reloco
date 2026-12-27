// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// cobs.hpp: the coding, and frames with a CRC.

#include <gtest/gtest.h>

#include <reloco/cobs.hpp>
#include <reloco/lifetime.hpp>

#include <algorithm>
#include <random>
#include <vector>

namespace {

using reloco::error;
using reloco::span;
using bytes = std::vector<std::byte>;

span<const std::byte> view(const bytes &v RELOCO_LIFETIMEBOUND) { return {v.data(), v.size()}; }
span<std::byte> room(bytes &v RELOCO_LIFETIMEBOUND) { return {v.data(), v.size()}; }
bytes copy(span<const std::byte> v) { return {v.begin(), v.end()}; }
bytes of(std::initializer_list<int> v) {
  bytes out;
  for (const int b : v) {
    out.push_back(static_cast<std::byte>(b));
  }
  return out;
}
/** @p count bytes from @p first on, without zeros. */
bytes run(int first, std::size_t count) {
  bytes out;
  for (std::size_t i = 0; i < count; ++i) {
    out.push_back(static_cast<std::byte>((static_cast<std::size_t>(first) + i - 1U) % 255U + 1U));
  }
  return out;
}
bytes operator+(bytes a, const bytes &b) {
  for (const std::byte v : b) {
    a.push_back(v);
  }
  return a;
}
bytes encoded(const bytes &in) {
  bytes out(reloco::cobs_bound(in.size()));
  const auto n = reloco::cobs_encode(view(in), room(out));
  EXPECT_TRUE(n);
  out.resize(n.value_or(0));
  return out;
}

TEST(CobsTest, KnownExamples) { // those of the Wikipedia article
  EXPECT_EQ(encoded({}), of({1}));
  EXPECT_EQ(encoded(of({0})), of({1, 1}));
  EXPECT_EQ(encoded(of({0, 0})), of({1, 1, 1}));
  EXPECT_EQ(encoded(of({0, 0x11, 0})), of({1, 2, 0x11, 1}));
  EXPECT_EQ(encoded(of({0x11, 0x22, 0, 0x33})), of({3, 0x11, 0x22, 2, 0x33}));
  EXPECT_EQ(encoded(of({0x11, 0x22, 0x33, 0x44})), of({5, 0x11, 0x22, 0x33, 0x44}));
  EXPECT_EQ(encoded(of({0x11, 0, 0, 0})), of({2, 0x11, 1, 1, 1}));
  EXPECT_EQ(encoded(run(1, 254)), of({0xFF}) + run(1, 254));
  EXPECT_EQ(encoded(of({0}) + run(1, 254)), of({1, 0xFF}) + run(1, 254));
  EXPECT_EQ(encoded(run(1, 255)), of({0xFF}) + run(1, 254) + of({2, 0xFF}));
  EXPECT_EQ(encoded(run(2, 254) + of({0})), of({0xFF}) + run(2, 254) + of({1, 1}));
  EXPECT_EQ(encoded(run(3, 253) + of({0, 1})), of({0xFE}) + run(3, 253) + of({2, 1}));
}

TEST(CobsTest, RoundTrips) {
  std::mt19937 random(3);
  for (std::size_t size = 0; size < 1200; ++size) {
    bytes in(size);
    const unsigned zeros = size % 4U == 0 ? 1U : size % 4U == 1 ? 40U : 100'000U;
    for (std::byte &b : in) {
      b = random() % zeros == 0 ? std::byte{0} : static_cast<std::byte>(random() % 255U + 1U);
    }
    const bytes sent = encoded(in);
    EXPECT_EQ(std::count(sent.begin(), sent.end(), std::byte{0}), 0);
    bytes out(size);
    const auto n = reloco::cobs_decode(view(sent), room(out));
    ASSERT_TRUE(n);
    ASSERT_EQ(*n, size);
    ASSERT_EQ(out, in);
    if (!sent.empty()) { // one byte less than it needs
      bytes small(sent.size() - 1U);
      EXPECT_EQ(reloco::cobs_encode(view(in), room(small)).error(), error::capacity_exceeded);
    }
    if (size != 0) {
      bytes small(size - 1U);
      EXPECT_EQ(reloco::cobs_decode(view(sent), room(small)).error(), error::capacity_exceeded);
    }
  }
}

TEST(CobsTest, RefusesWhatIsNotCobs) {
  bytes out(16);
  EXPECT_EQ(reloco::cobs_decode({}, room(out)).error(), error::bad_message);
  EXPECT_EQ(reloco::cobs_decode(view(of({3, 1})), room(out)).error(), error::bad_message);
  EXPECT_EQ(reloco::cobs_decode(view(of({2, 0})), room(out)).error(), error::bad_message);
  EXPECT_EQ(reloco::cobs_decode(view(of({0})), room(out)).error(), error::bad_message);
}

template <typename Crc = reloco::crc32> bytes framed(const bytes &packet) {
  bytes out(reloco::frame_bound<Crc>(packet.size()));
  const auto n = reloco::write_frame<Crc>(view(packet), room(out));
  EXPECT_TRUE(n);
  out.resize(n.value_or(0));
  return out;
}
/** What @p reader finds in @p line, in pieces of @p piece bytes. */
template <typename Reader> std::vector<bytes> received(Reader &reader, const bytes &line, std::size_t piece) {
  std::vector<bytes> out;
  for (std::size_t at = 0; at < line.size(); at += piece) {
    for (auto left = view(line).subspan(at, std::min(piece, line.size() - at)); !left.empty();) {
      const auto part = reader.next(left);
      left = left.subspan(part.consumed);
      if (part.packet.has_value()) {
        out.push_back(copy(*part.packet));
      }
    }
  }
  return out;
}

TEST(FrameTest, InPiecesOfAnySize) {
  const std::vector<bytes> packets{of({1, 0, 2}), {}, run(1, 600), of({0}), run(9, 254)};
  bytes line;
  for (const bytes &p : packets) {
    line = line + framed(p) + of({0, 0}); // an idle line
  }
  for (std::size_t piece = 1; piece < 300; ++piece) {
    bytes storage(604);
    reloco::frame_reader<> reader(room(storage));
    EXPECT_EQ(received(reader, line, piece), packets);
    EXPECT_EQ(reader.dropped(), 0U);
  }
}

TEST(FrameTest, OtherCrcs) {
  bytes storage(32);
  reloco::frame_reader<reloco::crc16_ccitt_false> reader(room(storage));
  const bytes packet = of({0, 1, 2, 3});
  EXPECT_EQ(received(reader, framed<reloco::crc16_ccitt_false>(packet), 7), std::vector<bytes>{packet});
}

TEST(FrameTest, FindsTheNextPacketAfterDamage) {
  RELOCO_UNSAFE("test code: iterators and indexes stay within the live containers the test made") {
    const bytes good = of({5, 0, 6, 7});
    const bytes sent = framed(good);
    for (std::size_t i = 0; i < sent.size(); ++i) {
      for (int bit = 0; bit < 8; ++bit) {
        bytes line = sent;
        line.at(i) ^= static_cast<std::byte>(1 << bit);
        bytes storage(64);
        reloco::frame_reader<> reader(room(storage));
        const auto got = received(reader, line + of({0}) + sent, 5);
        ASSERT_EQ(got, std::vector<bytes>{good});
        EXPECT_GE(reader.dropped(), 1U);
      }
      bytes line = sent; // a lost byte
      line.erase(line.begin() + static_cast<std::ptrdiff_t>(i));
      bytes storage(64);
      reloco::frame_reader<> reader(room(storage));
      EXPECT_EQ(received(reader, line + of({0}) + sent, 3).back(), good);
    }
  }
}

TEST(FrameTest, DropsWhatIsTooLong) {
  bytes storage(10);
  reloco::frame_reader<> reader(room(storage));
  const auto got = received(reader, framed(run(1, 7)) + framed(run(1, 6)), 100);
  EXPECT_EQ(got, std::vector<bytes>{run(1, 6)});
  EXPECT_EQ(reader.dropped(), 1U);
}

TEST(FrameTest, NeedsRoomForTheZero) {
  const bytes packet = run(1, 20);
  bytes out(framed(packet).size() - 1U);
  EXPECT_EQ(reloco::write_frame(view(packet), room(out)).error(), error::capacity_exceeded);
}

} // namespace
