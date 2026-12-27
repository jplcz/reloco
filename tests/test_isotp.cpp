// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>

#include <reloco/isotp.hpp>

#include <vector>

namespace isotp_tests {

using reloco::can_frame;
using reloco::duration;
using reloco::error;
using reloco::instant;
using reloco::isotp_link;
using reloco::isotp_options;
using reloco::span;
using bytes = std::vector<std::byte>;
using link = isotp_link<4095>;

isotp_options near_side() {
  isotp_options o;
  o.send_id = 0x7E0;
  o.receive_id = 0x7E8;
  return o;
}
isotp_options far_side() {
  isotp_options o;
  o.send_id = 0x7E8;
  o.receive_id = 0x7E0;
  return o;
}
bytes message(std::size_t size) {
  bytes out;
  for (std::size_t i = 0; i < size; ++i) {
    out.push_back(static_cast<std::byte>((i * 7U) & 0xFFU));
  }
  return out;
}
span<const std::byte> view(const bytes &v RELOCO_LIFETIMEBOUND) { return {v.data(), v.size()}; }
std::vector<unsigned> list(const can_frame &f) {
  std::vector<unsigned> out;
  for (const std::byte b : f.bytes()) {
    out.push_back(std::to_integer<unsigned>(b));
  }
  return out;
}

struct outcome {
  bytes got;
  std::size_t frames{0};
  duration took{};
};
/** Takes a frame from one to the other, if there is one. */
bool step(link &from, link &to, instant now, std::size_t lose, outcome &out) {
  const auto f = from.transmit(now);
  if (!f.has_value()) {
    return false;
  }
  ++out.frames;
  if (out.frames != lose) {
    const auto got = to.receive(*f, now);
    if (got && got->has_value()) {
      for (const std::byte x : **got) {
        out.got.push_back(x);
      }
    }
  }
  return true;
}
/** Lets both talk until all is quiet; @p lose is the number of the frame that gets lost. */
outcome talk(link &a, link &b, std::size_t lose = ~std::size_t{0}) {
  outcome out;
  const instant start{};
  instant now = start;
  for (int idle = 0; idle < 2;) {
    const bool there = step(a, b, now, lose, out);
    const bool back = step(b, a, now, lose, out);
    if (there || back) {
      idle = 0;
      continue;
    }
    const auto x = a.next_timeout();
    const auto y = b.next_timeout();
    if (!x.has_value() && !y.has_value()) {
      ++idle;
    } else {
      now = !y.has_value() || (x.has_value() && *x < *y) ? *x : *y;
    }
  }
  out.took = now - start;
  return out;
}

TEST(IsoTp, FramesAsOnTheBus) {
  link a(near_side());
  const instant now{};
  ASSERT_TRUE(a.send(view({std::byte{0x01}, std::byte{0x0C}})));
  const auto single = a.transmit(now);
  ASSERT_TRUE(single.has_value());
  EXPECT_EQ(single->id, 0x7E0U);
  EXPECT_EQ(list(*single), (std::vector<unsigned>{2, 1, 0x0C, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC}));
  EXPECT_TRUE(a.status());

  link b(far_side());
  ASSERT_TRUE(b.send(view(message(20))));
  EXPECT_EQ(b.status().error(), error::busy);
  EXPECT_EQ(b.send(view(message(1))).error(), error::busy);
  const auto first = b.transmit(now);
  ASSERT_TRUE(first.has_value());
  EXPECT_EQ(list(*first), (std::vector<unsigned>{0x10, 20, 0, 7, 14, 21, 28, 35}));
  EXPECT_FALSE(b.transmit(now).has_value()); // not before the other end says so
  ASSERT_TRUE(a.receive(*first, now));
  const auto go = a.transmit(now);
  ASSERT_TRUE(go.has_value());
  EXPECT_EQ(list(*go), (std::vector<unsigned>{0x30, 0, 0, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC}));
}

TEST(IsoTp, AllSizes) {
  for (const std::size_t size : {1U, 7U, 8U, 13U, 14U, 100U, 4095U}) {
    for (const unsigned block : {0U, 1U, 3U, 255U}) {
      isotp_options o = far_side();
      o.block_size = static_cast<std::uint8_t>(block);
      link a(near_side());
      link b(o);
      const bytes sent = message(size);
      ASSERT_TRUE(a.send(view(sent)));
      EXPECT_EQ(talk(a, b).got, sent) << size << " " << block;
      EXPECT_TRUE(a.status());
    }
  }
}

TEST(IsoTp, KeepsTheTimeBetweenFrames) {
  isotp_options o = far_side();
  o.separation = duration::from_millis(5);
  link a(near_side());
  link b(o);
  ASSERT_TRUE(a.send(view(message(6 + 7 * 11))));
  EXPECT_EQ(talk(a, b).took, duration::from_millis(50));
  o.separation = duration::from_micros(250); // rounded up to what can be said
  link c(o);
  ASSERT_TRUE(a.send(view(message(6 + 7 * 11))));
  EXPECT_EQ(talk(a, c).took, duration::from_micros(3000));
}

TEST(IsoTp, SaysWhatWentWrong) {
  {
    link a(near_side());
    link b(far_side());
    ASSERT_TRUE(a.send(view(message(50))));
    EXPECT_TRUE(talk(a, b, 2).got.empty()); // the permission is lost
    EXPECT_EQ(a.status().error(), error::timed_out);
    ASSERT_TRUE(a.send(view(message(50))));
    EXPECT_TRUE(talk(a, b, 4).got.empty()); // one in the middle
    EXPECT_TRUE(a.status());
    ASSERT_TRUE(a.send(view(message(50))));
    EXPECT_EQ(talk(a, b).got, message(50)); // and all is well again
  }
  {
    link a(near_side());
    isotp_link<20> small(far_side());
    const instant now{};
    ASSERT_TRUE(a.send(view(message(21))));
    const auto first = a.transmit(now);
    ASSERT_TRUE(first.has_value() && small.receive(*first, now));
    const auto no = small.transmit(now);
    ASSERT_TRUE(no.has_value() && a.receive(*no, now));
    EXPECT_EQ(a.status().error(), error::message_too_large);
  }
}

TEST(IsoTp, IgnoresOthersAndRefusesNonsense) {
  link a(near_side());
  const instant now{};
  can_frame f;
  f.id = 0x123;
  f.size = 8;
  f.data[0] = std::byte{2};
  EXPECT_FALSE(a.receive(f, now).value_or(span<const std::byte>()).has_value());
  f.id = 0x7E8;
  EXPECT_TRUE(a.receive(f, now).value_or(reloco::nullopt).has_value());
  for (const unsigned head : {0x00U, 0x08U, 0x10U, 0x40U}) { // sizes 0, 8, and 0 again; and no such kind
    f.data[0] = static_cast<std::byte>(head);
    f.data[1] = std::byte{0};
    EXPECT_EQ(a.receive(f, now).error(), error::bad_message) << head;
  }
  f.size = 0;
  EXPECT_EQ(a.receive(f, now).error(), error::bad_message);
  EXPECT_EQ(a.send({}).error(), error::invalid_argument);
  EXPECT_FALSE(a.next_timeout().has_value());
}

} // namespace isotp_tests
