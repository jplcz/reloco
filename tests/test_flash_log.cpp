// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// flash_log.hpp, on memory that loses power at every step in turn.

#include "flash_sim.hpp"

#include <gtest/gtest.h>

#include <reloco/flash_log.hpp>

#include <algorithm>
#include <map>
#include <string>
#include <vector>

namespace {

using reloco::error;
using reloco::flash_geometry;
using reloco::flash_log_position;
using reloco::span;
using reloco::string_view;
using log = reloco::flash_log<flash_sim_driver>;
using model = std::map<std::uint64_t, std::string>;

string_view sv(const std::string &s RELOCO_LIFETIMEBOUND) { return {s.data(), s.size()}; }
std::string str(string_view s) {
  RELOCO_UNSAFE("the range of a live view") { return {s.begin(), s.end()}; }
}
reloco::result<log> opened(const flash_memory &m RELOCO_LIFETIMEBOUND) { return log::open(flash_sim_driver(m)); }

std::uint64_t first_of(const model &m) {
  RELOCO_UNSAFE("only for one that is not empty") { return m.begin()->first; }
}
std::uint64_t last_of(const model &m) {
  RELOCO_UNSAFE("only for one that is not empty") { return m.rbegin()->first; }
}
void drop_before(model &m, std::uint64_t number) {
  while (!m.empty() && first_of(m) < number) {
    m.erase(first_of(m));
  }
}

/** What is there from @p at on. */
model from(log &l, flash_log_position &at) {
  model out;
  reloco::array<std::byte, 600> room{};
  for (;;) {
    const auto r = l.next(at, room.as_span());
    EXPECT_TRUE(r);
    if (!r || !r->has_value()) {
      return out;
    }
    EXPECT_EQ((*r)->size, (*r)->data.size());
    EXPECT_TRUE(out.empty() || last_of(out) < (*r)->number);
    out[(*r)->number] = str(string_view::from_bytes((*r)->data));
  }
}
model all(log &l) {
  flash_log_position at;
  return from(l, at);
}
/** Records of all sizes up to that of a small sector. */
std::string text(std::size_t n) {
  return std::to_string(n) + std::string(n * 7 % 150, static_cast<char>('a' + n % 26));
}

/** Whether @p found is the last of @p written, at least @p least of them. */
void expect_newest(const model &found, const model &written, std::size_t least) {
  ASSERT_GE(found.size(), std::min(least, written.size()));
  if (found.empty()) {
    return;
  }
  model expected = written;
  drop_before(expected, first_of(found));
  EXPECT_EQ(found, expected);
}

const std::vector<flash_geometry> shapes{
    {256, 2, 1}, {256, 3, 4}, {512, 4, 8}, {512, 2, 32}, {384, 5, 16, std::byte{0}}, {4096, 2, 2}};

} // namespace

TEST(FlashLogTest, KeepsTheNewestRecords) {
  for (const flash_geometry &shape : shapes) {
    const flash_memory memory(shape, 1U);
    model written;
    {
      auto l = opened(memory);
      ASSERT_TRUE(l);
      EXPECT_TRUE(all(*l).empty());
      for (std::size_t i = 0; i < 300; ++i) {
        const auto n = l->append(sv(text(i)).as_bytes());
        ASSERT_TRUE(n);
        EXPECT_EQ(*n, i);
        written[i] = text(i);
        if (i % 13 == 0) {
          expect_newest(all(*l), written, 1);
        }
      }
      EXPECT_EQ(l->next_number(), 300U);
    }
    auto l = opened(memory);
    ASSERT_TRUE(l);
    EXPECT_EQ(l->next_number(), 300U);
    expect_newest(all(*l), written, (shape.sector_count - 1) * (shape.sector_size / 256));
    EXPECT_EQ(memory->mistakes, 0U);
  }
}

TEST(FlashLogTest, OpeningWritesNothing) {
  const flash_memory memory(flash_geometry{256, 3, 4}, 1U);
  auto l = opened(memory);
  ASSERT_TRUE(l && l->append(string_view("record").as_bytes()));
  const auto before = memory->bytes;
  auto again = opened(memory);
  ASSERT_TRUE(again);
  EXPECT_EQ(all(*again), (model{{0, "record"}}));
  EXPECT_EQ(memory->bytes, before);
}

TEST(FlashLogTest, ReadsOnWhereItWas) {
  const flash_memory memory(flash_geometry{256, 4, 4}, 1U);
  auto l = opened(memory);
  ASSERT_TRUE(l);
  flash_log_position at;
  EXPECT_TRUE(from(*l, at).empty());
  for (std::size_t i = 0; i < 100; ++i) {
    ASSERT_TRUE(l->append(sv(text(i)).as_bytes()));
    EXPECT_EQ(from(*l, at), (model{{i, text(i)}}));
    EXPECT_EQ(at.number, i + 1);
  }
  // Now so many that the place is gone.
  model written;
  for (std::size_t i = 100; i < 200; ++i) {
    ASSERT_TRUE(l->append(sv(text(i)).as_bytes()));
    written[i] = text(i);
  }
  const model found = from(*l, at);
  expect_newest(found, written, 3);
  EXPECT_LT(found.size(), 100U);
}

TEST(FlashLogTest, FindsByNumber) {
  const flash_memory memory(flash_geometry{256, 4, 4}, 1U);
  auto l = opened(memory);
  ASSERT_TRUE(l);
  EXPECT_EQ(l->find(5).value_or(flash_log_position{0, 0, 9}).number, 0U);
  for (std::size_t i = 0; i < 100; ++i) {
    ASSERT_TRUE(l->append(sv(text(i)).as_bytes()));
  }
  const model there = all(*l);
  ASSERT_GT(there.size(), 4U);
  for (std::uint64_t n = 0; n < 103; ++n) {
    auto at = l->find(n);
    ASSERT_TRUE(at);
    const model found = from(*l, *at);
    EXPECT_EQ(found.size(), n < 100 ? std::min<std::size_t>(there.size(), 100 - n) : 0U) << n;
  }
}

TEST(FlashLogTest, Limits) {
  for (const flash_geometry &shape : shapes) {
    const flash_memory memory(shape, 1U);
    auto l = opened(memory);
    ASSERT_TRUE(l);
    EXPECT_EQ(l->append({}).error(), error::invalid_argument);
    const std::string big(l->max_record(), 'x');
    EXPECT_EQ(l->append(sv(big + "x").as_bytes()).error(), error::message_too_large);
    for (int i = 0; i < 7; ++i) {
      ASSERT_TRUE(l->append(sv(big).as_bytes()));
    }
    reloco::array<std::byte, 3> small{};
    flash_log_position at;
    const auto r = l->next(at, small.as_span());
    ASSERT_TRUE(r && r->has_value());
    EXPECT_EQ((*r)->number, 7 - shape.sector_count);
    EXPECT_EQ((*r)->size, big.size());
    EXPECT_EQ((*r)->data.size(), 3U);
  }
  for (const flash_geometry &shape : std::vector<flash_geometry>{
           {256, 1, 4}, {256, 2, 0}, {256, 2, 3}, {256, 2, 64}, {258, 2, 4}, {32, 2, 32}, {28, 2, 4}}) {
    const flash_memory memory(flash_geometry{1024, 2, 1}, 1U);
    memory->shape = shape;
    EXPECT_EQ(opened(memory).error(), error::invalid_argument);
    EXPECT_EQ(memory->mistakes, 0U);
  }
}

TEST(FlashLogTest, Clear) {
  const flash_memory memory(flash_geometry{256, 4, 4}, 1U);
  auto l = opened(memory);
  ASSERT_TRUE(l && l->clear());
  EXPECT_EQ(l->sectors_begun(), 0U);
  for (std::size_t i = 0; i < 50; ++i) {
    ASSERT_TRUE(l->append(sv(text(i)).as_bytes()));
  }
  ASSERT_TRUE(l->clear());
  EXPECT_TRUE(all(*l).empty());
  auto again = opened(memory);
  ASSERT_TRUE(again);
  EXPECT_TRUE(all(*again).empty());
  const auto n = again->append(string_view("new").as_bytes());
  ASSERT_TRUE(n);
  EXPECT_EQ(*n, 50U);
  EXPECT_EQ(all(*again), (model{{50, "new"}}));
}

TEST(FlashLogTest, SurvivesALossOfPowerAtEveryStep) {
  for (const flash_geometry &shape : shapes) {
    for (const bool ecc : {false, true}) {
      const flash_memory memory(shape, 7U);
      memory->ecc = ecc;
      model written;
      std::uint64_t last = 0;
      for (std::size_t round = 0; round < 400; ++round) {
        auto l = opened(memory);
        ASSERT_TRUE(l);
        model there = all(*l);
        if (!there.empty() && last_of(there) >= last && written.count(last_of(there)) == 0) {
          written[last_of(there)] = there.at(last_of(there)); // it was cut short after its last step
        }
        expect_newest(there, written, shape.sector_count - 1);
        ASSERT_GE(l->next_number(), last);
        memory->steps_left = round % 97;
        for (std::size_t i = round;; ++i) {
          const std::uint64_t expected = l->next_number(); // that of one that is not there can come again
          const auto n = l->append(sv(text(i)).as_bytes());
          if (!n) {
            break;
          }
          last = *n + 1;
          EXPECT_EQ(*n, expected);
          written[*n] = text(i);
        }
        ASSERT_TRUE(memory->off);
        memory->off = false;
        memory->steps_left = ~std::size_t{0};
        drop_before(written, last - std::min<std::uint64_t>(last, 200));
      }
      EXPECT_EQ(memory->mistakes, 0U);
    }
  }
}

TEST(FlashLogTest, StepsOverDamage) {
  const flash_memory memory(flash_geometry{1024, 2, 4}, 1U);
  auto l = opened(memory);
  ASSERT_TRUE(l);
  model written;
  for (std::size_t i = 0; i < 10; ++i) {
    ASSERT_TRUE(l->append(sv("record " + std::to_string(i)).as_bytes())); // 8 + 8 bytes each, from 20 on
    written[i] = "record " + std::to_string(i);
  }
  memory->bytes.at(20 + 3 * 16 + 9) ^= std::byte{1}; // the data of the fourth
  written.erase(3);
  EXPECT_EQ(all(*l), written);
  l = opened(memory);
  ASSERT_TRUE(l);
  EXPECT_EQ(all(*l), written);
  EXPECT_EQ(l->next_number(), 10U);
  memory->bytes.at(20 + 6 * 16) ^= std::byte{1}; // the size of the seventh: what is behind it cannot be found
  l = opened(memory);
  ASSERT_TRUE(l);
  const auto n = l->append(string_view("later").as_bytes());
  ASSERT_TRUE(n);
  model after{{*n, "later"}};
  for (const auto &[number, record] : written) {
    if (number < 6) {
      after[number] = record;
    }
  }
  EXPECT_EQ(all(*l), after);
}
