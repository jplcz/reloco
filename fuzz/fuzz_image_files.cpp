// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// ihex.hpp, srecord.hpp and uf2.hpp.
//
// Input: [what to do] [size of the pieces] then a file, or an address (4) and data.
// Checked: a file gives the same however it is cut, and nothing after an error; what is written is read as the same
// bytes at the same places; a UF2 block that is read is written as one that says the same.

#include "fuzz_common.hpp"

#include <reloco/array.hpp>
#include <reloco/ihex.hpp>
#include <reloco/srecord.hpp>
#include <reloco/uf2.hpp>

#include <algorithm>
#include <cstdint>
#include <utility>
#include <vector>

namespace {

using reloco::span;
using bytes = std::vector<std::byte>;

span<const std::byte> view(const bytes &v) { return {v.data(), v.size()}; }

struct outcome {
  std::vector<std::pair<std::uint32_t, std::byte>> data; // in the order of the file
  bool good{true};
  bool done{false};
  reloco::optional<std::uint32_t> start;
};
template <typename Reader> outcome read(span<const std::byte> file, std::size_t piece) {
  Reader reader;
  outcome out;
  for (std::size_t at = 0; at < file.size() && out.good; at += piece) {
    for (auto left = file.subspan(at, std::min(piece, file.size() - at)); !left.empty();) {
      const auto step = reader.next(left);
      if (!step) {
        out.good = false;
        break;
      }
      RELOCO_FUZZ_CHECK(step->consumed <= left.size());
      RELOCO_FUZZ_CHECK(step->consumed != 0 || step->piece.has_value());
      left = left.subspan(step->consumed);
      if (step->piece.has_value()) {
        RELOCO_FUZZ_CHECK(!step->piece->data.empty());
        std::uint32_t address = step->piece->address;
        for (const std::byte b : step->piece->data) {
          out.data.emplace_back(address, b);
          ++address;
        }
      }
    }
  }
  out.done = reader.is_done();
  out.start = reader.start();
  RELOCO_FUZZ_CHECK(out.good || !out.done);
  return out;
}
template <typename Reader> void check_file(span<const std::byte> file, std::size_t piece) {
  const outcome whole = read<Reader>(file, file.size() + 1);
  const outcome parts = read<Reader>(file, piece);
  RELOCO_FUZZ_CHECK(whole.good == parts.good && whole.done == parts.done && whole.data == parts.data);
}

void add(bytes &file, reloco::string_view text) {
  const auto more = text.as_bytes();
  file.insert(file.end(), more.begin(), more.end());
}
void check_same(const outcome &got, std::uint32_t address, span<const std::byte> data, std::uint32_t start) {
  RELOCO_FUZZ_CHECK(got.good && got.done && got.start == start && got.data.size() == data.size());
  for (std::size_t i = 0; i < data.size(); ++i) {
    RELOCO_FUZZ_CHECK(got.data[i].first == address + i && got.data[i].second == data[i]);
  }
}

void check_block(span<const std::byte> given) {
  bytes sector(given.begin(), given.end());
  sector.resize(reloco::uf2_block_size);
  bytes with_magic = sector; // or else hardly any would be one
  reloco::detail::uf2_store({with_magic.data(), with_magic.size()}, 0, reloco::detail::uf2_magic);
  reloco::detail::uf2_store({with_magic.data(), with_magic.size()}, 4, reloco::detail::uf2_magic_2);
  reloco::detail::uf2_store({with_magic.data(), with_magic.size()}, 508, reloco::detail::uf2_magic_end);
  (void)reloco::read_uf2(view(sector));
  const auto block = reloco::read_uf2(view(with_magic));
  reloco::array<std::uint32_t, 2> seen{};
  reloco::uf2_receiver receiver(seen.as_span());
  const bool taken = receiver.take(view(with_magic)).has_value();
  RELOCO_FUZZ_CHECK(!taken || (block && block->count <= 64 && !receiver.take(view(with_magic)).has_value()));
  if (!block) {
    return;
  }
  bytes again(reloco::uf2_block_size);
  RELOCO_FUZZ_CHECK(reloco::write_uf2(*block, {again.data(), again.size()}).has_value());
  const auto same = reloco::read_uf2(view(again));
  RELOCO_FUZZ_CHECK(same && same->piece.address == block->piece.address && same->piece.data.equals(block->piece.data) &&
                    same->number == block->number && same->count == block->count && same->family == block->family &&
                    same->is_for_flash == block->is_for_flash);
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  if (size > 1U << 13U) {
    return 0;
  }
  reloco_fuzz::input in(data, size);
  const unsigned what = in.take_byte();
  const std::size_t piece = std::size_t{in.take_byte()} + 1U;
  if (what % 4U < 3U) {
    const auto file = in.bytes();
    if (what % 4U == 0) {
      check_file<reloco::ihex_reader>(file, piece);
    } else if (what % 4U == 1) {
      check_file<reloco::srecord_reader>(file, piece);
    } else {
      check_block(file.first(std::min(file.size(), reloco::uf2_block_size)));
    }
    return 0;
  }
  std::uint32_t address = 0;
  for (int i = 0; i < 4; ++i) {
    address = address << 8U | in.take_byte();
  }
  const auto rest = in.bytes();
  if (!rest.empty() && rest.size() - 1 > 0xFFFFFFFFU - address) {
    return 0;
  }
  const std::size_t per_line = (piece - 1) % 32U + 1U;
  bytes hex;
  bytes motorola;
  reloco::ihex_writer as_hex(per_line);
  reloco::srecord_writer as_motorola(static_cast<reloco::srecord_address>(2U + what / 4U % 3U), per_line);
  add(motorola, as_motorola.begin("fuzz"));
  bool fits = true;
  std::uint32_t at = address;
  for (auto left = rest; !left.empty();) {
    const auto step = as_hex.next(at, left);
    RELOCO_FUZZ_CHECK(step.consumed != 0 && step.consumed <= per_line);
    add(hex, step.text);
    at += static_cast<std::uint32_t>(step.consumed);
    left = left.subspan(step.consumed);
  }
  at = address;
  for (auto left = rest; !left.empty() && fits;) {
    const auto step = as_motorola.next(at, left);
    fits = step.has_value();
    if (fits) {
      RELOCO_FUZZ_CHECK(step->consumed != 0 && step->consumed <= per_line);
      add(motorola, step->text);
      at += static_cast<std::uint32_t>(step->consumed);
      left = left.subspan(step->consumed);
    }
  }
  add(hex, as_hex.end(address));
  add(motorola, as_motorola.end(0x1234));
  check_same(read<reloco::ihex_reader>(view(hex), piece), address, rest, address);
  if (fits) {
    check_same(read<reloco::srecord_reader>(view(motorola), piece), address, rest, 0x1234);
  }
  return 0;
}
