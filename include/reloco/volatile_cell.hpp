// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file volatile_cell.hpp
 * @brief Rust's `VolatileCell<T>` (the `vcell` crate): a value that other hardware reads and writes as well, such
 * as a DMA descriptor word a device controller fills in. It is changed through shared access, and every `get()`
 * and `set()` is a volatile access: the compiler never caches, merges or drops one, so a loop polling a completion
 * bit sees the device's store. Ordering against other memory stays the caller's (a barrier), as with Rust's
 * `read_volatile` and `write_volatile`.
 *
 * @code
 * struct descriptor {
 *   reloco::volatile_cell<std::uint32_t> status;
 * };
 * const descriptor &d = block.at<descriptor>(0); // shared: the device writes it too
 * while ((d.status.get() & done_bit) == 0) {}
 * @endcode
 */

#include "from_bytes.hpp"
#include "lifetime.hpp"
#include "relocatable.hpp"
#include "send_sync.hpp"

#include <type_traits>

namespace reloco {

/** @brief A scalar that other hardware may read and write at any time: volatile access through `&self`. */
template <typename T> class volatile_cell : private detail::requires_explicit_send_sync {
  static_assert(std::is_scalar_v<T> && !std::is_pointer_v<T>,
                "volatile_cell holds a number or an enum: a device word, never a pointer");

public:
  constexpr volatile_cell() noexcept : value_() {}
  constexpr explicit volatile_cell(T value) noexcept : value_(value) {}
  /** @brief A copy is one volatile read of @p other (a snapshot of a descriptor). */
  volatile_cell(const volatile_cell &other) noexcept : value_(other.get()) {}
  /** @brief One volatile read of @p other, then one volatile write of this cell. */
  volatile_cell &operator=(const volatile_cell &other) noexcept {
    set(other.get());
    return *this;
  }
  ~volatile_cell() = default;

  /** @brief The current value, read once (Rust's `VolatileCell::get`). */
  [[nodiscard]] T get() const noexcept { return value_; }
  /** @brief Stores @p value once, through shared access (Rust's `VolatileCell::set`). */
  void set(T value) const noexcept { value_ = value; }

private:
  RELOCO_UNSAFE("written only by set(), one volatile store of a scalar: Rust's VolatileCell holds an UnsafeCell, and "
                "a device may change it at any time anyway")
  mutable volatile T value_;
};

/** @brief Every bit pattern is a `volatile_cell<T>` exactly when it is a `T`: the cell holds nothing else. */
template <typename T>
struct RELOCO_UNSAFE("it holds one T and nothing else") is_from_bytes<volatile_cell<T>> : is_from_bytes<T> {};

template <typename T>
struct RELOCO_UNSAFE("it holds one scalar and nothing else") is_trivially_relocatable<volatile_cell<T>>
    : std::true_type {};

template <typename T>
struct RELOCO_UNSAFE("it holds one scalar and nothing else; moved to another thread, only that thread reaches it")
    is_send<volatile_cell<T>> : std::true_type {};

/** @brief Shared access changes the value without synchronization: never `Sync` (as Rust's `VolatileCell`). */
template <typename T> struct is_sync<volatile_cell<T>> : std::false_type {};

} // namespace reloco
