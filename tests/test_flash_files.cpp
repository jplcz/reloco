// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// flash_files.hpp, on memory that loses power at every step in turn, compared with a map.

#include "flash_sim.hpp"

#include <gtest/gtest.h>

#include <reloco/flash_files.hpp>

#include <algorithm>
#include <map>
#include <string>
#include <vector>

namespace {

using reloco::error;
using reloco::flash_file;
using reloco::flash_geometry;
using reloco::result;
using reloco::span;
using reloco::string_view;
using files = reloco::flash_files<flash_sim_driver>;
using model = std::map<std::string, std::string>;

string_view sv(const std::string &s RELOCO_LIFETIMEBOUND) { return {s.data(), s.size()}; }
void add(std::string &to, string_view more) {
  for (const char c : more) {
    to += c;
  }
}

/** The memory that flash_files needs. */
struct tables {
  explicit tables(std::size_t slots, std::size_t extents) : slot(slots), extent(extents) {}
  std::vector<reloco::flash_file_slot> slot;
  std::vector<reloco::flash_file_extent> extent;
};
result<files> opened(const flash_memory &m RELOCO_LIFETIMEBOUND, tables &t RELOCO_LIFETIMEBOUND) {
  return files::open(flash_sim_driver(m), span<reloco::flash_file_slot>(t.slot.data(), t.slot.size()),
                     span<reloco::flash_file_extent>(t.extent.data(), t.extent.size()));
}

std::string content(files &fs, flash_file f, std::size_t piece = 100) {
  std::string out;
  std::vector<std::byte> room(piece);
  for (;;) {
    const auto n = fs.read(f, static_cast<std::uint32_t>(out.size()), span<std::byte>(room.data(), room.size()));
    EXPECT_TRUE(n);
    if (!n || *n == 0) {
      return out;
    }
    add(out, string_view::from_bytes(span<const std::byte>(room.data(), *n)));
  }
}
model all(files &fs) {
  model out;
  reloco::array<char, 255> room{};
  flash_file at;
  for (;;) {
    std::string name;
    std::uint32_t size = 0;
    {
      const auto r = fs.next(at, room.as_span());
      EXPECT_TRUE(r);
      if (!r || !r->has_value()) {
        break;
      }
      at = (*r)->file;
      size = (*r)->size;
      add(name, (*r)->name);
    }
    EXPECT_EQ(out.count(name), 0U);
    out[name] = content(fs, at);
    EXPECT_EQ(out[name].size(), size);
  }
  EXPECT_EQ(out.size(), fs.file_count());
  return out;
}
/** Text of which every piece can be told from any other. */
std::string text(std::size_t n, std::size_t from = 0) {
  std::string out;
  for (std::size_t i = from; out.size() < n; ++i) {
    out += std::to_string(i) + ",";
  }
  out.resize(n);
  return out;
}
const std::vector<flash_geometry> shapes{
    {256, 4, 1}, {256, 6, 4}, {512, 5, 8}, {512, 8, 32}, {384, 6, 16, std::byte{0}}, {4096, 4, 2}, {1024, 2, 4}};

result<void> append(files &fs, const std::string &name, const std::string &data) {
  const auto f = fs.find(sv(name));
  if (!f) {
    return reloco::unexpected(f.error());
  }
  return fs.append(*f, sv(data).as_bytes());
}

} // namespace

TEST(FlashFilesTest, DoesWhatFilesDo) {
  for (const flash_geometry &shape : shapes) {
    const flash_memory memory(shape, 1U);
    tables t(8, 100);
    {
      auto fs = opened(memory, t);
      ASSERT_TRUE(fs);
      EXPECT_TRUE(all(*fs).empty());
      EXPECT_EQ(fs->find("a").error(), error::not_found);
      const auto a = fs->create("a");
      const auto b = fs->create("b");
      ASSERT_TRUE(a && b);
      EXPECT_NE(*a, *b);
      EXPECT_EQ(fs->create("a").error(), error::already_exists);
      EXPECT_EQ(fs->create("").error(), error::invalid_argument);
      EXPECT_EQ(fs->create(sv(std::string(256, 'x'))).error(), error::invalid_argument);
      EXPECT_TRUE(fs->append(*a, string_view("one").as_bytes()));
      EXPECT_TRUE(fs->append(*b, string_view("two").as_bytes()));
      EXPECT_TRUE(fs->append(*a, string_view(" and three").as_bytes()));
      EXPECT_TRUE(fs->append(*a, {}));
      EXPECT_EQ(fs->size(*a).value_or(0), 13U);
      EXPECT_EQ(content(*fs, *a, 1), "one and three");
      reloco::array<std::byte, 5> part{};
      EXPECT_EQ(fs->read(*a, 2, part.as_span()).value_or(0), 5U);
      EXPECT_EQ(string_view::from_bytes(part.as_span()), "e and");
      EXPECT_EQ(fs->read(*a, 13, part.as_span()).value_or(1), 0U);
      EXPECT_EQ(fs->read(*a, 0xFFFFFFFF, part.as_span()).value_or(1), 0U);
      EXPECT_TRUE(fs->rename(*b, "c"));
      EXPECT_TRUE(fs->rename(*b, "c"));
      EXPECT_EQ(all(*fs), (model{{"a", "one and three"}, {"c", "two"}}));
      EXPECT_TRUE(fs->rename(*b, "a")); // instead of the old one
      EXPECT_EQ(fs->size(*a).error(), error::not_found);
      EXPECT_EQ(fs->append(*a, {}).error(), error::not_found);
      EXPECT_EQ(fs->rename(*a, "x").error(), error::not_found);
      EXPECT_EQ(fs->remove(*a).error(), error::not_found);
      EXPECT_EQ(all(*fs), (model{{"a", "two"}}));
      EXPECT_TRUE(fs->check());
    }
    const auto before = memory->bytes;
    auto fs = opened(memory, t);
    ASSERT_TRUE(fs);
    EXPECT_EQ(all(*fs), (model{{"a", "two"}}));
    EXPECT_EQ(memory->bytes, before); // opening writes nothing
    const auto last = fs->find("a");
    ASSERT_TRUE(last);
    EXPECT_TRUE(fs->remove(*last));
    EXPECT_TRUE(all(*fs).empty());
    EXPECT_EQ(memory->mistakes, 0U);
  }
}

TEST(FlashFilesTest, FillsUpAndRecovers) {
  for (const flash_geometry &shape : shapes) {
    const flash_memory memory(shape, 2U);
    tables t(8, 400);
    auto fs = opened(memory, t);
    ASSERT_TRUE(fs);
    model m{{"keep", text(50)}};
    ASSERT_TRUE(fs->create("keep") && append(*fs, "keep", m.at("keep")));
    for (std::size_t round = 0; round < 6; ++round) {
      const std::size_t piece = 5 + round * 40;
      const auto f = fs->create("big");
      ASSERT_TRUE(f);
      std::string data;
      result<void> r;
      const std::size_t erases = fs->sectors_begun();
      while (r) {
        const std::string more = text(piece, data.size());
        r = fs->append(*f, sv(more).as_bytes());
        data += r ? more : more.substr(0, fs->size(*f).value_or(0) - data.size());
      }
      EXPECT_EQ(r.error(), error::no_space);
      EXPECT_LE(fs->sectors_begun() - erases, 20 * shape.sector_count) << shape.sector_size;
      EXPECT_GT(data.size(), 0U);
      m["big"] = data;
      EXPECT_EQ(all(*fs), m);
      fs = opened(memory, t);
      ASSERT_TRUE(fs);
      EXPECT_EQ(all(*fs), m);
      const auto big = fs->find("big");
      ASSERT_TRUE(big);
      EXPECT_TRUE(fs->remove(*big)); // always possible
      m.erase("big");
      EXPECT_EQ(all(*fs), m);
    }
    std::size_t most = 0;
    std::size_t least = ~std::size_t{0};
    for (const std::size_t n : memory->erases) {
      most = std::max(most, n);
      least = std::min(least, n);
    }
    EXPECT_LE(most - least, 1U); // all wear alike
    EXPECT_EQ(memory->mistakes, 0U);
  }
}

TEST(FlashFilesTest, JoinsSmallPieces) {
  const flash_memory memory(flash_geometry{4096, 4, 4}, 3U);
  tables t(4, 150);
  auto fs = opened(memory, t);
  ASSERT_TRUE(fs && fs->create("log"));
  std::string data;
  for (std::size_t i = 0; i < 500; ++i) { // more than there are extents
    const std::string line = "line " + std::to_string(i) + "\n";
    ASSERT_TRUE(append(*fs, "log", line)) << i;
    data += line;
  }
  EXPECT_EQ(all(*fs), (model{{"log", data}}));
  EXPECT_LT(fs->extent_count(), 150U);
  tables few(4, 2);
  EXPECT_EQ(opened(memory, few).error(), error::capacity_exceeded);
  tables none(0, 150);
  EXPECT_EQ(opened(memory, none).error(), error::capacity_exceeded);
}

TEST(FlashFilesTest, SurvivesALossOfPowerAtEveryStep) {
  for (const flash_geometry &shape : shapes) {
    for (const bool ecc : {false, true}) {
      const flash_memory memory(shape, 7U);
      memory->ecc = ecc;
      std::mt19937 random(5);
      const auto below = [](std::mt19937 &by, std::size_t n) { return static_cast<std::size_t>(by() % n); };
      model now;
      std::size_t done = 0;
      for (std::size_t round = 0; round < 700; ++round) {
        tables t(6, 200);
        memory->off = false;
        memory->steps_left = ~std::size_t{0};
        auto fs = opened(memory, t);
        ASSERT_TRUE(fs);
        ASSERT_EQ(all(*fs), now) << shape.sector_size << " " << round;
        memory->steps_left = round * 37 % (3 * shape.sector_size / shape.program_size + 5);
        while (!memory->off) {
          const std::string name = "file" + std::to_string(below(random, 6));
          const std::string other = "file" + std::to_string(below(random, 6));
          const auto f = fs->find(sv(name));
          if (memory->off) {
            break;
          }
          ASSERT_EQ(static_cast<bool>(f), now.count(name) != 0);
          model then = now;
          result<void> r;
          bool partial = false;
          const std::size_t what = below(random, 10);
          if (!f) {
            const auto made = fs->create(sv(name));
            r = made ? result<void>() : result<void>(reloco::unexpected(made.error()));
            then[name] = "";
          } else if (what < 6) {
            const std::string more = text(1 + below(random, what == 0 ? 400 : 60), done);
            partial = more.size() > fs->max_whole();
            r = fs->append(*f, sv(more).as_bytes());
            then[name] += more;
          } else if (what < 8) {
            r = fs->rename(*f, sv(other));
            if (name != other) {
              then[other] = then.at(name);
              then.erase(name);
            }
          } else {
            r = fs->remove(*f);
            ASSERT_TRUE(r || memory->off); // there is always room for that
            then.erase(name);
          }
          if (r) {
            now = then;
            ++done;
            continue;
          }
          if (r.error() == error::no_space || r.error() == error::capacity_exceeded) {
            ASSERT_FALSE(memory->off);
            if (partial) {
              now[name] = then.at(name).substr(0, fs->size(*f).value_or(0));
            }
            continue;
          }
          ASSERT_TRUE(memory->off);
          // All of it or nothing, or a part of what was long.
          memory->off = false;
          memory->steps_left = ~std::size_t{0};
          auto again = opened(memory, t);
          ASSERT_TRUE(again);
          const model there = all(*again);
          if (partial && there.count(name) != 0) {
            const std::string &got = there.at(name);
            ASSERT_GE(got.size(), now.at(name).size());
            then[name] = then.at(name).substr(0, got.size());
            now = then;
          }
          ASSERT_TRUE(there == now || there == then) << shape.sector_size << " " << round;
          now = there;
          break;
        }
      }
      EXPECT_GT(done, 700U);
      EXPECT_EQ(memory->mistakes, 0U);
    }
  }
}

TEST(FlashFilesTest, SeesDamage) {
  const flash_geometry shape{512, 6, 4};
  const flash_memory memory(shape, 9U);
  tables t(6, 100);
  model m;
  {
    auto fs = opened(memory, t);
    ASSERT_TRUE(fs);
    for (const char letter : {'a', 'b', 'c'}) {
      const std::string name(1, letter);
      m[name] = text(300, m.size() * 1000);
      ASSERT_TRUE(fs->create(sv(name)) && append(*fs, name, m.at(name)));
    }
    ASSERT_TRUE(fs->check());
  }
  const auto good = memory->bytes;
  std::size_t noticed = 0;
  for (std::size_t at = 0; at < good.size(); at += 7) {
    memory->bytes = good;
    memory->bytes.at(at) ^= std::byte{0x10};
    auto fs = opened(memory, t);
    ASSERT_TRUE(fs);
    noticed += fs->check() ? 0U : 1U;
    for (const auto &[name, data] : m) { // what can be read is right
      const auto f = fs->find(sv(name));
      reloco::array<std::byte, 300> room{};
      const auto n = f ? fs->read(*f, 0, room.as_span()) : result<std::size_t>(reloco::unexpected(f.error()));
      if (n) {
        EXPECT_EQ(string_view::from_bytes(span<const std::byte>(room.as_span()).first(*n)), sv(data).substr(0, *n));
      }
    }
    // And it goes on.
    const auto f = fs->find("new");
    const auto made = f ? f : fs->create("new");
    ASSERT_TRUE(made);
    for (std::size_t i = 0; i < 20; ++i) {
      ASSERT_TRUE(fs->append(*made, sv(text(30)).as_bytes()));
    }
    EXPECT_EQ(content(*fs, *made).size(), 600U);
    memory->programmed.assign(memory->programmed.size(), false); // the simulation does not know of the old bytes
  }
  EXPECT_GT(noticed, 50U);
}

TEST(FlashFilesTest, RefusesImpossibleMemory) {
  tables t(4, 4);
  for (const flash_geometry &shape : {flash_geometry{256, 1, 1}, flash_geometry{128, 4, 1}, flash_geometry{512, 4, 3},
                                      flash_geometry{512, 4, 64}, flash_geometry{0, 4, 1}}) {
    const flash_memory memory(flash_geometry{512, 4, 1}, 1U);
    memory->shape = shape;
    EXPECT_EQ(opened(memory, t).error(), error::invalid_argument);
  }
}
