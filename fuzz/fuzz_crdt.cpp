// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// crdt.hpp and crdt_text.hpp: three people change a map and a text and send each other messages, some of them damaged
// or made up. What is refused changes nothing, what the callback is told gives the text, and good messages make all
// the same.

#include "fuzz_common.hpp"

#include <reloco/crdt.hpp>
#include <reloco/crdt_text.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace {

using bytes = reloco::vector<std::byte>;
using reloco::span;
using reloco::string_view;

reloco::allocator_ref memory() { return reloco::default_allocator(); }
std::string all_of(const reloco::crdt_text &t) {
  std::string s;
  t.for_each_part(0, t.size(), [&s](string_view part) { s += part.to_std(); });
  RELOCO_FUZZ_CHECK(s.size() == t.size());
  return s;
}
std::string all_of(const reloco::crdt_map &m) {
  std::string s;
  std::size_t n = 0;
  m.for_each([&s, &n](string_view k, span<const std::byte> v) {
    s += k.to_std();
    s += '=';
    s += string_view::from_bytes(v).to_std();
    s += ';';
    ++n;
  });
  RELOCO_FUZZ_CHECK(n == m.size());
  return s;
}
void damage(reloco_fuzz::input &in, bytes &b) {
  for (std::size_t n = in.take_byte() % 4U; n != 0 && !b.empty(); --n) {
    b[in.take_u16() % b.size()] = static_cast<std::byte>(in.take_byte());
  }
  b.truncate(b.size() - std::min<std::size_t>(b.size(), in.take_byte() % 3U));
}
void merge(reloco::crdt_text &t, const bytes &b) {
  std::string shown = all_of(t);
  const std::string before = shown;
  const auto r = t.try_merge(span<const std::byte>(b), [&shown](const reloco::crdt_text_change &c) noexcept {
    RELOCO_FUZZ_CHECK(c.at <= shown.size() && c.erased <= shown.size() - c.at);
    shown.replace(c.at, c.erased, std::string(c.inserted.to_std()));
  });
  RELOCO_FUZZ_CHECK(all_of(t) == (r ? shown : before));
}
void merge(reloco::crdt_map &m, const bytes &b) {
  const std::string before = all_of(m);
  if (!m.try_merge(span<const std::byte>(b))) {
    RELOCO_FUZZ_CHECK(all_of(m) == before);
  }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size);
  std::array<reloco::crdt_text, 3> texts{reloco::crdt_text(5, memory()), reloco::crdt_text(1, memory()),
                                         reloco::crdt_text(900, memory())};
  std::array<reloco::crdt_map, 3> maps{reloco::crdt_map(5, memory()), reloco::crdt_map(1, memory()),
                                       reloco::crdt_map(900, memory())};
  bool is_honest = true; // a made up message may give a letter that others know differently
  for (int steps = 0; steps < 200 && in.size() != 0; ++steps) {
    const std::uint8_t what = in.take_byte();
    reloco::crdt_text &t = texts[what % 3U];
    reloco::crdt_map &m = maps[what % 3U];
    const std::uint8_t other = in.take_byte() % 3U;
    const std::uint8_t a = in.take_byte();
    switch (what / 3U % 8U) {
    case 0:
    case 1: {
      const std::array<char, 3> text{static_cast<char>('a' + a % 26U), 'x', 'y'};
      RELOCO_FUZZ_CHECK(t.try_insert(in.take_u16() % (t.size() + 1U), string_view(text.data(), 1U + a % 3U)));
      break;
    }
    case 2: {
      const std::size_t at = in.take_u16() % (t.size() + 1U);
      RELOCO_FUZZ_CHECK(t.try_erase(at, at + std::min<std::size_t>(t.size() - at, a % 16U)));
      break;
    }
    case 3: {
      const auto v = texts[other].try_version(memory());
      bytes b;
      RELOCO_FUZZ_CHECK(v && t.try_encode_since(*v, b));
      if (a % 4U == 0) {
        damage(in, b);
        is_honest = false;
      }
      merge(texts[other], b);
      break;
    }
    case 4: {
      const std::array<char, 1> key{static_cast<char>('a' + a % 5U)};
      const string_view k(key.data(), 1);
      if (a >= 128) {
        RELOCO_FUZZ_CHECK(m.try_erase(k));
      } else {
        RELOCO_FUZZ_CHECK(m.try_set(k, span<const char>(key.data(), a / 64U).as_bytes()));
      }
      break;
    }
    case 5: {
      bytes b;
      RELOCO_FUZZ_CHECK(m.try_encode_since(maps[other].version(), b));
      if (a % 4U == 0) {
        damage(in, b);
        is_honest = false;
      }
      merge(maps[other], b);
      break;
    }
    case 6: {
      const auto anchor = t.anchor(a);
      const auto at = t.position(anchor);
      RELOCO_FUZZ_CHECK(at && *at == std::min<std::size_t>(a, t.size()));
      (void)texts[other].position(anchor);
      break;
    }
    default: { // something made up
      bytes b;
      (void)b.try_push_back(static_cast<std::byte>(a % 2U == 0 ? 0xC3 : 0xC2));
      (void)b.try_push_back(std::byte{1});
      for (std::size_t n = a; n != 0 && in.size() != 0; --n) {
        (void)b.try_push_back(static_cast<std::byte>(in.take_byte()));
      }
      merge(t, b);
      merge(m, b);
      is_honest = false;
    }
    }
  }
  if (!is_honest) {
    return 0;
  }
  for (std::size_t k = 0; k < 18; ++k) {
    const std::size_t to = k / 3U % 3U;
    const auto v = texts[to].try_version(memory());
    bytes text;
    bytes map;
    RELOCO_FUZZ_CHECK(v && texts[k % 3U].try_encode_since(*v, text) &&
                      maps[k % 3U].try_encode_since(maps[to].version(), map));
    RELOCO_FUZZ_CHECK(texts[to].try_merge(span<const std::byte>(text)) &&
                      maps[to].try_merge(span<const std::byte>(map)));
  }
  RELOCO_FUZZ_CHECK(all_of(texts[0]) == all_of(texts[1]) && all_of(texts[0]) == all_of(texts[2]));
  RELOCO_FUZZ_CHECK(all_of(maps[0]) == all_of(maps[1]) && all_of(maps[0]) == all_of(maps[2]));
  return 0;
}
