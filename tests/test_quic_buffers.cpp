// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Both ends of a stream of quic.hpp, against simple models, with packets that are lost, late and doubled.

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/detail/quic_buffers.hpp>
#include <reloco/inline_vector.hpp>
#include <reloco/random.hpp>

#include <algorithm>

namespace {

namespace detail = reloco::quic::detail;
using detail::range;

TEST(QuicBuffers, RangesAreASet) {
  for (std::uint64_t seed = 0; seed < 200; ++seed) {
    reloco::xoshiro256ss random(seed);
    detail::range_set<6> set;
    reloco::array<bool, 64> model{};
    for (int step = 0; step < 60; ++step) {
      const std::uint64_t begin = reloco::uniform_below(random, 60);
      const range r{begin, begin + reloco::uniform_below(random, 5)};
      const auto before = model;
      for (std::uint64_t i = r.begin; i < r.end; ++i) {
        model[i] = true;
      }
      if (!set.add(r)) {
        EXPECT_EQ(set.size(), 6U);
        model = before;
      }
      if (reloco::uniform_below(random, 20) == 0) {
        const std::uint64_t low = reloco::uniform_below(random, 64);
        set.remove_below(low);
        std::fill(model.begin(), model.begin() + static_cast<std::ptrdiff_t>(low), false);
      }
      for (std::uint64_t i = 0; i < 64; ++i) {
        ASSERT_EQ(set.has(i), model[i]) << seed << ' ' << step << ' ' << i;
      }
      for (std::size_t i = 1; i < set.size(); ++i) {
        ASSERT_LT(set[i - 1].end, set[i].begin);
      }
    }
    // One that finds no place is covered.
    const range far{100 + 2 * seed, 101 + 2 * seed};
    set.add_or_cover(far);
    EXPECT_TRUE(set.has(far.begin));
  }
}

TEST(QuicBuffers, EverythingArrivesOnce) {
  struct packet {
    std::uint64_t offset{0};
    std::size_t size{0};
    bool end{false};
    reloco::array<std::byte, 40> data{};
  };
  constexpr std::uint64_t total = 5000;
  const auto at = [](std::uint64_t i) { return static_cast<std::byte>((i * 7 + i / 256) & 0xFF); };
  for (std::uint64_t seed = 0; seed < 100; ++seed) {
    reloco::xoshiro256ss random(seed);
    reloco::array<std::byte, 300> out{};
    reloco::array<std::byte, 200> in{};
    detail::send_half sender(out.as_span());
    detail::receive_half receiver(in.as_span());
    reloco::inline_vector<packet, 12> wire;
    std::uint64_t written = 0;
    std::uint64_t got = 0;
    bool end_came = false;
    int steps = 0;
    while (!sender.done() || got < total) {
      ASSERT_LT(++steps, 100000) << seed;
      switch (reloco::uniform_below(random, 4)) {
      case 0: { // the program writes
        reloco::array<std::byte, 90> text{};
        const std::uint64_t n = std::min<std::uint64_t>(reloco::uniform_below(random, 90), total - written);
        for (std::uint64_t i = 0; i < n; ++i) {
          text[i] = at(written + i);
        }
        if (!sender.ended()) {
          written += sender.write(text.as_span().first(n), written + n == total);
        }
        break;
      }
      case 1: // one is sent
        if (wire.size() < 12 && sender.wants(receiver.limit())) {
          const auto p = sender.take(1 + reloco::uniform_below(random, 40), receiver.limit());
          packet q;
          q.offset = p.offset;
          q.size = p.data.size();
          q.end = p.end;
          q.data.as_span().first(q.size).copy_from(p.data);
          ASSERT_TRUE(wire.try_push_back(q));
        }
        break;
      case 2: // one arrives, or is lost, or both: only its acknowledgement was
        if (!wire.empty()) {
          const std::size_t i = reloco::uniform_below(random, wire.size());
          const packet q = wire[i];
          const range r{q.offset, q.offset + q.size};
          const std::uint64_t fate = reloco::uniform_below(random, 4);
          const bool came = fate != 0 && receiver.put(q.offset, q.data.as_span().first(q.size));
          end_came = end_came || (came && q.end);
          if (came && fate != 1) {
            sender.arrived(r, q.end);
          } else {
            sender.lost(r, q.end);
          }
          wire[i] = wire[wire.size() - 1];
          wire.pop_back();
        }
        break;
      default: { // the program reads
        const auto ready = receiver.ready();
        const std::size_t n = ready.empty() ? 0 : 1 + reloco::uniform_below(random, ready.size());
        for (std::size_t i = 0; i < n; ++i) {
          ASSERT_EQ(ready[i], at(got + i)) << seed;
        }
        receiver.consume(n);
        got += n;
        break;
      }
      }
    }
    EXPECT_TRUE(end_came);
    EXPECT_EQ(got, total);
    EXPECT_EQ(receiver.highest(), total);
  }
}

TEST(QuicBuffers, NothingBeyondTheLimit) {
  reloco::array<std::byte, 16> room{};
  const reloco::array<std::byte, 17> data{};
  detail::receive_half r(room.as_span());
  EXPECT_FALSE(r.put(0, data.as_span()));
  EXPECT_FALSE(r.put(16, data.as_span().first(1)));
  EXPECT_TRUE(r.put(0, data.as_span().first(16)));
  r.consume(100); // no more than there is
  EXPECT_EQ(r.base(), 16U);
  EXPECT_EQ(r.limit(), 32U);
  EXPECT_TRUE(r.put(3, data.as_span().first(5))); // old
  EXPECT_TRUE(r.ready().empty());
}

} // namespace
