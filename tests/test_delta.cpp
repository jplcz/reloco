// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// delta.hpp: patches between versions that differ like programs do, and patches that are damaged.

#include <gtest/gtest.h>

#include "flash_sim.hpp"

#include <reloco/array.hpp>
#include <reloco/crc.hpp>
#include <reloco/delta.hpp>
#include <reloco/firmware_update.hpp>
#include <reloco/lifetime.hpp>

#include <random>
#include <string>
#include <vector>

namespace {

using reloco::delta_memory;
using reloco::delta_patcher;
using reloco::error;
using reloco::result;
using reloco::span;
using bytes = std::vector<std::byte>;

span<std::byte> room(bytes &v RELOCO_LIFETIMEBOUND) { return {v.data(), v.size()}; }
span<const std::byte> view(const bytes &v RELOCO_LIFETIMEBOUND) { return {v.data(), v.size()}; }

struct collector {
  bytes all;
  std::size_t calls{0};
  std::size_t fail_at{~std::size_t{0}};
  result<void> write(span<const std::byte> more) noexcept {
    if (++calls > fail_at) {
      return reloco::unexpected(error::io_error);
    }
    for (const std::byte b : more) {
      all.push_back(b);
    }
    return {};
  }
};

bytes patch_for(const bytes &from, const bytes &to) {
  const auto made = reloco::make_delta(view(from), view(to));
  EXPECT_TRUE(made.has_value());
  bytes out;
  if (made) {
    for (const std::byte b : *made) {
      out.push_back(b);
    }
  }
  return out;
}

result<void> apply(const bytes &from, span<const std::byte> patch, collector &out, std::size_t work_size = 64,
                   std::size_t piece = 13, std::size_t already = 0) {
  bytes work(work_size);
  delta_memory old(view(from));
  delta_patcher p(room(work), already);
  while (!patch.empty()) {
    const std::size_t n = std::min(piece, patch.size());
    if (auto ok = p.write(old, out, patch.first(n)); !ok) {
      EXPECT_EQ(p.write(old, out, patch.first(n)).error(), error::invalid_state);
      return ok;
    }
    patch = patch.subspan(n);
  }
  return p.finish();
}

/** Makes a patch, and applies it. How large it is. */
std::size_t round_trip(const bytes &from, const bytes &to) {
  const bytes patch = patch_for(from, to);
  for (const std::size_t work : {1U, 64U, 5000U}) {
    collector got;
    const auto ok = apply(from, view(patch), got, work, work == 1 ? 1 : 29);
    EXPECT_TRUE(ok.has_value());
    EXPECT_TRUE(got.all == to);
  }
  return patch.size();
}

bytes noise(std::size_t size, unsigned seed) {
  std::mt19937 random(seed);
  bytes out(size);
  for (std::byte &b : out) {
    b = static_cast<std::byte>(random() & 0xFFU);
  }
  return out;
}

/** Something like machine code: functions with calls of each other, by address. */
bytes program(unsigned functions, unsigned longer, std::size_t by) {
  std::vector<std::size_t> starts;
  std::size_t at = 0;
  for (unsigned f = 0; f < functions; ++f) {
    starts.push_back(at);
    at += 160 + (f == longer ? by : 0);
  }
  bytes out;
  for (unsigned f = 0; f < functions; ++f) {
    std::mt19937 random(f);
    const std::size_t words = 40 + (f == longer ? by / 4 : 0);
    for (std::size_t w = 0; w < words; ++w) {
      const std::size_t word = w % 8 == 5 ? 0x08000000U + starts.at(random() % functions) : random();
      for (unsigned i = 0; i < 4; ++i) {
        out.push_back(static_cast<std::byte>(word >> (8U * i) & 0xFFU));
      }
    }
  }
  return out;
}

TEST(Delta, Small) {
  const bytes some = noise(100, 1);
  EXPECT_EQ(round_trip({}, {}), 14U);
  round_trip({}, some);
  round_trip(some, {});
  EXPECT_LE(round_trip(some, some), 14U + 3U);
  for (std::size_t size = 1; size < 40; ++size) {
    const bytes a = noise(size, 2);
    bytes b = a;
    round_trip(a, b);
    b.at(size / 2) ^= std::byte{1};
    round_trip(a, b);
    b.push_back(std::byte{7});
    round_trip(a, b);
    round_trip(b, a);
    round_trip(a, noise(size + 3, 3));
  }
}

TEST(Delta, CodeThatMoved) {
  const bytes from = program(400, 1000, 0);
  // One function in the middle has 20 more instructions: half of the addresses change.
  const bytes to = program(400, 200, 80);
  ASSERT_EQ(to.size(), from.size() + 80);
  const std::size_t size = round_trip(from, to);
  EXPECT_LT(size, from.size() / 8);
  EXPECT_LT(round_trip(to, from), from.size() / 8);
}

TEST(Delta, Edits) {
  std::mt19937 random(5);
  for (int round = 0; round < 60; ++round) {
    const bytes from = noise(500 + random() % 3000, static_cast<unsigned>(random()));
    bytes to;
    for (std::size_t at = 0; at < from.size();) { // pieces from anywhere, some with changes
      const std::size_t n = 1 + random() % 300;
      std::size_t place = random() % 4 == 0 ? random() % from.size() : at;
      for (std::size_t i = 0; i < n; ++i, ++place) {
        std::byte b = from.at(place % from.size());
        if (random() % 40 == 0) {
          b = static_cast<std::byte>(random() & 0xFFU);
        }
        to.push_back(b);
      }
      at += n;
    }
    EXPECT_LT(round_trip(from, to), to.size());
  }
}

TEST(Delta, NothingInCommon) {
  const bytes from = noise(5000, 6);
  const bytes to = noise(5000, 7);
  EXPECT_LT(round_trip(from, to), 5000U + 60U); // hardly larger than the new version itself
  const bytes blank(20000, std::byte{0xFF});
  EXPECT_LT(round_trip(from, blank), 1000U);
  round_trip(blank, from);
  EXPECT_LT(round_trip(blank, bytes(30000, std::byte{0xFF})), 200U);
}

TEST(Delta, AnotherOldVersion) {
  const bytes from = noise(900, 8);
  const bytes to = noise(1000, 9);
  const bytes patch = patch_for(from, to);
  for (bytes other : {noise(900, 10), noise(899, 8), bytes()}) {
    collector got;
    EXPECT_EQ(apply(other, view(patch), got).error(), error::invalid_argument);
    EXPECT_TRUE(got.all.empty());
  }
}

TEST(Delta, SaysWhatItIs) {
  const bytes from = noise(300, 11);
  const bytes to = noise(200, 12);
  const bytes patch = patch_for(from, to);
  bytes work(16);
  delta_memory old(view(from));
  collector out;
  delta_patcher p(room(work));
  EXPECT_FALSE(p.info().has_value());
  ASSERT_TRUE(p.write(old, out, view(patch).first(4 + 2 + 2 + 7)).has_value());
  EXPECT_FALSE(p.info().has_value());
  ASSERT_TRUE(p.write(old, out, view(patch).subspan(15, 1)).has_value());
  const auto info = p.info();
  ASSERT_TRUE(info.has_value());
  EXPECT_EQ(info->old_size, 300U);
  EXPECT_EQ(info->new_size, 200U);
  EXPECT_EQ(info->old_crc, reloco::crc32::compute(view(from)));
  EXPECT_EQ(info->new_crc, reloco::crc32::compute(view(to)));
  EXPECT_EQ(p.made(), 0U);
  EXPECT_EQ(p.finish().error(), error::invalid_state);
  ASSERT_TRUE(p.write(old, out, view(patch).subspan(16)).has_value());
  EXPECT_EQ(p.made(), 200U);
  EXPECT_TRUE(p.finish().has_value());
  EXPECT_EQ(p.write(old, out, view(patch).first(1)).error(), error::bad_message); // after its end

  delta_patcher without({});
  EXPECT_EQ(without.write(old, out, view(patch)).error(), error::invalid_state);
}

TEST(Delta, Damaged) {
  const bytes from = program(12, 100, 0);
  const bytes to = program(12, 4, 40);
  const bytes patch = patch_for(from, to);
  for (std::size_t i = 0; i < patch.size(); ++i) {
    for (const unsigned bit : {1U, 0x80U}) {
      bytes bad = patch;
      bad.at(i) ^= static_cast<std::byte>(bit);
      collector got;
      EXPECT_FALSE(apply(from, view(bad), got).has_value()) << i;
      EXPECT_LE(got.all.size(), to.size() + 128); // unless the size itself is what changed
    }
  }
  for (std::size_t size = 0; size < patch.size(); ++size) {
    collector got;
    EXPECT_EQ(apply(from, view(patch).first(size), got).error(), error::invalid_state);
  }
}

TEST(Delta, ErrorsOfTheMemory) {
  const bytes from = noise(2000, 13);
  bytes to = from;
  to.at(1000) ^= std::byte{4};
  const bytes patch = patch_for(from, to);
  collector got;
  got.fail_at = 3;
  EXPECT_EQ(apply(from, view(patch), got).error(), error::io_error);
  EXPECT_EQ(got.all.size(), 192U);
  // From there on, with a new patcher.
  got.fail_at = ~std::size_t{0};
  EXPECT_TRUE(apply(from, view(patch), got, 64, 13, got.all.size()).has_value());
  EXPECT_TRUE(got.all == to);
  for (std::size_t already = 0; already <= to.size(); already += 37) {
    collector rest;
    EXPECT_TRUE(apply(from, view(patch), rest, 50, 100, already).has_value());
    EXPECT_EQ(rest.all.size(), to.size() - already);
  }
}

// ---- into the slots of firmware_update.hpp ----

struct quick_seal { // not a signature at all
  using signature_type = reloco::array<std::byte, 64>;
  [[nodiscard]] result<signature_type> sign(span<const std::byte> message) const noexcept {
    signature_type out{};
    out[0] = static_cast<std::byte>(reloco::crc32::compute(message) & 0xFFU);
    return out;
  }
  [[nodiscard]] result<void> verify(span<const std::byte> message, const signature_type &signature) const noexcept {
    const auto expected = sign(message);
    return expected && *expected == signature ? result<void>()
                                              : result<void>(reloco::unexpected(error::security_violation));
  }
};
using slots = reloco::firmware_slots<flash_sim_driver, quick_seal>;

/** The image that runs, in flash. */
struct RELOCO_POINTER running_image {
  flash_sim_driver driver;
  std::size_t at;
  [[nodiscard]] result<void> read(std::size_t from, span<std::byte> out) noexcept {
    return driver.read(at + from, out);
  }
};

TEST(Delta, IntoTheOtherSlotWithPowerLosses) {
  const bytes first = program(30, 100, 0);
  const bytes second = program(30, 7, 60);
  quick_seal maker;
  const auto header_for = [](const quick_seal &by, const bytes &image, std::uint32_t version) {
    const auto digest = reloco::sha256(view(image)).value_or(reloco::sha256_digest{});
    return reloco::make_firmware_header({7, version, static_cast<std::uint32_t>(image.size()), digest}, by)
        .value_or(reloco::firmware_header{});
  };
  const auto old_header = header_for(maker, first, 1);
  const auto new_header = header_for(maker, second, 2);
  const bytes patch = patch_for(first, second);

  const flash_memory memory(reloco::flash_geometry{512, 24, 8}, 1U);
  reloco::firmware_layout layout;
  layout.sectors = 12;
  layout.first_sector = {0, 12};
  layout.image_offset = 128;
  layout.product = 7;
  bytes work(100);
  quick_seal seal;
  { // the first one arrives as a whole
    slots all(flash_sim_driver(memory), layout, seal);
    ASSERT_TRUE(all.begin(1, old_header).has_value());
    ASSERT_TRUE(all.write(view(first)).has_value());
    ASSERT_TRUE(all.finish(room(work)).has_value());
    ASSERT_TRUE(all.confirm(0).has_value());
  }
  int losses = 0;
  bool done = false;
  while (!done && losses < 50) {
    RELOCO_UNSAFE("nothing else refers to the simulated memory here") {
      memory->off = false;
      memory->steps_left = 200;
    }
    slots all(flash_sim_driver(memory), layout, seal);
    const auto already = all.begin(0, new_header);
    if (already) {
      const auto info = all.info(0);
      ASSERT_TRUE(info.has_value());
      running_image old{flash_sim_driver(memory), info->at};
      delta_patcher p(room(work), *already);
      done = p.write(old, all, view(patch)).has_value() && p.finish().has_value();
    }
    if (done) {
      RELOCO_UNSAFE("nothing else refers to the simulated memory here") { memory->steps_left = ~std::size_t{0}; }
      ASSERT_TRUE(all.finish(room(work)).has_value());
    } else {
      ++losses;
    }
  }
  EXPECT_TRUE(done);
  EXPECT_GT(losses, 1);
  slots all(flash_sim_driver(memory), layout, seal);
  const auto chosen = all.choose(room(work));
  ASSERT_TRUE(chosen.has_value());
  EXPECT_EQ(chosen->info.version, 2U);
}

} // namespace
