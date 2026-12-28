// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file uf2.hpp
 * @brief UF2, the files that are copied to a bootloader which looks like a USB drive.
 *
 * Every block of 512 bytes says where its data belongs and how many blocks there are, as computers write the blocks of
 * a file in any order, some of them twice, and others that are not of the file at all.
 *
 * @code
 * reloco::array<std::uint32_t, reloco::uf2_words_for(4096)> seen{};       // a bit for each block of the largest file
 * reloco::uf2_receiver file(seen.as_span(), 0xE48BFF56);                  // the family: what kind of chip we are
 *
 * // For each sector that the computer writes:
 * if (auto block = file.take(sector); block.has_value()) flash(block->piece.address, block->piece.data);
 * if (file.is_whole()) restart();
 *
 * // And to write such a file:
 * for (std::uint32_t i = 0; i < count; ++i) {
 *   (void)reloco::write_uf2({{base + i * 256, image.subspan(i * 256, 256)}, i, count, family}, sector);
 *   save(sector);
 * }
 * @endcode
 *
 * - Nothing in a block tells whether it is damaged or forged: check the image itself.
 * - Boot ROMs want 256 bytes in each block, at addresses that are multiples of it.
 */

#include "detail/image_file.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

inline constexpr std::size_t uf2_block_size = 512;
/** @brief The most data that a block has room for. */
inline constexpr std::size_t uf2_max_data = 476;

/** @brief What is in a block. */
struct RELOCO_POINTER uf2_block {
  image_piece piece{};
  std::uint32_t number{0}; ///< Of this block, less than `count`.
  std::uint32_t count{0};  ///< Of blocks, all of them with the same family.
  optional<std::uint32_t> family{};
  bool is_for_flash{true}; ///< Or else it is something for people, or a file inside of this one.
};

namespace detail {
inline constexpr std::uint32_t uf2_magic = 0x0A324655;
inline constexpr std::uint32_t uf2_magic_2 = 0x9E5D5157;
inline constexpr std::uint32_t uf2_magic_end = 0x0AB16F30;
inline constexpr std::uint32_t uf2_not_flash = 0x1;
inline constexpr std::uint32_t uf2_is_file = 0x1000;
inline constexpr std::uint32_t uf2_has_family = 0x2000;

[[nodiscard]] constexpr std::uint32_t uf2_load(span<const std::byte> from, std::size_t at) noexcept {
  std::uint32_t v = 0;
  for (std::size_t i = 4; i != 0; --i) {
    v = v << 8U | std::to_integer<std::uint32_t>(from[at + i - 1]);
  }
  return v;
}
constexpr void uf2_store(span<std::byte> to, std::size_t at, std::uint32_t v) noexcept {
  for (std::size_t i = 0; i < 4; ++i) {
    to[at + i] = static_cast<std::byte>(v >> (8U * i) & 0xFFU);
  }
}
} // namespace detail

/** @brief Reads a block of 512 bytes. `bad_message` if it is none. */
[[nodiscard]] inline result<uf2_block> read_uf2(span<const std::byte> block RELOCO_LIFETIMEBOUND) noexcept {
  using detail::uf2_load;
  if (block.size() != uf2_block_size || uf2_load(block, 0) != detail::uf2_magic ||
      uf2_load(block, 4) != detail::uf2_magic_2 || uf2_load(block, 508) != detail::uf2_magic_end) {
    return reloco::unexpected(error::bad_message);
  }
  const std::uint32_t flags = uf2_load(block, 8);
  const std::uint32_t address = uf2_load(block, 12);
  const std::uint32_t size = uf2_load(block, 16);
  uf2_block out;
  out.number = uf2_load(block, 20);
  out.count = uf2_load(block, 24);
  if (size > uf2_max_data || out.number >= out.count || (size != 0 && size - 1 > 0xFFFFFFFFU - address)) {
    return reloco::unexpected(error::bad_message);
  }
  out.piece = {address, block.subspan(32, size)};
  if ((flags & detail::uf2_has_family) != 0) {
    out.family = uf2_load(block, 28);
  }
  out.is_for_flash = (flags & (detail::uf2_not_flash | detail::uf2_is_file)) == 0;
  return out;
}

/** @brief Writes a block of 512 bytes. `invalid_argument` if there is too much data, or no block of that number, and
 * `capacity_exceeded` if @p out is smaller. */
[[nodiscard]] inline result<void> write_uf2(const uf2_block &block, span<std::byte> out) noexcept {
  using detail::uf2_store;
  const span<const std::byte> data = block.piece.data;
  if (data.size() > uf2_max_data || block.number >= block.count) {
    return reloco::unexpected(error::invalid_argument);
  }
  if (out.size() < uf2_block_size) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  out.first(uf2_block_size).fill(std::byte{0});
  uf2_store(out, 0, detail::uf2_magic);
  uf2_store(out, 4, detail::uf2_magic_2);
  uf2_store(out, 8,
            (block.family.has_value() ? detail::uf2_has_family : 0U) |
                (block.is_for_flash ? 0U : detail::uf2_not_flash));
  uf2_store(out, 12, block.piece.address);
  uf2_store(out, 16, static_cast<std::uint32_t>(data.size()));
  uf2_store(out, 20, block.number);
  uf2_store(out, 24, block.count);
  uf2_store(out, 28, block.family.value_or(0));
  out.subspan(32, data.size()).copy_from(data);
  uf2_store(out, 508, detail::uf2_magic_end);
  return {};
}

/** @brief How many words a receiver needs for files of up to @p blocks blocks. */
[[nodiscard]] constexpr std::size_t uf2_words_for(std::size_t blocks) noexcept {
  return blocks / 32 + (blocks % 32 != 0 ? 1 : 0);
}

/** @brief Picks the blocks of one file out of what a computer writes; see the file comment. */
class RELOCO_POINTER uf2_receiver {
public:
  /** @brief @p seen has a bit for each block. With a @p family, blocks of others are not for us, nor those without
   * any. */
  explicit uf2_receiver(span<std::uint32_t> seen RELOCO_LIFETIMEBOUND,
                        optional<std::uint32_t> family = nullopt) noexcept
      : seen_(seen), family_(family) {
    seen_.fill(0);
  }

  /** @brief What is in @p sector, if it is a block for us that was not there before. The first one says how many there
   * are; others that say something else, and files that are too large, are not taken. */
  [[nodiscard]] optional<uf2_block> take(span<const std::byte> sector RELOCO_LIFETIMEBOUND) noexcept {
    const auto block = read_uf2(sector);
    if (!block || !block->is_for_flash || (family_.has_value() && block->family != family_)) {
      return nullopt;
    }
    if (count_ == 0) {
      if (uf2_words_for(block->count) > seen_.size()) {
        return nullopt;
      }
      count_ = block->count;
    }
    if (block->count != count_) {
      return nullopt;
    }
    std::uint32_t &word = seen_[block->number / 32U];
    const std::uint32_t bit = std::uint32_t{1} << (block->number % 32U);
    if ((word & bit) != 0) {
      return nullopt;
    }
    word |= bit;
    ++taken_;
    return *block;
  }

  /** @brief How many blocks were taken. */
  [[nodiscard]] std::uint32_t taken() const noexcept { return taken_; }
  /** @brief How many there are; 0 before the first. */
  [[nodiscard]] std::uint32_t count() const noexcept { return count_; }
  [[nodiscard]] bool is_whole() const noexcept { return count_ != 0 && taken_ == count_; }
  /** @brief Begins again, with any file. */
  void reset() noexcept {
    seen_.fill(0);
    count_ = 0;
    taken_ = 0;
  }

private:
  span<std::uint32_t> seen_;
  optional<std::uint32_t> family_;
  std::uint32_t count_{0};
  std::uint32_t taken_{0};
};

} // namespace reloco
