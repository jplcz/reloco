// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file untrusted.hpp
 * @brief `untrusted<T>` and `untrusted_bytes`: data that crosses a trust boundary, and memory the other side can still
 * change.
 *
 * Two bugs live at such a boundary (a guest's ring, a user-space buffer, shared memory, a packet). One is using a
 * value nobody checked. The other is the double fetch: checking a length in shared memory, then reading it again to
 * use it, after the other side changed it. These types leave no way to write either by accident:
 *
 * - `untrusted_bytes` lends out no reference to the memory; every read copies.
 * - What it reads is an `untrusted<T>`, which gives up its value only through a check, and only once.
 *
 * @code
 * const reloco::untrusted_bytes ring(shared);
 * auto length = ring.read<std::uint32_t>(offset);                          // result<untrusted<std::uint32_t>>
 * if (!length) return reloco::unexpected(length.error());
 * auto size = std::move(*length).at_most(std::uint32_t{max_packet});       // result<std::uint32_t>
 * @endcode
 *
 * `fetch<T>(source, offset)` does the same for any source with `read(offset, span<std::byte>)`, such as
 * `shared_memory_map`. `T` must be valid for every bit pattern (`is_from_bytes`, see `from_bytes.hpp`): the check is
 * about what the value means, never about whether it is a value at all.
 */

#include "detail/floating.hpp"
#include "detail/shared_bytes.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "from_bytes.hpp"
#include "lifetime.hpp"
#include "span.hpp"

#include <cstddef>
#include <functional>
#include <type_traits>
#include <utility>

namespace reloco {

/**
 * @brief A value from outside that nobody has checked yet.
 *
 * Every way to the value consumes the object and takes a check. Move-only, so one fetch is checked once.
 */
template <typename T> class [[nodiscard]] untrusted {
  static_assert(std::is_trivially_copyable_v<T> && is_from_bytes_v<T>,
                "untrusted<T>: outside data can hold any bytes, so every bit pattern must be a T (is_from_bytes)");

public:
  using value_type = T;

  explicit constexpr untrusted(const T &value) noexcept : value_(value) {}
  untrusted(untrusted &&) noexcept = default;
  untrusted &operator=(untrusted &&) noexcept = default;
  untrusted(const untrusted &) = delete;
  untrusted &operator=(const untrusted &) = delete;

  /** @brief The value if @p check, a predicate on `const T &`, accepts it; `error::security_violation` otherwise. */
  template <typename Check> [[nodiscard]] constexpr result<T> validate(Check &&check) && noexcept {
    static_assert(std::is_invocable_r_v<bool, Check, const T &>, "untrusted::validate takes a predicate on const T &");
    if (!std::invoke(std::forward<Check>(check), std::as_const(value_))) {
      return reloco::unexpected(error::security_violation);
    }
    return value_;
  }

  /** @brief What @p parse makes of the value: a `result<U>`, so that checking and converting are one step. */
  template <typename Parse> [[nodiscard]] constexpr auto parse(Parse &&parse) && noexcept {
    return std::invoke(std::forward<Parse>(parse), std::as_const(value_));
  }

  /** @brief The number if it is less than @p limit (an index into @p limit elements); `error::out_of_range` if not. */
  [[nodiscard]] constexpr result<T> below(T limit) && noexcept {
    static_assert(std::is_unsigned_v<T>, "untrusted::below needs an unsigned number: use within for a signed one");
    if (!(value_ < limit)) {
      return reloco::unexpected(error::out_of_range);
    }
    return value_;
  }
  /** @brief The number if it is not more than @p limit (a size); `error::out_of_range` otherwise. */
  [[nodiscard]] constexpr result<T> at_most(T limit) && noexcept {
    static_assert(std::is_unsigned_v<T>, "untrusted::at_most needs an unsigned number: use within for a signed one");
    return std::move(*this).within(T{}, limit);
  }
  /** @brief The number if `low <= value <= high`; `error::out_of_range` otherwise (always for a NaN). */
  [[nodiscard]] constexpr result<T> within(T low, T high) && noexcept {
    static_assert(std::is_arithmetic_v<T>, "untrusted::within needs a number");
    if (!(value_ >= low && value_ <= high)) {
      return reloco::unexpected(error::out_of_range);
    }
    return value_;
  }

  /** @brief The value, unchecked. */
  RELOCO_UNSAFE("callers use the value only where any value is harmless, or check it themselves")
  [[nodiscard]] constexpr T trust() && noexcept { return value_; }

private:
  T value_;
};

/**
 * @brief Copies one `T` out of @p source at @p offset. @p source has `read(offset, span<std::byte>)` returning
 * `result<void>`, and its errors are passed on.
 */
template <typename T, typename Source>
[[nodiscard]] result<untrusted<T>> fetch(const Source &source, std::size_t offset) noexcept {
  T value{};
  if (const auto r = source.read(offset, bytes_of_mut(value)); !r) {
    return reloco::unexpected(r.error());
  }
  return untrusted<T>(value);
}

/**
 * @brief A view of memory that someone outside this program may be changing.
 *
 * Reads copy, a byte at a time with relaxed atomic loads: one that overlaps a write returns part old and part new
 * bytes, which the check on the copy then judges. They order nothing else; synchronize through other means.
 */
class RELOCO_POINTER RELOCO_SEND RELOCO_SYNC RELOCO_UNSAFE("the bytes are only read, by atomic loads") untrusted_bytes {
public:
  constexpr untrusted_bytes() noexcept = default;
  /** @brief Views memory this program lends to the other side. Until the view ends, use it only through views. */
  explicit untrusted_bytes(span<std::byte> memory RELOCO_LIFETIMEBOUND) noexcept : data_(memory.data()), size_(memory.size()) {}

  /** @brief Views @p size bytes that are not this program's own, such as a mapping of a guest's memory. */
  RELOCO_UNSAFE("callers pass size readable bytes that stay mapped while the view is used, and that this program "
                "accesses only atomically")
  [[nodiscard]] static untrusted_bytes from_raw(std::byte *data, std::size_t size) noexcept {
    RELOCO_UNSAFE("this function's contract: callers pass size readable bytes that stay mapped while the view is used, "
                  "and that this program accesses only atomically") {
      return untrusted_bytes(data, size);
    }
  }

  [[nodiscard]] constexpr std::size_t size() const noexcept { return size_; }
  [[nodiscard]] constexpr bool empty() const noexcept { return size_ == 0; }

  /** @brief Copies one `T` out; `error::out_of_bounds` if it does not lie within the view. Any alignment will do. */
  template <typename T> [[nodiscard]] result<untrusted<T>> read(std::size_t offset) const noexcept {
    return fetch<T>(*this, offset);
  }

  /** @brief Fills @p out from @p offset; `error::out_of_bounds`, copying nothing, if that passes the end. */
  result<void> read(std::size_t offset, span<std::byte> out) const noexcept {
    if (!contains(offset, out.size())) {
      return reloco::unexpected(error::out_of_bounds);
    }
    if (!out.empty()) {
      RELOCO_UNSAFE("the range was checked, and the constructor's callers access the bytes only atomically") {
        detail::load_shared_bytes(data_ + offset, out);
      }
    }
    return {};
  }

  /** @brief The @p size bytes from @p offset; `error::out_of_bounds` if they do not lie within the view. */
  [[nodiscard]] result<untrusted_bytes> subview(std::size_t offset, std::size_t size) const noexcept {
    if (!contains(offset, size)) {
      return reloco::unexpected(error::out_of_bounds);
    }
    RELOCO_UNSAFE("the range was checked, and lies within the bytes this view may read") {
      return untrusted_bytes(data_ + offset, size);
    }
  }

protected:
  RELOCO_UNSAFE("callers pass size readable bytes, accessed only atomically while the view is used")
  constexpr untrusted_bytes(std::byte *data, std::size_t size) noexcept : data_(data), size_(size) {}

  [[nodiscard]] constexpr bool contains(std::size_t offset, std::size_t size) const noexcept {
    return offset <= size_ && size <= size_ - offset;
  }

  RELOCO_UNSAFE("size_ readable bytes, accessed only atomically")
  std::byte *data_{nullptr};
  std::size_t size_{0};
};

/** @brief An `untrusted_bytes` that can also be written. Writing is `const`: the memory is shared anyway. */
class RELOCO_POINTER RELOCO_SEND RELOCO_SYNC RELOCO_UNSAFE("const members change the bytes only by atomic stores")
    untrusted_bytes_mut : public untrusted_bytes {
public:
  constexpr untrusted_bytes_mut() noexcept = default;
  explicit untrusted_bytes_mut(span<std::byte> memory RELOCO_LIFETIMEBOUND) noexcept : untrusted_bytes(memory) {}

  RELOCO_UNSAFE("callers pass size readable and writable bytes that stay mapped while the view is used, and that this "
                "program accesses only atomically")
  [[nodiscard]] static untrusted_bytes_mut from_raw(std::byte *data, std::size_t size) noexcept {
    RELOCO_UNSAFE("this function's contract: callers pass size readable and writable bytes that stay mapped while the "
                  "view is used, and that this program accesses only atomically") {
      return untrusted_bytes_mut(data, size);
    }
  }

  /**
   * @brief Stores @p value at @p offset; `error::out_of_bounds`, storing nothing, if it does not fit. `T` must have no
   * padding, whose bytes would tell the other side what was in this program's memory.
   */
  template <typename T> result<void> write(std::size_t offset, const T &value) const noexcept {
    static_assert(std::is_trivially_copyable_v<T> &&
                      (std::has_unique_object_representations_v<T> || detail::is_float_v<T>),
                  "untrusted_bytes_mut::write: T has padding, which would leak memory to the other side");
    static_assert(!std::is_pointer_v<T>, "untrusted_bytes_mut::write: a pointer tells the other side an address");
    return write(offset, span<const T>(&value, 1).as_bytes());
  }

  /** @brief Copies @p bytes to @p offset; `error::out_of_bounds`, copying nothing, if that passes the end. */
  result<void> write(std::size_t offset, span<const std::byte> bytes) const noexcept {
    if (!contains(offset, bytes.size())) {
      return reloco::unexpected(error::out_of_bounds);
    }
    if (!bytes.empty()) {
      RELOCO_UNSAFE("the range was checked, the bytes are writable, and they are accessed only atomically") {
        detail::store_shared_bytes(data_ + offset, bytes);
      }
    }
    return {};
  }

  /** @brief As `untrusted_bytes::subview`, still writable. */
  [[nodiscard]] result<untrusted_bytes_mut> subview(std::size_t offset, std::size_t size) const noexcept {
    if (!contains(offset, size)) {
      return reloco::unexpected(error::out_of_bounds);
    }
    RELOCO_UNSAFE("the range was checked, and lies within the bytes this view may access") {
      return untrusted_bytes_mut(data_ + offset, size);
    }
  }

private:
  RELOCO_UNSAFE("callers pass size writable bytes, accessed only atomically while the view is used")
  constexpr untrusted_bytes_mut(std::byte *data, std::size_t size) noexcept {
    data_ = data;
    size_ = size;
  }
};

} // namespace reloco
