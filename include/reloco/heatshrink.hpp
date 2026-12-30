// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file heatshrink.hpp
 * @brief Compression for the smallest devices: unpacking takes a window of 16 bytes to 32 KiB, and some 40 bytes more.
 * The format is that of the heatshrink library.
 *
 * @code
 * constexpr reloco::heatshrink_format format{8, 4};                 // a window of 2^8 bytes; copies of up to 2^4
 * reloco::array<std::byte, format.window_size()> window;
 * reloco::heatshrink_decoder unpack(window.as_span(), format);
 * for (auto left = received; !left.empty();) {                      // pieces of any size, as they come
 *   const auto step = unpack.next(left, buffer);                    // result
 *   if (!step) return step.error();
 *   write(buffer.first(step->produced));
 *   left = left.subspan(step->consumed);
 * }
 *
 * auto size = reloco::heatshrink_compress(image, out, format);      // result<std::size_t>: all at once, on the PC
 * @endcode
 *
 * - Both sides must know the format: nothing in the data tells, nor how long it is, nor whether it is damaged. Send
 *   the size and a check along (`crc.hpp`, `firmware_update.hpp`).
 * - A larger window finds more; 2^8 to 2^11 with copies of 2^4 or 2^5 suit programs and logs. `inflate.hpp` and
 *   `zstd.hpp` compress better, and need 32 KiB and more.
 */

#include "detail/assert.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "span.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief What both sides have to agree on. */
struct heatshrink_format {
  unsigned window_bits{8};    ///< 4 to 15.
  unsigned lookahead_bits{4}; ///< At least 3, and less than `window_bits`.

  [[nodiscard]] constexpr bool is_valid() const noexcept {
    return window_bits >= 4 && window_bits <= 15 && lookahead_bits >= 3 && lookahead_bits < window_bits;
  }
  [[nodiscard]] constexpr std::size_t window_size() const noexcept { return std::size_t{1} << window_bits; }
  /** @brief The longest copy. */
  [[nodiscard]] constexpr std::size_t max_copy() const noexcept { return std::size_t{1} << lookahead_bits; }
};

struct heatshrink_step {
  std::size_t consumed{0};
  std::size_t produced{0};
};

/** @brief Unpacks; see the file comment. */
class RELOCO_POINTER heatshrink_decoder {
public:
  /** @brief @p window has `format.window_size()` bytes; what is in it does not matter. */
  explicit heatshrink_decoder(span<std::byte> window RELOCO_LIFETIMEBOUND, heatshrink_format format = {}) noexcept
      : window_(window), format_(format) {
    RELOCO_ASSERT(format.is_valid() && window.size() == format.window_size(), "heatshrink: wrong format or window");
  }

  /** @brief Goes on until @p in is used up or @p out is full. Call it again with what is left; with an empty @p in, for
   * what did not fit. `bad_message` for a copy of what was never there; there is nothing after that. */
  [[nodiscard]] result<heatshrink_step> next(span<const std::byte> in, span<std::byte> out) noexcept {
    heatshrink_step step;
    while (!failed_) {
      if (copy_ != 0) {
        if (step.produced == out.size()) {
          return step;
        }
        --copy_;
        put(window_[(at_ - distance_) & (window_.size() - 1)], out, step);
        continue;
      }
      const unsigned wanted = wanted_bits();
      if (part_ == part::literal && step.produced == out.size()) {
        return step; // keeps the bits, as there is no place for the byte
      }
      while (count_ < wanted) {
        if (step.consumed == in.size()) {
          return step;
        }
        bits_ = bits_ << 8U | std::to_integer<std::uint32_t>(in[step.consumed]);
        ++step.consumed;
        count_ += 8;
      }
      count_ -= wanted;
      const std::uint32_t value = bits_ >> count_ & ((std::uint32_t{1} << wanted) - 1U);
      bits_ &= (std::uint32_t{1} << count_) - 1U;
      take(value, out, step);
    }
    return reloco::unexpected(error::bad_message);
  }

  /** @brief Whether the data can end here: what is left is only what fills the last byte. */
  [[nodiscard]] bool can_end() const noexcept {
    return !failed_ && copy_ == 0 && bits_ == 0 &&
           (part_ == part::tag || (part_ == part::distance && count_ + 1U < 8U) ||
            (part_ == part::length && distance_ == 1 && saturating_sum(count_, 1U, format_.window_bits) < 8U));
  }
  /** @brief Begins with other data. */
  void reset() noexcept {
    bits_ = 0;
    count_ = 0;
    at_ = 0;
    filled_ = 0;
    copy_ = 0;
    part_ = part::tag;
    failed_ = false;
  }

private:
  enum class part : std::uint8_t { tag, literal, distance, length };

  [[nodiscard]] unsigned wanted_bits() const noexcept {
    switch (part_) {
    case part::tag:
      return 1;
    case part::literal:
      return 8;
    case part::distance:
      return format_.window_bits;
    default:
      return format_.lookahead_bits;
    }
  }
  void take(std::uint32_t value, span<std::byte> out, heatshrink_step &step) noexcept {
    switch (part_) {
    case part::tag:
      part_ = value != 0 ? part::literal : part::distance;
      break;
    case part::literal:
      put(static_cast<std::byte>(value), out, step);
      part_ = part::tag;
      break;
    case part::distance:
      distance_ = std::size_t{value} + 1;
      part_ = part::length;
      break;
    default:
      copy_ = std::size_t{value} + 1;
      failed_ = distance_ > filled_;
      part_ = part::tag;
    }
  }
  void put(std::byte b, span<std::byte> out, heatshrink_step &step) noexcept {
    out[step.produced] = b;
    ++step.produced;
    window_[at_] = b;
    at_ = (at_ + 1) & (window_.size() - 1);
    filled_ = std::min(filled_ + 1, window_.size());
  }

  span<std::byte> window_;
  heatshrink_format format_;
  std::uint32_t bits_{0}; // the last count_ of them are still to be read
  unsigned count_{0};
  std::size_t at_{0}; // where the next byte goes in the window
  std::size_t filled_{0};
  std::size_t distance_{0};
  std::size_t copy_{0};
  part part_{part::tag};
  bool failed_{false};
};

/** @brief The most that `heatshrink_compress` makes of @p size bytes. */
[[nodiscard]] constexpr std::size_t heatshrink_bound(std::size_t size) noexcept { return size + size / 8 + 1; }

namespace detail {

class RELOCO_POINTER heatshrink_bits {
public:
  explicit heatshrink_bits(span<std::byte> out RELOCO_LIFETIMEBOUND) noexcept : out_(out) {}
  void put(std::uint32_t value, unsigned count) noexcept {
    bits_ = bits_ << count | value;
    count_ += count;
    while (count_ >= 8) {
      count_ -= 8;
      byte(bits_ >> count_);
    }
    bits_ &= (std::uint32_t{1} << count_) - 1U;
  }
  [[nodiscard]] result<std::size_t> finish() noexcept {
    if (count_ != 0) {
      byte(bits_ << (8U - count_));
    }
    return size_ <= out_.size() ? result<std::size_t>(size_) : reloco::unexpected(error::capacity_exceeded);
  }

private:
  void byte(std::uint32_t b) noexcept {
    if (size_ < out_.size()) {
      out_[size_] = static_cast<std::byte>(b & 0xFFU);
    }
    ++size_;
  }

  span<std::byte> out_;
  std::size_t size_{0};
  std::uint32_t bits_{0};
  unsigned count_{0};
};

struct heatshrink_copy {
  std::size_t distance{0};
  std::size_t size{0};
};
/** @brief The longest that is before @p at as well, the closest of them. */
[[nodiscard]] inline heatshrink_copy heatshrink_find(span<const std::byte> in, std::size_t at,
                                                     heatshrink_format format) noexcept {
  heatshrink_copy best;
  const std::size_t most = std::min(format.max_copy(), in.size() - at);
  const std::size_t farthest = std::min(format.window_size(), at);
  for (std::size_t d = 1; d <= farthest && best.size < most; ++d) {
    if (in[at - d + best.size] != in[at + best.size]) {
      continue; // cannot be longer
    }
    std::size_t n = 0;
    while (n < most && in[at - d + n] == in[at + n]) {
      ++n;
    }
    if (n > best.size) {
      best = {d, n};
    }
  }
  return best;
}

} // namespace detail

/**
 * @brief Packs @p in into @p out; how much it takes. `capacity_exceeded` if @p out is too small: `heatshrink_bound` is
 * always enough. It needs no memory, but looks through the window for each byte, so a large window takes long.
 */
[[nodiscard]] inline result<std::size_t> heatshrink_compress(span<const std::byte> in, span<std::byte> out,
                                                             heatshrink_format format = {}) noexcept {
  if (!format.is_valid()) {
    return reloco::unexpected(error::invalid_argument);
  }
  detail::heatshrink_bits bits(out);
  const std::size_t copy_cost = std::size_t{1} + format.window_bits + format.lookahead_bits;
  for (std::size_t at = 0; at < in.size();) {
    const detail::heatshrink_copy c = detail::heatshrink_find(in, at, format);
    if (saturating_product(c.size, 9U) > copy_cost) {
      bits.put(0, 1);
      bits.put(static_cast<std::uint32_t>(c.distance - 1), format.window_bits);
      bits.put(static_cast<std::uint32_t>(c.size - 1), format.lookahead_bits);
      at += c.size;
    } else {
      bits.put(0x100U | std::to_integer<std::uint32_t>(in[at]), 9);
      ++at;
    }
  }
  return bits.finish();
}

} // namespace reloco
