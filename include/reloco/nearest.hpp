// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file nearest.hpp
 * @brief Which of many vectors are most like one: what a model for faces, voices, words, gestures or vibrations gives
 * is such a vector, and things that are alike have vectors that are near. Without looking at all of them, with integers
 * only, in memory that you give, which may be flash.
 *
 * @code
 * using people = reloco::nearest_index<reloco::nearest_cosine>;               // vectors of int8_t
 * auto known = people::try_create(128, vectors, words);                       // 128 numbers each; your two arrays
 * auto number = known->add(face, work);                                       // 0, 1, 2, ... one after the other
 *
 * reloco::array<reloco::nearest_found, 5> best{};
 * auto n = known->view().search(face, best.as_span(), 50, work);              // the nearest first
 * if (n && *n != 0 && best[0].distance < limit) greet(best[0].number);
 *
 * auto stored = reloco::nearest_view<reloco::nearest_cosine>::open(flash_vectors, flash_words);  // later, as it is
 * @endcode
 *
 * | Metric | Vectors of | Distance |
 * |---|---|---|
 * | `nearest_squared` | `int8_t` | the sum of the squares of all differences |
 * | `nearest_cosine` | `int8_t`, at most 4096 | of the directions only: 0 is the same, 2^20 a right angle, 2^21
 * opposite | | `nearest_bits` | `uint8_t` | how many bits are different; for hashes of pictures, and vectors of signs |
 *
 * `to_int8` makes an `int8_t` vector from larger integers. For up to 8 numbers, such as a place or a color, take
 * `kd_tree.hpp`, which is exact.
 *
 * - **The result is nearly right**: some of the nearest may be missing. @p effort says how many candidates are kept
 *   while it looks: more finds more, and takes longer. `nearest_scan` looks at all, which is exact, needs no index, and
 *   is fast enough for some thousands.
 * - **How it works** (HNSW; Malkov and Yashunin, 2016): each vector knows some others near it, and a search goes from
 *   one to whichever of its neighbors is nearer. Few vectors are also on a higher level, where the steps are larger. So
 *   the time grows with the logarithm of how many there are.
 * - **Memory**: the vectors, and `words_for(...)` words of 4 bytes: about 36 for each vector with 16 links. More links
 *   are better for long vectors, and take more time and memory. To work, a search needs `search_work(effort)` words of
 * 8 bytes, and `add` needs `build_work(effort)`.
 * - Several threads may search at once, each with its own work, while nobody changes the index.
 * - The two arrays are all there is: written to flash or a file as they are, they can be opened on any processor with
 *   the same byte order. `open` looks at all links, so a damaged index gives wrong results, but does no harm.
 */

#include "bit_ops.hpp"
#include "detail/assert.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace reloco {

/** @brief One that was found. */
struct nearest_found {
  std::uint32_t number{0};   ///< As `nearest_index::add` gave it, or its place in the array.
  std::uint32_t distance{0}; ///< As the metric counts.

  friend constexpr bool operator==(const nearest_found &a, const nearest_found &b) noexcept {
    return a.number == b.number && a.distance == b.distance;
  }
  friend constexpr bool operator!=(const nearest_found &a, const nearest_found &b) noexcept { return !(a == b); }
};

namespace detail {

/** @brief The sum of what @p each makes of the pairs of @p a and @p b, which have the same size. In one loop without
 * checks, which compilers turn into vector instructions. */
template <typename T, typename F>
[[nodiscard]] RELOCO_ALWAYS_INLINE inline std::uint32_t nearest_sum(span<const T> a, span<const T> b, F each) noexcept {
  RELOCO_ASSERT(a.size() == b.size(), "nearest: vectors of different sizes");
  std::uint32_t sum = 0;
  RELOCO_UNSAFE("i is below the size of both") {
    const T *const x = a.data();
    const T *const y = b.data();
    for (std::size_t i = 0; i < a.size(); ++i) {
      sum += each(x[i], y[i]);
    }
  }
  return sum;
}
[[nodiscard]] constexpr std::uint32_t nearest_root(std::uint64_t n) noexcept {
  std::uint64_t root = 0;
  for (std::uint64_t bit = std::uint64_t{1} << 31U; bit != 0; bit >>= 1U) {
    if ((root | bit) * (root | bit) <= n) {
      root |= bit;
    }
  }
  return static_cast<std::uint32_t>(root);
}

} // namespace detail

/** @brief The sum of the squares of the differences of all numbers, which is small if all are alike. */
struct nearest_squared {
  using element = std::int8_t;
  static constexpr std::uint32_t id = 1;
  static constexpr std::size_t most = 65535; // the sum has 32 bits
  static constexpr bool has_length = false;

  [[nodiscard]] static std::uint32_t length(span<const element>) noexcept { return 0; }
  [[nodiscard]] static std::uint32_t distance(span<const element> a, std::uint32_t, span<const element> b,
                                              std::uint32_t) noexcept {
    return detail::nearest_sum(a, b, [](std::int8_t x, std::int8_t y) noexcept {
      const int d = int{x} - int{y};
      return static_cast<std::uint32_t>(d * d);
    });
  }
};
/** @brief The angle between two vectors, however long they are: what most models are made for. */
struct nearest_cosine {
  using element = std::int8_t;
  static constexpr std::uint32_t id = 2;
  static constexpr std::size_t most = 4096;
  static constexpr bool has_length = true;
  static constexpr std::uint32_t one = 1U << 20U; ///< The distance at a right angle.

  /** @brief 256 times the length, rounded down; at most 2^21. */
  [[nodiscard]] static std::uint32_t length(span<const element> v) noexcept {
    const std::uint32_t sum = product(v, v);
    return detail::nearest_root(std::uint64_t{sum} << 16U);
  }
  [[nodiscard]] static std::uint32_t distance(span<const element> a, std::uint32_t a_length, span<const element> b,
                                              std::uint32_t b_length) noexcept {
    const std::uint32_t sum = product(a, b); // at most 2^26, and maybe negative
    const bool away = sum >> 31U != 0;
    const std::uint64_t size = away ? 0U - sum : sum;
    const std::uint64_t lengths = std::uint64_t{a_length} * b_length;
    if (lengths == 0) { // a vector of zeros is like nothing
      return one;
    }
    const auto cosine = static_cast<std::uint32_t>(std::min<std::uint64_t>((size << 36U) / lengths, one));
    return away ? one + cosine : one - cosine;
  }

private:
  [[nodiscard]] static std::uint32_t product(span<const element> a, span<const element> b) noexcept {
    return detail::nearest_sum(
        a, b, [](std::int8_t x, std::int8_t y) noexcept { return static_cast<std::uint32_t>(int{x} * int{y}); });
  }
};
/** @brief How many bits are different. */
struct nearest_bits {
  using element = std::uint8_t;
  static constexpr std::uint32_t id = 3;
  static constexpr std::size_t most = 65535;
  static constexpr bool has_length = false;

  [[nodiscard]] static std::uint32_t length(span<const element>) noexcept { return 0; }
  [[nodiscard]] static std::uint32_t distance(span<const element> a, std::uint32_t, span<const element> b,
                                              std::uint32_t) noexcept {
    RELOCO_ASSERT(a.size() == b.size(), "nearest: vectors of different sizes");
    std::uint32_t sum = 0;
    for (; a.size() >= sizeof(std::uint64_t);
         a = a.subspan(sizeof(std::uint64_t)), b = b.subspan(sizeof(std::uint64_t))) {
      sum += count_ones(word(a) ^ word(b));
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
      sum += count_ones(static_cast<std::uint8_t>(a[i] ^ b[i]));
    }
    return sum;
  }

private:
  /** @brief The first 8 bytes, in any order. */
  [[nodiscard]] static std::uint64_t word(span<const element> v) noexcept {
    std::uint64_t w = 0;
    RELOCO_UNSAFE("v has as many bytes") { std::memcpy(&w, v.data(), sizeof(w)); }
    return w;
  }
};

/** @brief Makes @p in as small as it must be, so that its largest number becomes 127 or -127. That changes its length,
 * but not its direction, as `nearest_cosine` looks at. Both have the same size. */
inline void to_int8(span<const std::int32_t> in, span<std::int8_t> out) noexcept {
  RELOCO_ASSERT(in.size() == out.size(), "to_int8: the sizes differ");
  std::int64_t largest = 1;
  for (const std::int32_t v : in) {
    largest = std::max(largest, v < 0 ? -std::int64_t{v} : std::int64_t{v});
  }
  for (std::size_t i = 0; i < in.size(); ++i) {
    const std::int64_t scaled = std::int64_t{in[i]} * 254;
    out[i] = static_cast<std::int8_t>((scaled + (scaled < 0 ? -largest : largest)) / (2 * largest)); // to the nearest
  }
}

/** @brief Looks at all vectors, one after the other in @p vectors, each as long as @p query: exact. Fills @p out with
 * the nearest, the nearest first, and of equal ones that with the lower number. Gives how many there are. */
template <typename Metric>
[[nodiscard]] std::size_t nearest_scan(span<const typename Metric::element> vectors,
                                       span<const typename Metric::element> query, span<nearest_found> out) noexcept {
  RELOCO_ASSERT(!query.empty() && query.size() <= Metric::most, "nearest_scan: too few or too many numbers");
  const std::uint32_t length = Metric::length(query);
  std::size_t found = 0;
  std::uint32_t number = 0;
  for (; vectors.size() >= query.size() && !out.empty(); vectors = vectors.subspan(query.size()), ++number) {
    const auto one = vectors.first(query.size());
    const std::uint32_t d = Metric::distance(query, length, one, Metric::length(one));
    if (found == out.size() && d >= out[found - 1U].distance) {
      continue;
    }
    std::size_t at = found < out.size() ? found++ : found - 1U;
    for (; at != 0 && out[at - 1U].distance > d; --at) {
      out[at] = out[at - 1U];
    }
    out[at] = {number, d};
  }
  return found;
}

namespace detail {

/** @brief Where things are in the words of an index. All offsets are in words. */
struct nearest_layout {
  enum : std::uint32_t { magic = 0x4E4E'5231 };
  enum field : std::uint8_t { f_magic, f_metric, f_numbers, f_links, f_capacity, f_count, f_entry, f_blocks, head };
  /** @brief Of a record: how many links on the lowest level (8 bits), on how many higher levels it is (4 bits), and
   * whether it was removed; then its first block for higher levels, its length, and the links of the lowest level. */
  enum part : std::uint8_t { p_info, p_block, p_length, p_links };
  static constexpr std::uint32_t removed = 1U << 31U;
  static constexpr std::uint32_t most_levels = 15;
  static constexpr std::uint32_t least_links = 2;
  static constexpr std::uint32_t most_links = 64;

  std::uint32_t numbers{0}; // in each vector
  std::uint32_t links{0};   // on a higher level; twice as many on the lowest
  std::uint32_t capacity{0};

  [[nodiscard]] constexpr std::size_t record_size() const noexcept {
    return std::size_t{p_links} + 2U * std::size_t{links};
  }
  [[nodiscard]] constexpr std::size_t block_size() const noexcept { return std::size_t{links} + 1U; }
  /** @brief One vector in `links` is on the next level, and of these one in `links` on the one after that. */
  [[nodiscard]] constexpr std::uint32_t blocks() const noexcept { return capacity / (links - 1U) + 2U; }
  [[nodiscard]] constexpr std::uint64_t size() const noexcept {
    return head + std::uint64_t{capacity} * record_size() + std::uint64_t{blocks()} * block_size();
  }
  [[nodiscard]] constexpr std::size_t record(std::uint32_t n) const noexcept { return head + n * record_size(); }
  [[nodiscard]] constexpr std::size_t block(std::uint32_t b) const noexcept {
    return record(capacity) + b * block_size();
  }
};

/** @brief Candidates, the nearest first: the distance, the number, and whether its neighbors were looked at. Of equally
 * near ones the newest is first: so new copies of a vector link to each other, one after the other, and all are found.
 * If the oldest were first, all would link to these, and these to none of them. */
class RELOCO_POINTER nearest_pool {
public:
  explicit nearest_pool(span<std::uint64_t> room RELOCO_LIFETIMEBOUND) noexcept : room_(room) {}

  [[nodiscard]] static constexpr std::uint64_t key(std::uint32_t distance, std::uint32_t number) noexcept {
    return std::uint64_t{distance} << 32U | std::uint64_t{0x7FFF'FFFFU - number} << 1U;
  }
  [[nodiscard]] static constexpr std::uint32_t number_of(std::uint64_t key) noexcept {
    return 0x7FFF'FFFFU - (static_cast<std::uint32_t>(key) >> 1U);
  }
  [[nodiscard]] static constexpr std::uint32_t distance_of(std::uint64_t key) noexcept {
    return static_cast<std::uint32_t>(key >> 32U);
  }

  /** @brief Takes one if there is room, or if it is nearer than the last, which then goes. */
  void insert(std::uint64_t key) noexcept {
    if (size_ == room_.size() && (size_ == 0 || key >= room_[size_ - 1U])) {
      return;
    }
    std::size_t at = size_ < room_.size() ? size_++ : size_ - 1U;
    for (; at != 0 && room_[at - 1U] > key; --at) {
      room_[at] = room_[at - 1U];
    }
    room_[at] = key;
    next_ = std::min(next_, at);
  }
  /** @brief The nearest whose neighbors were not looked at yet. */
  [[nodiscard]] optional<std::uint32_t> next() noexcept {
    for (; next_ < size_; ++next_) {
      if ((room_[next_] & 1U) == 0) {
        room_[next_] |= 1U;
        return number_of(room_[next_++]);
      }
    }
    return nullopt;
  }
  /** @brief To go through the same ones on another level. */
  void reopen() noexcept {
    for (std::uint64_t &key : room_.first(size_)) {
      key &= ~std::uint64_t{1};
    }
    next_ = 0;
  }
  [[nodiscard]] span<const std::uint64_t> all() const noexcept { return room_.first(size_); }

private:
  span<std::uint64_t> room_;
  std::size_t size_{0};
  std::size_t next_{0};
};

} // namespace detail

/** @brief An index to search in. See the file comment. */
template <typename Metric> class RELOCO_POINTER nearest_view {
  using layout = detail::nearest_layout;
  using pool = detail::nearest_pool;

public:
  using element = typename Metric::element;

  /**
   * @brief An index that was made before, here or elsewhere. It looks at all links, which takes as long as to read
   * them. `bad_message` if it is damaged, or made for another metric; `no_space` if an array is too short.
   */
  [[nodiscard]] static result<nearest_view> open(span<const element> vectors RELOCO_LIFETIMEBOUND,
                                                 span<const std::uint32_t> words RELOCO_LIFETIMEBOUND) noexcept {
    if (words.size() < layout::head) {
      return reloco::unexpected(error::no_space);
    }
    const layout where{words[layout::f_numbers], words[layout::f_links], words[layout::f_capacity]};
    if (words[layout::f_magic] != layout::magic || words[layout::f_metric] != Metric::id || !is_possible(where)) {
      return reloco::unexpected(error::bad_message);
    }
    const std::uint32_t count = words[layout::f_count];
    if (words.size() < where.size() || vectors.size() < std::uint64_t{count} * where.numbers) {
      return reloco::unexpected(error::no_space);
    }
    const nearest_view made(vectors, words, where);
    if (!made.is_sound()) {
      return reloco::unexpected(error::bad_message);
    }
    return made;
  }

  [[nodiscard]] std::uint32_t size() const noexcept { return words_[layout::f_count]; }
  [[nodiscard]] std::uint32_t capacity() const noexcept { return where_.capacity; }
  /** @brief How many numbers a vector has. */
  [[nodiscard]] std::uint32_t numbers() const noexcept { return where_.numbers; }
  [[nodiscard]] span<const element> vector(std::uint32_t number) const noexcept {
    RELOCO_ASSERT(number < size(), "nearest: no such vector");
    return numbers_of(number);
  }
  [[nodiscard]] bool is_removed(std::uint32_t number) const noexcept {
    RELOCO_ASSERT(number < size(), "nearest: no such vector");
    return (part(number, layout::p_info) & layout::removed) != 0;
  }

  /** @brief How many words `search` needs with @p effort. */
  [[nodiscard]] std::size_t search_work(std::size_t effort) const noexcept {
    return saturating_add(size() / 64U + std::size_t{1}, effort);
  }
  /**
   * @brief Fills @p out with those that are nearest to @p query, the nearest first, and gives how many: fewer than
   * there is room for only if there are not so many, or many were removed. Each search for the same gives the same.
   *
   * @p effort: how many candidates it keeps, at least as many as @p out has room for; try 50. `invalid_argument`:
   * @p query has another size. `no_space`: @p work is smaller than `search_work(effort)`.
   */
  [[nodiscard]] result<std::size_t> search(span<const element> query, span<nearest_found> out, std::size_t effort,
                                           span<std::uint64_t> work) const noexcept {
    effort = std::max(effort, out.size());
    if (query.size() != where_.numbers) {
      return reloco::unexpected(error::invalid_argument);
    }
    if (work.size() < search_work(effort)) {
      return reloco::unexpected(error::no_space);
    }
    if (size() == 0 || out.empty()) {
      return std::size_t{0};
    }
    const std::uint32_t length = Metric::length(query);
    const std::size_t marks = work.size() - effort;
    pool found(work.subspan(marks));
    found.insert(descend(query, length, 0));
    explore(query, length, 0, found, work.first(marks));
    std::size_t n = 0;
    for (const std::uint64_t key : found.all()) {
      if (n < out.size() && !is_removed(pool::number_of(key))) {
        out[n++] = {pool::number_of(key), pool::distance_of(key)};
      }
    }
    return n;
  }

private:
  template <typename> friend class nearest_index;

  nearest_view(span<const element> vectors RELOCO_LIFETIMEBOUND, span<const std::uint32_t> words RELOCO_LIFETIMEBOUND,
               layout where) noexcept
      : vectors_(vectors), words_(words), where_(where) {}

  [[nodiscard]] static bool is_possible(const layout &w) noexcept {
    return w.numbers != 0 && w.numbers <= Metric::most && w.links >= layout::least_links &&
           w.links <= layout::most_links && w.capacity <= 0x7FFF'FFFFU;
  }
  [[nodiscard]] bool is_sound() const noexcept {
    const std::uint32_t count = size();
    const std::uint32_t used = words_[layout::f_blocks];
    if (count > where_.capacity || used > where_.blocks() || (count != 0 && words_[layout::f_entry] >= count)) {
      return false;
    }
    for (std::uint32_t n = 0; n < count; ++n) {
      const std::uint32_t levels = levels_of(n);
      if (levels != 0 && (part(n, layout::p_block) > used || levels > used - part(n, layout::p_block))) {
        return false;
      }
      if ((part(n, layout::p_info) & 0xFFU) > 2U * std::uint64_t{where_.links}) {
        return false;
      }
    }
    for (std::uint32_t n = 0; n < count; ++n) { // now that the levels of all are known to be good
      for (std::uint32_t level = 0; level <= levels_of(n); ++level) {
        if (level != 0 && words_[block_of(n, level)] > where_.links) {
          return false;
        }
        for (const std::uint32_t other : neighbors(n, level)) {
          if (other >= count || levels_of(other) < level) {
            return false;
          }
        }
      }
    }
    return true;
  }

  [[nodiscard]] std::uint32_t part(std::uint32_t n, layout::part p) const noexcept {
    return words_[where_.record(n) + p];
  }
  [[nodiscard]] std::uint32_t levels_of(std::uint32_t n) const noexcept {
    return (part(n, layout::p_info) >> 8U) & layout::most_levels;
  }
  /** @brief Where the links of a higher level are, after how many there are. */
  [[nodiscard]] std::size_t block_of(std::uint32_t n, std::uint32_t level) const noexcept {
    return where_.block(part(n, layout::p_block) + (level - 1U));
  }
  [[nodiscard]] span<const std::uint32_t> neighbors(std::uint32_t n, std::uint32_t level) const noexcept {
    if (level == 0) {
      return words_.subspan(where_.record(n)).subspan(layout::p_links, part(n, layout::p_info) & 0xFFU);
    }
    const std::size_t at = block_of(n, level);
    return words_.subspan(at + 1U, words_[at]);
  }
  /** @brief Also of the one that is being added, and not counted yet. */
  [[nodiscard]] span<const element> numbers_of(std::uint32_t n) const noexcept {
    return vectors_.subspan(std::size_t{n} * where_.numbers, where_.numbers);
  }
  [[nodiscard]] std::uint32_t distance(span<const element> query, std::uint32_t length,
                                       std::uint32_t n) const noexcept {
    return Metric::distance(query, length, numbers_of(n), part(n, layout::p_length));
  }
  [[nodiscard]] std::uint32_t distance(std::uint32_t a, std::uint32_t b) const noexcept {
    return distance(numbers_of(a), part(a, layout::p_length), b);
  }

  /** @brief From the entry down to the level above @p until, each time to the nearest one there. */
  [[nodiscard]] std::uint64_t descend(span<const element> query, std::uint32_t length,
                                      std::uint32_t until) const noexcept {
    std::uint32_t at = words_[layout::f_entry];
    std::uint32_t best = distance(query, length, at);
    for (std::uint32_t level = levels_of(at); level > until; --level) {
      for (bool moved = true; moved;) {
        moved = false;
        for (const std::uint32_t n : neighbors(at, level)) {
          const std::uint32_t d = distance(query, length, n);
          if (d < best) {
            best = d;
            at = n;
            moved = true;
          }
        }
      }
    }
    return pool::key(best, at);
  }
  /** @brief Looks at the neighbors of the nearest in @p found, until those of all in it were looked at. */
  void explore(span<const element> query, std::uint32_t length, std::uint32_t level, pool &found,
               span<std::uint64_t> marks) const noexcept {
    marks.fill(0);
    for (const std::uint64_t key : found.all()) {
      (void)mark(marks, pool::number_of(key));
    }
    while (const auto n = found.next()) {
      for (const std::uint32_t other : neighbors(*n, level)) {
        if (mark(marks, other)) {
          found.insert(pool::key(distance(query, length, other), other));
        }
      }
    }
  }
  /** @brief Whether it was not marked before. */
  [[nodiscard]] static bool mark(span<std::uint64_t> marks, std::uint32_t n) noexcept {
    std::uint64_t &word = marks[n / 64U];
    const std::uint64_t bit = std::uint64_t{1} << (n % 64U);
    const bool is_new = (word & bit) == 0;
    word |= bit;
    return is_new;
  }

  span<const element> vectors_;
  span<const std::uint32_t> words_;
  layout where_;
};

/** @brief An index that grows. See the file comment. */
template <typename Metric> class RELOCO_POINTER nearest_index {
  using layout = detail::nearest_layout;
  using pool = detail::nearest_pool;

public:
  using element = typename Metric::element;

  /** @brief How many words an index for so many vectors needs. `out_of_range`: more than there can be. */
  [[nodiscard]] static result<std::size_t> words_for(std::uint32_t capacity, std::uint32_t links = 16) noexcept {
    const layout where{1, links, capacity};
    if (!nearest_view<Metric>::is_possible(where) || where.size() > ~std::size_t{0} / sizeof(std::uint32_t)) {
      return reloco::unexpected(error::out_of_range);
    }
    return static_cast<std::size_t>(where.size());
  }

  /**
   * @brief An empty index for vectors of @p numbers numbers, as many as fit into both arrays. @p links: from 2 to 64;
   * 8 is good for short vectors, 32 for long ones. `invalid_argument`: one of these is not possible. `no_space`:
   * @p words is too small for one vector.
   */
  [[nodiscard]] static result<nearest_index> try_create(std::uint32_t numbers,
                                                        span<element> vectors RELOCO_LIFETIMEBOUND,
                                                        span<std::uint32_t> words RELOCO_LIFETIMEBOUND,
                                                        std::uint32_t links = 16) noexcept {
    layout where{numbers, links, 0};
    if (!nearest_view<Metric>::is_possible(where)) {
      return reloco::unexpected(error::invalid_argument);
    }
    const std::size_t most = std::min<std::size_t>(vectors.size() / numbers, 0x7FFF'FFFFU);
    std::size_t low = 0; // as many fit
    std::size_t high = most + 1U;
    while (high - low > 1) {
      const std::size_t middle = low + (high - low) / 2U;
      where.capacity = static_cast<std::uint32_t>(middle);
      (where.size() <= words.size() ? low : high) = middle;
    }
    where.capacity = static_cast<std::uint32_t>(low);
    if (low == 0) {
      return reloco::unexpected(error::no_space);
    }
    words.first(layout::head).fill(0);
    words[layout::f_magic] = layout::magic;
    words[layout::f_metric] = Metric::id;
    words[layout::f_numbers] = numbers;
    words[layout::f_links] = links;
    words[layout::f_capacity] = where.capacity;
    return nearest_index(vectors, words, where);
  }
  /** @brief One that was made before, to go on with it. Errors as of `nearest_view::open`; `no_space` also if there is
   * no room for as many vectors as it was made for. */
  [[nodiscard]] static result<nearest_index> open(span<element> vectors RELOCO_LIFETIMEBOUND,
                                                  span<std::uint32_t> words RELOCO_LIFETIMEBOUND) noexcept {
    const auto as = nearest_view<Metric>::open(vectors, words);
    if (!as) {
      return reloco::unexpected(as.error());
    }
    const layout where = as->where_;
    if (vectors.size() < std::uint64_t{where.capacity} * where.numbers) {
      return reloco::unexpected(error::no_space);
    }
    return nearest_index(vectors, words, where);
  }

  /** @brief To search in. Not while something is added. */
  [[nodiscard]] nearest_view<Metric> view() const noexcept RELOCO_LIFETIMEBOUND {
    return nearest_view<Metric>(vectors_, words_, where_);
  }
  [[nodiscard]] std::uint32_t size() const noexcept { return words_[layout::f_count]; }
  [[nodiscard]] std::uint32_t capacity() const noexcept { return where_.capacity; }

  /** @brief How many words `add` needs with @p effort. */
  [[nodiscard]] std::size_t build_work(std::size_t effort = 100) const noexcept {
    return saturating_add(where_.capacity / 64U + 2U * std::size_t{where_.links} + 2U, effort);
  }
  /**
   * @brief Copies a vector, and gives its number: the next one. What it costs is about a search with @p effort, and
   * again that much to choose the links. More effort here makes all later searches better.
   *
   * `invalid_argument`: it has another size. `capacity_exceeded`: the index is full. `no_space`: @p work is smaller
   * than `build_work(effort)`.
   */
  [[nodiscard]] result<std::uint32_t> add(span<const element> v, span<std::uint64_t> work,
                                          std::size_t effort = 100) noexcept {
    const std::uint32_t n = size();
    if (v.size() != where_.numbers) {
      return reloco::unexpected(error::invalid_argument);
    }
    if (n == where_.capacity) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    if (effort == 0 || work.size() < build_work(effort)) {
      return reloco::unexpected(error::no_space);
    }
    vectors_.subspan(std::size_t{n} * where_.numbers, where_.numbers).copy_from(v);
    const std::uint32_t levels = take_levels(n);
    const std::size_t record = where_.record(n);
    words_[record + layout::p_info] = levels << 8U;
    words_[record + layout::p_block] = words_[layout::f_blocks];
    words_[record + layout::p_length] = Metric::length(v);
    for (std::uint32_t level = 1; level <= levels; ++level) {
      words_[where_.block(words_[layout::f_blocks] + level - 1U)] = 0;
    }
    words_[layout::f_blocks] += levels;
    if (n != 0) {
      const std::size_t marks = where_.capacity / 64U + 1U;
      const span<std::uint64_t> rest = work.subspan(marks);
      link(n, levels, work.first(marks), rest.first(effort), rest.subspan(effort));
    }
    words_[layout::f_count] = n + 1U;
    if (n == 0 || levels > view().levels_of(words_[layout::f_entry])) {
      words_[layout::f_entry] = n;
    }
    return n;
  }
  /** @brief From now on it is not found. Its room is not used again, as others are found by way of it: if many were
   * removed, make a new index. */
  void remove(std::uint32_t number) noexcept {
    RELOCO_ASSERT(number < size(), "nearest: no such vector");
    words_[where_.record(number) + layout::p_info] |= layout::removed;
  }

private:
  nearest_index(span<element> vectors RELOCO_LIFETIMEBOUND, span<std::uint32_t> words RELOCO_LIFETIMEBOUND,
                layout where) noexcept
      : vectors_(vectors), words_(words), where_(where) {}

  /** @brief On how many higher levels the vector @p n is. By a hash of its number, so that an index is always made the
   * same; and fewer if there is no room. */
  [[nodiscard]] std::uint32_t take_levels(std::uint32_t n) const noexcept {
    std::uint64_t h = (std::uint64_t{n} + 1U) * 0x9E37'79B9'7F4A'7C15U; // splitmix64
    h = (h ^ (h >> 30U)) * 0xBF58'476D'1CE4'E5B9U;
    h = (h ^ (h >> 27U)) * 0x94D0'49BB'1331'11EBU;
    h ^= h >> 31U;
    const std::uint32_t room = std::min(where_.blocks() - words_[layout::f_blocks], layout::most_levels);
    std::uint32_t levels = 0;
    for (; levels < room && h % where_.links == 0; h /= where_.links) {
      ++levels;
    }
    return levels;
  }

  /** @brief Finds the neighbors of the new vector on each of its levels, and links both ways. */
  void link(std::uint32_t n, std::uint32_t levels, span<std::uint64_t> marks, span<std::uint64_t> candidates,
            span<std::uint64_t> few) noexcept {
    const std::uint32_t top = view().levels_of(words_[layout::f_entry]);
    const std::uint32_t length = words_[where_.record(n) + layout::p_length];
    const span<const element> v = view().numbers_of(n);
    pool found(candidates);
    found.insert(view().descend(v, length, levels));
    for (std::uint32_t level = std::min(top, levels) + 1U; level-- != 0;) {
      view().explore(v, length, level, found, marks);
      choose(n, level, found.all());
      const std::size_t count = view().neighbors(n, level).size();
      for (std::size_t i = 0; i < count; ++i) {
        link_back(view().neighbors(n, level)[i], n, level, few);
      }
      found.reopen();
    }
  }
  [[nodiscard]] std::uint32_t most_links(std::uint32_t level) const noexcept {
    return level == 0 ? 2U * where_.links : where_.links;
  }
  /** @brief Links @p from to @p to. If it has as many links as it can, the least useful one goes. */
  void link_back(std::uint32_t from, std::uint32_t to, std::uint32_t level, span<std::uint64_t> few) noexcept {
    const std::size_t count = view().neighbors(from, level).size();
    if (count < most_links(level)) {
      put_link(from, level, count, to);
      return;
    }
    pool all(few);
    all.insert(pool::key(view().distance(from, to), to));
    for (std::size_t i = 0; i < count; ++i) {
      const std::uint32_t other = view().neighbors(from, level)[i];
      all.insert(pool::key(view().distance(from, other), other));
    }
    choose(from, level, all.all());
  }
  /** @brief Appends a link. */
  void put_link(std::uint32_t from, std::uint32_t level, std::size_t count, std::uint32_t to) noexcept {
    const std::size_t at =
        level == 0 ? where_.record(from) + layout::p_links : view().block_of(from, level) + std::size_t{1};
    words_[at + count] = to;
    ++words_[level == 0 ? where_.record(from) + layout::p_info : at - 1U]; // the count is in the lowest bits
  }
  void clear_links(std::uint32_t from, std::uint32_t level) noexcept {
    std::uint32_t &info = words_[level == 0 ? where_.record(from) + layout::p_info : view().block_of(from, level)];
    info = level == 0 ? info & ~std::uint32_t{0xFF} : 0U;
  }
  /**
   * @brief The links of @p from, out of candidates with the nearest first. One that is nearer to another that was
   * chosen than to @p from is left out at first, as there is a way to it: so links go in all directions, and lead out
   * of a group of vectors that are alike. What room is left is for the nearest of those.
   */
  void choose(std::uint32_t from, std::uint32_t level, span<const std::uint64_t> candidates) noexcept {
    clear_links(from, level);
    add_links(from, level, candidates, false);
    add_links(from, level, candidates, true);
  }
  void add_links(std::uint32_t from, std::uint32_t level, span<const std::uint64_t> candidates, bool any) noexcept {
    std::size_t count = view().neighbors(from, level).size();
    for (const std::uint64_t key : candidates) {
      if (count == most_links(level)) {
        return;
      }
      const std::uint32_t n = pool::number_of(key);
      if (any ? is_linked(from, n, level) : has_way(from, n, pool::distance_of(key), level)) {
        continue;
      }
      put_link(from, level, count++, n);
    }
  }
  [[nodiscard]] bool is_linked(std::uint32_t from, std::uint32_t to, std::uint32_t level) const noexcept {
    const span<const std::uint32_t> links = view().neighbors(from, level);
    for (const std::uint32_t n : links) {
      if (n == to) {
        return true;
      }
    }
    return false;
  }
  /** @brief Whether a link of @p from is nearer to @p to than it is itself. A copy of @p from is not: it has the same
   * way to go. Else many equal vectors would only know each other, and nobody would get out. */
  [[nodiscard]] bool has_way(std::uint32_t from, std::uint32_t to, std::uint32_t distance,
                             std::uint32_t level) const noexcept {
    const span<const std::uint32_t> links = view().neighbors(from, level);
    for (const std::uint32_t n : links) {
      const std::uint32_t d = view().distance(n, to);
      if (d < distance || (d == distance && (distance == 0 || view().distance(from, n) != 0))) {
        return true;
      }
    }
    return false;
  }

  span<element> vectors_;
  span<std::uint32_t> words_;
  layout where_;
};

} // namespace reloco
