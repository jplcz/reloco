// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// flash_log.hpp against a std::map, on memory that loses power, and on memory with anything in it.
//
// Input: [mode] then operations of 3 bytes, or for mode bit 7 what is in the memory. mode bits 0-1: the program size;
// bits 2-3: the number of sectors; bit 4: error correction. An operation: [kind] [size] [steps].
// Checked: after each operation, and after each loss of power, the records are the newest of the model, in order, but
// that the one cut short may or may not be there; no unit is programmed twice between erases.

#include "../tests/flash_sim.hpp"
#include "fuzz_common.hpp"

#include <reloco/flash_log.hpp>

#include <algorithm>
#include <map>
#include <string>

namespace {

using reloco::span;
using reloco::string_view;
using log_type = reloco::flash_log<flash_sim_driver>;
using model = std::map<std::uint64_t, std::string>;

model from(log_type &l, reloco::flash_log_position at) {
  model out;
  reloco::array<std::byte, 256> room{};
  for (;;) {
    const auto r = l.next(at, room.as_span());
    RELOCO_FUZZ_CHECK_OK(r);
    if (!r->has_value()) {
      return out;
    }
    RELOCO_FUZZ_CHECK((*r)->size == (*r)->data.size() && (out.empty() || out.rbegin()->first < (*r)->number));
    const auto text = string_view::from_bytes((*r)->data);
    out[(*r)->number] = std::string(text.begin(), text.end());
  }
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
  if ((mode & 128U) != 0) {
    const auto rest = in.bytes();
    std::copy(rest.begin(), rest.begin() + static_cast<std::ptrdiff_t>(std::min(rest.size(), memory->bytes.size())),
              memory->bytes.begin());
    auto l = log_type::open(flash_sim_driver(memory));
    RELOCO_FUZZ_CHECK_OK(l);
    (void)l->find(size);
    const auto n = l->append(string_view("value").as_bytes());
    if (n) {
      const auto at = l->find(*n);
      RELOCO_FUZZ_CHECK_OK(at);
      RELOCO_FUZZ_CHECK(from(*l, *at).count(*n) == 1);
    }
    RELOCO_FUZZ_CHECK(memory->mistakes == 0);
    return 0;
  }
  auto l = log_type::open(flash_sim_driver(memory));
  RELOCO_FUZZ_CHECK_OK(l);
  model expected;
  while (in.size() != 0) {
    const unsigned op = in.take_byte();
    const std::string text(1 + in.take_byte() % l->max_record(), static_cast<char>('a' + op % 26U));
    const unsigned steps = in.take_byte();
    if ((op & 4U) != 0) {
      memory->steps_left = steps % 64U;
    }
    const std::uint64_t number = l->next_number();
    bool done = false;
    const bool clear = (op & 0xF0U) == 0x30U;
    if (clear) {
      done = l->clear().has_value();
      if (done) {
        expected.clear();
      }
    } else {
      const auto n = l->append(string_view(text.data(), text.size()).as_bytes());
      done = n.has_value();
      RELOCO_FUZZ_CHECK(!done || *n == number);
      if (done) {
        expected[number] = text;
      }
    }
    memory->steps_left = ~std::size_t{0};
    if (memory->off) {
      RELOCO_FUZZ_CHECK(!done);
      memory->off = false;
      auto again = log_type::open(flash_sim_driver(memory));
      RELOCO_FUZZ_CHECK_OK(again);
      l = std::move(again);
    } else {
      RELOCO_FUZZ_CHECK(done);
    }
    const model now = from(*l, {});
    if (!done && !clear && now.count(number) != 0) {
      expected[number] = text;
    }
    // The newest are there: a sector goes only when another one has begun.
    RELOCO_FUZZ_CHECK(now.size() <= expected.size() && (done == false || clear || now.count(number) == 1));
    while (now.size() < expected.size()) {
      expected.erase(expected.begin());
    }
    RELOCO_FUZZ_CHECK(now == expected);
    const std::uint64_t some = l->next_number() - std::min<std::uint64_t>(l->next_number(), steps % 16U);
    const auto at = l->find(some);
    RELOCO_FUZZ_CHECK_OK(at);
    model later = now;
    while (!later.empty() && later.begin()->first < some) {
      later.erase(later.begin());
    }
    RELOCO_FUZZ_CHECK(from(*l, *at) == later);
    RELOCO_FUZZ_CHECK(memory->mistakes == 0);
  }
  return 0;
}
