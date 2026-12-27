// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// flash_store.hpp, on memory that loses power at every step in turn.

#include "flash_sim.hpp"

#include <gtest/gtest.h>

#include <reloco/flash_store.hpp>

#include <algorithm>
#include <map>
#include <string>
#include <vector>

namespace {

using reloco::error;
using reloco::flash_geometry;
using reloco::span;
using reloco::string_view;
using store = reloco::flash_store<flash_sim_driver>;
using model = std::map<std::string, std::string>;

string_view sv(const std::string &s RELOCO_LIFETIMEBOUND) { return {s.data(), s.size()}; }
std::string str(string_view s) {
  RELOCO_UNSAFE("the range of a live view") { return {s.begin(), s.end()}; }
}

reloco::result<store> opened(const flash_memory &m RELOCO_LIFETIMEBOUND) { return store::open(flash_sim_driver(m)); }

/** The value of @p name, or "(none)". */
std::string value(store &s, const std::string &name) {
  std::vector<std::byte> out(4096);
  const span<std::byte> room(out.data(), out.size());
  const auto n = s.get(sv(name), room);
  if (!n) {
    EXPECT_EQ(n.error(), error::not_found);
    return "(none)";
  }
  return str(string_view::from_bytes(span<const std::byte>(room).first(*n)));
}
model all(store &s) {
  std::vector<std::string> names;
  EXPECT_TRUE(s.for_each([&names](string_view name, std::size_t) noexcept { names.push_back(str(name)); }));
  model out;
  for (const std::string &n : names) {
    EXPECT_TRUE(out.emplace(n, value(s, n)).second) << n; // each once
  }
  return out;
}

const std::vector<flash_geometry> shapes{
    {256, 2, 1}, {256, 3, 4}, {512, 4, 8}, {512, 2, 32}, {384, 5, 16, std::byte{0}}, {4096, 2, 2}};

TEST(FlashStoreTest, KeepsValues) {
  for (const flash_geometry &shape : shapes) {
    const flash_memory memory(shape, 1U);
    {
      auto s = opened(memory);
      ASSERT_TRUE(s);
      EXPECT_EQ(value(*s, "a"), "(none)");
      EXPECT_FALSE(s->remove("a").value_or(true));
      ASSERT_TRUE(s->put("a", string_view("one").as_bytes()));
      ASSERT_TRUE(s->put("empty", {}));
      ASSERT_TRUE(s->put("b", string_view("two").as_bytes()));
      ASSERT_TRUE(s->put("a", string_view("three").as_bytes()));
      EXPECT_TRUE(s->remove("b").value_or(false));
      EXPECT_EQ(all(*s), (model{{"a", "three"}, {"empty", ""}}));
      reloco::array<std::byte, 4> small{};
      EXPECT_EQ(s->get("a", small.as_span()).error(), error::capacity_exceeded);
      const auto size = s->size_of("a");
      ASSERT_TRUE(size && size->has_value());
      EXPECT_EQ(**size, 5U);
    }
    auto s = opened(memory);
    ASSERT_TRUE(s);
    EXPECT_EQ(all(*s), (model{{"a", "three"}, {"empty", ""}}));
    EXPECT_EQ(memory->mistakes, 0U);
  }
}

TEST(FlashStoreTest, OpeningAndPuttingTheSameWritesNothing) {
  const flash_memory memory(flash_geometry{256, 3, 4}, 1U);
  auto s = opened(memory);
  ASSERT_TRUE(s && s->put("name", string_view("value").as_bytes()));
  const auto before = memory->bytes;
  ASSERT_TRUE(s->put("name", string_view("value").as_bytes()));
  EXPECT_TRUE(opened(memory));
  EXPECT_EQ(memory->bytes, before);
}

TEST(FlashStoreTest, WearsAllSectorsAlike) {
  RELOCO_UNSAFE("test code: iterators and indexes stay within the live containers the test made") {
    const flash_memory memory(flash_geometry{256, 5, 4}, 1U);
    auto s = opened(memory);
    ASSERT_TRUE(s && s->put("fixed", string_view("stays where it is").as_bytes()));
    for (int i = 0; i < 5000; ++i) {
      ASSERT_TRUE(s->put("counter", sv(std::to_string(i)).as_bytes()));
    }
    const auto [least, most] = std::minmax_element(memory->erases.begin(), memory->erases.end());
    EXPECT_LE(*most - *least, 1U);
    EXPECT_GT(*least, 50U);
    EXPECT_EQ(all(*s), (model{{"counter", "4999"}, {"fixed", "stays where it is"}}));
    EXPECT_EQ(memory->mistakes, 0U);
  }
}

TEST(FlashStoreTest, Limits) {
  for (const flash_geometry &shape : shapes) {
    const flash_memory memory(shape, 1U);
    auto s = opened(memory);
    ASSERT_TRUE(s);
    EXPECT_EQ(s->put("", {}).error(), error::invalid_argument);
    EXPECT_EQ(s->put(sv(std::string(65, 'n')), {}).error(), error::invalid_argument);
    const std::string name(64, 'n');
    const std::string big(s->max_value(64), 'v');
    EXPECT_EQ(s->put(sv(name), sv(big + "v").as_bytes()).error(), error::message_too_large);
    ASSERT_TRUE(s->put(sv(name), sv(big).as_bytes()));

    // Until it is full: then nothing is erased in vain, what is there stays, and removing makes room.
    std::size_t count = 0;
    error e{};
    while (e == error{}) {
      ASSERT_LT(count, 1000U);
      if (auto r = s->put(sv("k" + std::to_string(count)), string_view("0123456789").as_bytes()); r) {
        ++count;
      } else {
        e = r.error();
      }
    }
    EXPECT_EQ(e, error::no_space);
    const auto erased = memory->erases;
    EXPECT_EQ(s->put("another", string_view("0123456789").as_bytes()).error(), error::no_space);
    EXPECT_EQ(memory->erases, erased);
    const model full = all(*s);
    EXPECT_EQ(full.size(), count + 1U);
    for (const auto &[n, v] : full) {
      ASSERT_TRUE(s->remove(sv(n)).value_or(false)) << n;
    }
    EXPECT_TRUE(all(*s).empty());
    ASSERT_TRUE(s->put("another", string_view("0123456789").as_bytes()));
    EXPECT_EQ(memory->mistakes, 0U);
  }
}

TEST(FlashStoreTest, RefusesGeometries) {
  for (const flash_geometry &shape :
       std::vector<flash_geometry>{{256, 1, 1}, {256, 2, 3}, {256, 2, 64}, {250, 2, 4}, {128, 2, 1}}) {
    const flash_memory memory(shape, 1U);
    EXPECT_EQ(opened(memory).error(), error::invalid_argument);
  }
}

/** One change: `put`, or with an empty optional `remove`. */
struct change {
  std::string name;
  reloco::optional<std::string> value;
};
std::vector<change> changes(std::size_t count, unsigned seed) {
  std::mt19937 random(seed);
  std::vector<change> out;
  for (std::size_t i = 0; i < count; ++i) {
    change c{"key" + std::to_string(random() % 4U), {}};
    if (random() % 4U != 0) {
      c.value = std::string(random() % 20U, 'x') + std::to_string(i);
    }
    out.push_back(std::move(c));
  }
  return out;
}
bool apply(store &s, const change &c) {
  return c.value.has_value() ? static_cast<bool>(s.put(sv(c.name), sv(*c.value).as_bytes()))
                             : static_cast<bool>(s.remove(sv(c.name)));
}
void apply(model &m, const change &c) {
  if (c.value.has_value()) {
    m[c.name] = *c.value;
  } else {
    m.erase(c.name);
  }
}

TEST(FlashStoreTest, SurvivesALossOfPowerAtEveryStep) {
  RELOCO_UNSAFE("test code: iterators and indexes stay within the live containers the test made") {
    for (const bool ecc : {false, true}) {
      for (const flash_geometry &shape : shapes) {
        if (shape.sector_size > 512) {
          continue;
        }
        const auto list = changes(60, 5);
        bool done = false;
        for (std::size_t steps = 0; !done; steps += 1U + steps / 200U) {
          const flash_memory memory(shape, static_cast<unsigned>(steps));
          memory->ecc = ecc;
          memory->steps_left = steps;
          model expected;
          done = true;
          auto s = opened(memory);
          ASSERT_TRUE(s);
          for (std::size_t i = 0; i < list.size(); ++i) {
            model after = expected;
            apply(after, list[i]);
            if (!apply(*s, list[i])) {
              ASSERT_TRUE(memory->off);
              done = false;
              memory->off = false; // the power is back, for a moment only, and then for good
              memory->steps_left = steps % 7U;
              s = opened(memory);
              ASSERT_TRUE(s);
              const model now = all(*s);
              ASSERT_TRUE(now == expected || now == after) << "steps " << steps << ", change " << i;
              if (!apply(*s, list[i])) {
                ASSERT_TRUE(memory->off);
                memory->off = false;
                memory->steps_left = ~std::size_t{0};
                s = opened(memory);
                ASSERT_TRUE(s);
                const model then = all(*s);
                ASSERT_TRUE(then == now || then == after) << "steps " << steps << ", change " << i;
                ASSERT_TRUE(apply(*s, list[i]));
              }
            }
            expected = std::move(after);
          }
          ASSERT_EQ(all(*s), expected) << "steps " << steps;
          s = opened(memory);
          ASSERT_TRUE(s);
          ASSERT_EQ(all(*s), expected) << "steps " << steps;
          ASSERT_EQ(memory->mistakes, 0U);
        }
      }
    }
  }
}

TEST(FlashStoreTest, SkipsDamage) {
  RELOCO_UNSAFE("test code: iterators and indexes stay within the live containers the test made") {
    const flash_memory memory(flash_geometry{512, 2, 1}, 1U);
    auto s = opened(memory);
    ASSERT_TRUE(s && s->put("a", string_view("first").as_bytes()) && s->put("b", string_view("other").as_bytes()));
    ASSERT_TRUE(s->put("a", string_view("second").as_bytes()));
    const std::string text = "second";
    const auto at = std::search(memory->bytes.begin(), memory->bytes.end(), text.begin(), text.end(),
                                [](std::byte b, char c) { return b == static_cast<std::byte>(c); });
    ASSERT_NE(at, memory->bytes.end());
    *at ^= std::byte{1};
    s = opened(memory);
    ASSERT_TRUE(s);
    EXPECT_EQ(all(*s), (model{{"a", "first"}, {"b", "other"}}));
  }
}

} // namespace
