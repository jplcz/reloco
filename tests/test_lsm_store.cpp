// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// lsm_store.hpp, against a map, on a flash memory that loses power at every step in turn and counts what a driver must
// not do.

#include <gtest/gtest.h>

#include <reloco/lifetime.hpp>
#include <reloco/lsm_file.hpp>
#include <reloco/lsm_store.hpp>
#include <reloco/measured_allocator.hpp>
#include <reloco/random.hpp>
#include <reloco/string.hpp>
#include <reloco/value_ref.hpp>

#include "flash_sim.hpp"

#include <algorithm>
#include <cstdint>
#include <map>
#include <random>
#include <string>
#include <utility>
#include <vector>

#if RELOCO_HAS_POSIX_FD
#include <unistd.h>
#endif

namespace {

using reloco::error;
using reloco::flash_geometry;
using reloco::lsm_batch;
using reloco::lsm_settings;
using reloco::span;
using reloco::string_view;
using store = reloco::lsm_store<flash_sim_driver>;
using model = std::map<std::string, std::string>;

reloco::allocator_ref memory() { return reloco::default_allocator(); }
span<const std::byte> of(const std::string &s RELOCO_LIFETIMEBOUND) {
  return span<const char>(s.data(), s.size()).as_bytes();
}
std::string str(span<const std::byte> b) { return std::string(string_view::from_bytes(b).to_std()); }

lsm_settings small(std::size_t bytes = 2048) {
  lsm_settings s;
  s.memory = bytes;
  s.block_size = 256;
  s.runs = 2;
  s.growth = 3;
  return s;
}
reloco::result<store> opened(const flash_memory &m RELOCO_LIFETIMEBOUND, const lsm_settings &s = small()) {
  return store::open(flash_sim_driver(m), s, memory());
}
/** @brief All that is there, from @p from on. */
model all(store &s, const std::string &from = {}) {
  model out;
  auto at = s.scan(of(from));
  EXPECT_TRUE(at);
  std::string last;
  while (at) {
    const auto e = at->next();
    EXPECT_TRUE(e);
    if (!e || !e->has_value()) {
      break;
    }
    const std::string key = str((*e)->key);
    EXPECT_TRUE(out.empty() || last < key);
    out[key] = str((*e)->value);
    last = key;
  }
  return out;
}
void expect_finds(store &s, const model &m, reloco::xoshiro256ss &random, int count) {
  for (int i = 0; i < count; ++i) {
    const std::string key = "k" + std::to_string(random.next() % 700U);
    const auto v = s.find(of(key));
    ASSERT_TRUE(v);
    ASSERT_EQ(v->has_value(), m.count(key) == 1) << key;
    if (*v) {
      ASSERT_EQ(str(**v), m.at(key)) << key;
    }
  }
}
model from(const model &m, const std::string &key) {
  model out;
  for (const auto &[k, v] : m) {
    if (k >= key) {
      out[k] = v;
    }
  }
  return out;
}

/** @brief A disk with a cache: of what was written since the last `sync`, any part may be there after a loss of power.
 */
struct cached_disk {
  explicit cached_disk(const flash_geometry &geometry)
      : shape(geometry), bytes(shape.sector_size * shape.sector_count, '\0'), safe(bytes) {}
  struct piece {
    std::size_t at{0};
    std::string data;
  };
  flash_geometry shape;
  std::string bytes; ///< As the store sees it.
  std::string safe;  ///< What surely survives.
  std::vector<piece> open;
  std::size_t steps_left{~std::size_t{0}};
  bool off{false};

  [[nodiscard]] reloco::result<void> step() {
    off = off || steps_left-- == 0;
    return off ? reloco::unexpected(error::io_error) : reloco::result<void>();
  }
  void power_cycle(reloco::xoshiro256ss &random) {
    for (const piece &p : open) {
      for (std::size_t i = 0; i < p.data.size(); i += 512) { // in any parts
        if (random.next() % 2U == 0) {
          const std::string part = p.data.substr(i, 512);
          safe.replace(p.at + i, part.size(), part);
        }
      }
    }
    open.clear();
    bytes = safe;
    off = false;
    steps_left = ~std::size_t{0};
  }
};
using disk_cell = test_cell<cached_disk>;
class RELOCO_POINTER cached_driver {
public:
  explicit cached_driver(const disk_cell &disk RELOCO_LIFETIMEBOUND) noexcept : disk_(disk) {}
  [[nodiscard]] flash_geometry geometry() const noexcept { return (*disk_)->shape; }
  [[nodiscard]] reloco::result<void> read(std::size_t at, span<std::byte> out) noexcept {
    const std::string part = (*disk_)->bytes.substr(at, out.size());
    out.copy_from(of(part));
    return {};
  }
  [[nodiscard]] reloco::result<void> program(std::size_t at, span<const std::byte> data) noexcept {
    (*disk_)->open.push_back({at, str(data)});
    (*disk_)->bytes.replace(at, data.size(), str(data));
    return (*disk_)->step();
  }
  [[nodiscard]] reloco::result<void> erase(std::size_t) noexcept { return {}; }
  [[nodiscard]] reloco::result<void> sync() noexcept {
    RELOCO_RETURN_IF_ERROR((*disk_)->step());
    (*disk_)->safe = (*disk_)->bytes;
    (*disk_)->open.clear();
    return {};
  }

private:
  reloco::value_ref<const disk_cell> disk_;
};
template <typename Flash> model read_all(reloco::lsm_store<Flash> &s) {
  model out;
  auto at = s.scan();
  while (at) {
    const auto e = at->next();
    EXPECT_TRUE(e);
    if (!e || !e->has_value()) {
      break;
    }
    out[str((*e)->key)] = str((*e)->value);
  }
  return out;
}

const std::vector<flash_geometry> shapes{{1024, 80, 1}, {1024, 100, 32}, {4096, 40, 4}, {2048, 64, 8, std::byte{0}}};

} // namespace

TEST(LsmStore, AgainstAMap) {
  for (const flash_geometry &shape : shapes) {
    const flash_memory flash(shape, 1U);
    model m;
    reloco::xoshiro256ss random(shape.sector_size + shape.program_size);
    for (int round = 0; round < 12; ++round) {
      auto s = opened(flash);
      ASSERT_TRUE(s);
      ASSERT_EQ(all(*s), m);
      for (int i = 0; i < 700; ++i) {
        const std::string key = "k" + std::to_string(random.next() % 700U);
        if (random.next() % 4U == 0) {
          ASSERT_TRUE(s->remove(of(key)));
          m.erase(key);
        } else {
          const std::string value(random.next() % 50U, static_cast<char>('a' + i % 26));
          ASSERT_TRUE(s->put(of(key), of(value)));
          m[key] = value;
        }
      }
      if (round % 4 == 1) {
        while (s->maintain().value_or(false)) {
        }
      } else if (round % 4 == 2) {
        ASSERT_TRUE(s->compact());
        EXPECT_EQ(s->tables(0), 0U);
      } else if (round % 4 == 3) {
        ASSERT_TRUE(s->flush());
      }
      ASSERT_EQ(all(*s), m);
      const std::string key = "k" + std::to_string(random.next() % 700U);
      ASSERT_EQ(all(*s, key), from(m, key));
      expect_finds(*s, m, random, 300);
    }
    EXPECT_EQ(flash->mistakes, 0U);
    std::size_t most = 0;
    std::size_t least = ~std::size_t{0};
    for (const std::size_t n : flash->erases) {
      most = std::max(most, n);
      least = std::min(least, n);
    }
    EXPECT_LE(most, least * 3U + 8U); // they wear nearly alike
  }
}

TEST(LsmStore, WhatComesInOrderIsNotMerged) {
  const flash_memory flash(flash_geometry{1024, 200, 4}, 2U);
  auto s = opened(flash);
  ASSERT_TRUE(s);
  for (int i = 0; i < 2000; ++i) {
    const std::string key = std::to_string(100000 + i);
    ASSERT_TRUE(s->put(of(key), of("value of " + key)));
  }
  ASSERT_TRUE(s->flush());
  EXPECT_EQ(s->tables(0), 0U);
  std::size_t erased = 0;
  for (const std::size_t n : flash->erases) {
    erased += n;
  }
  EXPECT_LT(erased, 350U); // the log, and each table once: 100 and 60, and lists
  EXPECT_EQ(all(*s).size(), 2000U);
}

TEST(LsmStore, KeysAndValuesOfAllSizes) {
  const flash_memory flash(flash_geometry{4096, 200, 4}, 3U);
  auto s = opened(flash, small(8192));
  ASSERT_TRUE(s);
  model m;
  reloco::xoshiro256ss random(4);
  ASSERT_EQ(s->max_key(), 256U);
  for (int i = 0; i < 300; ++i) {
    const std::string key(random.next() % 257U, static_cast<char>(random.next() % 3U * 127U));
    const std::size_t most = s->max_value(key.size());
    const std::string value(random.next() % 8U == 0 ? most : random.next() % 200U, static_cast<char>('0' + i % 70));
    ASSERT_TRUE(s->put(of(key), of(value))) << key.size() << " " << value.size();
    m[key] = value;
    ASSERT_EQ(s->put(of(key), of(std::string(most + 1, 'x'))).error(), error::capacity_exceeded);
  }
  ASSERT_EQ(s->put(of(std::string(257, 'x')), {}).error(), error::capacity_exceeded);
  ASSERT_EQ(all(*s), m);
  ASSERT_TRUE(s->compact());
  ASSERT_EQ(all(*s), m);
  auto again = opened(flash, small(4096)); // with other settings
  ASSERT_TRUE(again);
  ASSERT_EQ(all(*again), m);
  reloco::array<std::byte, 4> part{};
  ASSERT_TRUE(again->put(of("long"), of("123456")));
  EXPECT_EQ(again->get(of("long"), part.as_span()).value(), 6U);
  EXPECT_EQ(str(part.as_span()), "1234");
  EXPECT_EQ(again->get(of("none"), part.as_span()).error(), error::not_found);
  EXPECT_EQ(flash->mistakes, 0U);
}

// Batches change several keys at once. After a loss of power at any step there is a state after one of them, not older
// than the last one that was confirmed.
TEST(LsmStore, SurvivesALossOfPowerAtEveryStep) {
  for (const bool ecc : {false, true}) {
    const flash_memory flash(flash_geometry{1024, 60, 8}, 5U);
    flash->ecc = ecc;
    model m;
    model next; // with the batch that was cut short
    reloco::xoshiro256ss random(ecc ? 6 : 7);
    std::uint64_t cut = 0;
    for (std::size_t round = 0; round < 1500; ++round) {
      flash->off = false;
      flash->steps_left = ~std::size_t{0};
      auto s = opened(flash, small(1024));
      ASSERT_TRUE(s) << round;
      const model there = all(*s);
      ASSERT_TRUE(there == m || there == next) << round;
      m = there;
      next = m;
      flash->steps_left = random.next() % 2500U;
      while (!flash->off) {
        lsm_batch batch(memory());
        next = m;
        for (std::uint64_t n = 1 + random.next() % 4U; n != 0; --n) {
          const std::string key = "k" + std::to_string(random.next() % 200U);
          if (random.next() % 4U == 0) {
            ASSERT_TRUE(batch.remove(of(key)));
            next.erase(key);
          } else {
            const std::string value = std::to_string(round) + std::string(random.next() % 40U, 'v');
            ASSERT_TRUE(batch.put(of(key), of(value)));
            next[key] = value;
          }
        }
        if (s->write(batch)) {
          m = next;
        } else {
          ASSERT_TRUE(flash->off);
          ++cut;
          EXPECT_EQ(s->put(of("a"), of("b")).error(), error::state_not_recoverable);
          EXPECT_EQ(s->find(of("a")).error(), error::state_not_recoverable);
        }
      }
    }
    EXPECT_GT(cut, 1400U);
    EXPECT_EQ(flash->mistakes, 0U);
  }
}

// With `sync` off the last batches may be gone, but what is there is the state after one of them.
TEST(LsmStore, SurvivesADiskWithACache) {
  for (const bool sync : {true, false}) {
    const disk_cell disk(flash_geometry{1024, 60, 1});
    lsm_settings settings = small(1024);
    settings.sync = sync;
    reloco::xoshiro256ss random(sync ? 20 : 21);
    std::vector<model> states(1); // from the last one that is safe on
    std::size_t lost = 0;
    for (int round = 0; round < 500; ++round) {
      disk->power_cycle(random);
      auto s = reloco::lsm_store<cached_driver>::open(cached_driver(disk), settings, memory());
      ASSERT_TRUE(s) << round;
      const model there = read_all(*s);
      std::size_t gone = 0; // how many batches
      while (gone < states.size() && states.at(states.size() - 1 - gone) != there) {
        ++gone;
      }
      ASSERT_LT(gone, states.size()) << round;
      lost += gone > 1 ? 1U : 0U;
      states.assign(1, there);
      disk->steps_left = random.next() % 300U;
      model m = there;
      for (int i = 0; !disk->off; ++i) {
        lsm_batch batch(memory());
        for (std::uint64_t n = 1 + random.next() % 3U; n != 0; --n) {
          const std::string key = "k" + std::to_string(random.next() % 150U);
          const std::string value =
              std::to_string(round) + " " + std::to_string(i) + std::string(random.next() % 30U, 'v');
          ASSERT_TRUE(batch.put(of(key), of(value)));
          m[key] = value;
        }
        const bool done = s->write(batch).has_value();
        states.push_back(m);
        if (done && (sync || (i % 20 == 19 && (i % 40 == 19 ? s->sync() : s->flush())))) { // both make it safe
          states.assign(1, m);
        }
      }
    }
    EXPECT_EQ(lost > 50, !sync) << lost; // else this test says nothing
  }
}

TEST(LsmStore, AFullMemory) {
  const flash_memory flash(flash_geometry{1024, 64, 4}, 8U);
  auto s = opened(flash);
  ASSERT_TRUE(s);
  model m;
  for (int i = 0; i < 3000; ++i) {
    const std::string key = "k" + std::to_string(i * 7919 % 3000);
    const auto r = s->put(of(key), of(std::string(20, 'x')));
    if (!r) {
      ASSERT_EQ(r.error(), error::no_space);
      break;
    }
    m[key] = std::string(20, 'x');
  }
  EXPECT_GT(m.size(), 700U); // of 64 KiB, with some 30 bytes each
  ASSERT_LT(m.size(), 3000U);
  EXPECT_EQ(all(*s), m);
  auto t = opened(flash);
  ASSERT_TRUE(t);
  EXPECT_EQ(all(*t), m);
  // Removing works, and makes room.
  model left;
  int i = 0;
  for (const auto &[k, v] : m) {
    if (++i % 2 == 0) {
      ASSERT_TRUE(t->remove(of(k))) << i;
    } else {
      left[k] = v;
    }
  }
  EXPECT_EQ(all(*t), left);
  ASSERT_TRUE(t->compact());
  for (i = 0; i < 100; ++i) {
    const std::string key = "new" + std::to_string(i);
    ASSERT_TRUE(t->put(of(key), of("value")));
    left[key] = "value";
  }
  EXPECT_EQ(all(*t), left);
  EXPECT_EQ(flash->mistakes, 0U);
}

TEST(LsmStore, DamageIsFound) {
  const flash_geometry shape{1024, 60, 4};
  const flash_memory flash(shape, 9U);
  model m;
  {
    auto s = opened(flash);
    ASSERT_TRUE(s);
    for (int i = 0; i < 600; ++i) {
      const std::string key = "k" + std::to_string(i * 7919 % 400);
      ASSERT_TRUE(s->put(of(key), of(key + " " + std::to_string(i))));
      m[key] = key + " " + std::to_string(i);
    }
    ASSERT_TRUE(s->flush());
  }
  const std::vector<std::byte> good = flash->bytes;
  reloco::xoshiro256ss random(10);
  int found = 0;
  for (int round = 0; round < 1500; ++round) {
    flash->bytes = good;
    flash->bytes.at(random.next() % good.size()) ^= static_cast<std::byte>(1U + random.next() % 255U);
    auto s = opened(flash);
    if (!s) {
      ASSERT_EQ(s.error(), error::bad_message);
      ++found;
      continue;
    }
    auto at = s->scan();
    model there;
    while (at) {
      const auto e = at->next();
      if (!e) {
        ASSERT_EQ(e.error(), error::bad_message);
        at = reloco::unexpected(e.error());
        break;
      }
      if (!e->has_value()) {
        break;
      }
      there[str((*e)->key)] = str((*e)->value);
    }
    if (at) {
      ASSERT_EQ(there, m) << round; // it was in a sector that is free
    } else {
      ++found;
    }
  }
  EXPECT_GT(found, 200);
}

TEST(LsmStore, WithoutMemory) {
  const flash_memory flash(flash_geometry{1024, 64, 4}, 11U);
  model m;
  int failed = 0;
  reloco::xoshiro256ss random(12);
  for (std::size_t limit = 200; limit < 24000; limit += 150) {
    reloco::measured_allocator few("few", memory(), limit);
    auto s = store::open(flash_sim_driver(flash), small(), few.ref());
    if (!s) {
      ASSERT_EQ(s.error(), error::allocation_failed);
      ++failed;
      continue;
    }
    for (int i = 0; i < 60; ++i) {
      const std::string key = "k" + std::to_string(random.next() % 100U);
      const std::string value = std::to_string(limit) + " " + std::to_string(i);
      if (s->put(of(key), of(value))) {
        m[key] = value;
      } else {
        ++failed;
      }
    }
    auto again = opened(flash);
    ASSERT_TRUE(again);
    ASSERT_EQ(all(*again), m);
  }
  EXPECT_GT(failed, 100);
  EXPECT_EQ(flash->mistakes, 0U);
}

TEST(LsmStore, RefusesWhatItCannotUse) {
  for (const flash_geometry &shape : {flash_geometry{1024, 5, 4}, flash_geometry{256, 200, 4}}) {
    const flash_memory flash(shape, 1U);
    EXPECT_EQ(opened(flash).error(), error::invalid_argument);
  }
  const flash_memory flash(flash_geometry{1024, 64, 4}, 1U);
  {
    auto s = opened(flash);
    ASSERT_TRUE(s && s->put(of("a"), of("b")));
  }
  flash->shape.sector_count = 60; // another geometry
  EXPECT_EQ(opened(flash).error(), error::invalid_argument);
}

#if RELOCO_HAS_POSIX_FD
TEST(LsmStore, InAFile) {
  const std::string name = ::testing::TempDir() + "reloco_test_lsm" + std::to_string(std::random_device{}());
  auto path = reloco::string::try_create(string_view(name.data(), name.size()));
  ASSERT_TRUE(path);
  reloco::fd_open_options options;
  options.read = options.write = options.create = true;
  model m;
  for (int round = 0; round < 3; ++round) {
    auto file = reloco::owned_c_fd::open(*path, options);
    ASSERT_TRUE(file);
    lsm_settings settings;
    settings.memory = 16384;
    settings.sync = round == 1;
    auto s =
        reloco::lsm_store<reloco::lsm_file>::open(reloco::lsm_file(std::move(*file), 16384, 400), settings, memory());
    ASSERT_TRUE(s);
    ASSERT_EQ(read_all(*s), m);
    for (int i = 0; i < (round == 1 ? 50 : 5000); ++i) {
      const std::string key = std::to_string(i * 7919 % 4001);
      const std::string value = std::to_string(round) + std::string(20, 'x');
      ASSERT_TRUE(s->put(of(key), of(value)));
      m[key] = value;
    }
    ASSERT_EQ(read_all(*s), m);
  }
  RELOCO_UNSAFE("test code: the path is NUL-terminated and alive for the call") { ::unlink(path->unsafe_c_str()); }
}
#endif
