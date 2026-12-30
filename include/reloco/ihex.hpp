// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file ihex.hpp
 * @brief Intel HEX files, which carry the image of a firmware as text: read and written piece by piece.
 *
 * @code
 * reloco::ihex_reader file;
 * for (auto left = received; !left.empty();) {                      // pieces of any size, as they come
 *   auto step = file.next(left);                                    // result
 *   if (!step) return report(step.error(), file.line());
 *   left = left.subspan(step->consumed);
 *   if (step->piece.has_value()) flash(step->piece->address, step->piece->data);
 * }
 * if (!file.is_done()) ...                                          // the last record is missing
 *
 * reloco::ihex_writer out;
 * while (!left.empty()) {
 *   const auto step = out.next(address, left);
 *   save(step.text);
 *   address += step.consumed;
 *   left = left.subspan(step.consumed);
 * }
 * save(out.end(entry));
 * @endcode
 *
 * - The reader takes all kinds of records, small letters, and lines that end in any way. A damaged record is
 *   `bad_message`; there is nothing after that.
 * - The sum of a record finds typing errors, not much more, and forgery not at all: check the image itself.
 * - Pieces come in the order of the file, which need not be that of the addresses, and may overlap.
 */

#include "detail/image_file.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief Reads Intel HEX; see the file comment. */
class ihex_reader {
public:
  /** @brief Reads up to the next piece of the image, or all of @p text. `bad_message` for what is no such file. */
  [[nodiscard]] result<image_read_step> next(span<const std::byte> text) & noexcept RELOCO_LIFETIMEBOUND {
    if (rest_ != 0) { // of a record that went on at the beginning of its segment
      const span<const std::byte> data = record_.bytes().subspan(4 + rest_, size_ - rest_);
      rest_ = 0;
      return image_read_step{0, image_piece{base_, data}};
    }
    for (std::size_t i = 0; i < text.size() && !failed_; ++i) {
      const std::byte b = text[i];
      line_ += b == std::byte{'\n'} ? 1U : 0U;
      if (!in_record_) {
        if (b == std::byte{':'} && !done_) {
          in_record_ = true;
          record_.begin(5);
        } else {
          failed_ = !detail::is_image_space(b);
        }
        continue;
      }
      if (!record_.put(b)) {
        failed_ = true;
        break;
      }
      if (!record_.is_whole()) {
        continue;
      }
      in_record_ = false;
      if (const auto piece = take_record(); piece.has_value()) {
        return image_read_step{i + 1, piece};
      }
    }
    if (failed_) {
      return reloco::unexpected(error::bad_message);
    }
    return image_read_step{text.size(), nullopt};
  }
  [[nodiscard]] result<image_read_step> next(string_view text) & noexcept RELOCO_LIFETIMEBOUND {
    return next(text.as_bytes());
  }

  /** @brief Whether the record that ends the file was there. */
  [[nodiscard]] bool is_done() const noexcept { return done_ && !failed_; }
  /** @brief Where the program starts, if the file says so. In a file with segments, CS times 16 plus IP. */
  [[nodiscard]] optional<std::uint32_t> start() const noexcept { return start_; }
  /** @brief The line it is in, from 1 on. */
  [[nodiscard]] std::size_t line() const noexcept { return line_; }

private:
  [[nodiscard]] optional<image_piece> take_record() noexcept RELOCO_LIFETIMEBOUND {
    const span<const std::byte> all = record_.bytes();
    size_ = all.size() - 5;
    const std::uint32_t offset = record_.number(1, 2);
    const auto kind = std::to_integer<unsigned>(all[3]);
    failed_ = record_.sum() != 0;
    if (failed_) {
      return nullopt;
    }
    switch (kind) {
    case 0:
      return take_data(offset);
    case 1:
      failed_ = size_ != 0;
      done_ = true;
      break;
    case 2:
    case 4:
      failed_ = size_ != 2;
      in_segments_ = kind == 2;
      base_ = failed_ ? 0 : record_.number(4, 2) << (in_segments_ ? 4U : 16U);
      break;
    case 3:
    case 5:
      failed_ = size_ != 4;
      if (!failed_) {
        start_ = kind == 5 ? record_.number(4, 4) : (record_.number(4, 2) << 4U) + record_.number(6, 2);
      }
      break;
    default:
      failed_ = true;
    }
    return nullopt;
  }
  /** @brief The size_ bytes of data in the record. */
  [[nodiscard]] optional<image_piece> take_data(std::uint32_t offset) noexcept RELOCO_LIFETIMEBOUND {
    if (size_ == 0) {
      return nullopt;
    }
    const std::uint32_t address = wrapping_add(base_, offset); // modulo 2^32, as the format counts
    std::size_t n = size_;
    if (in_segments_) { // whose end is followed by its beginning
      n = std::min<std::size_t>(n, 0x10000U - offset);
      rest_ = n == size_ ? 0 : n;
    } else if (n - 1 > 0xFFFFFFFFU - address) { // beyond the last address
      failed_ = true;
      return nullopt;
    }
    return image_piece{address, record_.bytes().subspan(4, n)};
  }

  detail::hex_record record_{};
  std::size_t size_{0}; // of the data in the record
  std::size_t rest_{0}; // where in that to go on; 0 if there is no more
  std::size_t line_{1};
  std::uint32_t base_{0};
  optional<std::uint32_t> start_{};
  bool in_segments_{false};
  bool in_record_{false};
  bool done_{false};
  bool failed_{false};
};

/** @brief Writes Intel HEX with addresses of 32 bits; see the file comment. */
class ihex_writer {
public:
  static constexpr std::size_t max_per_line = 32;

  /** @brief With up to @p per_line bytes of data in a line, at most `max_per_line`. */
  explicit ihex_writer(std::size_t per_line = 16) noexcept : per_line_(per_line) {
    RELOCO_ASSERT(per_line != 0 && per_line <= max_per_line, "ihex: 1 to 32 bytes in a line");
  }

  /** @brief A line with the beginning of @p data, which belongs at @p address. */
  [[nodiscard]] image_write_step next(std::uint32_t address,
                                      span<const std::byte> data) & noexcept RELOCO_LIFETIMEBOUND {
    out_.clear();
    if (data.empty()) {
      return {};
    }
    if (address >> 16U != upper_) {
      upper_ = address >> 16U;
      begin(2, 0, 4);
      out_.put_number(upper_, 2);
      end_line();
    }
    // Lines end where a multiple of their size does, and a record cannot go beyond the 64 KiB it is in.
    const std::uint32_t offset = address & 0xFFFFU;
    const std::size_t n = std::min({data.size(), per_line_ - address % per_line_, std::size_t{0x10000U - offset}});
    begin(n, offset, 0);
    out_.put_bytes(data.first(n));
    end_line();
    return {n, out_.text()};
  }
  /** @brief The end of the file, and where the program starts. The writer can begin another one then. */
  [[nodiscard]] string_view end(optional<std::uint32_t> start = nullopt) & noexcept RELOCO_LIFETIMEBOUND {
    out_.clear();
    if (start.has_value()) {
      begin(4, 0, 5);
      out_.put_number(*start, 4);
      end_line();
    }
    begin(0, 0, 1);
    end_line();
    upper_ = 0;
    return out_.text();
  }

private:
  void begin(std::size_t size, std::uint32_t offset, std::uint32_t kind) noexcept {
    out_.put(':');
    out_.put_byte(static_cast<std::uint32_t>(size));
    out_.put_number(offset, 2);
    out_.put_byte(kind);
  }
  void end_line() noexcept {
    const std::uint32_t sum = out_.take_sum();
    out_.put_byte(0U - sum); // so that with it, all is 0
    (void)out_.take_sum();
    out_.put('\n');
  }

  detail::hex_lines<16 + 12 + 2 * max_per_line> out_{}; // the upper half of the address, and a line of data
  std::size_t per_line_;
  std::uint32_t upper_{0};
};

} // namespace reloco
