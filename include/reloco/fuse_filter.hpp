// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file fuse_filter.hpp
 * @brief `fuse_filter<T>`: "certainly not there" or "probably there" for a set that does not change, in the least
 * memory (the binary fuse filter of Graf and Lemire, 2022): 9 bits for each value of a large set (up to 13 if there are
 * only a thousand), and wrong once in 256 times; or twice the bits, and once in 65536. The table in `cuckoo_filter.hpp`
 * compares it with others.
 *
 * @code
 * RELOCO_ASSIGN_OR_RETURN(auto bad, reloco::fuse_filter<reloco::string_view>::try_create(revoked, alloc));
 * if (!bad.might_contain(serial)) return {};                     // certain, after three looks at memory
 *
 * file.write(bad.header(), bad.marks());                         // made on a computer, used on a device:
 * auto there = reloco::fuse_filter_view<reloco::string_view>::open(header, marks);     // no memory needed
 * @endcode
 */

#include "array.hpp"
#include "bit_ops.hpp"
#include "default_allocator.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "hash.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "sorting.hpp"
#include "span.hpp"
#include "vector.hpp"

#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>

namespace reloco {

/** @brief What a filter needs besides its marks. */
struct fuse_filter_header {
  std::uint64_t seed{0};
  std::uint32_t segment_size{4}; ///< A power of 2.
  std::uint32_t segments{1};     ///< In which a value may begin; there are two more.
};

namespace detail {

/** @brief From here on only the hash matters: it is mixed with the seed, as the first one may not work. */
[[nodiscard]] constexpr std::uint64_t fuse_mix(std::uint64_t hash, std::uint64_t seed) noexcept {
  std::uint64_t h = hash + seed;
  h = (h ^ h >> 33U) * 0xFF51AFD7ED558CCDU;
  h = (h ^ h >> 33U) * 0xC4CEB9FE1A85EC53U;
  return h ^ h >> 33U;
}
/** @brief Three places in three segments, one after the other. */
[[nodiscard]] constexpr array<std::size_t, 3> fuse_places_of(std::uint64_t mixed,
                                                             const fuse_filter_header &h) noexcept {
  // The upper half of a product of 64 bits with 32 + 32 bits: a number below that of the places to begin at.
  const std::uint64_t begins = std::uint64_t{h.segment_size} * h.segments;
  const std::uint64_t low = (mixed & 0xFFFFFFFFU) * begins >> 32U;
  const std::uint64_t first = ((mixed >> 32U) * begins + low) >> 32U;
  const std::uint64_t mask = h.segment_size - 1U;
  const std::uint64_t second = (first + h.segment_size) ^ (mixed >> 18U & mask);
  const std::uint64_t third = (first + h.segment_size + h.segment_size) ^ (mixed & mask);
  return {{static_cast<std::size_t>(first), static_cast<std::size_t>(second), static_cast<std::size_t>(third)}};
}
template <typename Mark> [[nodiscard]] constexpr Mark fuse_mark_of(std::uint64_t mixed) noexcept {
  return static_cast<Mark>(mixed ^ mixed >> 32U);
}

} // namespace detail

/** @brief A filter that is somewhere else, such as in flash memory. */
template <typename T, typename Mark = std::uint8_t, typename H = mix_hasher> class RELOCO_POINTER fuse_filter_view {
  static_assert(is_hashable_v<T, H>, "fuse_filter: no hash_traits<T> for this type");

public:
  /** @brief `invalid_argument` if @p header does not fit @p marks, which it is checked for: any will do, but only the
   * right ones give the right answers. */
  [[nodiscard]] static result<fuse_filter_view> open(const fuse_filter_header &header,
                                                     span<const Mark> marks RELOCO_LIFETIMEBOUND) noexcept {
    if (!is_power_of_two(header.segment_size) || header.segment_size > max_segment || header.segments == 0 ||
        header.segments > 0x7FFFFFFFU / header.segment_size - 2U ||
        marks.size() != std::size_t{header.segment_size} * (std::size_t{header.segments} + 2U)) {
      return reloco::unexpected(error::invalid_argument);
    }
    return fuse_filter_view(header, marks);
  }
  /** @brief `false`: @p value is not in the set. `true`: it probably is. */
  [[nodiscard]] bool might_contain(const T &value) const noexcept {
    const std::uint64_t mixed = detail::fuse_mix(hash_one<H>(value), header_.seed);
    const array<std::size_t, 3> at = detail::fuse_places_of(mixed, header_);
    return detail::fuse_mark_of<Mark>(mixed) == (marks_[at[0]] ^ marks_[at[1]] ^ marks_[at[2]]);
  }

private:
  template <typename, typename, typename> friend class fuse_filter;
  static constexpr std::uint32_t max_segment = 262144;
  fuse_filter_view(const fuse_filter_header &header, span<const Mark> marks RELOCO_LIFETIMEBOUND) noexcept
      : header_(header), marks_(marks) {}
  fuse_filter_header header_;
  span<const Mark> marks_;
};

/** @brief A filter with its marks; see the file comment. @p Mark is `std::uint8_t` or `std::uint16_t`. Move-only. */
template <typename T, typename Mark = std::uint8_t, typename H = mix_hasher> class RELOCO_OWNER fuse_filter {
  static_assert(is_hashable_v<T, H>, "fuse_filter: no hash_traits<T> for this type");
  static_assert(std::is_same_v<Mark, std::uint16_t> || std::is_same_v<Mark, std::uint8_t>,
                "fuse_filter: marks have 8 or 16 bits");

public:
  fuse_filter(fuse_filter &&) noexcept = default;
  fuse_filter &operator=(fuse_filter &&) noexcept = default;
  fuse_filter(const fuse_filter &) = delete;
  fuse_filter &operator=(const fuse_filter &) = delete;

  /** @brief The filter of @p values, which may be there more than once. As it is made, it needs about 35 bytes more for
   * each. `capacity_exceeded` for more than 2^30. */
  [[nodiscard]] static result<fuse_filter>
  try_create(span<const T> values, allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept {
    if (values.size() > std::size_t{1} << 30U) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    RELOCO_ASSIGN_OR_RETURN(auto hashes, vector<std::uint64_t>::try_allocate_sized(alloc, values.size()));
    RELOCO_ASSIGN_OR_RETURN(auto order, vector<std::uint64_t>::try_allocate_sized(alloc, values.size()));
    for (std::size_t i = 0; i < values.size(); ++i) {
      hashes[i] = hash_one<H>(values[i]);
    }
    std::size_t count = 0;
    {
      RELOCO_ASSIGN_OR_RETURN(auto counts, vector<radix_counts>::try_allocate_sized(alloc, 1));
      radix_sort(span<std::uint64_t>(hashes), span<std::uint64_t>(order), counts[0]);
      for (std::size_t i = 0; i < hashes.size(); ++i) {
        const std::uint64_t hash = hashes[i];
        if (count == 0 || hashes[count - 1U] != hash) {
          hashes[count++] = hash;
        }
      }
    }
    fuse_filter_header header = shape_of(count);
    const std::size_t places = std::size_t{header.segment_size} * (std::size_t{header.segments} + 2U);
    RELOCO_ASSIGN_OR_RETURN(auto marks, vector<Mark>::try_allocate_sized(alloc, places));
    RELOCO_ASSIGN_OR_RETURN(auto users, vector<user>::try_allocate_sized(alloc, places));
    RELOCO_ASSIGN_OR_RETURN(auto waiting, vector<std::uint32_t>::try_allocate_sized(alloc, places));
    RELOCO_ASSIGN_OR_RETURN(auto place_of, vector<std::uint32_t>::try_allocate_sized(alloc, count));
    // Each try works with a probability of well over a half.
    for (unsigned tries = 0; tries < 100; ++tries) {
      header.seed = header.seed * 0x5851F42D4C957F2DU + 0x14057B7EF767814FU;
      if (put_in_order(header, span<const std::uint64_t>(hashes).first(count), users, waiting, order, place_of)) {
        for (std::size_t i = count; i != 0; --i) {
          const std::uint64_t mixed = order[i - 1U];
          const array<std::size_t, 3> at = detail::fuse_places_of(mixed, header);
          const std::size_t own = place_of[i - 1U]; // which nobody after it in the order uses
          marks[own] =
              static_cast<Mark>(detail::fuse_mark_of<Mark>(mixed) ^ marks[at[0]] ^ marks[at[1]] ^ marks[at[2]]);
        }
        return fuse_filter(header, std::move(marks));
      }
    }
    return reloco::unexpected(error::invalid_state); // the hash is bad: many values have nearly the same
  }

  /** @brief `false`: @p value is not in the set. `true`: it probably is. */
  [[nodiscard]] bool might_contain(const T &value) const noexcept { return view().might_contain(value); }
  [[nodiscard]] fuse_filter_view<T, Mark, H> view() const noexcept RELOCO_LIFETIMEBOUND {
    return fuse_filter_view<T, Mark, H>(header_, span<const Mark>(marks_));
  }
  /** @name What to keep to open it later, with `fuse_filter_view`. */
  ///@{
  [[nodiscard]] const fuse_filter_header &header() const noexcept RELOCO_LIFETIMEBOUND { return header_; }
  [[nodiscard]] span<const Mark> marks() const noexcept RELOCO_LIFETIMEBOUND { return span<const Mark>(marks_); }
  ///@}

private:
  /** @brief Who uses a place: how many, and all of their hashes combined. */
  struct user {
    std::uint64_t hashes{0};
    std::uint32_t count{0};
  };
  fuse_filter(const fuse_filter_header &header, vector<Mark> marks) noexcept
      : header_(header), marks_(std::move(marks)) {}

  [[nodiscard]] static fuse_filter_header shape_of(std::size_t count) noexcept {
    fuse_filter_header h;
    // 2^k for floor(log(count) / log(3.33) + 2.25), and 1.125 places for each value, or more if there are few.
    std::uint64_t limit = 2465; // in thousandths: 3.33^(k - 2.25), from k = 3 on
    while (h.segment_size < 262144U && saturating_product(std::uint64_t{count}, std::uint64_t{1000}) >= limit) {
      h.segment_size *= 2U;
      limit = limit * 333U / 100U;
    }
    const std::uint64_t log = count < 2 ? 1 : 63U - leading_zeros(std::uint64_t{count});
    const std::uint64_t thousandths = 875U + 4983U / log;
    const std::uint64_t places =
        saturating_product(std::uint64_t{count}, thousandths < 1125U ? std::uint64_t{1125} : thousandths) / 1000U + 1U;
    const std::uint64_t segments = (places + h.segment_size - 1U) / h.segment_size;
    h.segments = segments <= 2 ? 1U : static_cast<std::uint32_t>(segments - 2U);
    return h;
  }
  /** @brief Finds an order in which each value has a place that none of those after it uses; false if there is none. */
  [[nodiscard]] static bool put_in_order(const fuse_filter_header &header, span<const std::uint64_t> hashes,
                                         span<user> users, span<std::uint32_t> waiting, span<std::uint64_t> order,
                                         span<std::uint32_t> place_of) noexcept {
    users.fill(user{});
    for (const std::uint64_t hash : hashes) {
      const std::uint64_t mixed = detail::fuse_mix(hash, header.seed);
      for (const std::size_t at : detail::fuse_places_of(mixed, header)) {
        users[at].hashes ^= mixed;
        ++users[at].count;
      }
    }
    std::size_t size = 0; // of what waits: places with one user, each once
    for (std::size_t i = 0; i < users.size(); ++i) {
      if (users[i].count == 1) {
        waiting[size++] = static_cast<std::uint32_t>(i);
      }
    }
    std::size_t done = 0;
    while (size != 0) {
      const std::uint32_t own = waiting[--size];
      if (users[own].count != 1) {
        continue;
      }
      const std::uint64_t mixed = users[own].hashes;
      order[done] = mixed;
      place_of[done++] = own;
      for (const std::size_t at : detail::fuse_places_of(mixed, header)) {
        users[at].hashes ^= mixed;
        --users[at].count;
        if (users[at].count == 1) {
          waiting[size++] = static_cast<std::uint32_t>(at);
        }
      }
    }
    return done == hashes.size();
  }

  fuse_filter_header header_;
  vector<Mark> marks_;
};

} // namespace reloco
