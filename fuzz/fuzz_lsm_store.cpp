// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// lsm_store.hpp against a map: changes, merging, loss of power at any step, and damage, which must be found or not
// matter.

#include "fuzz_common.hpp"

#include <reloco/lsm_store.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace {

using reloco::span;
using reloco::string_view;

constexpr std::size_t sector = 512;
constexpr std::size_t sectors = 48;

struct memory {
  std::vector<std::byte> bytes = std::vector<std::byte>(sector * sectors, std::byte{0xFF});
  std::size_t steps = ~std::size_t{0};

  [[nodiscard]] bool step() { return steps != 0 && --steps != 0; }
};
struct driver {
  memory *m;
  [[nodiscard]] reloco::flash_geometry geometry() const noexcept { return {sector, sectors, 4, std::byte{0xFF}}; }
  [[nodiscard]] reloco::result<void> read(std::size_t at, span<std::byte> out) noexcept {
    RELOCO_FUZZ_CHECK(at <= m->bytes.size() && out.size() <= m->bytes.size() - at);
    for (std::size_t i = 0; i < out.size(); ++i) {
      out[i] = m->bytes[at + i];
    }
    return {};
  }
  [[nodiscard]] reloco::result<void> program(std::size_t at, span<const std::byte> data) noexcept {
    RELOCO_FUZZ_CHECK(at % 4 == 0 && data.size() % 4 == 0 && at / sector == (at + data.size() - 1) / sector);
    for (std::size_t i = 0; i < data.size(); i += 4) {
      if (!m->step()) {
        return reloco::unexpected(reloco::error::io_error);
      }
      for (std::size_t k = i; k < i + 4; ++k) {
        RELOCO_FUZZ_CHECK(m->bytes[at + k] == std::byte{0xFF}); // each once
        m->bytes[at + k] = data[k];
      }
    }
    return {};
  }
  [[nodiscard]] reloco::result<void> erase(std::size_t s) noexcept {
    if (!m->step()) {
      return reloco::unexpected(reloco::error::io_error);
    }
    std::fill_n(m->bytes.begin() + static_cast<std::ptrdiff_t>(s * sector), sector, std::byte{0xFF});
    return {};
  }
};

using model = std::map<std::string, std::string>;
using store = reloco::lsm_store<driver>;
span<const std::byte> of(const std::string &s) { return span<const char>(s.data(), s.size()).as_bytes(); }
std::string str(span<const std::byte> b) { return std::string(string_view::from_bytes(b).to_std()); }

reloco::result<store> opened(memory &m) {
  reloco::lsm_settings s;
  s.memory = 512;
  s.block_size = 64;
  s.runs = 2;
  s.growth = 2;
  return store::open(driver{&m}, s, reloco::default_allocator());
}
/** @brief Whether all could be read; then it is @p out. */
bool read_all(store &s, model &out) {
  out.clear();
  auto at = s.scan();
  while (at) {
    const auto e = at->next();
    if (!e) {
      RELOCO_FUZZ_CHECK(e.error() == reloco::error::bad_message);
      return false;
    }
    if (!e->has_value()) {
      return true;
    }
    RELOCO_FUZZ_CHECK(out.emplace(str((*e)->key), str((*e)->value)).second);
  }
  return false;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size);
  memory m;
  model now;
  model there;
  auto first = opened(m);
  RELOCO_FUZZ_CHECK(first);
  reloco::optional<store> s(std::move(*first));
  for (int steps = 0; steps < 400 && in.size() != 0; ++steps) {
    const std::uint8_t what = in.take_byte();
    model next = now;
    bool done = true;
    bool fits = true;
    switch (what % 16U) {
    case 0:
      done = s->flush().has_value();
      break;
    case 1:
      done = s->maintain().has_value();
      break;
    case 2:
      done = s->compact().has_value();
      break;
    case 3: // the power goes soon
      m.steps = 1U + in.take_u16() % 1024U;
      break;
    case 4: { // opened again
      auto again = opened(m);
      RELOCO_FUZZ_CHECK(again);
      s.emplace(std::move(*again));
      break;
    }
    case 5: {
      const std::string key(1, static_cast<char>(in.take_byte() % 64U));
      const auto v = s->find(of(key));
      RELOCO_FUZZ_CHECK(v && v->has_value() == (now.count(key) == 1));
      RELOCO_FUZZ_CHECK(!*v || str(**v) == now.at(key));
      break;
    }
    default: {
      reloco::lsm_batch batch(reloco::default_allocator());
      for (unsigned n = 1U + what / 64U; n != 0; --n) {
        const std::uint8_t k = in.take_byte();
        const std::uint8_t v = in.take_byte();
        const std::string key(1U + k / 64U, static_cast<char>(k % 64U));
        if (v % 4U == 0) {
          RELOCO_FUZZ_CHECK(batch.remove(of(key)));
          next.erase(key);
        } else {
          const std::string value(v / 2U, static_cast<char>(steps));
          RELOCO_FUZZ_CHECK(batch.put(of(key), of(value)));
          next[key] = value;
        }
      }
      const auto r = s->write(batch);
      fits = r || (r.error() != reloco::error::no_space && r.error() != reloco::error::capacity_exceeded);
      done = r || !fits;
      break;
    }
    }
    if (!done && m.steps != 0) {
      continue; // merging had no room
    }
    if (done) {
      now = fits ? next : now;
      continue;
    }
    m.steps = ~std::size_t{0};
    auto again = opened(m);
    RELOCO_FUZZ_CHECK(again);
    s.emplace(std::move(*again));
    RELOCO_FUZZ_CHECK(read_all(*s, there) && (there == now || there == next));
    now = there;
  }
  m.steps = ~std::size_t{0};
  auto again = opened(m);
  RELOCO_FUZZ_CHECK(again && read_all(*again, there) && there == now);
  // Damage.
  for (std::size_t i = 0; i < size; i += 3) {
    m.bytes[(data[i] * std::size_t{257} + i * 31U) % m.bytes.size()] ^= static_cast<std::byte>(data[size - 1U - i]);
    if (i % 24U == 0) {
      if (auto damaged = opened(m)) {
        (void)read_all(*damaged, there);
        (void)damaged->put(of("a"), of("b"));
        (void)damaged->compact();
      }
      auto last = opened(m);
      RELOCO_FUZZ_CHECK(last || last.error() == reloco::error::bad_message);
    }
  }
  return 0;
}
