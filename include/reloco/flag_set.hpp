// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file flag_set.hpp
 * @brief Rust `bitflags`: a type-safe set of flags stored in one integer.
 *
 * Why it exists: hardware registers, permissions and option words are bit masks. With plain integers nothing stops
 * `READ | 0x80` or mixing flags of different kinds, and `~mask` happily sets bits that mean nothing. `flag_set<E>`
 * keeps the compact representation but only accepts values of one scoped enum `E`, and it knows which bits are valid.
 *
 * ```cpp
 * enum class perm : std::uint8_t { read = 1, write = 2, exec = 4 };
 *
 * template <> struct reloco::flag_set_traits<perm> {
 *   static constexpr std::uint8_t all = 7;  // every valid bit
 * };
 * RELOCO_FLAG_SET_OPERATORS(perm)           // in the enum's namespace: lets you write perm::read | perm::write
 *
 * auto p = perm::read | perm::write;        // flag_set<perm>
 * p.insert(perm::exec);
 * bool can_write = p.contains(perm::write);
 * auto rest = ~p;                           // only valid bits: here empty
 * auto parsed = reloco::flag_set<perm>::from_bits(raw);  // empty optional when raw has unknown bits
 * ```
 *
 * Enumerators may be single bits or named combinations (`read_write = 3`). Every enumerator must lie inside `all`
 * (checked with `RELOCO_ASSERT` when a flag is converted to a set).
 */

#include "detail/assert.hpp"
#include "hash.hpp"
#include "optional.hpp"

#include <type_traits>

namespace reloco {

/**
 * @brief Opt-in customization point. Specialize with `static constexpr <underlying type> all = <mask of valid bits>;`.
 */
template <typename E, typename Enable = void> struct flag_set_traits;

/** @brief A set of flags of scoped enum `E`; see the file comment. */
template <typename E> class flag_set {
  static_assert(std::is_enum_v<E>, "flag_set<E> needs an enum");
  using bits_type = std::underlying_type_t<E>;
  static constexpr bits_type ALL = flag_set_traits<E>::all;

public:
  using enum_type = E;
  using underlying_type = bits_type;

  constexpr flag_set() noexcept = default;
  // NOLINTNEXTLINE(reloco-explicit-conversion): a single flag is a set of one, as in Rust's bitflags.
  constexpr flag_set(E flag) noexcept : bits_(static_cast<bits_type>(flag)) {
    RELOCO_ASSERT((bits_ & static_cast<bits_type>(~ALL)) == 0, "flag outside the declared mask of valid bits");
  }

  /** @brief The set containing every valid flag. */
  [[nodiscard]] static constexpr flag_set all() noexcept { return from_raw(ALL); }
  /** @brief The empty set. */
  [[nodiscard]] static constexpr flag_set none() noexcept { return flag_set(); }

  /** @brief Builds a set from raw bits; empty when any bit is not a valid flag. */
  [[nodiscard]] static constexpr optional<flag_set> from_bits(bits_type bits) noexcept {
    if ((bits & static_cast<bits_type>(~ALL)) != 0) {
      return nullopt;
    }
    return optional<flag_set>(from_raw(bits));
  }
  /** @brief Builds a set from raw bits, silently dropping bits that are not valid flags. */
  [[nodiscard]] static constexpr flag_set from_bits_truncate(bits_type bits) noexcept {
    return from_raw(static_cast<bits_type>(bits & ALL));
  }

  [[nodiscard]] constexpr bits_type bits() const noexcept { return bits_; }
  [[nodiscard]] constexpr bool is_empty() const noexcept { return bits_ == 0; }
  [[nodiscard]] constexpr bool is_all() const noexcept { return bits_ == ALL; }

  /** @brief True when every flag of @p other is in this set. */
  [[nodiscard]] constexpr bool contains(flag_set other) const noexcept { return (bits_ & other.bits_) == other.bits_; }
  /** @brief True when at least one flag of @p other is in this set. */
  [[nodiscard]] constexpr bool intersects(flag_set other) const noexcept { return (bits_ & other.bits_) != 0; }

  constexpr void insert(flag_set other) noexcept { bits_ = static_cast<bits_type>(bits_ | other.bits_); }
  constexpr void remove(flag_set other) noexcept { bits_ = static_cast<bits_type>(bits_ & ~other.bits_); }
  constexpr void toggle(flag_set other) noexcept { bits_ = static_cast<bits_type>(bits_ ^ other.bits_); }
  constexpr void set(flag_set other, bool on) noexcept {
    if (on) {
      insert(other);
    } else {
      remove(other);
    }
  }

  [[nodiscard]] friend constexpr flag_set operator|(flag_set a, flag_set b) noexcept {
    return from_raw(static_cast<bits_type>(a.bits_ | b.bits_));
  }
  [[nodiscard]] friend constexpr flag_set operator&(flag_set a, flag_set b) noexcept {
    return from_raw(static_cast<bits_type>(a.bits_ & b.bits_));
  }
  [[nodiscard]] friend constexpr flag_set operator^(flag_set a, flag_set b) noexcept {
    return from_raw(static_cast<bits_type>(a.bits_ ^ b.bits_));
  }
  /** @brief Set difference: the flags of @p a that are not in @p b. */
  [[nodiscard]] friend constexpr flag_set operator-(flag_set a, flag_set b) noexcept {
    return from_raw(static_cast<bits_type>(a.bits_ & ~b.bits_));
  }
  /** @brief Complement within the valid flags only. */
  [[nodiscard]] constexpr flag_set operator~() const noexcept { return from_raw(static_cast<bits_type>(~bits_ & ALL)); }

  constexpr flag_set &operator|=(flag_set o) & noexcept { return *this = *this | o; }
  constexpr flag_set &operator&=(flag_set o) & noexcept { return *this = *this & o; }
  constexpr flag_set &operator^=(flag_set o) & noexcept { return *this = *this ^ o; }
  constexpr flag_set &operator-=(flag_set o) & noexcept { return *this = *this - o; }

  [[nodiscard]] friend constexpr bool operator==(flag_set a, flag_set b) noexcept { return a.bits_ == b.bits_; }
  [[nodiscard]] friend constexpr bool operator!=(flag_set a, flag_set b) noexcept { return a.bits_ != b.bits_; }

private:
  static constexpr flag_set from_raw(bits_type bits) noexcept {
    flag_set s;
    s.bits_ = bits;
    return s;
  }

  bits_type bits_ = 0;
};

/** @brief A flag set hashes as its raw bits. */
template <typename E> struct hash_traits<flag_set<E>> {
  template <typename H> static constexpr void hash(H &h, const flag_set<E> &v) noexcept {
    hash_traits<typename flag_set<E>::underlying_type>::hash(h, v.bits());
  }
};

} // namespace reloco

/**
 * @brief Defines `E | E`, `E & E`, `E ^ E` and `~E` returning `flag_set<E>`. Use in the enum's own namespace (so
 * argument-dependent lookup finds them), after specializing `reloco::flag_set_traits<E>`.
 */
#define RELOCO_FLAG_SET_OPERATORS(E)                                                                                   \
  [[nodiscard]] constexpr ::reloco::flag_set<E> operator|(E a, E b) noexcept {                                         \
    return ::reloco::flag_set<E>(a) | ::reloco::flag_set<E>(b);                                                        \
  }                                                                                                                    \
  [[nodiscard]] constexpr ::reloco::flag_set<E> operator&(E a, E b) noexcept {                                         \
    return ::reloco::flag_set<E>(a) & ::reloco::flag_set<E>(b);                                                        \
  }                                                                                                                    \
  [[nodiscard]] constexpr ::reloco::flag_set<E> operator^(E a, E b) noexcept {                                         \
    return ::reloco::flag_set<E>(a) ^ ::reloco::flag_set<E>(b);                                                        \
  }                                                                                                                    \
  [[nodiscard]] constexpr ::reloco::flag_set<E> operator~(E a) noexcept { return ~::reloco::flag_set<E>(a); }
