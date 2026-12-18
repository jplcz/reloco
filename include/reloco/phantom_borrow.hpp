// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file phantom_borrow.hpp
 * @brief `phantom_borrow<T>`: a zero-size borrow of a `T`, matching Rust's `PhantomData<&'a T>`. */

#include "lifetime.hpp"

namespace reloco {

/**
 * @brief A borrow of a `T` that stores nothing, matching Rust's `PhantomData<&'a T>`.
 *
 * A handle to a resource that is not memory (a descriptor number, a kernel handle) keeps one as a field to borrow
 * the object that owns the resource: built from that owner, the handle cannot outlive it, as reloco-tidy and clang
 * see it. Default-constructed it borrows nothing, for a handle whose resource lives for the whole program or that
 * unsafe code vouches for.
 *
 * @code
 * class borrowed_fd {
 * public:
 *   explicit borrowed_fd(const owned_fd &owner RELOCO_LIFETIMEBOUND) noexcept : fd_(owner.raw()), owner_(owner) {}
 * private:
 *   int fd_;
 *   RELOCO_NO_UNIQUE_ADDRESS phantom_borrow<owned_fd> owner_;
 * };
 * @endcode
 */
template <typename T> class RELOCO_POINTER RELOCO_PHANTOM_BORROW phantom_borrow {
public:
  constexpr phantom_borrow() noexcept = default;
  constexpr explicit phantom_borrow(const T &owner RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    (void)owner;
  }
};

} // namespace reloco
