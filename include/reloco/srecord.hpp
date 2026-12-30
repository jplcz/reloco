// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file srecord.hpp
 * @brief Motorola S-record files (SREC, S19, S28, S37), which carry the image of a firmware as text: read and written
 * piece by piece.
 *
 * @code
 * reloco::srecord_reader file;
 * for (auto left = received; !left.empty();) {                      // pieces of any size, as they come
 *   auto step = file.next(left);                                    // result
 *   if (!step) return report(step.error(), file.line());
 *   left = left.subspan(step->consumed);
 *   if (step->piece.has_value()) flash(step->piece->address, step->piece->data);
 * }
 * if (!file.is_done()) ...                                          // the last record is missing
 *
 * reloco::srecord_writer out;                                       // S3: addresses of 32 bits
 * save(out.begin("bootloader"));
 * auto step = out.next(address, left);                              // result; in a loop, as in ihex.hpp
 * save(out.end(entry));
 * @endcode
 *
 * - A damaged record is `bad_message`, and so is a file with fewer or more records than it says that it has; there is
 *   nothing after that.
 * - The sum of a record finds typing errors, not much more, and forgery not at all: check the image itself.
 * - Pieces come in the order of the file, which need not be that of the addresses, and may overlap.
 */

#include "bit_ops.hpp"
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

/** @brief Reads S-records; see the file comment. */
class srecord_reader {
public:
  /** @brief Reads up to the next piece of the image, or all of @p text. `bad_message` for what is no such file. */
  [[nodiscard]] result<image_read_step> next(span<const std::byte> text) & noexcept RELOCO_LIFETIMEBOUND {
    for (std::size_t i = 0; i < text.size() && !failed_; ++i) {
      const std::byte b = text[i];
      line_ += b == std::byte{'\n'} ? 1U : 0U;
      if (at_ == place::between) {
        if ((b == std::byte{'S'} || b == std::byte{'s'}) && !done_) {
          at_ = place::kind;
        } else {
          failed_ = !detail::is_image_space(b);
        }
        continue;
      }
      if (at_ == place::kind) {
        kind_ = std::to_integer<unsigned>(b) - '0';
        failed_ = kind_ > 9 || kind_ == 4;
        at_ = place::record;
        record_.begin(1);
        continue;
      }
      if (!record_.put(b)) {
        failed_ = true;
        break;
      }
      if (!record_.is_whole()) {
        continue;
      }
      at_ = place::between;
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
  /** @brief Where the program starts; files that do not know have 0 there. */
  [[nodiscard]] optional<std::uint32_t> start() const noexcept { return start_; }
  /** @brief The line it is in, from 1 on. */
  [[nodiscard]] std::size_t line() const noexcept { return line_; }

private:
  enum class place : std::uint8_t { between, kind, record };

  /** @brief How many bytes the address has, or the count of the records. */
  [[nodiscard]] static constexpr std::size_t width_of(unsigned kind) noexcept {
    return kind == 2 || kind == 6 || kind == 8 ? 3 : kind == 3 || kind == 7 ? 4 : 2;
  }
  [[nodiscard]] optional<image_piece> take_record() noexcept RELOCO_LIFETIMEBOUND {
    const span<const std::byte> all = record_.bytes();
    const std::size_t width = width_of(kind_);
    failed_ = record_.sum() != 0xFF || all.size() < width + 2;
    if (failed_) {
      return nullopt;
    }
    const std::uint32_t address = record_.number(1, width);
    const span<const std::byte> data = all.subspan(1 + width, all.size() - width - 2);
    if (kind_ == 0) { // a name, for people
      return nullopt;
    }
    if (kind_ <= 3) {
      ++count_;
      failed_ = !data.empty() && data.size() - 1 > 0xFFFFFFFFU - address; // beyond the last address
      return failed_ || data.empty() ? optional<image_piece>() : optional<image_piece>(image_piece{address, data});
    }
    failed_ = !data.empty();
    if (kind_ <= 6) {
      failed_ = failed_ || address != count_;
    } else {
      done_ = true;
      start_ = address;
    }
    return nullopt;
  }

  detail::hex_record record_{};
  std::size_t line_{1};
  std::size_t count_{0};
  optional<std::uint32_t> start_{};
  unsigned kind_{0};
  place at_{place::between};
  bool done_{false};
  bool failed_{false};
};

/** @brief How many bits the addresses in a file have: records S1, S2 and S3. */
enum class srecord_address : std::uint8_t { bits16 = 2, bits24 = 3, bits32 = 4 };

/** @brief Writes S-records; see the file comment. */
class srecord_writer {
public:
  static constexpr std::size_t max_per_line = 32;

  /** @brief With up to @p per_line bytes of data in a line, at most `max_per_line`. */
  explicit srecord_writer(srecord_address address = srecord_address::bits32, std::size_t per_line = 16) noexcept
      : per_line_(per_line), width_(static_cast<std::size_t>(address)) {
    RELOCO_ASSERT(per_line != 0 && per_line <= max_per_line, "srecord: 1 to 32 bytes in a line");
  }

  /** @brief The beginning of the file, with a name for people; what is longer than `max_per_line` is left out. */
  [[nodiscard]] string_view begin(string_view name = {}) & noexcept RELOCO_LIFETIMEBOUND {
    out_.clear();
    count_ = 0;
    line(0, 0, 2, name.as_bytes().first(std::min(name.size(), max_per_line)));
    return out_.text();
  }
  /** @brief A line with the beginning of @p data, which belongs at @p address. `out_of_range` if the addresses of this
   * file cannot be so high. */
  [[nodiscard]] result<image_write_step> next(std::uint32_t address,
                                              span<const std::byte> data) & noexcept RELOCO_LIFETIMEBOUND {
    out_.clear();
    if (data.empty()) {
      return image_write_step{};
    }
    const std::size_t n = std::min(data.size(), per_line_ - address % per_line_);
    if (n - 1 > last() || address > last() - (n - 1)) {
      return reloco::unexpected(error::out_of_range);
    }
    line(static_cast<unsigned>(width_ - 1), address, width_, data.first(n));
    ++count_;
    return image_write_step{n, out_.text()};
  }
  /** @brief The end of the file: how many lines there were, and where the program starts, of which there are as many
   * bits as of the other addresses. */
  [[nodiscard]] string_view end(std::uint32_t start = 0) & noexcept RELOCO_LIFETIMEBOUND {
    out_.clear();
    if (count_ <= 0xFFFFFFU) { // or else there is no way to say it
      const bool is_short = count_ <= 0xFFFFU;
      line(is_short ? 5 : 6, static_cast<std::uint32_t>(count_), is_short ? 2 : 3, {});
    }
    line(static_cast<unsigned>(11 - width_), start, width_, {});
    count_ = 0;
    return out_.text();
  }

private:
  [[nodiscard]] std::uint32_t last() const noexcept {
    return low_bits<std::uint32_t>(static_cast<unsigned>(8U * width_));
  }
  void line(unsigned kind, std::uint32_t address, std::size_t width, span<const std::byte> data) noexcept {
    out_.put('S');
    out_.put(static_cast<char>('0' + kind));
    out_.put_byte(static_cast<std::uint32_t>(width + data.size() + 1));
    out_.put_number(address, width);
    out_.put_bytes(data);
    const std::uint32_t sum = out_.take_sum();
    out_.put_byte(~sum); // so that with it, all is 0xFF
    (void)out_.take_sum();
    out_.put('\n');
  }

  detail::hex_lines<15 + 2 * max_per_line> out_{};
  std::size_t per_line_;
  std::size_t width_;
  std::size_t count_{0};
};

} // namespace reloco
