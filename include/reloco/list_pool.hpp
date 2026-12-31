// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file list_pool.hpp
 * @brief Very many short lists of numbers in one piece of memory. A `pooled_list` is 32 bits, and one that is empty
 * takes nothing else: for the operands of instructions, the children of nodes, the members of groups.
 *
 * @code
 * reloco::list_pool<value_id> pool(alloc);
 * reloco::pooled_list<value_id> args;                 // a part of your struct
 * auto ok = pool.try_push_back(args, a);
 * ok = pool.try_append(args, more);
 * for (const value_id v : pool.view(args)) ...
 * pool.release(args);                                 // its memory is for other lists now
 * @endcode
 *
 * The elements are `std::uint32_t` or a `typed_index` of that size. A list belongs to its pool: copying the
 * `pooled_list` gives another name of the same list, and once one of them has changed the others must not be used (as
 * with indices, this reads wrong numbers, but nothing outside of the pool). `clear` ends all lists at once.
 */

#include "array.hpp"
#include "bit_ops.hpp"
#include "default_allocator.hpp"
#include "detail/assert.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "span.hpp"
#include "typed_index.hpp"
#include "vector.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace reloco {

template <typename T> class list_pool;

/** @brief The name of a list in a `list_pool`; empty at first. */
template <typename T> class pooled_list {
public:
  constexpr pooled_list() noexcept = default;
  [[nodiscard]] constexpr bool empty() const noexcept { return at_ == 0; }

private:
  friend class list_pool<T>;
  constexpr explicit pooled_list(std::uint32_t at) noexcept : at_(at) {}
  std::uint32_t at_{0}; // of the first element, whose predecessor is the size; 0: empty
};

/** @brief The memory of many `pooled_list`s; see the file comment. Move-only. */
template <typename T> class RELOCO_OWNER list_pool {
  static_assert(std::is_same_v<T, std::uint32_t> ||
                    (detail::is_typed_index<T>::value && sizeof(T) == sizeof(std::uint32_t)),
                "list_pool: T must be std::uint32_t or a typed_index of 32 bits");

public:
  using list = pooled_list<T>;

  explicit list_pool(allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept : words_(alloc) {}

  [[nodiscard]] std::size_t size(list l) const noexcept { return l.empty() ? 0 : number(words_[before(l)]); }
  /** @brief The elements, until the pool changes. */
  [[nodiscard]] span<const T> view(list l) const & noexcept RELOCO_LIFETIMEBOUND {
    return l.empty() ? span<const T>() : span<const T>(words_).subspan(l.at_, size(l));
  }
  span<const T> view(list l) const && = delete;
  /** @brief The same, to be changed. */
  [[nodiscard]] span<T> edit(list l) & noexcept RELOCO_LIFETIMEBOUND {
    return l.empty() ? span<T>() : span<T>(words_).subspan(l.at_, size(l));
  }

  /** @brief Adds an element. After an error the list is as before, as with all others here. */
  [[nodiscard]] result<void> try_push_back(list &l, T value) noexcept {
    const std::size_t n = size(l);
    RELOCO_RETURN_IF_ERROR(try_resize(l, n, n + 1));
    words_[l.at_ + n] = value;
    return {};
  }
  /** @brief Adds elements, which must not be in this pool. */
  [[nodiscard]] result<void> try_append(list &l, span<const T> values) noexcept {
    if (values.empty()) {
      return {};
    }
    const std::size_t n = size(l);
    if (values.size() > max_size - n) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    RELOCO_RETURN_IF_ERROR(try_resize(l, n, n + values.size()));
    span<T>(words_).subspan(l.at_ + n, values.size()).copy_from(values);
    return {};
  }
  /** @brief Puts an element in front of the one at @p at, or at the end if that is the size. */
  [[nodiscard]] result<void> try_insert(list &l, std::size_t at, T value) noexcept {
    const std::size_t n = size(l);
    RELOCO_ASSERT(at <= n, "list_pool: no such place");
    RELOCO_RETURN_IF_ERROR(try_resize(l, n, n + 1));
    for (std::size_t i = n; i > at; --i) {
      words_[l.at_ + i] = words_[l.at_ + i - 1];
    }
    words_[l.at_ + at] = value;
    return {};
  }
  /** @brief Takes one out; those behind it move up. */
  void remove(list &l, std::size_t at) noexcept {
    const std::size_t n = size(l);
    RELOCO_ASSERT(at < n, "list_pool: no such element");
    for (std::size_t i = at + 1; i < n; ++i) {
      words_[l.at_ + i - 1] = words_[l.at_ + i];
    }
    truncate(l, n - 1);
  }
  /** @brief The same, but only the last one moves, to its place. */
  void swap_remove(list &l, std::size_t at) noexcept {
    const std::size_t n = size(l);
    RELOCO_ASSERT(at < n, "list_pool: no such element");
    words_[l.at_ + at] = words_[l.at_ + n - 1];
    truncate(l, n - 1);
  }
  /** @brief Keeps the first @p size elements, if there are more. */
  void truncate(list &l, std::size_t size) noexcept {
    const std::size_t n = this->size(l);
    if (size >= n) {
      return;
    }
    if (size == 0) {
      release(l);
      return;
    }
    // A block that is too large is given back in halves, so that the size says how large it is.
    const std::size_t block = l.at_ - 1U;
    for (unsigned c = class_of(n); c > class_of(size); --c) {
      give_back(block + room_of(c - 1), c - 1);
    }
    words_[block] = element(size);
  }
  /** @brief Another list with the same elements. */
  [[nodiscard]] result<list> try_copy(list l) noexcept {
    list copy;
    const std::size_t n = size(l);
    if (n != 0) {
      RELOCO_RETURN_IF_ERROR(try_resize(copy, 0, n));
      for (std::size_t i = 0; i < n; ++i) {
        words_[copy.at_ + i] = words_[l.at_ + i];
      }
    }
    return copy;
  }
  /** @brief Makes the list empty, and its memory free for others. */
  void release(list &l) noexcept {
    if (!l.empty()) {
      give_back(before(l), class_of(size(l)));
      l = list();
    }
  }
  /** @brief Ends all lists: none of them may be used after that. The memory stays. */
  void clear() noexcept {
    words_.clear();
    free_ = {};
  }

private:
  // Blocks have 4, 8, 16... words, the size of the list in the first one. A free block has the next one of its size in
  // its second word, plus 1.
  static constexpr unsigned classes = 29;
  static constexpr std::size_t max_size = 0x3FFFFFFF;

  [[nodiscard]] static constexpr std::size_t room_of(unsigned c) noexcept { return std::size_t{4} << c; }
  [[nodiscard]] static constexpr unsigned class_of(std::size_t size) noexcept {
    return size < 4 ? 0U : 30U - static_cast<unsigned>(leading_zeros(static_cast<std::uint32_t>(size)));
  }
  [[nodiscard]] static std::uint32_t number(T v) noexcept {
    if constexpr (std::is_same_v<T, std::uint32_t>) {
      return v;
    } else {
      return v.raw();
    }
  }
  [[nodiscard]] static T element(std::size_t v) noexcept { return T(static_cast<std::uint32_t>(v)); }
  [[nodiscard]] static std::size_t before(list l) noexcept { return l.at_ - 1U; }

  void give_back(std::size_t block, unsigned c) noexcept {
    words_[block] = element(0);
    words_[block + 1] = element(free_[c]);
    free_[c] = static_cast<std::uint32_t>(block + 1);
  }
  [[nodiscard]] result<std::size_t> try_take(unsigned c) noexcept {
    if (free_[c] != 0) {
      const std::size_t block = free_[c] - 1U;
      free_[c] = number(words_[block + 1]);
      return block;
    }
    const std::size_t block = words_.size();
    const auto end = checked_add(block, room_of(c));
    if (!end || *end > max_size) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    RELOCO_RETURN_IF_ERROR(words_.try_resize(*end));
    return block;
  }
  // From n elements to more of them; those that are new are anything.
  [[nodiscard]] result<void> try_resize(list &l, std::size_t n, std::size_t size) noexcept {
    if (size > max_size) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    if (l.empty() || class_of(n) != class_of(size)) {
      RELOCO_ASSIGN_OR_RETURN(const std::size_t block, try_take(class_of(size)));
      for (std::size_t i = 0; i < n; ++i) {
        words_[block + 1 + i] = words_[l.at_ + i];
      }
      release(l);
      l = list(static_cast<std::uint32_t>(block + 1));
    }
    words_[before(l)] = element(size);
    return {};
  }

  vector<T> words_;
  array<std::uint32_t, classes> free_{};
};

} // namespace reloco
