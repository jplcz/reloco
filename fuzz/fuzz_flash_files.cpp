// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// flash_files.hpp against a std::map, on memory that loses power, and on memory with anything in it.
//
// Input: [mode] then operations of 4 bytes, or for mode bit 7 what is in the memory. mode bits 0-1: the program size;
// bits 2-3: the number of sectors; bit 4: error correction. An operation: [kind and file] [other file] [size] [steps].
// Checked: after each loss of power, the files are those of the model, but that the last operation may or may not have
// happened, or for a long append, a part of it; no unit is programmed twice between erases; removing always works.

#include "../tests/flash_sim.hpp"
#include "fuzz_common.hpp"

#include <reloco/flash_files.hpp>

#include <algorithm>
#include <map>
#include <string>

namespace {

using reloco::span;
using reloco::string_view;
using files = reloco::flash_files<flash_sim_driver>;
using model = std::map<std::string, std::string>;

struct tables {
  reloco::array<reloco::flash_file_slot, 6> slots{};
  reloco::array<reloco::flash_file_extent, 40> extents{};
};
string_view sv(const std::string &s) { return {s.data(), s.size()}; }

model all(files &fs) {
  model out;
  reloco::array<char, 255> name{};
  reloco::array<std::byte, 200> part{};
  reloco::flash_file at;
  for (;;) {
    const auto f = fs.next(at, name.as_span());
    RELOCO_FUZZ_CHECK_OK(f);
    if (!f->has_value()) {
      break;
    }
    at = (*f)->file;
    const std::string key((*f)->name.begin(), (*f)->name.end());
    RELOCO_FUZZ_CHECK(out.count(key) == 0);
    std::string &text = out[key];
    for (;;) {
      const auto n = fs.read(at, static_cast<std::uint32_t>(text.size()), part.as_span());
      RELOCO_FUZZ_CHECK_OK(n);
      if (*n == 0) {
        break;
      }
      const auto more = string_view::from_bytes(part.as_span().first(*n));
      text.append(more.begin(), more.end());
    }
    RELOCO_FUZZ_CHECK(text.size() == (*f)->size);
  }
  RELOCO_FUZZ_CHECK(out.size() == fs.file_count());
  return out;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  if (size > 4096) {
    return 0;
  }
  reloco_fuzz::input in(data, size);
  const unsigned mode = in.take_byte();
  static constexpr std::size_t units[] = {1, 4, 8, 32};
  const flash_memory memory(reloco::flash_geometry{256, 2U + (mode >> 2U & 3U), units[mode & 3U]}, mode);
  memory->ecc = (mode & 16U) != 0;
  tables t;
  if ((mode & 128U) != 0) {
    const auto rest = in.bytes();
    std::copy(rest.begin(), rest.begin() + static_cast<std::ptrdiff_t>(std::min(rest.size(), memory->bytes.size())),
              memory->bytes.begin());
    auto fs = files::open(flash_sim_driver(memory), t.slots.as_span(), t.extents.as_span());
    if (fs) {
      const auto f = fs->create("name");
      (void)(f ? fs->append(*f, string_view("value").as_bytes()) : reloco::result<void>());
      (void)fs->check();
      reloco::array<std::byte, 50> room{};
      reloco::array<char, 255> name{};
      reloco::flash_file at;
      for (;;) {
        const auto each = fs->next(at, name.as_span());
        if (!each || !each->has_value()) {
          break;
        }
        at = (*each)->file;
        (void)fs->read(at, static_cast<std::uint32_t>(size), room.as_span());
      }
    }
    return 0;
  }
  auto fs = files::open(flash_sim_driver(memory), t.slots.as_span(), t.extents.as_span());
  RELOCO_FUZZ_CHECK_OK(fs);
  model now;
  while (in.size() != 0) {
    const unsigned op = in.take_byte();
    const std::string name(1 + (op & 7U) % 5U, 'n');
    const std::string other(1 + in.take_byte() % 5U, 'n');
    const std::string text(in.take_byte(), static_cast<char>('a' + now.size() + op % 16U));
    const unsigned steps = in.take_byte();
    const auto f = fs->find(sv(name));
    RELOCO_FUZZ_CHECK(f.has_value() == (now.count(name) != 0));
    if ((op & 8U) != 0) {
      memory->steps_left = steps;
    }
    model then = now;
    reloco::result<void> r;
    bool partial = false;
    const unsigned what = op >> 4U;
    if (!f) {
      const auto made = fs->create(sv(name));
      r = made ? reloco::result<void>() : reloco::result<void>(reloco::unexpected(made.error()));
      then[name] = "";
    } else if (what < 10) {
      partial = text.size() > fs->max_whole();
      r = fs->append(*f, sv(text).as_bytes());
      then[name] += text;
    } else if (what < 13) {
      r = fs->rename(*f, sv(other));
      if (name != other) {
        then[other] = then[name];
        then.erase(name);
      }
    } else {
      r = fs->remove(*f);
      then.erase(name);
      RELOCO_FUZZ_CHECK(r || memory->off);
    }
    if (r) {
      now = then;
    } else if (!memory->off) {
      RELOCO_FUZZ_CHECK(r.error() == reloco::error::no_space || r.error() == reloco::error::capacity_exceeded);
      if (partial) {
        now[name] = then[name].substr(0, fs->size(*f).value_or(0));
      }
    }
    const bool cut = memory->off;
    memory->off = false;
    memory->steps_left = ~std::size_t{0};
    if (!cut) {
      RELOCO_FUZZ_CHECK(all(*fs) == now);
      continue;
    }
    fs = files::open(flash_sim_driver(memory), t.slots.as_span(), t.extents.as_span());
    RELOCO_FUZZ_CHECK_OK(fs);
    const model there = all(*fs);
    if (!r && partial && there.count(name) != 0) {
      const std::string &got = there.at(name);
      RELOCO_FUZZ_CHECK(got.size() >= now[name].size() && got.size() <= then[name].size());
      then[name].resize(got.size());
      now = then;
    }
    RELOCO_FUZZ_CHECK(there == now || (!r && there == then));
    now = there;
  }
  RELOCO_FUZZ_CHECK(memory->mistakes == 0);
  return 0;
}
