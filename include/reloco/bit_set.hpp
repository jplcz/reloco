// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file bit_set.hpp
 * @brief One bit for each of the numbers from 0 on: `bit_set`, whose size is known at run time, and
 * `inline_bit_set<Bits>` with a fixed one, without an allocation.
 *
 * @code
 * reloco::bit_set live(alloc);
 * RELOCO_RETURN_IF_ERROR(live.try_resize(operations.size()));      // all clear
 * live.set(3);
 * live.set_range(8, 12);                                           // 8, 9, 10 and 11
 * for (const std::size_t i : live.ones()) ...                      // 3, 8, 9, 10, 11
 *
 * bool changed = true;                                             // until nothing changes any more
 * while (changed)
 *   changed = live_in.unite(live_out);                             // also intersect and subtract
 * @endcode
 *
 * A number that is too large, and two sets of different sizes, are errors of the program (`RELOCO_ASSERT`). For a few
 * members out of a large range, or a set that is cleared very often, see `sparse_set.hpp`; for the flags of an enum,
 * `flag_set.hpp`.
 */

#include "array.hpp"
#include "bit_ops.hpp"
#include "default_allocator.hpp"
#include "detail/assert.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "vector.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <type_traits>

namespace reloco {

namespace detail {

using bit_set_word = std::conditional_t<sizeof(void *) >= 8, std::uint64_t, std::uint32_t>;
inline constexpr std::size_t bit_set_word_bits = std::numeric_limits<bit_set_word>::digits;

/** @brief The members of a set, the lowest first. */
class RELOCO_POINTER bit_set_ones {
public:
  class RELOCO_POINTER iterator {
  public:
    constexpr explicit iterator(span<const bit_set_word> words RELOCO_LIFETIMEBOUND) noexcept
        : words_(words), left_(words.empty() ? 0 : words[0]) {
      skip_empty();
    }
    [[nodiscard]] constexpr std::size_t operator*() const noexcept {
      return word_ * bit_set_word_bits + trailing_zeros(left_);
    }
    constexpr iterator &operator++() noexcept RELOCO_LIFETIMEBOUND {
      left_ &= left_ - 1;
      skip_empty();
      return *this;
    }
    [[nodiscard]] constexpr bool operator!=(std::nullptr_t) const noexcept { return left_ != 0; }
    [[nodiscard]] constexpr bool operator==(std::nullptr_t) const noexcept { return left_ == 0; }

  private:
    constexpr void skip_empty() noexcept {
      while (left_ == 0 && word_ + 1 < words_.size()) {
        ++word_;
        left_ = words_[word_];
      }
    }
    span<const bit_set_word> words_;
    std::size_t word_{0};
    bit_set_word left_{0};
  };

  constexpr explicit bit_set_ones(span<const bit_set_word> words RELOCO_LIFETIMEBOUND) noexcept : words_(words) {}
  [[nodiscard]] constexpr iterator begin() const noexcept { return iterator(words_); }
  [[nodiscard]] constexpr std::nullptr_t end() const noexcept { return nullptr; }

private:
  span<const bit_set_word> words_;
};

/** @brief All that both sets can do. @p Set gives its words, in which the bits after the last one are 0. */
template <typename Set> class bit_set_operations {
  using word = bit_set_word;

public:
  [[nodiscard]] constexpr bool test(std::size_t i) const noexcept {
    RELOCO_ASSERT(i < self().size(), "bit_set: no such bit");
    return (self().words()[i / bit_set_word_bits] >> (i % bit_set_word_bits) & 1U) != 0;
  }
  constexpr void set(std::size_t i) noexcept {
    RELOCO_ASSERT(i < self().size(), "bit_set: no such bit");
    self().words()[i / bit_set_word_bits] |= word{1} << (i % bit_set_word_bits);
  }
  constexpr void set(std::size_t i, bool on) noexcept { on ? set(i) : reset(i); }
  constexpr void reset(std::size_t i) noexcept {
    RELOCO_ASSERT(i < self().size(), "bit_set: no such bit");
    self().words()[i / bit_set_word_bits] &= ~(word{1} << (i % bit_set_word_bits));
  }
  /** @brief Sets it; whether it was clear before. */
  constexpr bool insert(std::size_t i) noexcept {
    const bool added = !test(i);
    set(i);
    return added;
  }
  /** @brief Clears it; whether it was set before. */
  constexpr bool remove(std::size_t i) noexcept {
    const bool was = test(i);
    reset(i);
    return was;
  }
  /** @brief All from @p first up to, but not with, @p last. */
  constexpr void set_range(std::size_t first, std::size_t last) noexcept {
    in_range(first, last, [](word &w, word mask) noexcept { w |= mask; });
  }
  constexpr void reset_range(std::size_t first, std::size_t last) noexcept {
    in_range(first, last, [](word &w, word mask) noexcept { w &= ~mask; });
  }
  constexpr void set_all() noexcept { set_range(0, self().size()); }
  /** @brief Clears all of them; the size stays. */
  constexpr void reset_all() noexcept { self().words().fill(0); }

  /** @brief How many are set. */
  [[nodiscard]] constexpr std::size_t count() const noexcept {
    std::size_t n = 0;
    for (const word w : self().words()) {
      n += count_ones(w);
    }
    return n;
  }
  [[nodiscard]] constexpr bool any() const noexcept {
    for (const word w : self().words()) {
      if (w != 0) {
        return true;
      }
    }
    return false;
  }
  [[nodiscard]] constexpr bool none() const noexcept { return !any(); }
  [[nodiscard]] constexpr bool all() const noexcept { return !next_zero(0).has_value(); }

  /** @brief The first that is set, from @p i on; @p i may be too large. */
  [[nodiscard]] constexpr optional<std::size_t> next_one(std::size_t i = 0) const noexcept { return next(i, word{0}); }
  /** @brief The first that is clear, from @p i on. */
  [[nodiscard]] constexpr optional<std::size_t> next_zero(std::size_t i = 0) const noexcept {
    return next(i, static_cast<word>(~word{0}));
  }
  /** @brief All that are set, for a loop. */
  [[nodiscard]] constexpr bit_set_ones ones() const & noexcept RELOCO_LIFETIMEBOUND {
    return bit_set_ones(self().words());
  }
  bit_set_ones ones() const && = delete;

  /** @brief Adds all that are in @p other; whether any were new. */
  constexpr bool unite(const Set &other) noexcept {
    return join(other, [](word a, word b) noexcept { return a | b; });
  }
  /** @brief Keeps only what is also in @p other; whether anything went. */
  constexpr bool intersect(const Set &other) noexcept {
    return join(other, [](word a, word b) noexcept { return a & b; });
  }
  /** @brief Takes away all that are in @p other; whether anything went. */
  constexpr bool subtract(const Set &other) noexcept {
    return join(other, [](word a, word b) noexcept { return a & ~b; });
  }
  /** @brief Whether both have one in common. */
  [[nodiscard]] constexpr bool intersects(const Set &other) const noexcept {
    return !every(other, [](word a, word b) noexcept { return (a & b) == 0; });
  }
  /** @brief Whether all in this are in @p other as well. */
  [[nodiscard]] constexpr bool is_subset_of(const Set &other) const noexcept {
    return every(other, [](word a, word b) noexcept { return (a & ~b) == 0; });
  }
  [[nodiscard]] friend constexpr bool operator==(const Set &a, const Set &b) noexcept {
    return a.size() == b.size() && a.every(b, [](word x, word y) noexcept { return x == y; });
  }
  [[nodiscard]] friend constexpr bool operator!=(const Set &a, const Set &b) noexcept { return !(a == b); }

private:
  friend Set;
  constexpr bit_set_operations() noexcept = default;
  [[nodiscard]] constexpr Set &self() noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("only a Set can make one of these, as a part of itself") { return static_cast<Set &>(*this); }
  }
  [[nodiscard]] constexpr const Set &self() const noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("only a Set can make one of these, as a part of itself") { return static_cast<const Set &>(*this); }
  }

  template <typename Change> constexpr void in_range(std::size_t first, std::size_t last, Change change) noexcept {
    RELOCO_ASSERT(first <= last && last <= self().size(), "bit_set: no such bits");
    const span<word> w = self().words();
    while (first < last) {
      const std::size_t at = first % bit_set_word_bits;
      const std::size_t n = last - first < bit_set_word_bits - at ? last - first : bit_set_word_bits - at;
      change(w[first / bit_set_word_bits],
             static_cast<word>(static_cast<word>(~word{0}) >> (bit_set_word_bits - n) << at));
      first += n;
    }
  }
  [[nodiscard]] constexpr optional<std::size_t> next(std::size_t i, word flip) const noexcept {
    if (i >= self().size()) {
      return nullopt;
    }
    const span<const word> w = self().words();
    std::size_t at = i / bit_set_word_bits;
    word left = (w[at] ^ flip) >> (i % bit_set_word_bits) << (i % bit_set_word_bits);
    while (left == 0) {
      if (++at == w.size()) {
        return nullopt;
      }
      left = w[at] ^ flip;
    }
    const std::size_t found = saturating_sum(saturating_product(at, bit_set_word_bits), trailing_zeros(left));
    return found < self().size() ? optional<std::size_t>(found) : nullopt;
  }
  template <typename Join> constexpr bool join(const Set &other, Join joined) noexcept {
    RELOCO_ASSERT(self().size() == other.size(), "bit_set: sets of different sizes");
    const span<word> to = self().words();
    const span<const word> from = other.words();
    word changed = 0;
    for (std::size_t i = 0; i < to.size(); ++i) {
      const auto v = static_cast<word>(joined(to[i], from[i]));
      changed |= v ^ to[i];
      to[i] = v;
    }
    return changed != 0;
  }
  template <typename Test> [[nodiscard]] constexpr bool every(const Set &other, Test good) const noexcept {
    RELOCO_ASSERT(self().size() == other.size(), "bit_set: sets of different sizes");
    const span<const word> a = self().words();
    const span<const word> b = other.words();
    for (std::size_t i = 0; i < a.size(); ++i) {
      if (!good(a[i], b[i])) {
        return false;
      }
    }
    return true;
  }
};

} // namespace detail

/** @brief A set of which the size is known at run time; see the file comment. Empty at first. */
class RELOCO_OWNER bit_set : public detail::bit_set_operations<bit_set> {
public:
  explicit bit_set(allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept : words_(alloc) {}

  /** @brief How many bits there are. */
  [[nodiscard]] std::size_t size() const noexcept { return size_; }
  /** @brief Room for @p size bits, all of them clear. It keeps memory that it has. After an error it is as before. */
  [[nodiscard]] result<void> try_resize(std::size_t size) noexcept {
    const std::size_t words = size / detail::bit_set_word_bits + (size % detail::bit_set_word_bits != 0 ? 1 : 0);
    RELOCO_RETURN_IF_ERROR(words_.try_assign(words, detail::bit_set_word{0}));
    size_ = size;
    return {};
  }
  /** @brief A copy. */
  [[nodiscard]] result<bit_set> try_clone(allocator_ref alloc RELOCO_LIFETIMEBOUND) const noexcept {
    bit_set copy(alloc);
    RELOCO_RETURN_IF_ERROR(copy.try_resize(size_));
    copy.words().copy_from(words());
    return copy;
  }
  /** @brief A copy, in the same memory. */
  [[nodiscard]] result<bit_set> try_clone() const noexcept { return try_clone(words_.get_allocator()); }

private:
  friend class detail::bit_set_operations<bit_set>;
  [[nodiscard]] span<detail::bit_set_word> words() noexcept RELOCO_LIFETIMEBOUND {
    return span<detail::bit_set_word>(words_);
  }
  [[nodiscard]] span<const detail::bit_set_word> words() const noexcept RELOCO_LIFETIMEBOUND {
    return span<const detail::bit_set_word>(words_);
  }
  vector<detail::bit_set_word> words_;
  std::size_t size_{0};
};

/** @brief A set of @p Bits bits, in the object itself. All are clear at first. */
template <std::size_t Bits>
class RELOCO_OWNER inline_bit_set : public detail::bit_set_operations<inline_bit_set<Bits>> {
  static_assert(Bits != 0, "inline_bit_set: no bits");

public:
  constexpr inline_bit_set() noexcept = default;
  [[nodiscard]] static constexpr std::size_t size() noexcept { return Bits; }

private:
  friend class detail::bit_set_operations<inline_bit_set>;
  [[nodiscard]] constexpr span<detail::bit_set_word> words() noexcept RELOCO_LIFETIMEBOUND { return words_.as_span(); }
  [[nodiscard]] constexpr span<const detail::bit_set_word> words() const noexcept RELOCO_LIFETIMEBOUND {
    return words_.as_span();
  }
  array<detail::bit_set_word, (Bits - 1) / detail::bit_set_word_bits + 1> words_{};
};

} // namespace reloco
