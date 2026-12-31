// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file zstd_compress.hpp
 * @brief Zstandard compression (RFC 8878), from one input buffer into one output buffer, never allocating. `zstd.hpp`
 * is the other direction, as are `zstd -d` and everything else that knows the format.
 *
 * @code
 * static reloco::zstd_workspace work;            // 0.5 MiB: static, a member, or from an allocator; not on the stack
 * auto n = reloco::zstd_compress(image, out, work);                      // result<std::size_t>: the bytes written
 *
 * static reloco::basic_zstd_workspace<12> small;                         // 40 KiB, for a small machine
 * auto m = reloco::zstd_compress(log, out, small, reloco::zstd_level::smallest);
 * @endcode
 *
 * - An output of `zstd_bound(size)` bytes is always enough; for a smaller one the error is `capacity_exceeded` if the
 *   data does not fit. What does not compress is stored as it is, which costs next to nothing.
 * - `basic_zstd_workspace<WindowBits>` looks back 2^WindowBits bytes for repetitions, 10 to 22 bits. More compresses
 *   better and takes memory, here about eight times as much, and there as much as the window: a decoder that works
 *   piece by piece needs `zstd_window_size`.
 * - Data that comes in pieces may be compressed one by one: several frames in a row are one file for `zstd`, and for
 *   `zstd_decoder`, which goes on with the next. Pieces of some 100 KB or more lose little.
 * - The frame says how large its content is, and has a checksum of it.
 *
 * Small messages have little to repeat. A dictionary is what comes before them, made by `zstd --train` from messages
 * like them, or just some bytes that are:
 *
 * @code
 * static reloco::zstd_dictionary words;                                  // 0.9 MiB; prepared once, then for all
 * threads if (auto r = words.load(trained); !r) return ...;                      // copies what it needs auto k =
 * reloco::zstd_compress(message, out, work, words, {reloco::zstd_level::balanced, false});     // no checksum
 *
 * auto r = decoder.decompress(out.first(*k), back, trained);             // the bytes themselves
 * @endcode
 */

#include "array.hpp"
#include "bit_ops.hpp"
#include "deflate.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "xxhash.hpp"
#include "zstd.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace reloco {

/** @brief How long to look for repetitions. */
enum class zstd_level : std::uint8_t { fastest, balanced, smallest };

namespace detail::zstd {

/** @brief Literals, and then a repetition of something before. */
struct sequence {
  std::uint32_t literals{0};
  std::uint32_t length{0};
  std::uint32_t offset{0}; // as it is written: 1 to 3 for one of the last three, else the distance and 3
};
/** @brief What a symbol does to the state of an FSE code. */
struct fse_step {
  std::uint32_t bits{0};
  std::int32_t find{0};
};
/** @brief An FSE code to write with. */
template <std::size_t States, std::size_t Symbols> struct fse_writer_table {
  array<std::uint16_t, States> next{};
  array<fse_step, Symbols> steps{};
};
struct pack_tables {
  array<std::uint32_t, 256> count{};
  array<std::int16_t, 53> normal{};
  array<std::uint8_t, 512> spread{};
  fse_writer_table<512, 36> literal_lengths{};
  fse_writer_table<256, 32> offsets{};
  fse_writer_table<512, 53> match_lengths{}; // also for the weights
  array<std::uint8_t, 256> huffman_length{};
  array<std::uint16_t, 256> huffman_code{};
  array<std::uint8_t, 256> old_length{}; // of the last block that had a code
  array<std::uint16_t, 256> old_code{};
  array<std::uint8_t, 256> weights{};
  array<std::uint16_t, 256> frequency{};
  array<std::uint32_t, 288> scratch{};
  array<std::uint16_t, 288> order{};
};
/** @brief An FSE code that the decoder has from a dictionary. */
template <std::size_t States, std::size_t Symbols> struct known_table {
  array<std::int16_t, Symbols> normal{};
  fse_writer_table<States, Symbols> table{};
  std::uint8_t log{0};
};
/** @brief What a dictionary has besides bytes, and room for reading it. */
struct dictionary_codes {
  known_table<512, 36> literal_lengths{};
  known_table<256, 32> offsets{};
  known_table<512, 53> match_lengths{};
  array<std::uint8_t, 256> huffman_length{};
  array<std::uint16_t, 256> huffman_code{};
  array<std::uint32_t, 3> last{1, 4, 8};
  code_reader reader{};
  array<std::uint8_t, 512> spread{};
};
/** @brief A dictionary of any size. */
struct RELOCO_POINTER dictionary_view {
  span<const std::byte> content{};
  span<const std::uint32_t> head{}; // the last place in the content with the same four bytes, more or less
  span<const std::uint32_t> previous{};
  optional<const dictionary_codes &> codes{};
  std::uint32_t id{0};
};
/** @brief The places for a dictionary that is loaded. */
struct RELOCO_POINTER dictionary_space {
  span<std::byte> content;
  span<std::uint32_t> head;
  span<std::uint32_t> previous;
  dictionary_codes &codes;
};
/** @brief What was loaded. */
struct dictionary_info {
  std::size_t size{0};          ///< So many bytes of the content are kept.
  optional<std::uint32_t> id{}; ///< If it has codes.
};
[[nodiscard]] RELOCO_API result<dictionary_info> load_dictionary(span<const std::byte> in,
                                                                 const dictionary_space &to) noexcept;

/** @brief A workspace of any size. */
struct RELOCO_POINTER pack_space {
  span<std::uint32_t> head;
  span<std::uint32_t> previous;
  span<std::byte> literals;
  span<sequence> sequences;
  pack_tables &tables;
};

} // namespace detail::zstd

/** @brief The compressor's memory, provided by the caller. Reusable, one call at a time; contents don't matter. */
template <unsigned WindowBits = 16> class basic_zstd_workspace {
  static_assert(WindowBits >= 10 && WindowBits <= 22, "zstd: a window has 10 to 22 bits here");
  static constexpr std::size_t block = std::size_t{1} << (WindowBits < 17 ? WindowBits : 17U);

public:
  /** @brief For `zstd_compress`. */
  [[nodiscard]] operator detail::zstd::pack_space() & noexcept RELOCO_LIFETIMEBOUND {
    return {head_.as_span(), previous_.as_span(), literals_.as_span(), sequences_.as_span(), tables_};
  }

private:
  array<std::uint32_t, std::size_t{1} << (WindowBits < 18 ? WindowBits - 1U : 17U)> head_{};
  array<std::uint32_t, std::size_t{1} << WindowBits> previous_{};
  array<std::byte, block> literals_{};
  array<detail::zstd::sequence, (block / 16 > 256 ? block / 16 : 256)> sequences_{};
  detail::zstd::pack_tables tables_{};
};
using zstd_workspace = basic_zstd_workspace<>;

/** @brief A dictionary that is prepared for `zstd_compress`, with a copy of what it needs. Once loaded it is only read,
 * by any number of threads. It has room for 2^ContentBits bytes, and takes seven to nine times as much memory; of a
 * larger dictionary the end is used, which is where `zstd --train` puts what is most useful. */
template <unsigned ContentBits = 17> class basic_zstd_dictionary {
  static_assert(ContentBits >= 8 && ContentBits <= 22, "zstd: a dictionary has 8 to 22 bits here");

public:
  /** @brief Takes a dictionary from `zstd --train`, or any bytes that are like the data. `bad_message` if it begins as
   * the first kind does, but is damaged; then there is none. */
  [[nodiscard]] result<void> load(span<const std::byte> dictionary) noexcept {
    info_ = {};
    const auto r =
        detail::zstd::load_dictionary(dictionary, {content_.as_span(), head_.as_span(), previous_.as_span(), codes_});
    if (!r) {
      return reloco::unexpected(r.error());
    }
    info_ = *r;
    return {};
  }
  /** @brief The number that frames have; nothing for bytes without one. */
  [[nodiscard]] optional<std::uint32_t> id() const noexcept { return info_.id; }
  /** @brief For `zstd_compress`. */
  [[nodiscard]] operator detail::zstd::dictionary_view() const & noexcept RELOCO_LIFETIMEBOUND {
    detail::zstd::dictionary_view v;
    v.content = content_.as_span().first(info_.size);
    v.head = head_.as_span();
    v.previous = previous_.as_span();
    if (info_.id) {
      v.codes = codes_;
      v.id = *info_.id;
    }
    return v;
  }

private:
  array<std::byte, std::size_t{1} << ContentBits> content_{};
  array<std::uint32_t, std::size_t{1} << (ContentBits < 18 ? ContentBits - 1U : 17U)> head_{};
  array<std::uint32_t, std::size_t{1} << ContentBits> previous_{};
  detail::zstd::dictionary_codes codes_{};
  detail::zstd::dictionary_info info_{};
};
using zstd_dictionary = basic_zstd_dictionary<>;

/** @brief How to compress with a dictionary. */
struct zstd_options {
  zstd_level level{zstd_level::balanced};
  bool checksum{true}; ///< Four bytes, which are much for a small message, and may be there already on the way.
  bool id{true};       ///< One to four bytes that say which dictionary it is, for decoders that have several.
};

/** @brief The most bytes that `zstd_compress` writes for @p size bytes of input. */
[[nodiscard]] constexpr std::size_t zstd_bound(std::size_t size) noexcept { return size + size / 256U + 32U; }

/** @brief Compresses @p in into a frame; the bytes written to @p out. */
[[nodiscard]] RELOCO_API result<std::size_t> zstd_compress(span<const std::byte> in, span<std::byte> out,
                                                           detail::zstd::pack_space work,
                                                           zstd_level level = zstd_level::balanced) noexcept;
/** @brief Compresses @p in into a frame that can only be read with the same @p dictionary. */
[[nodiscard]] RELOCO_API result<std::size_t> zstd_compress(span<const std::byte> in, span<std::byte> out,
                                                           detail::zstd::pack_space work,
                                                           detail::zstd::dictionary_view dictionary,
                                                           const zstd_options &options = {}) noexcept;

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "zstd_compress.ipp"
#endif

} // namespace reloco
