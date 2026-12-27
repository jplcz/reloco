// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file cobs.hpp
 * @brief Packets over a serial line: COBS (Consistent Overhead Byte Stuffing), and frames of it with a CRC.
 *
 * COBS takes the zeros out of data, at a cost of one byte in 254, so that a zero can end each packet. A receiver that
 * lost bytes, or starts listening in the middle, is back in step at the next zero.
 *
 * @code
 * reloco::array<std::byte, reloco::frame_bound(100)> wire;
 * auto n = reloco::write_frame(packet, wire.as_span());             // result<std::size_t>: COBS, CRC and the zero
 *
 * reloco::array<std::byte, 104> storage;                            // the longest packet and its CRC
 * reloco::frame_reader<> frames(storage.as_span());
 * for (auto left = received; !left.empty();) {                      // pieces of any size, as they come
 *   const auto part = frames.next(left);
 *   left = left.subspan(part.consumed);
 *   if (part.packet.has_value()) use(*part.packet);                 // valid until the next call
 * }
 * @endcode
 *
 * Damaged frames are dropped and counted: a line that loses bytes does so at any time, and the packets after the loss
 * are good. The CRC finds damage, not forgery. `write_frame` and `frame_reader` use `crc32` unless told otherwise; both
 * ends must use the same one. It goes after the data, its lowest byte first.
 *
 * `cobs_encode` and `cobs_decode` are the coding alone, without the zero at the end.
 */

#include "crc.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief The most bytes that `cobs_encode` writes for @p size bytes. */
[[nodiscard]] constexpr std::size_t cobs_bound(std::size_t size) noexcept { return size + size / 254U + 1U; }

namespace detail {

/** @brief Writes COBS piece by piece. */
class RELOCO_POINTER cobs_writer {
public:
  constexpr explicit cobs_writer(span<std::byte> out RELOCO_LIFETIMEBOUND) noexcept : out_(out) {}

  constexpr void put(std::byte b) noexcept {
    if (size_ - code_at_ == 0xFFU) { // 254 bytes without a zero: the code says that none follows
      close();
    }
    if (b == std::byte{0}) {
      close();
    } else {
      append(b);
    }
  }
  constexpr void put(span<const std::byte> data) noexcept {
    for (const std::byte b : data) {
      put(b);
    }
  }
  /** @brief The bytes written; `capacity_exceeded` if they did not fit. */
  [[nodiscard]] result<std::size_t> finish() noexcept {
    const std::size_t end = size_;
    close();
    if (end > out_.size()) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    return end;
  }

private:
  constexpr void append(std::byte b) noexcept {
    if (size_ < out_.size()) {
      out_[size_] = b;
    }
    ++size_;
  }
  /** @brief Puts the distance to here where the last block began, and begins another. */
  constexpr void close() noexcept {
    if (code_at_ < out_.size()) {
      out_[code_at_] = static_cast<std::byte>(size_ - code_at_);
    }
    code_at_ = size_;
    ++size_;
  }

  span<std::byte> out_;
  std::size_t code_at_{0};
  std::size_t size_{1};
};

/** @brief Reads COBS byte by byte. */
class cobs_state {
public:
  /** @brief The byte that @p b, which is not zero, stands for, if any. */
  [[nodiscard]] constexpr optional<std::byte> take(std::byte b) noexcept {
    if (left_ != 0) {
      --left_;
      return b;
    }
    const bool zero = zero_follows_;
    left_ = static_cast<std::uint8_t>(std::to_integer<unsigned>(b) - 1U);
    zero_follows_ = b != std::byte{0xFF};
    return zero ? optional<std::byte>(std::byte{0}) : optional<std::byte>();
  }
  /** @brief The data may end here. */
  [[nodiscard]] constexpr bool complete() const noexcept { return left_ == 0; }

private:
  std::uint8_t left_{0};
  bool zero_follows_{false};
};

} // namespace detail

/** @brief Writes @p in without its zeros; the bytes written, at most `cobs_bound(in.size())`, or `capacity_exceeded`.
 * @p out must not overlap @p in. */
[[nodiscard]] inline result<std::size_t> cobs_encode(span<const std::byte> in, span<std::byte> out) noexcept {
  detail::cobs_writer w(out);
  w.put(in);
  return w.finish();
}

/** @brief The reverse; the bytes written, always fewer than @p in has. `bad_message` if @p in is not COBS,
 * `capacity_exceeded` if @p out is too small. */
[[nodiscard]] inline result<std::size_t> cobs_decode(span<const std::byte> in, span<std::byte> out) noexcept {
  detail::cobs_state state;
  std::size_t size = 0;
  for (const std::byte b : in) {
    if (b == std::byte{0}) {
      return reloco::unexpected(error::bad_message);
    }
    if (const optional<std::byte> got = state.take(b); got.has_value()) {
      if (size == out.size()) {
        return reloco::unexpected(error::capacity_exceeded);
      }
      out[size] = *got;
      ++size;
    }
  }
  if (in.empty() || !state.complete()) {
    return reloco::unexpected(error::bad_message);
  }
  return size;
}

/** @brief The most bytes that `write_frame` writes for a packet of @p size bytes. */
template <typename Crc = crc32> [[nodiscard]] constexpr std::size_t frame_bound(std::size_t size) noexcept {
  return cobs_bound(size + sizeof(typename Crc::value_type)) + 1U;
}

/** @brief Writes a packet, @p head and then @p packet, and its CRC in COBS, and the zero that ends it; the bytes
 * written, or `capacity_exceeded`. @p out must not overlap the others. */
template <typename Crc = crc32>
[[nodiscard]] result<std::size_t> write_frame(span<const std::byte> head, span<const std::byte> packet,
                                              span<std::byte> out) noexcept {
  detail::cobs_writer w(out);
  w.put(head);
  w.put(packet);
  Crc crc;
  crc.update(head);
  crc.update(packet);
  const std::uint64_t sum = crc.value();
  for (std::size_t i = 0; i < sizeof(typename Crc::value_type); ++i) {
    w.put(static_cast<std::byte>(sum >> (8U * i) & 0xFFU));
  }
  const result<std::size_t> size = w.finish();
  if (!size || *size == out.size()) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  out[*size] = std::byte{0};
  return *size + 1U;
}

/** @brief A frame of @p packet alone. */
template <typename Crc = crc32>
[[nodiscard]] result<std::size_t> write_frame(span<const std::byte> packet, span<std::byte> out) noexcept {
  return write_frame<Crc>(span<const std::byte>(), packet, out);
}

/** @brief What `frame_reader::next` made of its input. */
struct RELOCO_POINTER frame_part {
  std::size_t consumed{0}; ///< The bytes of the input that are done with.
  optional<span<const std::byte>> packet{};
};

namespace detail {

/** @brief `frame_reader` without its storage, which every call gets, always the same. */
template <typename Crc> class frame_scanner {
public:
  static constexpr std::size_t crc_size = sizeof(typename Crc::value_type);

  [[nodiscard]] constexpr frame_part next(span<const std::byte> in,
                                          span<std::byte> storage RELOCO_LIFETIMEBOUND) noexcept {
    std::size_t at = 0;
    while (at < in.size()) {
      const std::byte b = in[at];
      ++at;
      if (b != std::byte{0}) {
        begun_ = true;
        if (const optional<std::byte> got = state_.take(b); got.has_value()) {
          append(*got, storage);
        }
        continue;
      }
      const bool begun = begun_; // zeros may also fill an idle line
      const span<const std::byte> all = span<const std::byte>(storage).first(size_);
      const bool good = state_.complete() && !too_long_ && size_ >= crc_size && sum_matches(all);
      restart();
      if (good) {
        return {at, all.first(all.size() - crc_size)};
      }
      dropped_ += begun ? 1U : 0U;
    }
    return {at, nullopt};
  }
  [[nodiscard]] constexpr std::size_t dropped() const noexcept { return dropped_; }

private:
  constexpr void append(std::byte b, span<std::byte> storage) noexcept {
    if (size_ == storage.size()) {
      too_long_ = true;
      return;
    }
    storage[size_] = b;
    ++size_;
  }
  [[nodiscard]] static constexpr bool sum_matches(span<const std::byte> all) noexcept {
    const std::size_t size = all.size() - crc_size;
    std::uint64_t sent = 0;
    for (std::size_t i = 0; i < crc_size; ++i) {
      sent |= std::to_integer<std::uint64_t>(all[size + i]) << (8U * i);
    }
    return Crc::compute(all.first(size)) == sent;
  }
  constexpr void restart() noexcept {
    state_ = {};
    size_ = 0;
    too_long_ = false;
    begun_ = false;
  }

  std::size_t size_{0};
  std::size_t dropped_{0};
  cobs_state state_{};
  bool too_long_{false};
  bool begun_{false};
};

} // namespace detail

/** @brief Finds the packets of `write_frame` in what a line receives. */
template <typename Crc = crc32> class RELOCO_POINTER frame_reader {
public:
  static constexpr std::size_t crc_size = sizeof(typename Crc::value_type);

  /** @brief @p storage takes one packet and its CRC; longer ones are dropped. */
  constexpr explicit frame_reader(span<std::byte> storage RELOCO_LIFETIMEBOUND) noexcept : storage_(storage) {}

  /**
   * @brief Looks at @p in up to the end of a good packet, or all of it. The packet is a view into the storage, until
   * the next call.
   */
  [[nodiscard]] constexpr frame_part next(span<const std::byte> in) noexcept RELOCO_LIFETIMEBOUND {
    return scanner_.next(in, storage_);
  }

  /** @brief How many frames were damaged or too long. */
  [[nodiscard]] constexpr std::size_t dropped() const noexcept { return scanner_.dropped(); }

private:
  span<std::byte> storage_;
  detail::frame_scanner<Crc> scanner_{};
};

} // namespace reloco
