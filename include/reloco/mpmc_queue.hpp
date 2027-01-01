// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file mpmc_queue.hpp
 * @brief Bounded, lock-free, multi-producer/multi-consumer FIFO queue (Dmitry Vyukov's design): any number of
 * threads may call `try_push` and `try_pop` concurrently, without locks and without allocating.
 *
 * Each cell carries a sequence number saying whose turn it is: a producer claims the next position with a
 * compare-and-swap on the enqueue counter, constructs the element in place, then publishes it by advancing the
 * cell's sequence; a consumer does the mirror image. Producers and consumers touch separate cache lines except for
 * the cell they hand over.
 *
 * Neither side ever waits for another thread. If the cell a producer needs still holds an element that a consumer
 * has claimed but not finished taking, `try_push` reports the queue full; if the cell a consumer needs has been
 * claimed but not yet published by a producer, `try_pop` reports it empty, even if another producer has finished a
 * later push since. So the queue is linearizable but for these two errors. An interrupt handler that pushes or pops on
 * a CPU whose interrupted thread was midway through an operation on this queue gets an error instead of spinning
 * forever, and a thread preempted mid-operation only delays the elements behind its cell. Retry later, or treat the
 * error as backpressure.
 *
 * Elements may be any type with a non-throwing move constructor and destructor (not only trivially copyable ones,
 * unlike `spsc_ring_buffer`). Capacity is a power of two, at least 2.
 *
 * - `inline_mpmc_queue<T, Capacity>`: embedded storage. Its constructor is `constexpr` and all-zero cells are a
 *   valid empty queue, so a namespace-scope queue is constant-initialized: usable before any constructor runs.
 * - `outline_mpmc_queue<T>`: over caller-provided `mpmc_queue_cell<T>` storage (capacity rounded down).
 * - `heap_mpmc_queue<T>`: allocator-backed, `try_initialize(capacity)` (rounded up).
 *
 * Every queue in this family is non-copyable and non-movable; destroying one destroys the elements still in it
 * (with no other thread using it).
 *
 * @code
 * reloco::inline_mpmc_queue<work_item, 256> work;   // shared by all CPUs
 *
 * // Any thread or interrupt handler:
 * if (!work.try_push(work_item{...}))
 *   count_dropped();                                 // full (or a slot still being drained): backpressure
 *
 * // Any worker:
 * while (auto item = work.try_pop())
 *   run(*item);
 * @endcode
 */

#include "allocator.hpp"
#include "bit_ops.hpp"
#include "cache_line.hpp"
#include "default_allocator.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "fault_injection.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "send_sync.hpp"
#include "span.hpp"
#include "sync_atomic.hpp"
#include <atomic>
#include <cstddef>
#include <new>
#include <type_traits>
#include <utility>

namespace reloco {

/**
 * @brief Fault points of `mpmc_queue` (see `docs/fault-injection.md`), for simulating other threads in a
 * single-threaded test: a hook runs where a thread could be preempted, and may push and pop on the same queue
 * itself. Each receives the position (`std::size_t &`) the operation is about to claim or has claimed; it must not
 * change it.
 */
namespace fault {
/** @brief Before trying to claim position `pos` for a push: other operations here make the claim fail and retry. */
RELOCO_FAULT_TAG(mpmc_push_claim);
/** @brief After claiming `pos` for a push, before the element is constructed and published. */
RELOCO_FAULT_TAG(mpmc_push_publish);
/** @brief Before trying to claim position `pos` for a pop. */
RELOCO_FAULT_TAG(mpmc_pop_claim);
/** @brief After claiming `pos` for a pop, before the element is moved out and its cell released. */
RELOCO_FAULT_TAG(mpmc_pop_release);
} // namespace fault

/**
 * @brief One queue slot: a sequence number and room for one `T`. Exposed so `outline_mpmc_queue` can be given
 * storage. All-zero bytes are a valid empty cell.
 */

template <typename T> struct mpmc_queue_cell {
  /** @brief The cell's sequence minus its index: 0 initially, so zeroed memory is an empty queue. */
  sync_atomic<std::size_t> sequence{0};
  RELOCO_UNSAFE("raw storage: holds an object only while the cell's sequence says it is full")
  alignas(T) std::byte storage[sizeof(T)]{};
};

/**
 * @brief The queue algorithm over storage owned by a leaf class (`inline_mpmc_queue`, `outline_mpmc_queue`,
 * `heap_mpmc_queue`).
 */

template <typename T> class RELOCO_EXPORT RELOCO_POINTER mpmc_queue {
  // Pushes and pops are const: any number of threads share the queue, as Rust's ArrayQueue (&self).
  static_assert(std::is_nothrow_move_constructible_v<T>, "mpmc_queue elements need a noexcept move constructor");
  static_assert(std::is_nothrow_destructible_v<T>, "mpmc_queue elements need a noexcept destructor");

public:
  using value_type = T;
  using size_type = std::size_t;
  using cell_type = mpmc_queue_cell<T>;

  mpmc_queue(const mpmc_queue &) = delete;
  mpmc_queue &operator=(const mpmc_queue &) = delete;
  mpmc_queue(mpmc_queue &&) = delete;
  mpmc_queue &operator=(mpmc_queue &&) = delete;

  /**
   * @brief Appends @p value. `error::capacity_exceeded` if the queue is full (or the next cell is still being
   * emptied by a consumer); `error::invalid_argument` if a heap queue was never initialized.
   */
  [[nodiscard]] result<void> try_push(T value) const noexcept { return try_emplace(std::move(value)); }

  /** @brief Constructs an element in place at the back; errors as `try_push`. */
  template <typename... Args> [[nodiscard]] result<void> try_emplace(Args &&...args) const noexcept {
    static_assert(std::is_nothrow_constructible_v<T, Args...>, "try_emplace needs a noexcept constructor");
    if (cells_ == nullptr) {
      return reloco::unexpected(error::invalid_argument);
    }
    std::size_t pos = enqueue_pos_.load(std::memory_order_relaxed);
    cell_type *c = nullptr;
    for (;;) {
      RELOCO_UNSAFE("The cells pointer and placement new/destroy on cell storage are the queue's raw-memory core.") {
        c = &cells_[pos & mask_];
      }
      RELOCO_UNSAFE("c points at cells_[pos & mask_], a live cell of this queue") {
        const std::size_t seq = wrapping_add(c->sequence.load(std::memory_order_acquire), pos & mask_);
        const auto diff = static_cast<std::ptrdiff_t>(seq - pos);
        if (diff == 0) {
          RELOCO_FAULT_POINT_ARGS(fault::mpmc_push_claim, pos);
          if (enqueue_pos_.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed, std::memory_order_relaxed)) {
            break;
          }
        } else if (diff < 0) {
          return reloco::unexpected(error::capacity_exceeded);
        } else {
          pos = enqueue_pos_.load(std::memory_order_relaxed);
        }
      }
    }
    RELOCO_FAULT_POINT_ARGS(fault::mpmc_push_publish, pos);
    RELOCO_UNSAFE("The cells pointer and placement new/destroy on cell storage are the queue's raw-memory core.") {
      ::new (static_cast<void *>(c->storage)) T(std::forward<Args>(args)...);
    }
    RELOCO_UNSAFE("c is the cell this push claimed (the CAS on the enqueue position above), so publishing its sequence "
                  "is this call's alone") {
      c->sequence.store(pos + 1 - (pos & mask_), std::memory_order_release);
    }
    return {};
  }

  /**
   * @brief Removes the front element. `error::container_empty` if the queue is empty (or its front element is
   * still being written by a producer); `error::invalid_argument` if a heap queue was never initialized.
   */
  [[nodiscard]] result<T> try_pop() const noexcept {
    if (cells_ == nullptr) {
      return reloco::unexpected(error::invalid_argument);
    }
    std::size_t pos = dequeue_pos_.load(std::memory_order_relaxed);
    cell_type *c = nullptr;
    for (;;) {
      RELOCO_UNSAFE("The cells pointer and placement new/destroy on cell storage are the queue's raw-memory core.") {
        c = &cells_[pos & mask_];
      }
      RELOCO_UNSAFE("c points at cells_[pos & mask_], a live cell of this queue") {
        const std::size_t seq = wrapping_add(c->sequence.load(std::memory_order_acquire), pos & mask_);
        const auto diff = static_cast<std::ptrdiff_t>(seq - wrapping_add(pos, std::size_t{1}));
        if (diff == 0) {
          RELOCO_FAULT_POINT_ARGS(fault::mpmc_pop_claim, pos);
          if (dequeue_pos_.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed, std::memory_order_relaxed)) {
            break;
          }
        } else if (diff < 0) {
          return reloco::unexpected(error::container_empty);
        } else {
          pos = dequeue_pos_.load(std::memory_order_relaxed);
        }
      }
    }
    RELOCO_FAULT_POINT_ARGS(fault::mpmc_pop_release, pos);
    RELOCO_UNSAFE("this pop claimed c (the CAS on the dequeue position above) and its sequence says a pushed T is in "
                  "its storage, moved out once here") {
      T *element = std::launder(reinterpret_cast<T *>(c->storage));
      result<T> out(std::move(*element));
      element->~T();
      c->sequence.store(pos + mask_ + 1 - (pos & mask_), std::memory_order_release);
      return out;
    }
  }

  /** @brief Number of cells (0 for an uninitialized heap queue). */
  [[nodiscard]] size_type capacity() const noexcept { return cells_ == nullptr ? 0 : mask_ + 1; }

  /**
   * @brief Elements pushed and not yet popped, as of some recent moment: exact only while no other thread is
   * using the queue.
   */
  [[nodiscard]] size_type size_approx() const noexcept {
    const std::size_t head = dequeue_pos_.load(std::memory_order_acquire);
    const std::size_t tail = enqueue_pos_.load(std::memory_order_acquire);
    const auto diff = static_cast<std::ptrdiff_t>(tail - head);
    if (diff <= 0) {
      return 0;
    }
    return static_cast<size_type>(diff) > capacity() ? capacity() : static_cast<size_type>(diff);
  }

  [[nodiscard]] bool empty_approx() const noexcept { return size_approx() == 0; }

protected:
  constexpr mpmc_queue(cell_type *cells RELOCO_LIFETIMEBOUND, std::size_t capacity) noexcept
      : cells_(cells), mask_(capacity - 1) {
    if (cells != nullptr) {
      RELOCO_ASSERT(capacity >= 2 && is_power_of_two(capacity), "mpmc_queue capacity must be a power of 2, >= 2");
    }
  }

  ~mpmc_queue() = default;

  /** @brief Destroys the elements still queued; only with no other thread using the queue. */
  void destroy_remaining() noexcept {
    if constexpr (!std::is_trivially_destructible_v<T>) {
      if (cells_ == nullptr) {
        return;
      }
      while (try_pop()) {
      }
    }
  }

  /** @brief Points the queue at @p cells (heap queue initialization; before any other use). */
  void attach(cell_type *cells RELOCO_LIFETIME_CAPTURE_BY_THIS, std::size_t capacity) noexcept {
    cells_ = cells;
    mask_ = capacity - 1;
  }

  [[nodiscard]] cell_type *cells() const noexcept RELOCO_LIFETIMEBOUND { return cells_; }

private:
  alignas(cache_line_size) mutable sync_atomic<std::size_t> enqueue_pos_{0};
  alignas(cache_line_size) mutable sync_atomic<std::size_t> dequeue_pos_{0};
  alignas(cache_line_size) cell_type *cells_{nullptr};
  std::size_t mask_{0};
};

/**
 * @brief An MPMC queue with embedded storage for @p Capacity elements (a power of two, at least 2). Constant-
 * initialized at namespace scope.
 */

template <typename T, std::size_t Capacity> class inline_mpmc_queue : public mpmc_queue<T> {
  static_assert(Capacity >= 2 && (Capacity & (Capacity - 1)) == 0,
                "inline_mpmc_queue capacity must be a power of 2, >= 2");

  // The base only stores this array's address, which is valid before the member is initialized.
  // Mutable: pushes and pops are const (shared, as Rust's ArrayQueue::push takes &self) and write the cells.
  RELOCO_UNSAFE("indexed only by a position masked below Capacity; each cell's sequence hands it to one thread at a "
                "time")
  mutable mpmc_queue_cell<T> storage_[Capacity]{};

public:
  constexpr inline_mpmc_queue() noexcept : mpmc_queue<T>(storage_, Capacity) {}
  ~inline_mpmc_queue() noexcept { this->destroy_remaining(); }

  inline_mpmc_queue(const inline_mpmc_queue &) = delete;
  inline_mpmc_queue &operator=(const inline_mpmc_queue &) = delete;
  inline_mpmc_queue(inline_mpmc_queue &&) = delete;
  inline_mpmc_queue &operator=(inline_mpmc_queue &&) = delete;
};

/**
 * @brief An MPMC queue over caller-provided cells (static memory, a shared region, a pool). The capacity is the
 * span's size rounded down to a power of two; the cells are reset to empty. The storage must outlive the queue.
 */

template <typename T> class outline_mpmc_queue : public mpmc_queue<T> {
public:
  /** @brief Fewer than 2 cells give an unusable queue (capacity 0; every operation fails). */
  explicit outline_mpmc_queue(span<mpmc_queue_cell<T>> cells RELOCO_LIFETIMEBOUND) noexcept
      : mpmc_queue<T>(floor_power_of_two(cells.size()) != 0 ? cells.data() : nullptr,
                      floor_power_of_two(cells.size())) {
    for (std::size_t i = 0; i < floor_power_of_two(cells.size()); ++i) {
      RELOCO_UNSAFE("i stays below cells.size(); the cells are constructed once, before the queue is shared") {
        ::new (static_cast<void *>(&cells.data()[i])) mpmc_queue_cell<T>{};
      }
    }
  }
  ~outline_mpmc_queue() noexcept { this->destroy_remaining(); }

  outline_mpmc_queue(const outline_mpmc_queue &) = delete;
  outline_mpmc_queue &operator=(const outline_mpmc_queue &) = delete;
  outline_mpmc_queue(outline_mpmc_queue &&) = delete;
  outline_mpmc_queue &operator=(outline_mpmc_queue &&) = delete;

private:
  /** @brief Largest power of two <= n, or 0 below 2. */
  static constexpr std::size_t floor_power_of_two(std::size_t n) noexcept {
    if (n < 2) {
      return 0;
    }
    std::size_t p = 2;
    while (p <= n / 2) {
      p *= 2;
    }
    return p;
  }
};

/**
 * @brief An allocator-backed MPMC queue. Constructed inert; `try_initialize(capacity)` (rounded up to a power of
 * two, at least 2) allocates the cells once, before the queue is shared.
 */

template <typename T> class RELOCO_OWNER heap_mpmc_queue : public mpmc_queue<T> {
public:
  using size_type = typename mpmc_queue<T>::size_type;

  constexpr explicit heap_mpmc_queue(allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept
      : mpmc_queue<T>(nullptr, 0), alloc_(alloc) {}

  /**
   * @brief Allocates the cells. `error::invalid_argument` if already initialized, `error::integer_overflow` if the
   * rounded capacity does not fit, or the allocator's error.
   */
  [[nodiscard]] result<void> try_initialize(size_type requested_capacity) noexcept {
    if (this->cells() != nullptr) {
      return reloco::unexpected(error::invalid_argument);
    }
    auto capacity = next_power_of_two<size_type>(requested_capacity < 2 ? 2 : requested_capacity);
    if (!capacity) {
      return reloco::unexpected(capacity.error());
    }
    const auto bytes = checked_mul<size_type>(*capacity, sizeof(mpmc_queue_cell<T>));
    if (!bytes) {
      return reloco::unexpected(bytes.error());
    }
    RELOCO_UNSAFE("Owns the raw cell allocation.") {
      auto block = alloc_.allocate(*bytes, alignof(mpmc_queue_cell<T>));
      if (!block) {
        return reloco::unexpected(block.error());
      }
      auto *cells = static_cast<mpmc_queue_cell<T> *>(block->ptr);
      for (size_type i = 0; i < *capacity; ++i) {
        ::new (static_cast<void *>(&cells[i])) mpmc_queue_cell<T>{};
      }
      this->attach(cells, *capacity);
      return {};
    }
  }

  ~heap_mpmc_queue() noexcept {
    if (this->cells() != nullptr) {
      this->destroy_remaining();
      RELOCO_UNSAFE("Owns the raw cell allocation.") {
        alloc_.deallocate(this->cells(), this->capacity() * sizeof(mpmc_queue_cell<T>));
      }
    }
  }

  heap_mpmc_queue(const heap_mpmc_queue &) = delete;
  heap_mpmc_queue &operator=(const heap_mpmc_queue &) = delete;
  heap_mpmc_queue(heap_mpmc_queue &&) = delete;
  heap_mpmc_queue &operator=(heap_mpmc_queue &&) = delete;

private:
  allocator_ref alloc_;
};

/** @brief The queues move elements between threads, and every cell is handed to one thread at a time by its
 * sequence number: Send and Sync when the elements are Send (Rust's ArrayQueue). */
template <typename T>
struct RELOCO_UNSAFE("each cell belongs to one thread at a time, handed over by its sequence's acquire/release")
    is_send<mpmc_queue<T>> : std::bool_constant<is_send_v<T>> {};
template <typename T>
struct RELOCO_UNSAFE("each cell belongs to one thread at a time, handed over by its sequence's acquire/release")
    is_sync<mpmc_queue<T>> : std::bool_constant<is_send_v<T>> {};
template <typename T, std::size_t Capacity>
struct RELOCO_UNSAFE("as mpmc_queue; the cells are inline")
    is_send<inline_mpmc_queue<T, Capacity>> : std::bool_constant<is_send_v<T>> {};
template <typename T, std::size_t Capacity>
struct RELOCO_UNSAFE("as mpmc_queue; the cells are inline")
    is_sync<inline_mpmc_queue<T, Capacity>> : std::bool_constant<is_send_v<T>> {};
template <typename T>
struct RELOCO_UNSAFE("as mpmc_queue; the cells are borrowed, which the borrow rules track")
    is_send<outline_mpmc_queue<T>> : std::bool_constant<is_send_v<T>> {};
template <typename T>
struct RELOCO_UNSAFE("as mpmc_queue; the cells are borrowed, which the borrow rules track")
    is_sync<outline_mpmc_queue<T>> : std::bool_constant<is_send_v<T>> {};
template <typename T>
struct RELOCO_UNSAFE("as mpmc_queue; the cells are owned, and the allocator handle is Send and Sync")
    is_send<heap_mpmc_queue<T>> : std::bool_constant<is_send_v<T>> {};
template <typename T>
struct RELOCO_UNSAFE("as mpmc_queue; the cells are owned, and the allocator handle is Send and Sync")
    is_sync<heap_mpmc_queue<T>> : std::bool_constant<is_send_v<T>> {};

} // namespace reloco
