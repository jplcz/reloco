// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file special_member_gates.hpp
 * @brief Empty bases that delete a special member of the deriving class when a condition fails: a class whose
 * copy or move is written once (in a storage base) gets the copy or move its value type has, as Rust derives
 * `Clone` only for `T: Clone`. `std::is_copy_constructible` and friends then answer for the deriving class.
 */

namespace reloco::detail {

// Empty bases that conditionally delete a special member of the deriving class.
template <bool Enabled> struct copy_ctor_gate {};
template <> struct copy_ctor_gate<false> {
  copy_ctor_gate() = default;
  ~copy_ctor_gate() = default;
  copy_ctor_gate(const copy_ctor_gate &) = delete;
  copy_ctor_gate(copy_ctor_gate &&) = default;
  copy_ctor_gate &operator=(const copy_ctor_gate &) = default;
  copy_ctor_gate &operator=(copy_ctor_gate &&) = default;
};
template <bool Enabled> struct move_ctor_gate {};
template <> struct move_ctor_gate<false> {
  move_ctor_gate() = default;
  ~move_ctor_gate() = default;
  move_ctor_gate(const move_ctor_gate &) = default;
  move_ctor_gate(move_ctor_gate &&) = delete;
  move_ctor_gate &operator=(const move_ctor_gate &) = default;
  move_ctor_gate &operator=(move_ctor_gate &&) = default;
};
template <bool Enabled> struct copy_assign_gate {};
template <> struct copy_assign_gate<false> {
  copy_assign_gate() = default;
  ~copy_assign_gate() = default;
  copy_assign_gate(const copy_assign_gate &) = default;
  copy_assign_gate(copy_assign_gate &&) = default;
  copy_assign_gate &operator=(const copy_assign_gate &) = delete;
  copy_assign_gate &operator=(copy_assign_gate &&) = default;
};
template <bool Enabled> struct move_assign_gate {};
template <> struct move_assign_gate<false> {
  move_assign_gate() = default;
  ~move_assign_gate() = default;
  move_assign_gate(const move_assign_gate &) = default;
  move_assign_gate(move_assign_gate &&) = default;
  move_assign_gate &operator=(const move_assign_gate &) = default;
  move_assign_gate &operator=(move_assign_gate &&) = delete;
};

} // namespace reloco::detail
