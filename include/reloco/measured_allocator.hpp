// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file measured_allocator.hpp
 * @brief Counts what one part of a program takes from an allocator, and can limit it.
 *
 * @code
 * reloco::measured_allocator network("network", reloco::default_allocator());
 * reloco::measured_allocator parser("json", network.ref(), 1 << 20); // a part of it, with at most 1 MiB
 *
 * auto doc = reloco::json::parse(text, parser.ref());
 * const auto now = parser.stats();   // now.live, now.peak, now.blocks, now.allocations, now.failures
 * RELOCO_ASSERT(network.stats().blocks == 0, "something was not freed");
 * @endcode
 *
 * Bytes are counted as they were asked for. Whatever more the allocator below gives is not handed on, as a block may be
 * given back with any size between the two, and the sum would drift. Overhead of the allocator below is not in it.
 *
 * Threads may share it if they may share the allocator below. All counters are relaxed atomics: `stats()` while others
 * allocate is no exact moment, but each number was right at some time.
 */

#include "allocator.hpp"
#include "lifetime.hpp"
#include "send_sync.hpp"
#include "string_view.hpp"
#include "sync_atomic.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace reloco {

/** @brief What a `measured_allocator` has counted. */
struct memory_stats {
  std::size_t live{0};          ///< Bytes that are in use.
  std::size_t peak{0};          ///< The most that were at one time, since the last `reset_peak`.
  std::size_t blocks{0};        ///< Blocks that are in use.
  std::uint64_t allocations{0}; ///< Blocks that were given in all; one that grew or shrank counts once. On a CPU
                                ///< with 32 bits this and `failures` begin at 0 again after 2^32.
  std::uint64_t failures{0};    ///< Requests that failed, for the limit or below.
};

/** @brief The state of a `measured_allocator`. */
class RELOCO_OWNER measured_allocator_context {
public:
  constexpr measured_allocator_context(string_view name RELOCO_LIFETIMEBOUND, allocator_ref below RELOCO_LIFETIMEBOUND,
                                       std::size_t limit) noexcept
      : name_(name), below_(below), limit_(limit) {}
  measured_allocator_context(const measured_allocator_context &) = delete;
  measured_allocator_context &operator=(const measured_allocator_context &) = delete;

  [[nodiscard]] constexpr string_view name() const noexcept RELOCO_LIFETIMEBOUND { return name_; }
  [[nodiscard]] constexpr std::size_t limit() const noexcept { return limit_; }
  [[nodiscard]] memory_stats stats() const noexcept {
    memory_stats s;
    s.live = live_.load(std::memory_order_relaxed);
    s.peak = peak_.load(std::memory_order_relaxed);
    s.blocks = blocks_.load(std::memory_order_relaxed);
    s.allocations = allocations_.load(std::memory_order_relaxed);
    s.failures = failures_.load(std::memory_order_relaxed);
    return s;
  }
  void reset_peak() const noexcept { peak_.store(live_.load(std::memory_order_relaxed), std::memory_order_relaxed); }

  RELOCO_UNSAFE("callers free the block exactly once, through this allocator")
  [[nodiscard]] result<mem_block> try_allocate_block(std::size_t bytes, std::size_t alignment) const noexcept {
    if (!take(bytes)) {
      return refused(error::allocation_failed);
    }
    RELOCO_UNSAFE("this function's contract is that of the allocator below") {
      auto made = below_.allocate(bytes, alignment);
      if (!made) {
        give_back(bytes);
        return refused(made.error());
      }
      blocks_.fetch_add(1, std::memory_order_relaxed);
      allocations_.fetch_add(1, std::memory_order_relaxed);
      return mem_block{made->ptr, bytes};
    }
  }
  RELOCO_UNSAFE("callers pass a block this allocator returned, with its size, and do not use it afterwards")
  void deallocate_block(void *ptr, std::size_t bytes) const noexcept {
    RELOCO_UNSAFE("this function's contract is that of the allocator below") { below_.deallocate(ptr, bytes); }
    if (ptr != nullptr) {
      give_back(bytes);
      blocks_.fetch_sub(1, std::memory_order_relaxed);
    }
  }
  [[nodiscard]] RELOCO_UNSAFE("callers pass a live block this allocator returned, with its current size")
      result<std::size_t> try_expand_in_place(void *ptr, std::size_t old_size, std::size_t new_size) const noexcept {
    // No failure is counted: whoever asks takes another block then.
    if (!below_.can_expand_in_place()) {
      return reloco::unexpected(error::unsupported_operation);
    }
    const std::size_t more = new_size > old_size ? new_size - old_size : 0;
    if (!take(more)) {
      return reloco::unexpected(error::allocation_failed);
    }
    RELOCO_UNSAFE("this function's contract is that of the allocator below") {
      const auto grown = below_.expand_in_place(ptr, old_size, new_size);
      if (!grown) {
        give_back(more);
        return reloco::unexpected(grown.error());
      }
    }
    return old_size + more;
  }
  [[nodiscard]] RELOCO_UNSAFE(
      "callers pass null or a live block this allocator returned, with its size, and use only "
      "the result afterwards") result<mem_block> try_reallocate_block(void *ptr, std::size_t old_size,
                                                                      std::size_t new_size,
                                                                      std::size_t alignment) const noexcept {
    RELOCO_UNSAFE("this function's contract is that of the allocator below; without its help, the bytes that both "
                  "blocks have are copied") {
      if (ptr == nullptr) {
        return try_allocate_block(new_size, alignment);
      }
      if (!below_.can_reallocate()) {
        auto made = try_allocate_block(new_size, alignment);
        if (made) {
          std::memcpy(made->ptr, ptr, old_size < new_size ? old_size : new_size);
          deallocate_block(ptr, old_size);
        }
        return made;
      }
      const std::size_t more = new_size > old_size ? new_size - old_size : 0;
      if (!take(more)) {
        return refused(error::allocation_failed);
      }
      auto made = below_.reallocate(ptr, old_size, new_size, alignment);
      if (!made) {
        give_back(more);
        return refused(made.error());
      }
      give_back(old_size > new_size ? old_size - new_size : 0);
      return mem_block{made->ptr, new_size};
    }
  }
  RELOCO_UNSAFE("callers pass a live block this allocator returned, or a part of one")
  void advise_block(void *ptr, std::size_t bytes, usage_hint hint) const noexcept {
    if (below_.can_advise()) {
      RELOCO_UNSAFE("this function's contract is that of the allocator below") { below_.advise(ptr, bytes, hint); }
    }
  }

private:
  [[nodiscard]] bool take(std::size_t bytes) const noexcept {
    std::size_t live = live_.load(std::memory_order_relaxed);
    std::size_t now = 0;
    do {
      if (live > limit_ || bytes > limit_ - live) {
        return false;
      }
      now = live + bytes;
    } while (!live_.compare_exchange_weak(live, now, std::memory_order_relaxed, std::memory_order_relaxed));
    std::size_t most = peak_.load(std::memory_order_relaxed);
    while (most < now &&
           !peak_.compare_exchange_weak(most, now, std::memory_order_relaxed, std::memory_order_relaxed)) {
    }
    return true;
  }
  void give_back(std::size_t bytes) const noexcept { live_.fetch_sub(bytes, std::memory_order_relaxed); }
  [[nodiscard]] unexpected<error> refused(error why) const noexcept {
    failures_.fetch_add(1, std::memory_order_relaxed);
    return reloco::unexpected(why);
  }

  string_view name_;
  allocator_ref below_;
  std::size_t limit_;
  mutable sync_atomic<std::size_t> live_{0};
  mutable sync_atomic<std::size_t> peak_{0};
  mutable sync_atomic<std::size_t> blocks_{0};
  // As wide as an address: many CPUs with 32 bits have no larger atomics.
  mutable sync_atomic<std::size_t> allocations_{0};
  mutable sync_atomic<std::size_t> failures_{0};
};

/** @brief Names the backend of `measured_allocator`. */
struct measured_allocator_tag {};

template <> struct allocator_traits<measured_allocator_tag> {
  using context_type = measured_allocator_context;

  RELOCO_UNSAFE("callers free the block exactly once, through this allocator")
  [[nodiscard]] static result<mem_block> allocate(value_ref<const context_type> ctx, std::size_t bytes,
                                                  std::size_t alignment) noexcept {
    RELOCO_UNSAFE("the contract of allocator_ref, handed on") { return ctx->try_allocate_block(bytes, alignment); }
  }
  RELOCO_UNSAFE("callers pass a block this allocator returned, with its size, and do not use it afterwards")
  static void deallocate(value_ref<const context_type> ctx, void *ptr, std::size_t bytes) noexcept {
    RELOCO_UNSAFE("the contract of allocator_ref, handed on") { ctx->deallocate_block(ptr, bytes); }
  }
  [[nodiscard]] RELOCO_UNSAFE("callers pass a live block this allocator returned, with its current size") static result<
      std::size_t> expand_in_place(value_ref<const context_type> ctx, void *ptr, std::size_t old_size,
                                   std::size_t new_size) noexcept {
    RELOCO_UNSAFE("the contract of allocator_ref, handed on") {
      return ctx->try_expand_in_place(ptr, old_size, new_size);
    }
  }
  [[nodiscard]] RELOCO_UNSAFE(
      "callers pass null or a live block this allocator returned, with its size, and use only "
      "the result afterwards") static result<mem_block> reallocate(value_ref<const context_type> ctx, void *ptr,
                                                                   std::size_t old_size, std::size_t new_size,
                                                                   std::size_t alignment) noexcept {
    RELOCO_UNSAFE("the contract of allocator_ref, handed on") {
      return ctx->try_reallocate_block(ptr, old_size, new_size, alignment);
    }
  }
  RELOCO_UNSAFE("callers pass a live block this allocator returned, or a part of one")
  static void advise(value_ref<const context_type> ctx, void *ptr, std::size_t bytes, usage_hint hint) noexcept {
    RELOCO_UNSAFE("the contract of allocator_ref, handed on") { ctx->advise_block(ptr, bytes, hint); }
  }
};

/** @brief An allocator that counts what is taken from the one below it, and refuses more than a limit. */
class RELOCO_OWNER measured_allocator {
public:
  /** @brief @p name is only kept for whoever prints the numbers. Both must outlive this. */
  constexpr measured_allocator(string_view name RELOCO_LIFETIMEBOUND, allocator_ref below RELOCO_LIFETIMEBOUND,
                               std::size_t limit = ~std::size_t{0}) noexcept
      : context_(name, below, limit) {}
  measured_allocator(const measured_allocator &) = delete;
  measured_allocator &operator=(const measured_allocator &) = delete;

  [[nodiscard]] constexpr allocator_ref ref() const & noexcept RELOCO_LIFETIMEBOUND {
    return allocator_ref(measured_allocator_tag{}, context_);
  }
  allocator_ref ref() const && = delete;
  [[nodiscard]] constexpr string_view name() const noexcept RELOCO_LIFETIMEBOUND { return context_.name(); }
  /** @brief The most bytes that can be in use. */
  [[nodiscard]] constexpr std::size_t limit() const noexcept { return context_.limit(); }
  [[nodiscard]] memory_stats stats() const noexcept { return context_.stats(); }
  /** @brief The peak begins again with what is in use now. */
  void reset_peak() const noexcept { context_.reset_peak(); }

private:
  measured_allocator_context context_;
};

} // namespace reloco
