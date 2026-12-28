// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file id_allocator.hpp
 * @brief Small unique integers, such as handles, process ids and interrupt numbers, from a bitmap (Linux's IDA).
 *
 * @code
 * reloco::inline_id_allocator<1024> ids;            // 0 .. 1023, in 128 bytes of its own
 * auto id = ids.try_allocate();                     // result<std::size_t>: the lowest free one
 * ids.release(*id);
 *
 * auto lease = ids.try_lease();                     // gives the id back when it goes out of scope
 * use(lease->id());
 *
 * // As many as known at run time, in memory the caller provides:
 * static reloco::array<reloco::id_word, reloco::id_words_for(4096)> words;
 * reloco::id_allocator irqs(words.as_span(), count);
 * @endcode
 *
 * - `try_allocate` gives the lowest free id, which keeps tables indexed by id dense. `try_allocate_next` goes on after
 *   the last one it gave and wraps around, so an id is not soon used again: stale users are easier to notice.
 * - `reserve` takes one particular id.
 *
 * Every operation is `const`, lock-free and allocates nothing: threads and interrupt handlers may share the allocator.
 * Releasing an id happens before it is allocated again, so its next owner sees what the last one wrote. An allocation
 * that runs beside others may miss an id released meanwhile, but fails only after it has found every word full.
 */

#include "array.hpp"
#include "bit_ops.hpp"
#include "detail/assert.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "sync_atomic.hpp"

#include <atomic>
#include <cstddef>
#include <limits>
#include <type_traits>
#include <utility>

namespace reloco {

/** @brief One word of the bitmap: a set bit is an id in use, or one beyond the last. */
using id_word = sync_atomic<std::size_t>;

inline constexpr std::size_t id_word_bits = static_cast<std::size_t>(std::numeric_limits<std::size_t>::digits);

/** @brief How many words an allocator of @p count ids needs. */
[[nodiscard]] constexpr std::size_t id_words_for(std::size_t count) noexcept {
  return count / id_word_bits + (count % id_word_bits != 0 ? 1U : 0U);
}

template <typename Allocator> class id_lease;

namespace detail {

/** @brief The operations, on the words of @p Derived. */
template <typename Derived> class id_allocator_base {
public:
  id_allocator_base(const id_allocator_base &) = delete;
  id_allocator_base &operator=(const id_allocator_base &) = delete;

  /** @brief The lowest free id, or with others allocating and releasing at the same time, a low one;
   * `capacity_exceeded` if all are in use. */
  [[nodiscard]] result<std::size_t> try_allocate() const noexcept {
    const std::size_t from = first_free_.load(std::memory_order_relaxed);
    const optional<std::size_t> id = take_from(from * id_word_bits);
    if (!id) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    // Only a hint: if a release beside this moved it, that stays; one that was missed is found by wrapping around.
    if (std::size_t seen = from; *id / id_word_bits != from) {
      (void)first_free_.compare_exchange_strong(seen, *id / id_word_bits, std::memory_order_relaxed);
    }
    return *id;
  }

  /** @brief The first free id after the one this gave last, wrapping around; `capacity_exceeded` if all are in use. */
  [[nodiscard]] result<std::size_t> try_allocate_next() const noexcept {
    const optional<std::size_t> id = take_from(next_.load(std::memory_order_relaxed));
    if (!id) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    next_.store(*id + 1U == capacity() ? 0U : *id + 1U, std::memory_order_relaxed);
    return *id;
  }

  /** @brief Takes @p id; `already_exists` if it is in use, `out_of_bounds` if there is no such id. */
  [[nodiscard]] result<void> reserve(std::size_t id) const noexcept {
    if (id >= capacity()) {
      return reloco::unexpected(error::out_of_bounds);
    }
    const std::size_t bit = bit_of(id);
    if ((words()[id / id_word_bits].fetch_or(bit, std::memory_order_acquire) & bit) != 0) {
      return reloco::unexpected(error::already_exists);
    }
    return {};
  }

  /** @brief Gives @p id back. It must be in use: releasing twice could take it from its next owner. */
  void release(std::size_t id) const noexcept {
    RELOCO_ASSERT(id < capacity(), "id_allocator: released an id that is out of range");
    const std::size_t word = id / id_word_bits;
    const std::size_t bit = bit_of(id);
    const std::size_t before = words()[word].fetch_and(~bit, std::memory_order_release);
    RELOCO_ASSERT((before & bit) != 0, "id_allocator: released an id that is not in use");
    std::size_t hint = first_free_.load(std::memory_order_relaxed);
    while (word < hint && !first_free_.compare_exchange_weak(hint, word, std::memory_order_relaxed)) {
    }
  }

  /** @brief `try_allocate`, giving the id back when the lease ends. */
  [[nodiscard]] result<id_lease<Derived>> try_lease() const & noexcept RELOCO_LIFETIMEBOUND {
    const result<std::size_t> id = try_allocate();
    if (!id) {
      return reloco::unexpected(id.error());
    }
    return id_lease<Derived>(self(), *id);
  }
  result<id_lease<Derived>> try_lease() const && = delete;

  /** @brief Whether @p id is in use. Beside other threads, that may be over by the time this returns. */
  [[nodiscard]] bool contains(std::size_t id) const noexcept {
    return id < capacity() && (words()[id / id_word_bits].load(std::memory_order_relaxed) & bit_of(id)) != 0;
  }

  /** @brief How many ids are in use. Looks at every word. */
  [[nodiscard]] std::size_t size() const noexcept {
    std::size_t used = 0;
    for (const id_word &w : words()) {
      used += count_ones(w.load(std::memory_order_relaxed));
    }
    return used - (words().size() * id_word_bits - capacity());
  }

  /** @brief The ids are 0 to one less than this. */
  [[nodiscard]] std::size_t capacity() const noexcept { return self().capacity_of(); }

protected:
  id_allocator_base() noexcept = default;
  ~id_allocator_base() = default;

  /** @brief Frees every id, and takes those beyond the last. */
  static void clear(span<id_word> words, std::size_t count) noexcept {
    for (id_word &w : words) {
      w.store(0, std::memory_order_relaxed);
    }
    if (const std::size_t used = count % id_word_bits; used != 0) {
      words[words.size() - 1U].store(~std::size_t{0} << used, std::memory_order_relaxed);
    }
  }

private:
  [[nodiscard]] const Derived &self() const noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("Derived is the class that derives from this") { return static_cast<const Derived &>(*this); }
  }
  [[nodiscard]] span<id_word> words() const noexcept RELOCO_LIFETIMEBOUND { return self().words_of(); }
  [[nodiscard]] static constexpr std::size_t bit_of(std::size_t id) noexcept {
    return std::size_t{1} << (id % id_word_bits);
  }

  /** @brief The first free id at or after @p from, or else before it. */
  [[nodiscard]] optional<std::size_t> take_from(std::size_t from) const noexcept {
    const span<id_word> all = words();
    const std::size_t first = from / id_word_bits;
    // The word that from is in comes twice: first only the bits from there on, and at the end all of it.
    std::size_t below = (std::size_t{1} << (from % id_word_bits)) - 1U;
    for (std::size_t i = 0; i <= all.size(); ++i) {
      const std::size_t at = first + i < all.size() ? first + i : first + i - all.size();
      std::size_t seen = all[at].load(std::memory_order_relaxed);
      while ((seen | below) != ~std::size_t{0}) {
        const unsigned bit = trailing_zeros(~(seen | below));
        if (all[at].compare_exchange_weak(seen, seen | std::size_t{1} << bit, std::memory_order_acquire,
                                          std::memory_order_relaxed)) {
          return at * id_word_bits + bit;
        }
      }
      below = 0;
    }
    return nullopt;
  }

  mutable sync_atomic<std::size_t> first_free_{0}; // probably, no word before this one has a free id
  mutable sync_atomic<std::size_t> next_{0};
};

} // namespace detail

/** @brief Ids from a bitmap in memory that the caller provides; see the file comment. */
class RELOCO_POINTER id_allocator : public detail::id_allocator_base<id_allocator> {
public:
  /** @brief All of 0 to @p count - 1 are free. @p words has at least `id_words_for(count)` words, and one at least. */
  id_allocator(span<id_word> words RELOCO_LIFETIMEBOUND, std::size_t count) noexcept
      : words_(words.first(checked_words(words.size(), count))), count_(count) {
    clear(words_, count_);
  }

private:
  friend class detail::id_allocator_base<id_allocator>;

  [[nodiscard]] static std::size_t checked_words(std::size_t given, std::size_t count) noexcept {
    RELOCO_ASSERT(count != 0 && id_words_for(count) <= given, "id_allocator: too few words for this many ids");
    return id_words_for(count);
  }
  [[nodiscard]] span<id_word> words_of() const noexcept { return words_; }
  [[nodiscard]] std::size_t capacity_of() const noexcept { return count_; }

  span<id_word> words_;
  std::size_t count_;
};

/** @brief The ids 0 to @p Count - 1, with the bitmap inside; see the file comment. */
template <std::size_t Count> class inline_id_allocator : public detail::id_allocator_base<inline_id_allocator<Count>> {
  static_assert(Count != 0, "inline_id_allocator: Count must not be 0");

public:
  inline_id_allocator() noexcept { this->clear(words_.as_span(), Count); }

private:
  friend class detail::id_allocator_base<inline_id_allocator>;

  [[nodiscard]] span<id_word> words_of() const noexcept RELOCO_LIFETIMEBOUND { return words_.as_span(); }
  [[nodiscard]] static constexpr std::size_t capacity_of() noexcept { return Count; }

  RELOCO_UNSAFE("the words are atomic") mutable array<id_word, id_words_for(Count)> words_ {};
};

/** @brief An id that goes back to its allocator, which this borrows, at the end. */
template <typename Allocator> class RELOCO_POINTER id_lease {
public:
  id_lease(id_lease &&other) noexcept : from_(other.from_), id_(std::exchange(other.id_, nullopt)) {}
  id_lease(const id_lease &) = delete;
  id_lease &operator=(const id_lease &) = delete;
  id_lease &operator=(id_lease &&) = delete;
  ~id_lease() {
    if (id_.has_value()) {
      from_.release(*id_);
    }
  }

  /** @brief The id. The lease must not have been moved from. */
  [[nodiscard]] std::size_t id() const noexcept {
    RELOCO_ASSERT(id_.has_value(), "id_lease: used after it was moved from");
    return *id_;
  }
  /** @brief Ends the lease but keeps the id in use; the caller now has to release it. */
  [[nodiscard]] std::size_t keep() && noexcept {
    const std::size_t kept = id();
    id_ = nullopt;
    return kept;
  }

private:
  friend class detail::id_allocator_base<Allocator>;
  id_lease(const Allocator &from RELOCO_LIFETIMEBOUND, std::size_t id) noexcept : from_(from), id_(id) {}

  const Allocator &from_;
  optional<std::size_t> id_;
};

} // namespace reloco
