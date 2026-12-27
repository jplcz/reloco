// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// flash_store.hpp against a std::map, on memory that loses power, and on memory with anything in it.
//
// Input: [mode] then operations of 3 bytes, or for mode bit 7 what is in the memory-> mode bits 0-1: the program size;
// bits 2-3: the number of sectors; bit 4: error correction. An operation: [kind and name] [size or steps] [seed].
// Checked: after each operation, and after each loss of power, the values are those of the model, but that the
// operation cut short may or may not have been done; no unit is programmed twice between erases. With anything in the
// memory, the store opens, reads and writes without going outside of it.

#include "../tests/flash_sim.hpp"
#include "fuzz_common.hpp"

#include <algorithm>
#include <map>
#include <string>
#include <vector>

namespace {

using reloco::span;
using reloco::string_view;
using store = reloco::flash_store<flash_sim_driver>;
using model = std::map<std::string, std::string>;

string_view sv(const std::string &s) { return {s.data(), s.size()}; }
std::string str(string_view s) { return {s.begin(), s.end()}; }

model all(store &s) {
  std::vector<std::pair<std::string, std::size_t>> names;
  RELOCO_FUZZ_CHECK_OK(
      s.for_each([&names](string_view name, std::size_t size) noexcept { names.emplace_back(str(name), size); }));
  model out;
  std::vector<std::byte> value(512);
  for (const auto &[name, size] : names) {
    const auto n = s.get(sv(name), span<std::byte>(value.data(), value.size()));
    RELOCO_FUZZ_CHECK(n && *n == size);
    RELOCO_FUZZ_CHECK(out.emplace(name, str(string_view::from_bytes(span<const std::byte>(value.data(), *n)))).second);
  }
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
  if ((mode & 128U) != 0) {
    const auto rest = in.bytes();
    std::copy(rest.begin(), rest.begin() + static_cast<std::ptrdiff_t>(std::min(rest.size(), memory->bytes.size())),
              memory->bytes.begin());
    auto s = store::open(flash_sim_driver(memory));
    RELOCO_FUZZ_CHECK_OK(s);
    model expected = all(*s);
    if (const auto put = s->put("new", string_view("value").as_bytes())) {
      expected["new"] = "value";
    }
    RELOCO_FUZZ_CHECK(all(*s) == expected && memory->mistakes == 0);
    return 0;
  }
  auto s = store::open(flash_sim_driver(memory));
  RELOCO_FUZZ_CHECK_OK(s);
  model expected;
  while (in.size() != 0) {
    const unsigned op = in.take_byte();
    const std::size_t number = in.take_byte();
    const unsigned seed = in.take_byte();
    const std::string name = "n" + std::string(op >> 3U & 15U, 'a') + std::to_string(op >> 7U);
    model after = expected;
    bool done = false;
    reloco::error e{};
    if ((op & 4U) != 0) {
      memory->steps_left = number % 64U;
    }
    if ((op & 3U) != 0) {
      const std::string value(std::min<std::size_t>(seed, s->max_value(name.size())),
                              static_cast<char>('a' + number % 26U));
      const auto r = s->put(sv(name), sv(value).as_bytes());
      done = static_cast<bool>(r);
      e = done ? e : r.error();
      after[name] = value;
    } else {
      const auto r = s->remove(sv(name));
      done = static_cast<bool>(r);
      e = done ? e : r.error();
      RELOCO_FUZZ_CHECK(!done || *r == (after.erase(name) != 0));
      after.erase(name);
    }
    memory->steps_left = ~std::size_t{0};
    if (memory->off) {
      RELOCO_FUZZ_CHECK(!done);
      memory->off = false;
      auto again = store::open(flash_sim_driver(memory));
      RELOCO_FUZZ_CHECK_OK(again);
      s = std::move(again);
      const model now = all(*s);
      RELOCO_FUZZ_CHECK(now == expected || now == after);
      expected = now;
    } else {
      RELOCO_FUZZ_CHECK(done || (e == reloco::error::no_space && (op & 3U) != 0)); // there is always room to remove
      if (done) {
        expected = std::move(after);
      }
      RELOCO_FUZZ_CHECK(all(*s) == expected);
    }
    RELOCO_FUZZ_CHECK(memory->mistakes == 0);
  }
  return 0;
}
