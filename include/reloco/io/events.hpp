// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file events.hpp
 * @brief The readiness flags of the I/O reactor: what a watch waits for (`interest`), what it is told
 * (`io_events`), and how it is told (`trigger`).
 */

#include "../detail/compat.hpp"
#include "../lifetime.hpp"

#include <cstdint>

namespace reloco::io {

/**
 * @brief A set of readiness conditions. Used both for what a watch asks for and for what it is told:
 * `readable`, `writable` and `priority` can be asked for; `error` and `hangup` are always reported.
 */
class RELOCO_COPYABLE io_events {
public:
  using bits_type = std::uint32_t;

  static constexpr bits_type readable_bit = 1U << 0U;
  static constexpr bits_type writable_bit = 1U << 1U;
  static constexpr bits_type priority_bit = 1U << 2U;
  static constexpr bits_type error_bit = 1U << 3U;
  static constexpr bits_type hangup_bit = 1U << 4U;
  static constexpr bits_type all_bits = 0x1FU;

  constexpr io_events() noexcept = default;
  constexpr explicit io_events(bits_type bits) noexcept : bits_(bits & all_bits) {}

  [[nodiscard]] static constexpr io_events none() noexcept { return io_events(); }
  [[nodiscard]] static constexpr io_events readable() noexcept { return io_events(readable_bit); }
  [[nodiscard]] static constexpr io_events writable() noexcept { return io_events(writable_bit); }
  [[nodiscard]] static constexpr io_events priority() noexcept { return io_events(priority_bit); }
  [[nodiscard]] static constexpr io_events error() noexcept { return io_events(error_bit); }
  [[nodiscard]] static constexpr io_events hangup() noexcept { return io_events(hangup_bit); }

  [[nodiscard]] constexpr bits_type bits() const noexcept { return bits_; }
  [[nodiscard]] constexpr bool empty() const noexcept { return bits_ == 0; }
  [[nodiscard]] constexpr bool is_readable() const noexcept { return (bits_ & readable_bit) != 0; }
  [[nodiscard]] constexpr bool is_writable() const noexcept { return (bits_ & writable_bit) != 0; }
  [[nodiscard]] constexpr bool is_priority() const noexcept { return (bits_ & priority_bit) != 0; }
  [[nodiscard]] constexpr bool is_error() const noexcept { return (bits_ & error_bit) != 0; }
  [[nodiscard]] constexpr bool is_hangup() const noexcept { return (bits_ & hangup_bit) != 0; }
  /** @brief Whether any of @p other is set. */
  [[nodiscard]] constexpr bool any_of(io_events other) const noexcept { return (bits_ & other.bits_) != 0; }

  [[nodiscard]] friend constexpr io_events operator|(io_events a, io_events b) noexcept {
    return io_events(a.bits_ | b.bits_);
  }
  [[nodiscard]] friend constexpr io_events operator&(io_events a, io_events b) noexcept {
    return io_events(a.bits_ & b.bits_);
  }
  constexpr io_events &operator|=(io_events other) & noexcept {
    bits_ |= other.bits_;
    return *this;
  }
  /** @brief These events with every one of @p other cleared. */
  [[nodiscard]] constexpr io_events without(io_events other) const noexcept { return io_events(bits_ & ~other.bits_); }
  [[nodiscard]] friend constexpr bool operator==(io_events a, io_events b) noexcept { return a.bits_ == b.bits_; }
  [[nodiscard]] friend constexpr bool operator!=(io_events a, io_events b) noexcept { return a.bits_ != b.bits_; }

  /** @brief What a watch is told for interest @p wanted: the wanted conditions present in @p raw, plus `error` and
   * `hangup`, which are always reported. */
  [[nodiscard]] static constexpr io_events filter(io_events raw, io_events wanted) noexcept {
    return raw & (wanted | error() | hangup());
  }

private:
  bits_type bits_{0};
};

/** @brief What a watch asks for: an `io_events` made of `readable`, `writable` and `priority`. */
using interest = io_events;

/** @brief How a watch is told about readiness. */
enum class trigger : std::uint8_t {
  /** @brief Every time the reactor runs while the source is ready. */
  level,
  /** @brief When the source becomes ready (again); a backend without edge triggering reports this as `level`. */
  edge,
  /** @brief Once; the watch is then disarmed until `rearm`. */
  oneshot,
};

} // namespace reloco::io
