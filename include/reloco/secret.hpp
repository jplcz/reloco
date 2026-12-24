// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file secret.hpp
 * @brief `secret<T>`: a key, password or other value that must not leak, after Rust's `secrecy`.
 *
 * - Its bytes are wiped when it dies and when it is moved from (see `secure_wipe.hpp`).
 * - It cannot be copied, printed or compared with `==` by accident. `clone()` and `ct_eq()` say what they do.
 * - The value is reached only through `expose()`, which is easy to search for.
 *
 * @code
 * using key = reloco::secret<reloco::array<std::byte, 32>>;
 * auto k = key::try_init_with([](auto &bytes) noexcept { return reloco::posix::fill_random(bytes); });
 * cipher.start(k->expose());
 * @endcode
 *
 * Make one in place, with `init_with` or `try_init_with`, so that no other copy of the value ever exists; `take` wipes
 * the variable it takes from. A copy made from `expose()` is the caller's to wipe, and the compiler may leave parts of
 * a value in registers and spilled stack slots, which nothing here can reach. Use `secure_vector` for secrets whose
 * size is not fixed, and `posix::locked_memory` to keep one out of swap.
 */

#include "constant_time.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "secure_wipe.hpp"
#include "span.hpp"

#include <functional>
#include <type_traits>
#include <utility>

namespace reloco {

template <typename T> class [[nodiscard]] secret {
  static_assert(std::is_trivially_copyable_v<T> && !std::is_const_v<T>,
                "secret<T>: only a trivially copyable T can be wiped byte by byte");
  static_assert(std::is_nothrow_default_constructible_v<T>, "secret<T>: T must be nothrow default constructible");

public:
  using value_type = T;

  /** @brief A value-initialized secret: zeros, for an array of bytes. */
  secret() noexcept : value_{} {}

  /** @brief Takes the value out of @p from and wipes it there. */
  static secret take(T &from) noexcept {
    secret made;
    made.value_ = from;
    secure_wipe(from);
    return made;
  }

  /** @brief Has @p init fill in the value, given a `T &` to the secret itself, so that it is never anywhere else. */
  template <typename Init> static secret init_with(Init &&init) noexcept {
    secret made;
    std::invoke(std::forward<Init>(init), made.value_);
    return made;
  }
  /** @brief As `init_with`, for an @p init that returns a `result<void>`; what it wrote is wiped if it fails. */
  template <typename Init> [[nodiscard]] static result<secret> try_init_with(Init &&init) noexcept {
    secret made;
    if (const auto r = std::invoke(std::forward<Init>(init), made.value_); !r) {
      return reloco::unexpected(r.error());
    }
    return made;
  }

  secret(secret &&other) noexcept : value_(other.value_) { secure_wipe(other.value_); }
  secret &operator=(secret &&other) noexcept {
    if (this != &other) {
      value_ = other.value_;
      secure_wipe(other.value_);
    }
    return *this;
  }
  secret(const secret &) = delete;
  secret &operator=(const secret &) = delete;
  ~secret() { secure_wipe(value_); }

  /** @brief Another copy of the secret, wiped on its own. */
  secret clone() const noexcept {
    secret made;
    made.value_ = value_;
    return made;
  }

  /** @brief The value itself. Do not copy it further than it must go. */
  [[nodiscard]] const T &expose() const & noexcept RELOCO_LIFETIMEBOUND { return value_; }
  [[nodiscard]] const T &expose() const && = delete;
  /** @brief The value itself, to change it. */
  [[nodiscard]] T &expose_mut() & noexcept RELOCO_LIFETIMEBOUND { return value_; }

  /** @brief Whether both hold the same bytes, in constant time. `T` must have no padding. */
  ct_bool ct_eq(const secret &other) const noexcept {
    static_assert(std::has_unique_object_representations_v<T>, "secret::ct_eq: T has padding, or equal values with "
                                                               "different bytes");
    return reloco::ct_eq(span<const T>(&value_, 1).as_bytes(), span<const T>(&other.value_, 1).as_bytes());
  }

  /** @brief `==` could take a time that depends on the secret: use `ct_eq`. */
  friend bool operator==(const secret &, const secret &) = delete;
  friend bool operator!=(const secret &, const secret &) = delete;

private:
  T value_;
};

} // namespace reloco
