// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// compressed_set.hpp: what others wrote, and sets that change, against a bit for each number.
//
// Input: [which] then either the bytes of a set, or operations: [what] [block] [from: 2] [length: 2].
// Checked: what is read has its numbers in order, as many as it says, and is the same once written and read again; two
// sets that change and are joined hold what two models hold, whatever form their blocks have.

#include "fuzz_common.hpp"

#include <reloco/compressed_set.hpp>

#include <algorithm>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace {

using reloco::compressed_set;
constexpr std::uint32_t blocks = 2;
using model = std::bitset<blocks * 65536>;

void write_and_read(const compressed_set &s) {
  std::vector<std::byte> bytes(s.written_size());
  RELOCO_FUZZ_CHECK(s.write(bytes) == bytes.size());
  const auto back = compressed_set::try_read(bytes);
  RELOCO_FUZZ_CHECK(back.has_value() && *back == s);
}
void bytes_of_others(reloco::span<const std::byte> bytes) {
  auto s = compressed_set::try_read(bytes);
  if (!s) {
    return;
  }
  std::uint64_t n = 0;
  std::uint32_t before = 0;
  for (const std::uint32_t v : *s) {
    RELOCO_FUZZ_CHECK(n == 0 || v > before);
    before = v;
    ++n;
  }
  RELOCO_FUZZ_CHECK(n == s->size() && (n == 0 || s->last() == before));
  write_and_read(*s);
  auto copy = s->try_clone();
  RELOCO_FUZZ_CHECK(copy.has_value() && copy->try_optimize().has_value() && *copy == *s);
  write_and_read(*copy);
  RELOCO_FUZZ_CHECK(s->try_unite(*copy) == false && s->try_subtract(*copy) == (n != 0) && s->empty());
}
void operations(reloco_fuzz::input &in) {
  compressed_set a;
  compressed_set b;
  const auto ma = std::make_unique<model>();
  const auto mb = std::make_unique<model>();
  while (in.size() != 0) {
    const unsigned what = in.take_byte();
    compressed_set &s = what >= 128 ? b : a;
    model &m = what >= 128 ? *mb : *ma;
    const compressed_set &other = what >= 128 ? a : b;
    const model &mo = what >= 128 ? *ma : *mb;
    const std::uint32_t first = in.take_byte() % blocks * 65536U + in.take_u16();
    const std::uint32_t last = std::min<std::uint32_t>(blocks * 65536U - 1U, first + in.take_u16());
    switch (what % 10U) {
    case 0:
      RELOCO_FUZZ_CHECK(s.try_insert(first) == !m[first]);
      m.set(first);
      break;
    case 1:
      RELOCO_FUZZ_CHECK(s.try_remove(first) == m[first]);
      m.reset(first);
      break;
    case 2:
      RELOCO_FUZZ_CHECK(s.try_insert_range(first, last).has_value());
      for (std::uint32_t v = first; v <= last; ++v) {
        m.set(v);
      }
      break;
    case 3:
      RELOCO_FUZZ_CHECK(s.try_remove_range(first, last).has_value());
      for (std::uint32_t v = first; v <= last; ++v) {
        m.reset(v);
      }
      break;
    case 4: // many that are apart
      for (std::uint32_t v = first; v <= last; v += 3U + what / 32U) {
        RELOCO_FUZZ_CHECK(s.try_insert(v) == !m[v]);
        m.set(v);
      }
      break;
    case 5:
      RELOCO_FUZZ_CHECK(s.try_unite(other) == ((mo & ~m).any()));
      m |= mo;
      break;
    case 6:
      RELOCO_FUZZ_CHECK(s.count_common(other) == (m & mo).count());
      RELOCO_FUZZ_CHECK(s.try_intersect(other) == ((m & ~mo).any()));
      m &= mo;
      break;
    case 7:
      RELOCO_FUZZ_CHECK(s.try_subtract(other) == ((m & mo).any()));
      m &= ~mo;
      break;
    case 8:
      RELOCO_FUZZ_CHECK(s.try_toggle(other).has_value());
      m ^= mo;
      break;
    default:
      RELOCO_FUZZ_CHECK(s.try_optimize().has_value());
      break;
    }
    RELOCO_FUZZ_CHECK(s.size() == m.count());
    const auto seen = std::make_unique<model>();
    std::uint64_t n = 0;
    std::uint32_t before = 0;
    for (const std::uint32_t v : s) {
      RELOCO_FUZZ_CHECK(n == 0 || v > before);
      seen->set(v);
      if (n % 1000 == 0) {
        RELOCO_FUZZ_CHECK(s.nth(n) == v && s.count_below(v) == n && s.next(v) == v);
      }
      before = v;
      ++n;
    }
    RELOCO_FUZZ_CHECK(*seen == m && s.contains(first) == m[first]);
  }
  write_and_read(a);
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size);
  if (in.take_byte() % 2U == 0) {
    bytes_of_others(in.bytes());
  } else if (size < 300) {
    operations(in);
  }
  return 0;
}
