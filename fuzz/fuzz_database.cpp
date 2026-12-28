// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// database.hpp against a std::map, on a disk that loses power, and on a disk that was tampered with.
//
// Input: [mode] then operations of 4 bytes. mode bits 0-1: the pages in memory; bit 2: the size of the log; bit 7: in
// the end some pages are changed, and get a CRC that is right. An operation: [kind] [key] [size] [steps]. Checked: what
// is there is the state after a transaction, not older than the last durable one; pages are not lost; whatever is on
// the disk, nothing but errors or wrong values come of it.

#include "../tests/disk_sim.hpp"
#include "fuzz_common.hpp"

#include <reloco/database.hpp>

#include <algorithm>
#include <map>
#include <string>
#include <vector>

namespace {

using reloco::span;
using reloco::string_view;
using database = reloco::database<disk_sim_driver>;
using model = std::map<std::string, std::string>;

span<const std::byte> raw(const std::string &s) { return string_view(s.data(), s.size()).as_bytes(); }
std::string str(span<const std::byte> s) {
  const string_view v = string_view::from_bytes(s);
  return std::string(v.begin(), v.end());
}

model all(database &db) {
  model out;
  std::byte key[128];
  std::byte value[4096];
  reloco::database_cursor at{span<std::byte>(key)};
  std::string last;
  for (;;) {
    const auto e = db.next(at, span<std::byte>(value));
    RELOCO_FUZZ_CHECK_OK(e);
    if (!e->has_value()) {
      return out;
    }
    const std::string k = str((*e)->key);
    RELOCO_FUZZ_CHECK((*e)->size == (*e)->value.size() && (out.empty() || last < k));
    out[k] = str((*e)->value);
    last = k;
  }
}

std::string key_of(unsigned a, unsigned op) {
  return std::to_string(a % 64U) + std::string((op & 8U) != 0 ? 80 : 0, 'k');
}

/** Reads and changes a database that may have anything in it. */
void use_damaged(const disk_memory &disk, span<std::byte> memory) {
  auto db = database::open(disk_sim_driver(disk), memory);
  if (!db) {
    return;
  }
  std::byte key[128];
  std::byte value[64];
  reloco::database_cursor at{span<std::byte>(key)};
  for (int i = 0; i < 300; ++i) {
    const auto e = db->next(at, span<std::byte>(value));
    if (!e || !e->has_value()) {
      break;
    }
  }
  for (unsigned i = 0; i < 64; ++i) {
    auto tx = db->begin();
    if (!tx) {
      break;
    }
    const std::string k = key_of(i, i);
    (void)tx->get(raw(k), span<std::byte>(value));
    if (i % 2 == 0) {
      (void)tx->put(raw(k), raw(std::string(i * 13, 'x')));
    } else {
      (void)tx->remove(raw(k));
    }
    if (i % 4 < 2) {
      (void)std::move(*tx).commit();
    }
  }
}

} // namespace

namespace {

/** One transaction. @p states are those that may be on the disk; the last one is the state now. */
void change(database &db, const disk_memory &disk, reloco_fuzz::input &in, std::vector<model> &states) {
  model now = states.back();
  unsigned op = 0;
  bool good = true;
  auto tx = db.begin();
  RELOCO_FUZZ_CHECK_OK(tx);
  do {
    op = in.take_byte();
    const std::string key = key_of(in.take_byte(), op);
    const std::size_t length = in.take_byte() * ((op & 16U) != 0 ? 10U : 1U);
    const unsigned steps = in.take_byte();
    if ((op & 0xE0U) == 0xE0U) {
      disk->steps_left = steps;
    }
    if ((op & 1U) != 0) {
      const auto r = tx->remove(raw(key));
      good = r.has_value();
      RELOCO_FUZZ_CHECK(!good || *r == (now.erase(key) == 1));
    } else {
      const std::string value(length, static_cast<char>('a' + op % 26U));
      good = tx->put(raw(key), raw(value)).has_value();
      now[key] = value;
    }
  } while (good && (op & 6U) != 0 && in.size() >= 4);
  if ((op & 0xE0U) == 0x20U) {
    return; // undone
  }
  const bool durable = (op & 0xE0U) != 0x40U;
  const auto done = std::move(*tx).commit(durable ? reloco::database_commit::durable : reloco::database_commit::quick);
  RELOCO_FUZZ_CHECK(good || !done);
  if (done && durable) {
    states.clear();
  }
  if (done || (good && disk->off)) {
    states.push_back(now);
  }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  if (size > 2048) {
    return 0;
  }
  reloco_fuzz::input in(data, size);
  const unsigned mode = in.take_byte();
  const disk_memory disk(std::size_t{300} * 512, mode);
  const reloco::database_shape shape{512, (mode & 4U) != 0 ? 24U : 60U};
  std::vector<std::byte> room(shape.memory_size(4 + 5 * (mode & 3U)));
  const span<std::byte> memory(room.data(), room.size());
  RELOCO_FUZZ_CHECK_OK(database::create(disk_sim_driver(disk), shape, memory));
  std::vector<model> states{model{}};
  while (in.size() >= 4) {
    auto db = database::open(disk_sim_driver(disk), memory);
    RELOCO_FUZZ_CHECK_OK(db);
    const model found = all(*db);
    RELOCO_FUZZ_CHECK(db->size() == found.size());
    RELOCO_FUZZ_CHECK(std::find(states.begin(), states.end(), found) != states.end());
    states.assign(1, found);
    while (in.size() >= 4 && !disk->off) {
      change(*db, disk, in, states);
      if (!disk->off) {
        disk->steps_left = ~std::size_t{0};
        RELOCO_FUZZ_CHECK(all(*db) == states.back());
      }
    }
    disk->power_cycle();
  }
  if ((mode & 128U) != 0) {
    for (unsigned i = 0; i < 12; ++i) {
      const std::size_t at = 512 * (3 + disk->random() % 120);
      const std::size_t to = disk->random() % 4 != 0 ? disk->random() % 40 : disk->random() % 496;
      disk->bytes.at(at + to) = static_cast<std::byte>(disk->random() % 8 != 0 ? disk->random() % 16 : disk->random());
      const span<std::byte> page = span<std::byte>(disk->bytes.data(), disk->bytes.size()).subspan(at, 512);
      reloco::detail::db_page p(page);
      (void)p.seal(p.number(), p.generation(), p.previous());
    }
    use_damaged(disk, memory);
  }
  RELOCO_FUZZ_CHECK(disk->mistakes == 0);
  return 0;
}
