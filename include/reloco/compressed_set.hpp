// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file compressed_set.hpp
 * @brief A set of 32-bit numbers that is small whether they are few, many or in long rows, and quick to join with
 * others: a Roaring bitmap.
 *
 * @code
 * reloco::compressed_set red(alloc);
 * RELOCO_RETURN_IF_ERROR(red.try_insert(3));                    // result<bool>: whether it is new
 * RELOCO_RETURN_IF_ERROR(red.try_insert_range(1000, 2000000));  // both included; takes about 1 KiB
 * RELOCO_RETURN_IF_ERROR(red.try_intersect(large));             // also try_unite, try_subtract, try_toggle
 * for (const std::uint32_t i : red) ...                         // the lowest first
 *
 * red.count_below(5000);                                        // how many are smaller
 * red.nth(17);                                                  // optional: the 18th
 * auto n = red.write(buffer);                                   // red.written_size() bytes, for a file
 * auto back = reloco::compressed_set::try_read(bytes, alloc);   // bad_message if they are wrong
 * @endcode
 *
 * The numbers are in blocks of 65536 that differ only in their low half. A block is a sorted list of its numbers if
 * they are up to 4096, else a bit for each; or its rows of successive numbers, where that is smaller. Rows are looked
 * for when whole ranges are added and by `try_optimize`, which is worth calling before a set is stored or kept.
 *
 * `write` gives the format that Roaring libraries of other languages have in common, and `try_read` takes it, from
 * anybody: it checks all of it. After an error (there is no memory) a set is as it was before.
 *
 * For numbers up to a few thousand, `bit_set.hpp` is simpler and faster.
 */

#include "array.hpp"
#include "bit_ops.hpp"
#include "byte_cursor.hpp"
#include "default_allocator.hpp"
#include "detail/compat.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "vector.hpp"

#include <cstddef>
#include <cstdint>
#include <utility>

namespace reloco {

namespace detail {

/** @brief How a block of a `compressed_set` keeps its numbers, always in units of 16 bits. */
enum class compressed_kind : std::uint8_t {
  list, ///< The numbers, the lowest first; 4096 at most.
  bits, ///< 65536 bits.
  rows, ///< For each row its first number, and how many follow it.
};

inline constexpr std::size_t compressed_list_most = 4096;
inline constexpr std::size_t compressed_bits_units = 4096;

/** @brief The rows of successive numbers in a block. One may end where the next begins. */
class RELOCO_POINTER compressed_rows {
public:
  compressed_rows() noexcept = default;
  compressed_rows(compressed_kind kind, span<const std::uint16_t> units RELOCO_LIFETIMEBOUND) noexcept
      : units_(units), kind_(kind) {
    advance();
  }
  /** @brief Whether there is a row; else the others are not to be used. */
  [[nodiscard]] bool has() const noexcept { return has_; }
  [[nodiscard]] std::uint32_t first() const noexcept { return first_; }
  [[nodiscard]] std::uint32_t last() const noexcept { return last_; }

  /** @brief Goes to the next row. */
  void advance() noexcept {
    has_ = false;
    if (kind_ == compressed_kind::bits) {
      const std::uint32_t from = find(at_, 0);
      if (from == bits) {
        return;
      }
      first_ = from;
      at_ = find(from, 0xFFFFU);
      last_ = static_cast<std::uint32_t>(at_) - 1U;
    } else if (at_ == units_.size()) {
      return;
    } else if (kind_ == compressed_kind::list) {
      first_ = last_ = units_[at_++];
    } else {
      first_ = units_[at_];
      last_ = first_ + units_[at_ + 1];
      at_ += 2;
    }
    has_ = true;
  }

private:
  static constexpr std::uint32_t bits = 0x10000;

  // The first bit from `from` on that is not that of flip.
  [[nodiscard]] std::uint32_t find(std::size_t from, std::uint32_t flip) const noexcept {
    if (from >= bits) {
      return bits;
    }
    std::size_t unit = from / 16;
    std::uint32_t left = (units_[unit] ^ flip) >> (from % 16) << (from % 16);
    while (left == 0) {
      if (++unit == units_.size()) {
        return bits;
      }
      left = units_[unit] ^ flip;
    }
    return static_cast<std::uint32_t>(unit * 16 + trailing_zeros(left));
  }

  span<const std::uint16_t> units_;
  std::size_t at_{0};
  std::uint32_t first_{0};
  std::uint32_t last_{0};
  compressed_kind kind_{compressed_kind::list};
  bool has_{false};
};

/** @brief Which numbers stay when two sets are joined: those in both, only in the first, only in the second. */
struct compressed_join {
  bool both;
  bool only_a;
  bool only_b;
  [[nodiscard]] constexpr bool keeps(bool in_a, bool in_b) const noexcept {
    return in_a ? (in_b ? both : only_a) : in_b && only_b;
  }
};
inline constexpr compressed_join compressed_unite{true, true, true};
inline constexpr compressed_join compressed_intersect{true, false, false};
inline constexpr compressed_join compressed_subtract{false, true, false};
inline constexpr compressed_join compressed_toggle{false, true, true};

/** @brief Calls `emit(first, last)` for each row of the joined blocks; those are as long as can be. */
template <typename Emit>
void compressed_sweep(compressed_rows a, compressed_rows b, compressed_join how, Emit emit) noexcept {
  std::uint32_t begin = 0; // of a row that may go on
  std::uint32_t end = 0;   // the number after it; there is none if they are equal
  for (std::uint32_t at = 0; at <= 0xFFFFU && (a.has() || b.has());) {
    const bool in_a = a.has() && a.first() <= at;
    const bool in_b = b.has() && b.first() <= at;
    std::uint32_t last = 0xFFFFU; // up to here nothing changes
    if (a.has()) {
      const std::uint32_t edge = in_a ? a.last() : a.first() - 1U;
      last = edge < last ? edge : last;
    }
    if (b.has()) {
      const std::uint32_t edge = in_b ? b.last() : b.first() - 1U;
      last = edge < last ? edge : last;
    }
    if (how.keeps(in_a, in_b)) {
      if (begin == end || end != at) {
        if (begin != end) {
          emit(begin, end - 1U);
        }
        begin = at;
      }
      end = last + 1U;
    }
    at = last + 1U;
    if (a.has() && a.last() < at) {
      a.advance();
    }
    if (b.has() && b.last() < at) {
      b.advance();
    }
  }
  if (begin != end) {
    emit(begin, end - 1U);
  }
}

/** @brief How many bits are set. */
[[nodiscard]] inline std::uint32_t compressed_count(span<const std::uint16_t> units) noexcept {
  std::uint32_t n = 0;
  std::size_t i = 0;
  for (; units.size() - i >= 4; i += 4) {
    n +=
        static_cast<std::uint32_t>(count_ones(std::uint64_t{units[i]} | std::uint64_t{units[i + 1]} << 16U |
                                              std::uint64_t{units[i + 2]} << 32U | std::uint64_t{units[i + 3]} << 48U));
  }
  for (; i < units.size(); ++i) {
    n += static_cast<std::uint32_t>(count_ones(units[i]));
  }
  return n;
}

/** @brief The numbers of a `compressed_set` with the same high half. */
struct RELOCO_OWNER compressed_block {
  explicit compressed_block(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept : units(alloc) {}

  vector<std::uint16_t> units;
  std::uint32_t count{0}; // never 0 in a set
  std::uint16_t high{0};
  compressed_kind kind{compressed_kind::list};

  [[nodiscard]] compressed_rows rows() const noexcept RELOCO_LIFETIMEBOUND {
    return {kind, span<const std::uint16_t>(units)};
  }

  /** @brief In a list the first place whose number is not below @p low, in rows the first row that does not end below
   * it. */
  [[nodiscard]] std::size_t place_of(std::uint32_t low) const noexcept {
    const bool list = kind == compressed_kind::list;
    std::size_t from = 0;
    std::size_t to = list ? units.size() : units.size() / 2;
    while (from < to) {
      const std::size_t middle = from + (to - from) / 2;
      const std::uint32_t last =
          list ? std::uint32_t{units[middle]} : std::uint32_t{units[middle * 2]} + units[middle * 2 + 1];
      if (last < low) {
        from = middle + 1;
      } else {
        to = middle;
      }
    }
    return from;
  }
  [[nodiscard]] bool contains(std::uint32_t low) const noexcept {
    if (kind == compressed_kind::bits) {
      return (static_cast<unsigned>(units[low / 16]) >> (low % 16) & 1U) != 0;
    }
    const std::size_t at = place_of(low);
    return kind == compressed_kind::list ? at < units.size() && units[at] == low
                                         : at < units.size() / 2 && units[at * 2] <= low;
  }

  [[nodiscard]] result<compressed_block> try_clone(allocator_ref alloc RELOCO_LIFETIMEBOUND) const noexcept {
    compressed_block copy(alloc);
    RELOCO_RETURN_IF_ERROR(copy.units.try_assign(span<const std::uint16_t>(units)));
    copy.count = count;
    copy.high = high;
    copy.kind = kind;
    return copy;
  }

  /** @brief The numbers of @p a and @p b, joined, in the smallest form; rows only if @p with_rows. */
  [[nodiscard]] RELOCO_NOINLINE static result<compressed_block>
  try_sweep(compressed_rows a, compressed_rows b, compressed_join how, bool with_rows,
            allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept {
    compressed_block made(alloc);
    std::size_t rows = 0;
    std::uint32_t count = 0;
    compressed_sweep(a, b, how, [&rows, &count](std::uint32_t first, std::uint32_t last) noexcept {
      ++rows;
      count += last - first + 1U;
    });
    made.count = count;
    const std::size_t other = count <= compressed_list_most ? count : compressed_bits_units;
    if (with_rows && rows * 2 + 1 < other) {
      made.kind = compressed_kind::rows;
      RELOCO_RETURN_IF_ERROR(made.units.try_resize(rows * 2));
    } else {
      made.kind = count <= compressed_list_most ? compressed_kind::list : compressed_kind::bits;
      RELOCO_RETURN_IF_ERROR(made.units.try_resize(other));
    }
    const span<std::uint16_t> to(made.units);
    const compressed_kind kind = made.kind;
    std::size_t at = 0;
    compressed_sweep(a, b, how, [to, kind, &at](std::uint32_t first, std::uint32_t last) noexcept {
      if (kind == compressed_kind::rows) {
        to[at] = static_cast<std::uint16_t>(first);
        to[at + 1] = static_cast<std::uint16_t>(last - first);
        at += 2;
      } else if (kind == compressed_kind::list) {
        for (std::uint32_t v = first; v <= last; ++v) {
          to[at++] = static_cast<std::uint16_t>(v);
        }
      } else {
        for (std::uint32_t v = first; v <= last;) {
          const std::uint32_t room = 15U - v % 16U; // after v, in its unit
          const std::uint32_t n = (room < last - v ? room : last - v) + 1U;
          to[v / 16] = static_cast<std::uint16_t>(to[v / 16] | ((1U << n) - 1U) << (v % 16U));
          v += n;
        }
      }
    });
    return made;
  }

  /** @brief The numbers of @p a and @p b, joined. */
  [[nodiscard]] RELOCO_NOINLINE static result<compressed_block>
  try_join(const compressed_block &a, const compressed_block &b, compressed_join how,
           allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_ASSIGN_OR_RETURN(compressed_block made, try_join_low(a, b, how, alloc));
    made.high = a.high;
    return made;
  }
  /** @brief How many numbers are in both. */
  [[nodiscard]] static std::uint32_t count_both(const compressed_block &a, const compressed_block &b) noexcept {
    std::uint32_t n = 0;
    if (a.kind == compressed_kind::list || b.kind == compressed_kind::list) {
      const bool from_a = a.kind == compressed_kind::list && (b.kind != compressed_kind::list || a.count <= b.count);
      const compressed_block &list = from_a ? a : b;
      const compressed_block &other = from_a ? b : a;
      for (const std::uint16_t v : list.units) {
        n += other.contains(v) ? 1U : 0U;
      }
    } else {
      compressed_sweep(a.rows(), b.rows(), compressed_intersect,
                       [&n](std::uint32_t first, std::uint32_t last) noexcept { n += last - first + 1U; });
    }
    return n;
  }

private:
  [[nodiscard]] static result<compressed_block> try_join_low(const compressed_block &a, const compressed_block &b,
                                                             compressed_join how,
                                                             allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept {
    const bool list_a = a.kind == compressed_kind::list;
    const bool list_b = b.kind == compressed_kind::list;
    if (list_a && !how.only_b) { // intersect or subtract: some of a's
      return try_filter(a, b, how.both, alloc);
    }
    if (list_b && !how.only_a) {
      return try_filter(b, a, true, alloc);
    }
    const bool bits_a = a.kind == compressed_kind::bits;
    const bool bits_b = b.kind == compressed_kind::bits;
    if (bits_a && (bits_b || list_b)) {
      return try_join_bits(a, b, how, alloc);
    }
    if (bits_b && list_a) { // unite or toggle, which are the same the other way round
      return try_join_bits(b, a, how, alloc);
    }
    const bool with_rows = a.kind == compressed_kind::rows || b.kind == compressed_kind::rows;
    return try_sweep(a.rows(), b.rows(), how, with_rows, alloc);
  }
  /** @brief The numbers of @p list that are in @p other, or that are not. */
  [[nodiscard]] static result<compressed_block> try_filter(const compressed_block &list, const compressed_block &other,
                                                           bool in_other,
                                                           allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept {
    std::size_t n = 0;
    for (const std::uint16_t v : list.units) {
      n += other.contains(v) == in_other ? 1U : 0U;
    }
    compressed_block made(alloc);
    RELOCO_RETURN_IF_ERROR(made.units.try_resize(n));
    made.count = static_cast<std::uint32_t>(n);
    std::size_t at = 0;
    for (const std::uint16_t v : list.units) {
      if (other.contains(v) == in_other) {
        made.units[at++] = v;
      }
    }
    return made;
  }
  [[nodiscard]] static result<compressed_block> try_join_bits(const compressed_block &a, const compressed_block &b,
                                                              compressed_join how,
                                                              allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept {
    compressed_block made(alloc);
    made.kind = compressed_kind::bits;
    RELOCO_RETURN_IF_ERROR(made.units.try_assign(span<const std::uint16_t>(a.units)));
    const span<std::uint16_t> to(made.units);
    const std::uint32_t set = how.both ? 0xFFFFU : 0U;
    if (b.kind == compressed_kind::list) { // a's own stay: it is no intersection
      for (const std::uint16_t v : b.units) {
        const std::uint32_t bit = 1U << (v % 16U);
        const std::uint32_t was = to[v / 16U];
        const bool on = how.keeps((was & bit) != 0, true);
        to[v / 16U] = static_cast<std::uint16_t>(on ? was | bit : was & ~bit);
      }
    } else {
      const std::uint32_t mine = how.only_a ? 0xFFFFU : 0U;
      const std::uint32_t theirs = how.only_b ? 0xFFFFU : 0U;
      const span<const std::uint16_t> from(b.units);
      for (std::size_t i = 0; i < to.size(); ++i) {
        const std::uint32_t x = to[i];
        const std::uint32_t y = from[i];
        to[i] = static_cast<std::uint16_t>((x & y & set) | (x & ~y & mine) | (~x & y & theirs));
      }
    }
    made.count = compressed_count(to);
    if (made.count > compressed_list_most) {
      return made;
    }
    return try_sweep(made.rows(), compressed_rows(), compressed_unite, false, alloc);
  }
};

} // namespace detail

/** @brief A set of 32-bit numbers; see the file comment. */
class RELOCO_OWNER compressed_set {
  using block = detail::compressed_block;
  using kinds = detail::compressed_kind;

public:
  using value_type = std::uint32_t;

  /** @brief The numbers of a set, the lowest first. */
  class RELOCO_POINTER iterator {
  public:
    explicit iterator(span<const block> blocks RELOCO_LIFETIMEBOUND) noexcept : blocks_(blocks) { enter(); }
    [[nodiscard]] std::uint32_t operator*() const noexcept { return high_ | low_; }
    iterator &operator++() noexcept RELOCO_LIFETIMEBOUND {
      if (low_ != rows_.last()) {
        ++low_;
        return *this;
      }
      rows_.advance();
      if (rows_.has()) {
        low_ = rows_.first();
      } else {
        ++at_;
        enter();
      }
      return *this;
    }
    [[nodiscard]] bool operator!=(std::nullptr_t) const noexcept { return at_ != blocks_.size(); }
    [[nodiscard]] bool operator==(std::nullptr_t) const noexcept { return at_ == blocks_.size(); }

  private:
    void enter() noexcept {
      if (at_ != blocks_.size()) {
        rows_ = blocks_[at_].rows();
        high_ = std::uint32_t{blocks_[at_].high} << 16U;
        low_ = rows_.first();
      }
    }
    span<const block> blocks_;
    detail::compressed_rows rows_;
    std::size_t at_{0};
    std::uint32_t high_{0};
    std::uint32_t low_{0};
  };

  /** @brief An empty set; allocates nothing. */
  explicit compressed_set(allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept : blocks_(alloc) {}

  /** @brief How many numbers are in it. */
  [[nodiscard]] std::uint64_t size() const noexcept {
    std::uint64_t n = 0;
    for (const block &b : blocks_) {
      n += b.count;
    }
    return n;
  }
  [[nodiscard]] bool empty() const noexcept { return blocks_.empty(); }
  void clear() noexcept { blocks_.clear(); }
  [[nodiscard]] allocator_ref get_allocator() const noexcept { return blocks_.get_allocator(); }

  [[nodiscard]] iterator begin() const & noexcept RELOCO_LIFETIMEBOUND { return iterator(blocks_); }
  [[nodiscard]] std::nullptr_t end() const & noexcept { return nullptr; }
  iterator begin() const && = delete;
  std::nullptr_t end() const && = delete;

  [[nodiscard]] bool contains(std::uint32_t value) const noexcept {
    const std::size_t at = place_of(value >> 16U);
    return is_at(at, value) && blocks_[at].contains(value & 0xFFFFU);
  }
  /** @brief The lowest and the highest number. */
  [[nodiscard]] optional<std::uint32_t> first() const noexcept { return next(0); }
  [[nodiscard]] optional<std::uint32_t> last() const noexcept {
    const std::uint64_t n = size();
    return n == 0 ? nullopt : nth(n - 1);
  }
  /** @brief The lowest number that is not below @p from. */
  [[nodiscard]] optional<std::uint32_t> next(std::uint32_t from) const noexcept {
    std::uint32_t low = from & 0xFFFFU;
    for (std::size_t at = place_of(from >> 16U); at < blocks_.size(); ++at) {
      const block &b = blocks_[at];
      if (b.high != from >> 16U) {
        low = 0;
      }
      const auto found = next_in(b, low);
      if (found.has_value()) {
        return std::uint32_t{b.high} << 16U | *found;
      }
    }
    return nullopt;
  }
  /** @brief How many of its numbers are below @p value. */
  [[nodiscard]] std::uint64_t count_below(std::uint32_t value) const noexcept {
    const std::size_t at = place_of(value >> 16U);
    std::uint64_t n = 0;
    for (std::size_t i = 0; i < at; ++i) {
      n += blocks_[i].count;
    }
    return is_at(at, value) ? n + below_in(blocks_[at], value & 0xFFFFU) : n;
  }
  /** @brief The number that has @p index others below it. */
  [[nodiscard]] optional<std::uint32_t> nth(std::uint64_t index) const noexcept {
    for (const block &b : blocks_) {
      if (index < b.count) {
        return std::uint32_t{b.high} << 16U | nth_in(b, static_cast<std::uint32_t>(index));
      }
      index -= b.count;
    }
    return nullopt;
  }

  /** @brief Adds @p value; whether it is new. */
  [[nodiscard]] result<bool> try_insert(std::uint32_t value) noexcept {
    const std::size_t at = place_of(value >> 16U);
    const std::uint32_t low = value & 0xFFFFU;
    if (!is_at(at, value)) {
      block made(get_allocator());
      made.high = static_cast<std::uint16_t>(value >> 16U);
      made.count = 1;
      RELOCO_RETURN_IF_ERROR(made.units.try_push_back(static_cast<std::uint16_t>(low)));
      RELOCO_RETURN_IF_ERROR(blocks_.try_insert_at(at, std::move(made)));
      return true;
    }
    return insert_in(blocks_[at], low, get_allocator());
  }
  /** @brief Takes @p value out; whether it was there. This may need memory, to split a row. */
  [[nodiscard]] result<bool> try_remove(std::uint32_t value) noexcept {
    const std::size_t at = place_of(value >> 16U);
    if (!is_at(at, value) || !blocks_[at].contains(value & 0xFFFFU)) {
      return false;
    }
    if (blocks_[at].count == 1) {
      RELOCO_RETURN_IF_ERROR(blocks_.try_erase_at(at));
      return true;
    }
    RELOCO_RETURN_IF_ERROR(remove_in(blocks_[at], value & 0xFFFFU, get_allocator()));
    return true;
  }
  /** @brief Adds all from @p first to @p last, both included; whether any is new. `invalid_argument` if @p last is
   * below @p first. */
  [[nodiscard]] result<bool> try_insert_range(std::uint32_t first, std::uint32_t last) noexcept {
    RELOCO_ASSIGN_OR_RETURN(const compressed_set all, try_of_range(first, last, get_allocator()));
    return try_unite(all);
  }
  /** @brief Takes out all from @p first to @p last, both included; whether any was there. */
  [[nodiscard]] result<bool> try_remove_range(std::uint32_t first, std::uint32_t last) noexcept {
    RELOCO_ASSIGN_OR_RETURN(const compressed_set all, try_of_range(first, last, get_allocator()));
    return try_subtract(all);
  }

  /** @brief Adds all that are in @p other; whether any is new. */
  [[nodiscard]] result<bool> try_unite(const compressed_set &other) noexcept {
    return join(other, detail::compressed_unite);
  }
  /** @brief Keeps only what is also in @p other; whether anything went. */
  [[nodiscard]] result<bool> try_intersect(const compressed_set &other) noexcept {
    return join(other, detail::compressed_intersect);
  }
  /** @brief Takes out all that are in @p other; whether anything went. */
  [[nodiscard]] result<bool> try_subtract(const compressed_set &other) noexcept {
    return join(other, detail::compressed_subtract);
  }
  /** @brief Takes out those that are also in @p other and adds the others of it, so that those stay that are in one of
   * the two only. */
  [[nodiscard]] result<void> try_toggle(const compressed_set &other) noexcept {
    RELOCO_RETURN_IF_ERROR(join(other, detail::compressed_toggle));
    return {};
  }

  /** @brief How many are in both, without making a set of them. */
  [[nodiscard]] std::uint64_t count_common(const compressed_set &other) const noexcept {
    std::uint64_t n = 0;
    for_common(other, [&n](const block &a, const block &b) noexcept {
      n += block::count_both(a, b);
      return true;
    });
    return n;
  }
  /** @brief Whether one is in both. */
  [[nodiscard]] bool intersects(const compressed_set &other) const noexcept {
    bool any = false;
    for_common(other, [&any](const block &a, const block &b) noexcept {
      any = block::count_both(a, b) != 0;
      return !any;
    });
    return any;
  }
  /** @brief Whether all in this are in @p other as well. */
  [[nodiscard]] bool is_subset_of(const compressed_set &other) const noexcept { return count_common(other) == size(); }
  /** @brief Whether both have the same numbers, however they keep them. */
  [[nodiscard]] friend bool operator==(const compressed_set &a, const compressed_set &b) noexcept {
    return a.size() == b.size() && a.is_subset_of(b);
  }
  [[nodiscard]] friend bool operator!=(const compressed_set &a, const compressed_set &b) noexcept { return !(a == b); }

  /** @brief Puts each block in the form that is the smallest. */
  [[nodiscard]] result<void> try_optimize() noexcept {
    const allocator_ref alloc = get_allocator();
    for (block &b : blocks_) {
      RELOCO_ASSIGN_OR_RETURN(
          block made, block::try_sweep(b.rows(), detail::compressed_rows(), detail::compressed_unite, true, alloc));
      made.high = b.high;
      b = std::move(made);
    }
    return {};
  }
  /** @brief The memory for its numbers, in bytes. */
  [[nodiscard]] std::size_t memory_size() const noexcept {
    std::size_t n = blocks_.capacity() * sizeof(block);
    for (const block &b : blocks_) {
      n += b.units.capacity() * sizeof(std::uint16_t);
    }
    return n;
  }

  [[nodiscard]] result<compressed_set> try_clone(allocator_ref alloc RELOCO_LIFETIMEBOUND) const noexcept {
    compressed_set copy(alloc);
    RELOCO_RETURN_IF_ERROR(copy.blocks_.try_reserve(blocks_.size()));
    for (const block &b : blocks_) {
      RELOCO_ASSIGN_OR_RETURN(block one, b.try_clone(alloc));
      RELOCO_RETURN_IF_ERROR(copy.blocks_.try_push_back(std::move(one)));
    }
    return copy;
  }
  [[nodiscard]] result<compressed_set> try_clone() const noexcept { return try_clone(get_allocator()); }

  /** @brief How many bytes `write` needs. */
  [[nodiscard]] std::size_t written_size() const noexcept {
    std::size_t n = header_size(blocks_.size(), has_rows());
    for (const block &b : blocks_) {
      n += units_size(written_kind(b), b.count, b.units.size() / 2);
    }
    return n;
  }
  /** @brief Writes the set in the portable format of Roaring bitmaps; its size. `out_of_bounds` if @p out is too
   * small. */
  [[nodiscard]] result<std::size_t> write(span<std::byte> out) const noexcept {
    byte_writer w(out);
    const std::size_t n = blocks_.size();
    const bool rows = has_rows();
    if (rows) {
      RELOCO_RETURN_IF_ERROR(w.try_write_le(static_cast<std::uint32_t>(cookie_rows | (n - 1) << 16U)));
      for (std::size_t i = 0; i < n; i += 8) {
        unsigned flags = 0;
        for (std::size_t k = i; k < n && k < i + 8; ++k) {
          flags |= blocks_[k].kind == kinds::rows ? 1U << (k - i) : 0U;
        }
        RELOCO_RETURN_IF_ERROR(w.try_write_u8(static_cast<std::uint8_t>(flags)));
      }
    } else {
      RELOCO_RETURN_IF_ERROR(w.try_write_le(cookie_plain));
      RELOCO_RETURN_IF_ERROR(w.try_write_le(static_cast<std::uint32_t>(n)));
    }
    for (const block &b : blocks_) {
      RELOCO_RETURN_IF_ERROR(w.try_write_le(b.high));
      RELOCO_RETURN_IF_ERROR(w.try_write_le(static_cast<std::uint16_t>(b.count - 1U)));
    }
    if (has_offsets(n, rows)) {
      std::size_t at = header_size(n, rows);
      for (const block &b : blocks_) {
        RELOCO_RETURN_IF_ERROR(w.try_write_le(static_cast<std::uint32_t>(at)));
        at += units_size(written_kind(b), b.count, b.units.size() / 2);
      }
    }
    for (const block &b : blocks_) {
      if (b.kind == kinds::rows) {
        RELOCO_RETURN_IF_ERROR(w.try_write_le(static_cast<std::uint16_t>(b.units.size() / 2)));
      }
      if (written_kind(b) == b.kind) {
        for (const std::uint16_t u : b.units) {
          RELOCO_RETURN_IF_ERROR(w.try_write_le(u));
        }
        continue;
      }
      for (detail::compressed_rows r = b.rows(); r.has(); r.advance()) { // bits, now so few that it has to be a list
        for (std::uint32_t v = r.first(); v <= r.last(); ++v) {
          RELOCO_RETURN_IF_ERROR(w.try_write_le(static_cast<std::uint16_t>(v)));
        }
      }
    }
    return w.position();
  }
  /** @brief The set that was written as @p bytes, all of them. `bad_message` if they are not a set. The memory it takes
   * is about as large as they are. */
  [[nodiscard]] static result<compressed_set>
  try_read(span<const std::byte> bytes, allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept {
    result<compressed_set> made = read(bytes, alloc);
    if (!made && made.error() == error::out_of_bounds) { // of the reader
      return reloco::unexpected(error::bad_message);
    }
    return made;
  }

private:
  static constexpr std::uint32_t cookie_plain = 12346;
  static constexpr std::uint32_t cookie_rows = 12347;

  // ---- the set ----

  [[nodiscard]] std::size_t place_of(std::uint32_t high) const noexcept {
    std::size_t from = 0;
    std::size_t to = blocks_.size();
    while (from < to) {
      const std::size_t middle = from + (to - from) / 2;
      if (blocks_[middle].high < high) {
        from = middle + 1;
      } else {
        to = middle;
      }
    }
    return from;
  }
  [[nodiscard]] bool is_at(std::size_t at, std::uint32_t value) const noexcept {
    return at < blocks_.size() && blocks_[at].high == value >> 16U;
  }

  [[nodiscard]] static result<compressed_set> try_of_range(std::uint32_t first, std::uint32_t last,
                                                           allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept {
    if (last < first) {
      return reloco::unexpected(error::invalid_argument);
    }
    compressed_set all(alloc);
    RELOCO_RETURN_IF_ERROR(all.blocks_.try_reserve((last >> 16U) - (first >> 16U) + std::size_t{1}));
    for (std::uint32_t high = first >> 16U; high <= last >> 16U; ++high) {
      const std::uint32_t from = high == first >> 16U ? first & 0xFFFFU : 0U;
      const std::uint32_t to = high == last >> 16U ? last & 0xFFFFU : 0xFFFFU;
      block b(alloc);
      RELOCO_RETURN_IF_ERROR(b.units.try_resize(2));
      b.units[0] = static_cast<std::uint16_t>(from);
      b.units[1] = static_cast<std::uint16_t>(to - from);
      b.kind = kinds::rows;
      b.count = to - from + 1U;
      b.high = static_cast<std::uint16_t>(high);
      RELOCO_RETURN_IF_ERROR(all.blocks_.try_push_back(std::move(b)));
    }
    return all;
  }

  // Which of two blocks comes next, or both of them: a's, b's.
  struct turn {
    bool a;
    bool b;
  };
  [[nodiscard]] turn turn_of(const compressed_set &other, std::size_t i, std::size_t k) const noexcept {
    if (i == blocks_.size() || k == other.blocks_.size()) {
      return {i != blocks_.size(), k != other.blocks_.size()};
    }
    const std::uint32_t a = blocks_[i].high;
    const std::uint32_t b = other.blocks_[k].high;
    return {a <= b, b <= a};
  }
  /** @brief Calls @p f with the blocks that both have, until it gives false. */
  template <typename F> void for_common(const compressed_set &other, F f) const noexcept {
    std::size_t i = 0;
    std::size_t k = 0;
    while (i < blocks_.size() && k < other.blocks_.size()) {
      const turn t = turn_of(other, i, k);
      if (t.a && t.b && !f(blocks_[i], other.blocks_[k])) {
        return;
      }
      i += t.a ? 1U : 0U;
      k += t.b ? 1U : 0U;
    }
  }
  [[nodiscard]] result<bool> join(const compressed_set &other, detail::compressed_join how) noexcept {
    const allocator_ref alloc = get_allocator();
    const std::uint64_t before = size();
    vector<block> made(alloc); // all that is new, first, so that an error changes nothing
    std::size_t kept = 0;
    for (std::size_t i = 0, k = 0; i < blocks_.size() || k < other.blocks_.size();) {
      const turn t = turn_of(other, i, k);
      if (t.a && t.b) {
        RELOCO_ASSIGN_OR_RETURN(block both, block::try_join(blocks_[i], other.blocks_[k], how, alloc));
        RELOCO_RETURN_IF_ERROR(made.try_push_back(std::move(both)));
      } else if (t.b && how.only_b) {
        RELOCO_ASSIGN_OR_RETURN(block copy, other.blocks_[k].try_clone(alloc));
        RELOCO_RETURN_IF_ERROR(made.try_push_back(std::move(copy)));
      } else if (t.a && how.only_a) {
        ++kept;
      }
      i += t.a ? 1U : 0U;
      k += t.b ? 1U : 0U;
    }
    vector<block> all(alloc);
    RELOCO_RETURN_IF_ERROR(all.try_reserve(kept + made.size()));
    std::size_t next = 0;
    for (std::size_t i = 0, k = 0; i < blocks_.size() || k < other.blocks_.size();) {
      const turn t = turn_of(other, i, k);
      if (t.b && (t.a || how.only_b)) {
        if (made[next].count != 0) { // else nothing is left of the two
          RELOCO_RETURN_IF_ERROR(all.try_push_back(std::exchange(made[next], block(alloc))));
        }
        ++next;
      } else if (t.a && how.only_a) {
        RELOCO_RETURN_IF_ERROR(all.try_push_back(std::exchange(blocks_[i], block(alloc))));
      }
      i += t.a ? 1U : 0U;
      k += t.b ? 1U : 0U;
    }
    blocks_ = std::move(all);
    return size() != before; // which cannot stay as it was if one came or went
  }

  // ---- one block ----

  [[nodiscard]] static optional<std::uint32_t> next_in(const block &b, std::uint32_t low) noexcept {
    if (b.kind != kinds::bits) {
      const std::size_t at = b.place_of(low);
      if (b.kind == kinds::list) {
        return at < b.units.size() ? optional<std::uint32_t>(b.units[at]) : nullopt;
      }
      if (at >= b.units.size() / 2) {
        return nullopt;
      }
      return b.units[at * 2] > low ? std::uint32_t{b.units[at * 2]} : low;
    }
    std::size_t unit = low / 16;
    std::uint32_t left = std::uint32_t{b.units[unit]} >> (low % 16U) << (low % 16U);
    while (left == 0) {
      if (++unit == b.units.size()) {
        return nullopt;
      }
      left = b.units[unit];
    }
    return static_cast<std::uint32_t>(unit * 16 + trailing_zeros(left));
  }
  [[nodiscard]] static std::uint32_t below_in(const block &b, std::uint32_t low) noexcept {
    if (b.kind == kinds::list) {
      return static_cast<std::uint32_t>(b.place_of(low));
    }
    if (b.kind == kinds::bits) {
      const std::uint32_t part = b.units[low / 16] & ((1U << (low % 16U)) - 1U);
      return detail::compressed_count(span<const std::uint16_t>(b.units).first(low / 16)) +
             static_cast<std::uint32_t>(count_ones(part));
    }
    std::uint32_t n = 0;
    for (detail::compressed_rows r = b.rows(); r.has() && r.first() < low; r.advance()) {
      n += (r.last() < low ? r.last() + 1U : low) - r.first();
    }
    return n;
  }
  /** @brief The number at @p index, which is less than the count. */
  [[nodiscard]] static std::uint32_t nth_in(const block &b, std::uint32_t index) noexcept {
    if (b.kind == kinds::list) {
      return b.units[index];
    }
    if (b.kind == kinds::bits) {
      std::size_t unit = 0;
      for (std::uint32_t n = 0; (n = static_cast<std::uint32_t>(count_ones(b.units[unit]))) <= index; ++unit) {
        index -= n;
      }
      std::uint32_t left = b.units[unit];
      for (; index != 0; --index) {
        left &= left - 1U;
      }
      return static_cast<std::uint32_t>(unit * 16 + trailing_zeros(left));
    }
    detail::compressed_rows r = b.rows();
    while (index > r.last() - r.first()) {
      index -= r.last() - r.first() + 1U;
      r.advance();
    }
    return r.first() + index;
  }

  /** @brief @p b with the row from @p low to @p low added or taken out, in the best form. */
  [[nodiscard]] static result<void> remake(block &b, std::uint32_t low, detail::compressed_join how,
                                           allocator_ref alloc RELOCO_LIFETIME_CAPTURE_BY(b)) noexcept {
    const array<std::uint16_t, 1> one{static_cast<std::uint16_t>(low)};
    const bool rows = b.kind == kinds::rows;
    result<block> made =
        block::try_sweep(b.rows(), detail::compressed_rows(kinds::list, one.as_span()), how, rows, alloc);
    if (!made) {
      return reloco::unexpected(made.error());
    }
    b.units = std::move(made->units);
    b.kind = made->kind;
    b.count = made->count;
    return {};
  }
  [[nodiscard]] static result<bool> insert_in(block &b, std::uint32_t low,
                                              allocator_ref alloc RELOCO_LIFETIME_CAPTURE_BY(b)) noexcept {
    if (b.kind == kinds::bits) {
      const std::uint32_t was = b.units[low / 16];
      const std::uint32_t bit = 1U << (low % 16U);
      b.units[low / 16] = static_cast<std::uint16_t>(was | bit);
      b.count += (was & bit) != 0 ? 0U : 1U;
      return (was & bit) == 0;
    }
    if (b.contains(low)) {
      return false;
    }
    const std::size_t at = b.place_of(low);
    if (b.kind == kinds::list && b.count < detail::compressed_list_most) {
      RELOCO_RETURN_IF_ERROR(b.units.try_insert_at(at, static_cast<std::uint16_t>(low)));
      ++b.count;
      return true;
    }
    // The next number of a row that has room after it.
    if (b.kind == kinds::rows && at != 0 && std::uint32_t{b.units[at * 2 - 2]} + b.units[at * 2 - 1] + 1U == low &&
        (at * 2 == b.units.size() || b.units[at * 2] > low + 1U)) {
      ++b.units[at * 2 - 1];
      ++b.count;
      return true;
    }
    RELOCO_RETURN_IF_ERROR(remake(b, low, detail::compressed_unite, alloc));
    return true;
  }
  /** @brief Takes out @p low, which is there, and not the only one. */
  [[nodiscard]] static result<void> remove_in(block &b, std::uint32_t low,
                                              allocator_ref alloc RELOCO_LIFETIME_CAPTURE_BY(b)) noexcept {
    if (b.kind == kinds::list) {
      RELOCO_RETURN_IF_ERROR(b.units.try_erase_at(b.place_of(low)));
      --b.count;
      return {};
    }
    // Far below the number at which a list becomes bits, so that it does not go back and forth.
    if (b.kind == kinds::rows || b.count == detail::compressed_list_most / 2) {
      return remake(b, low, detail::compressed_subtract, alloc);
    }
    b.units[low / 16] = static_cast<std::uint16_t>(b.units[low / 16] & ~(1U << (low % 16U)));
    --b.count;
    return {};
  }

  // ---- the format ----

  [[nodiscard]] bool has_rows() const noexcept {
    for (const block &b : blocks_) {
      if (b.kind == kinds::rows) {
        return true;
      }
    }
    return false;
  }
  [[nodiscard]] static constexpr bool has_offsets(std::size_t blocks, bool rows) noexcept {
    return !rows || blocks >= 4;
  }
  [[nodiscard]] static constexpr std::size_t header_size(std::size_t blocks, bool rows) noexcept {
    return (rows ? 4 + (blocks + 7) / 8 : std::size_t{8}) + blocks * (has_offsets(blocks, rows) ? 8 : 4);
  }
  // In the format, the count tells whether a block without rows is a list or bits.
  [[nodiscard]] static kinds written_kind(const block &b) noexcept {
    return b.kind == kinds::rows ? kinds::rows : kind_for(b.count);
  }
  [[nodiscard]] static constexpr kinds kind_for(std::uint32_t count) noexcept {
    return count <= detail::compressed_list_most ? kinds::list : kinds::bits;
  }
  [[nodiscard]] static constexpr std::size_t units_size(kinds kind, std::uint32_t count, std::size_t rows) noexcept {
    return kind == kinds::rows ? 2 + rows * 4 : (kind == kinds::list ? count : detail::compressed_bits_units) * 2;
  }

  [[nodiscard]] static result<compressed_set> read(span<const std::byte> bytes,
                                                   allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept {
    byte_reader r(bytes);
    RELOCO_ASSIGN_OR_RETURN(const std::uint32_t cookie, r.try_read_le<std::uint32_t>());
    const bool rows = (cookie & 0xFFFFU) == cookie_rows;
    std::size_t n = (cookie >> 16U) + std::size_t{1};
    if (!rows) {
      RELOCO_ASSIGN_OR_RETURN(const std::uint32_t count, r.try_read_le<std::uint32_t>());
      n = count;
      if (cookie != cookie_plain || count > 0x10000U) {
        return reloco::unexpected(error::bad_message);
      }
    }
    RELOCO_ASSIGN_OR_RETURN(const span<const std::byte> flags, r.try_read_bytes(rows ? (n + 7) / 8 : 0));
    RELOCO_ASSIGN_OR_RETURN(byte_reader heads, r.try_split(n * 4));
    RELOCO_ASSIGN_OR_RETURN(byte_reader offsets, r.try_split(has_offsets(n, rows) ? n * 4 : 0));
    compressed_set all(alloc);
    RELOCO_RETURN_IF_ERROR(all.blocks_.try_reserve(n));
    for (std::size_t i = 0; i < n; ++i) {
      block b(alloc);
      RELOCO_ASSIGN_OR_RETURN(b.high, heads.try_read_le<std::uint16_t>());
      RELOCO_ASSIGN_OR_RETURN(const std::uint16_t more, heads.try_read_le<std::uint16_t>());
      b.count = more + 1U;
      if (i != 0 && b.high <= all.blocks_[i - 1].high) {
        return reloco::unexpected(error::bad_message);
      }
      if (offsets.size() != 0) {
        RELOCO_ASSIGN_OR_RETURN(const std::uint32_t offset, offsets.try_read_le<std::uint32_t>());
        if (offset != r.position()) {
          return reloco::unexpected(error::bad_message);
        }
      }
      b.kind = kind_for(b.count);
      std::size_t units = b.kind == kinds::list ? b.count : detail::compressed_bits_units;
      if (rows && (std::to_integer<unsigned>(flags[i / 8]) >> (i % 8) & 1U) != 0) {
        RELOCO_ASSIGN_OR_RETURN(const std::uint16_t count, r.try_read_le<std::uint16_t>());
        b.kind = kinds::rows;
        units = std::size_t{count} * 2;
      }
      RELOCO_ASSIGN_OR_RETURN(byte_reader from, r.try_split(units * 2));
      RELOCO_RETURN_IF_ERROR(b.units.try_resize(units));
      for (std::uint16_t &u : b.units) {
        RELOCO_ASSIGN_OR_RETURN(u, from.try_read_le<std::uint16_t>());
      }
      if (!is_good(b)) {
        return reloco::unexpected(error::bad_message);
      }
      RELOCO_RETURN_IF_ERROR(all.blocks_.try_push_back(std::move(b)));
    }
    if (!r.at_end()) {
      return reloco::unexpected(error::bad_message);
    }
    return all;
  }
  /** @brief Whether its numbers go up, and are as many as it says. */
  [[nodiscard]] static bool is_good(const block &b) noexcept {
    if (b.kind == kinds::bits) {
      return detail::compressed_count(b.units) == b.count;
    }
    std::uint32_t next = 0;
    std::uint32_t count = 0;
    for (detail::compressed_rows r = b.rows(); r.has(); r.advance()) {
      if (r.first() < next || r.last() > 0xFFFFU) {
        return false;
      }
      next = r.last() + 1U;
      count += next - r.first();
    }
    return count == b.count;
  }

  vector<block> blocks_; // the lowest first
};

} // namespace reloco
