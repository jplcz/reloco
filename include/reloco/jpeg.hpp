// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file jpeg.hpp
 * @brief Reads and writes JPEG pictures, all in the caller's memory: photos to show, and what a camera saw.
 *
 * @code
 * static reloco::jpeg_read_workspace work;                                 // 8 KiB: not on the stack
 * auto photo = reloco::jpeg_reader::open(file);                            // result; looks at what is before the
 * pixels auto room = photo->room(reloco::picture_format::rgb565);                 // how much memory it needs auto p =
 * photo->read(reloco::picture_format::rgb565, memory, work);      // result<picture>, at the front of the memory
 *
 * static reloco::jpeg_write_workspace pack;                                // 1.5 KiB
 * auto size = reloco::write_jpeg(frame, out, pack);                        // result<std::size_t>
 * auto small = reloco::write_jpeg(frame, out, pack, {50, reloco::jpeg_colors::quarter});
 * @endcode
 *
 * - Baseline and progressive files are read, gray, YCbCr, RGB, CMYK and YCCK, with any subsampling. Those with
 *   arithmetic coding, 12 bits or without loss are `unsupported_operation`; hardly any program writes them.
 * - Besides the pixels, `room` is 8 or 16 rows as they are in the file, and for progressive files two bytes for every
 *   value of the whole picture. **Look at `room` before you get the memory**: a file of a few bytes may declare a
 *   picture of 65535 by 65535 pixels.
 * - Cameras do not turn the pixels of a photo, but say how to: see `orientation`. Colour profiles are ignored.
 * - A file that is damaged or ends too early is `bad_message`.
 * - Written files are baseline, which everything can read. What is transparent is not looked at.
 */

#include "array.hpp"
#include "bit_ops.hpp"
#include "detail/assert.hpp"
#include "detail/compat.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "picture.hpp"
#include "span.hpp"
#include "string_view.hpp"
#include "yuv.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace reloco {

namespace detail::jpeg {

/** @brief A Huffman code to read with. */
struct code_table {
  array<std::uint16_t, 256> fast{};  // by the next 8 bits: the length of the code and the symbol; 0 if it is longer
  array<std::uint32_t, 17> end{};    // by length: the first 16 bits that are too large for it
  array<std::uint16_t, 17> offset{}; // by length: from a code to the place of its symbol
  array<std::uint8_t, 256> symbols{};
  bool there{false};
};
using block = array<std::int16_t, 64>;

/** @brief One of the colours of a file. */
struct component {
  std::uint8_t id{0};
  std::uint8_t h{1}; // blocks in a group, across and down
  std::uint8_t v{1};
  std::uint8_t quantizer{0};
  std::uint8_t dc{0}; // the codes of this scan
  std::uint8_t ac{0};
  std::uint32_t across{0}; // blocks in a row, those included that only fill the last group
  std::uint32_t down{0};
  std::uint32_t used_across{0}; // those with pixels of the picture
  std::uint32_t used_down{0};
};
/** @brief What a file says about itself before its first scan. */
struct frame {
  std::uint32_t width{0};
  std::uint32_t height{0};
  std::uint32_t groups_across{0};
  std::uint32_t groups_down{0};
  std::uint8_t count{0};
  std::uint8_t h{1}; // the most of any component
  std::uint8_t v{1};
  std::uint8_t orientation{1};
  std::uint8_t transform{0xFF}; // what Adobe's part says; 0xFF: there is none
  bool jfif{false};
  bool progressive{false};
  bool stored{false}; // the values of the whole picture are needed before the first pixel
  array<component, 4> components{};
};
struct read_tables {
  array<code_table, 4> dc{};
  array<code_table, 4> ac{};
  array<array<std::uint16_t, 64>, 4> quantizers{}; // in the order of the file
  array<bool, 4> has_quantizer{};
  array<std::int32_t, 4> before{}; // the last DC value of each component
  block values{};
  array<std::uint32_t, 64> scratch{};
  array<array<std::uint8_t, pixels::block>, 4> samples{};
  array<color, pixels::block> colors{};
};
struct write_tables {
  array<array<std::uint32_t, 64>, 2> reciprocals{};
  array<block, 4> luma{};
  array<block, 2> chroma{};
  array<std::uint32_t, 64> scratch{};
};
} // namespace detail::jpeg

class jpeg_reader;

/** @brief The memory to read with, besides that for the pixels. Reusable; its contents don't matter. */
class jpeg_read_workspace {
  friend class jpeg_reader;
  detail::jpeg::read_tables tables_{};
  detail::jpeg::frame frame_{}; // the file, with the codes of the present scan
};

/** @brief A JPEG file; see the file comment. */
class RELOCO_POINTER jpeg_reader {
public:
  /** @brief Looks at everything before the pixels. */
  [[nodiscard]] static RELOCO_API result<jpeg_reader> open(span<const std::byte> file RELOCO_LIFETIMEBOUND) noexcept;

  [[nodiscard]] std::uint32_t width() const noexcept { return frame_.width; }
  [[nodiscard]] std::uint32_t height() const noexcept { return frame_.height; }
  [[nodiscard]] bool is_gray() const noexcept { return frame_.count == 1; }
  [[nodiscard]] bool is_progressive() const noexcept { return frame_.progressive; }
  /**
   * @brief How the camera was held (EXIF): 1 if the pixels are as they should be shown, 3 if upside down, 6 if they
   * have to be turned clockwise, and 8 counterclockwise. 2, 4, 5 and 7 are mirrored as well, which cameras don't do.
   */
  [[nodiscard]] unsigned orientation() const noexcept { return frame_.orientation; }

  /** @brief The bytes that `read` needs; the largest number there is if no memory could be enough. */
  [[nodiscard]] RELOCO_API std::size_t room(picture_format f) const noexcept;

  /** @brief Reads the picture into the front of @p memory, which has at least `room(f)` bytes, all of which it may
   * use. */
  [[nodiscard]] RELOCO_API result<picture> read(picture_format f, span<std::byte> memory RELOCO_LIFETIMEBOUND,
                                                jpeg_read_workspace &work) const noexcept;

private:
  explicit jpeg_reader(span<const std::byte> file RELOCO_LIFETIMEBOUND) noexcept : file_(file) {}

  span<const std::byte> file_;
  detail::jpeg::frame frame_{};
};

/** @brief For how many pixels a colour is kept, while each has its own brightness. */
enum class jpeg_colors : std::uint8_t {
  all,     ///< Each has its own (4:4:4): for text and drawings.
  half,    ///< For two next to each other (4:2:2).
  quarter, ///< For 2 by 2 (4:2:0), as most photos are.
};
struct jpeg_options {
  std::uint8_t quality{85}; ///< 1 to 100. Below 50 it shows; above 95 files only get larger.
  jpeg_colors colors{jpeg_colors::quarter};
};

/** @brief The memory to write with. Reusable; its contents don't matter. */
class jpeg_write_workspace {
public:
  /** @brief For `write_jpeg`. */
  [[nodiscard]] operator detail::jpeg::write_tables &() & noexcept RELOCO_LIFETIMEBOUND { return tables_; }

private:
  detail::jpeg::write_tables tables_{};
};

/**
 * @brief Writes @p p as a JPEG file into @p out: its size, usually about a tenth of the pixels as `rgb8`.
 * `invalid_argument` for a picture whose pixels are not all there, or with more than 65535 in a row or column, or for a
 * quality that there isn't; `capacity_exceeded` if @p out is too small, where a lower quality may help.
 */
[[nodiscard]] RELOCO_API result<std::size_t>
write_jpeg(const picture &p, span<std::byte> out, detail::jpeg::write_tables &work, jpeg_options how = {}) noexcept;

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "jpeg.ipp"
#endif

} // namespace reloco
