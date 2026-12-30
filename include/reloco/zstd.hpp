// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file zstd.hpp
 * @brief Decompresses Zstandard (RFC 8878), in memory the caller provides: no allocation, and little stack.
 *
 * @code
 * // all at once: the output is also what matches refer to
 * static reloco::zstd_decoder decoder;                     // about 10 KiB of tables: not on the stack
 * auto r = decoder.decompress(in, out);                    // result<zstd_result>: {consumed, produced}
 *
 * // piece by piece, with a window
 * decoder.begin();
 * for (;;) {
 *   auto step = decoder.next(in, window);                  // in: what has come, from where the last step ended
 *   if (!step) return ...;
 *   write(step->output);                                   // in the window; valid until the next call
 *   in = in.subspan(step->consumed);                       // 0: it needs more than there is
 *   if (step->done) break;
 * }
 * @endcode
 *
 * - A window has room for what matches may refer to and for a block: `zstd_window_size(info)`, which is 128 KiB more
 * than what the compressor was told to use, or the whole content if that is less. With more room it has to move its
 * bytes less often. `next` gives `capacity_exceeded` if the window is too small for the frame.
 * - A step takes the head of a frame or one block, so the input buffer has to hold a whole compressed block: 128 KiB
 * and 3 bytes, or as much as the window of the frame if that is smaller. zstd's levels 1 to 19 have windows of 512 KiB
 * to 8 MiB; for a small device compress with `--zstd=wlog=14` or the like.
 * - The checksum of the content is checked if there is one. A frame that is skippable is skipped. Several frames in a
 *   row are decompressed one after the other, by further calls.
 * - Dictionaries are not supported: `unsupported_operation`.
 * - Damaged input gives `bad_message`, never anything outside of the output. What a frame says about its size is not to
 *   be trusted, any more than the frame.
 */

#include "array.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "xxhash.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

struct zstd_result {
  std::size_t consumed{0}; ///< Of the input.
  std::size_t produced{0}; ///< Of the output.
};

/** @brief What the head of a frame says. */
struct zstd_frame_info {
  std::size_t header_size{0};             ///< With the magic number.
  optional<std::uint64_t> content_size{}; ///< Not every compressor tells.
  std::uint64_t window{0};                ///< How far back a match can refer.
  std::uint32_t dictionary{0};            ///< 0: none.
  bool checksum{false};
};

/** @brief Reads the head of the frame at the beginning of @p in, which must not be a skippable one. Nothing if there is
 * more to come. */
[[nodiscard]] RELOCO_API result<optional<zstd_frame_info>> zstd_read_header(span<const std::byte> in) noexcept;

/** @brief The least window that `zstd_decoder::next` needs for a frame. */
[[nodiscard]] constexpr std::uint64_t zstd_window_size(const zstd_frame_info &f) noexcept {
  constexpr std::uint64_t block = std::uint64_t{128} * 1024;
  const std::uint64_t piece = f.window < block ? f.window : block;
  const std::uint64_t whole = saturating_sum(f.window, piece);
  return f.content_size.has_value() && *f.content_size < whole ? *f.content_size : whole;
}

/** @brief What a step of `zstd_decoder` has done. */
struct RELOCO_POINTER zstd_step {
  std::size_t consumed{0}; ///< 0: the input is not enough for a step.
  span<const std::byte> output{};
  bool done{false}; ///< That was the frame.
};

namespace detail::zstd {

/** @brief A state of an FSE code: what it stands for, and how the next one is found. */
struct fse_entry {
  std::uint16_t base{0};
  std::uint8_t symbol{0};
  std::uint8_t bits{0};
};
template <unsigned MaxLog> struct fse_table {
  array<fse_entry, std::size_t{1} << MaxLog> entries{};
  std::uint8_t log{0};
  bool valid{false};
};
struct huffman_entry {
  std::uint8_t symbol{0};
  std::uint8_t bits{0};
};
inline constexpr unsigned max_huffman_bits = 11;
struct huffman_table {
  array<huffman_entry, std::size_t{1} << max_huffman_bits> entries{};
  std::uint8_t log{0};
  bool valid{false};
};
/** @brief Where output goes: a part of it was there before, and matches may refer to it. */
struct RELOCO_POINTER sink {
  span<std::byte> room{};
  std::size_t at{0};
  std::size_t all{0}; // the size of the window, of which room may be the beginning
};

} // namespace detail::zstd

/** @brief Decompresses one frame at a time; see the file comment. It is big: make it a static or a member, or put it on
 * the heap. */
class zstd_decoder {
public:
  constexpr zstd_decoder() noexcept = default;

  /** @brief Decompresses the first frame of @p in into @p out; `capacity_exceeded` if it does not fit. What follows the
   * output in @p out may change. */
  [[nodiscard]] RELOCO_API result<zstd_result> decompress(span<const std::byte> in, span<std::byte> out) noexcept;

  /** @brief Begins a frame that is decompressed with `next`. */
  void begin() noexcept {
    whole_ = false;
    at_ = 0;
    stage_ = stage::header;
  }
  /** @brief Takes the next step with @p in, which goes on where the last step has ended. After the end of a frame it
   * begins with the next one. @p window has to be the same for all steps of a frame: matches refer to what is there. */
  [[nodiscard]] RELOCO_API result<zstd_step> next(span<const std::byte> in,
                                                  span<std::byte> window RELOCO_LIFETIMEBOUND) noexcept;

private:
  enum class stage : std::uint8_t { header, block, checksum };
  using counts_type = array<std::int16_t, 256>;

  [[nodiscard]] RELOCO_API result<zstd_step> next_header(span<const std::byte> in) noexcept;
  [[nodiscard]] RELOCO_API result<zstd_step> next_block(span<const std::byte> in,
                                                        span<std::byte> window RELOCO_LIFETIMEBOUND) noexcept;
  [[nodiscard]] RELOCO_API result<zstd_step> next_checksum(span<const std::byte> in) noexcept;
  /** @brief Makes room for a block at the end of @p window. */
  RELOCO_API void make_room(span<std::byte> window) noexcept;

  // A block of the kind "compressed".
  [[nodiscard]] RELOCO_API result<void> read_block(span<const std::byte> in, detail::zstd::sink &out) noexcept;
  /** @brief Puts the literals at the very end of @p out, from where the sequences take them, and gives how much of
   * @p in they took. */
  [[nodiscard]] RELOCO_API result<std::size_t> read_literals(span<const std::byte> in,
                                                             detail::zstd::sink &out) noexcept;
  [[nodiscard]] RELOCO_API result<std::size_t> read_huffman_table(span<const std::byte> in) noexcept;
  [[nodiscard]] RELOCO_API result<std::size_t> read_weights(span<const std::byte> in) noexcept;
  [[nodiscard]] RELOCO_API result<void> read_streams(span<const std::byte> in, span<std::byte> out, bool four) noexcept;
  [[nodiscard]] RELOCO_API result<void> read_sequences(span<const std::byte> in, detail::zstd::sink &out) noexcept;
  /** @brief The size of the three tables at the beginning of @p in, after which the sequences begin. */
  [[nodiscard]] RELOCO_API result<std::size_t> read_tables(span<const std::byte> in) noexcept;
  [[nodiscard]] RELOCO_API result<void> run_sequences(span<const std::byte> in, std::size_t count,
                                                      detail::zstd::sink &out) noexcept;
  template <unsigned MaxLog>
  [[nodiscard]] static result<std::size_t>
  read_table(span<const std::byte> in, unsigned mode, detail::zstd::fse_table<MaxLog> &table, counts_type &counts,
             span<const std::int8_t> usual, unsigned usual_log, unsigned max_symbol) noexcept;
  [[nodiscard]] static RELOCO_API result<std::size_t> read_counts(span<const std::byte> in, unsigned max_log,
                                                                  unsigned max_symbol, counts_type &counts,
                                                                  unsigned &log, std::size_t &symbols) noexcept;
  [[nodiscard]] static RELOCO_API result<void> make_table(span<detail::zstd::fse_entry> entries, unsigned log,
                                                          counts_type &counts, std::size_t symbols) noexcept;

  detail::zstd::fse_table<9> literal_lengths_{};
  detail::zstd::fse_table<8> offsets_{};
  detail::zstd::fse_table<9> match_lengths_{};
  detail::zstd::huffman_table huffman_{};
  detail::zstd::fse_table<6> weight_codes_{};
  array<std::uint8_t, 256> weights_{};
  counts_type counts_{};
  array<std::uint32_t, 3> repeated_{1, 4, 8};
  std::size_t literals_{0}; // how many there are at the end of the sink

  std::size_t at_{0}; // how much of the window is used
  std::uint64_t reach_{0};
  std::uint64_t produced_{0};
  optional<std::uint64_t> expected_{};
  std::size_t block_max_{0};
  xxh64_hasher hash_{};
  stage stage_{stage::header};
  bool checksum_{false};
  bool whole_{false}; // the window is the output, which stays where it is
};

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "zstd.ipp"
#endif

} // namespace reloco
