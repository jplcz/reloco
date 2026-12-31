// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file cuckoo_filter.hpp
 * @brief `cuckoo_filter<T>`: "certainly not there" or "probably there", as `bloom_filter`, but values can be removed
 * again (Fan and others, 2014).
 *
 * @code
 * RELOCO_ASSIGN_OR_RETURN(auto cached, reloco::cuckoo_filter<reloco::string_view>::try_create(10'000, alloc));
 * RELOCO_RETURN_IF_ERROR(cached.try_insert("a.html"));
 * if (!cached.might_contain(name)) return ask_the_server(name);       // certain
 * cached.remove("a.html");                                            // only what was inserted before
 * @endcode
 *
 * | | Bits for each value | Wrong "probably there" | Remove | Add later |
 * |---|---|---|---|---|
 * | `bloom_filter`, 10 bits | 10 | 1 % | no | yes |
 * | `cuckoo_filter`, 16-bit marks | 17 to 34 | 0.012 % | yes | yes |
 * | `cuckoo_filter`, 8-bit marks | 9 to 17 | 3 % | yes | yes |
 * | `fuse_filter` (`fuse_filter.hpp`), 8-bit marks | 9 | 0.4 % | no | no |
 *
 * Each value has a mark of a few bits, in one of two groups of four places. The number of groups is a power of 2, hence
 * the range.
 */

#include "bit_ops.hpp"
#include "default_allocator.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "hash.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "span.hpp"
#include "vector.hpp"

#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>

namespace reloco {

/** @brief See the file comment. @p Mark is `std::uint16_t` or `std::uint8_t`. Move-only. */
template <typename T, typename Mark = std::uint16_t, typename H = mix_hasher> class RELOCO_OWNER cuckoo_filter {
  static_assert(is_hashable_v<T, H>, "cuckoo_filter: no hash_traits<T> for this type");
  static_assert(std::is_same_v<Mark, std::uint16_t> || std::is_same_v<Mark, std::uint8_t>,
                "cuckoo_filter: marks have 8 or 16 bits");

public:
  cuckoo_filter(cuckoo_filter &&) noexcept = default;
  cuckoo_filter &operator=(cuckoo_filter &&) noexcept = default;
  cuckoo_filter(const cuckoo_filter &) = delete;
  cuckoo_filter &operator=(const cuckoo_filter &) = delete;

  /** @brief A filter with room for @p count values. All of its memory is taken here. */
  [[nodiscard]] static result<cuckoo_filter>
  try_create(std::size_t count, allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept {
    // It can be filled to about 95 %.
    const std::size_t places = saturating_sum(count, count / 16U + 4U);
    RELOCO_ASSIGN_OR_RETURN(const std::size_t groups, next_power_of_two(places / 4U + 1U));
    if (groups > 0x80000000U || groups > ~std::size_t{0} / (4U * sizeof(Mark))) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    RELOCO_ASSIGN_OR_RETURN(auto marks, vector<Mark>::try_allocate_sized(alloc, groups * 4U));
    return cuckoo_filter(std::move(marks));
  }

  /** @brief Adds @p value. One that is added more than once, up to 8 times, has to be removed as often.
   * `capacity_exceeded` if it is too full: then nothing has changed. */
  [[nodiscard]] result<void> try_insert(const T &value) noexcept {
    if (left_over_.mark != 0) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    entry e = entry_of(value);
    ++size_;
    for (unsigned moves = 0; moves < 500; ++moves) {
      if (put(e) || put(entry{other_group(e), e.mark})) {
        return {};
      }
      // Another one has to go to its other group.
      random_ = random_ * 0x5851F42D4C957F2DU + 0x14057B7EF767814FU;
      e.group = (random_ >> 40U & 1U) != 0 ? other_group(e) : e.group;
      Mark &place = group(e.group)[static_cast<std::size_t>(random_ >> 41U & 3U)];
      e.mark = std::exchange(place, e.mark);
      e.group = other_group(e);
    }
    left_over_ = e; // it is still found; and no more gets in
    return {};
  }
  /** @brief `false`: @p value is not there. `true`: it probably is. */
  [[nodiscard]] bool might_contain(const T &value) const noexcept {
    const entry e = entry_of(value);
    return has(e.group, e.mark) || has(other_group(e), e.mark) || is_left_over(e);
  }
  /** @brief Removes @p value, which has been inserted: if not, it may remove another one. Whether something was. */
  bool remove(const T &value) noexcept {
    const entry e = entry_of(value);
    if (is_left_over(e)) {
      left_over_ = entry{};
      --size_;
      return true;
    }
    if (!take(e) && !take(entry{other_group(e), e.mark})) {
      return false;
    }
    --size_;
    if (left_over_.mark != 0 && (put(left_over_) || put(entry{other_group(left_over_), left_over_.mark}))) {
      left_over_ = entry{};
    }
    return true;
  }
  void clear() noexcept {
    span<Mark>(marks_).fill(Mark{0});
    left_over_ = entry{};
    size_ = 0;
  }
  /** @brief How many values are in it. */
  [[nodiscard]] std::size_t size() const noexcept { return size_; }
  /** @brief How many places there are. */
  [[nodiscard]] std::size_t capacity() const noexcept { return marks_.size(); }

private:
  struct entry {
    std::uint32_t group{0};
    Mark mark{0}; ///< 0: none
  };
  explicit cuckoo_filter(vector<Mark> marks) noexcept : marks_(std::move(marks)) {}

  [[nodiscard]] std::uint32_t mask() const noexcept { return static_cast<std::uint32_t>(marks_.size() / 4U - 1U); }
  [[nodiscard]] entry entry_of(const T &value) const noexcept {
    const std::uint64_t hash = hash_one<H>(value);
    const Mark mark = static_cast<Mark>(hash >> 32U);
    return {static_cast<std::uint32_t>(hash & mask()), mark == 0 ? Mark{1} : mark};
  }
  /** @brief The other group in which this mark can be; the other one of that is this one again. */
  [[nodiscard]] std::uint32_t other_group(const entry &e) const noexcept {
    return (e.group ^ ((std::uint32_t{e.mark} * 0x5BD1E995U) >> 7U | 1U)) & mask();
  }
  [[nodiscard]] span<Mark> group(std::uint32_t which) noexcept RELOCO_LIFETIMEBOUND {
    return span<Mark>(marks_).subspan(std::size_t{which} * 4U, 4);
  }
  [[nodiscard]] bool has(std::uint32_t which, Mark mark) const noexcept {
    const span<const Mark> g = span<const Mark>(marks_).subspan(std::size_t{which} * 4U, 4);
    return g[0] == mark || g[1] == mark || g[2] == mark || g[3] == mark;
  }
  [[nodiscard]] bool is_left_over(const entry &e) const noexcept {
    return left_over_.mark == e.mark && (left_over_.group == e.group || other_group(left_over_) == e.group);
  }
  bool replace(std::uint32_t which, Mark from, Mark to) noexcept {
    for (Mark &m : group(which)) {
      if (m == from) {
        m = to;
        return true;
      }
    }
    return false;
  }
  bool put(entry e) noexcept { return replace(e.group, Mark{0}, e.mark); }
  bool take(entry e) noexcept { return replace(e.group, e.mark, Mark{0}); }

  vector<Mark> marks_;
  std::size_t size_{0};
  std::uint64_t random_{1};
  entry left_over_{};
};

} // namespace reloco
