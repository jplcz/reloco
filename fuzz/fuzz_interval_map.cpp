// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// interval_map.hpp and prefix_table.hpp, against a table of all keys and a list of all prefixes.
//
// Input: [which] then operations: [what] [from] [size or length] [value].
// Checked: both always hold what the model holds; the entries of the map are sorted, apart and as few as can be; a
// change that does not fit changes nothing; the table takes as many prefixes as it promises.

#include "fuzz_common.hpp"

#include <reloco/array.hpp>
#include <reloco/interval_map.hpp>
#include <reloco/prefix_table.hpp>

#include <algorithm>
#include <cstdint>
#include <map>
#include <utility>

namespace {

void intervals(reloco_fuzz::input &in) {
  reloco::inline_interval_map<std::uint8_t, int, 12> m;
  reloco::array<int, 256> model{};
  while (in.size() != 0) {
    const unsigned what = in.take_byte();
    const std::uint8_t from = in.take_byte();
    const auto to = static_cast<std::uint8_t>(std::min(255U, from + unsigned{in.take_byte()}));
    const int value = static_cast<int>(what / 4U % 3U) + 1;
    const reloco::range_inclusive<std::uint8_t> keys{from, to};
    const bool used = std::any_of(model.begin() + from, model.begin() + to + 1, [](int v) { return v != 0; });
    const bool full = !std::any_of(model.begin() + from, model.begin() + to + 1, [](int v) { return v == 0; });
    RELOCO_FUZZ_CHECK(m.covers(keys) == full && m.overlapping(keys).empty() == !used);
    const auto done = what % 4U == 0   ? m.try_erase(keys)
                      : what % 4U == 1 ? m.try_insert(keys, value)
                                       : m.try_assign(keys, value);
    if (done) {
      RELOCO_FUZZ_CHECK(what % 4U != 1 || !used);
      std::fill(model.begin() + from, model.begin() + to + 1, what % 4U == 0 ? 0 : value);
    } else if (done.error() == reloco::error::already_exists) {
      RELOCO_FUZZ_CHECK(what % 4U == 1 && used);
    } else {
      RELOCO_FUZZ_CHECK(done.error() == reloco::error::capacity_exceeded && m.size() >= 11);
    }
    std::size_t runs = 0;
    for (unsigned i = 0; i < 256; ++i) {
      const auto e = m.find(static_cast<std::uint8_t>(i));
      RELOCO_FUZZ_CHECK((e.has_value() ? e->value : 0) == model[i]);
      runs += model[i] != 0 && (i == 0 || model[i - 1] != model[i]) ? 1U : 0U;
    }
    RELOCO_FUZZ_CHECK(m.size() == runs);
  }
}

void prefixes(reloco_fuzz::input &in) {
  constexpr std::size_t capacity = 10;
  reloco::inline_prefix_table<std::uint8_t, unsigned, capacity> t;
  std::map<std::pair<unsigned, std::uint8_t>, unsigned> model;
  while (in.size() != 0) {
    const unsigned what = in.take_byte();
    const std::uint8_t address = in.take_byte();
    const unsigned length = in.take_byte() % 9U;
    const std::uint8_t prefix = reloco::prefix_of(address, length);
    if (what % 3U == 0) {
      RELOCO_FUZZ_CHECK(t.erase(address, length) == (model.erase({length, prefix}) != 0));
    } else {
      const auto done = t.try_assign(address, length, what);
      RELOCO_FUZZ_CHECK(prefix == address || !done);
      if (done) {
        model[{length, address}] = what;
      } else if (prefix == address) {
        RELOCO_FUZZ_CHECK(done.error() == reloco::error::capacity_exceeded && model.size() >= capacity);
      }
    }
    RELOCO_FUZZ_CHECK(t.size() == model.size());
    for (unsigned i = 0; i < 256; ++i) {
      const auto asked = static_cast<std::uint8_t>(i);
      const auto got = t.find(asked);
      unsigned best = 99;
      unsigned value = 0;
      for (const auto &[key, v] : model) { // from the shortest on
        if (reloco::prefix_of(asked, key.first) == key.second) {
          best = key.first;
          value = v;
        }
      }
      RELOCO_FUZZ_CHECK(got.has_value() ? got->length == best && got->value == value : best == 99);
    }
  }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  if (size > 1U << 10U) {
    return 0;
  }
  reloco_fuzz::input in(data, size);
  if (in.take_byte() % 2U == 0) {
    intervals(in);
  } else {
    prefixes(in);
  }
  return 0;
}
