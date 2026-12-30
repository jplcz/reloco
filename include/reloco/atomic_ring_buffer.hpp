// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file atomic_ring_buffer.hpp
 * @brief Lock-free, single-producer/single-consumer (SPSC) ring buffer for
 * handing trivially copyable data between exactly two threads without a
 * mutex.
 *
 * `spsc_ring_buffer<T>` splits its state across two cache lines
 * (`write_idx_`/`cached_read_idx_` for the producer, `read_idx_`/
 * `cached_write_idx_` for the consumer) to prevent false sharing, and
 * requires a power-of-two capacity so every index computation can use
 * `& mask_` instead of `% cap_`. Unlike `ring_buffer<T>` (see
 * `ring_buffer.hpp`), every container in this family is unconditionally
 * non-copyable and non-movable: moving or copying an object containing
 * `std::atomic` members while another thread may be reading/writing it is
 * inherently unsound.
 *
 * `inline_spsc_ring_buffer<T, Capacity>` (embedded, zero-allocation),
 * `outline_spsc_ring_buffer<T>` (non-owning, over a caller-supplied span),
 * and `heap_spsc_ring_buffer<T>` (allocator-backed, fallible
 * `try_initialize`) are the three public leaf containers.
 *
 * See `docs/atomic-ring-buffer.md` for the full design writeup, and
 * `docs/ring-buffer.md` / `ring_buffer.hpp` for the single-threaded,
 * growable counterpart this type's frame-parsing API mirrors.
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
#include <cstring>
#include <new>
#include <type_traits>
#include <utility>

namespace reloco {

/**
 * @brief Fault points of `spsc_ring_buffer` (see `docs/fault-injection.md`), for simulating the other thread in a
 * single-threaded test: a hook runs where one side could be preempted, and may run operations of the *other* side
 * (the producer's inside the consumer's and the other way round; never the same side, which the ring forbids).
 */
namespace fault {
/** @brief The producer has read the consumer's index and sized the free space, before handing it out. */
RELOCO_FAULT_TAG(spsc_producer_reserve);
/** @brief The producer is about to publish written elements. */
RELOCO_FAULT_TAG(spsc_producer_commit);
/** @brief The consumer has read the producer's index and sized the readable data, before handing it out. */
RELOCO_FAULT_TAG(spsc_consumer_acquire);
/** @brief The consumer is about to release consumed elements. */
RELOCO_FAULT_TAG(spsc_consumer_release);
} // namespace fault

template <typename T> class spsc_producer;
template <typename T> class spsc_consumer;

/**
 * @brief The core, allocation-free algorithmic engine for the lock-free queue.
 */
template <typename T> class RELOCO_EXPORT RELOCO_POINTER spsc_ring_buffer {
  static_assert(std::is_trivially_copyable_v<T>, "Lock-free buffer requires trivially copyable types");

protected:
  // ---- PRODUCER CACHE LINE ----
  alignas(cache_line_size) sync_atomic<std::size_t> write_idx_{0};
  std::size_t cached_read_idx_{0};

  // ---- CONSUMER CACHE LINE ----
  alignas(cache_line_size) sync_atomic<std::size_t> read_idx_{0};
  std::size_t cached_write_idx_{0};

  // ---- SHARED CONSTANT STATE ----
  alignas(cache_line_size) T *data_{nullptr};
  std::size_t cap_{0};
  std::size_t mask_{0};

  constexpr spsc_ring_buffer(T *data RELOCO_LIFETIMEBOUND, std::size_t capacity) noexcept
      : data_(data), cap_(capacity), mask_(capacity - 1) {
    if (data || capacity) {
      RELOCO_ASSERT(capacity >= 2, "SPSC capacity must be at least 2");
      RELOCO_ASSERT((capacity & (capacity - 1)) == 0, "SPSC capacity must be a power of 2");
    }
  }

public:
  using size_type = std::size_t;

  // Moving or copying an atomic structure in memory destroys thread safety.
  spsc_ring_buffer(const spsc_ring_buffer &) = delete;
  spsc_ring_buffer &operator=(const spsc_ring_buffer &) = delete;
  spsc_ring_buffer(spsc_ring_buffer &&) = delete;
  spsc_ring_buffer &operator=(spsc_ring_buffer &&) = delete;

  /**
   * @brief Constructs a trivially copyable object in-place directly inside the ring buffer.
   * Bypasses the stack entirely. (Similar to Rust's MaybeUninit placement).
   *
   * @note Marked unsafe so it's not executed without explicit approval
   */
  template <typename U, typename... Args>
  [[nodiscard]] RELOCO_UNSAFE(
      "callers do not use the returned pointer after the slot is committed or the buffer is destroyed")
      result<U *> try_emplace(Args &&...args) & noexcept {
    RELOCO_UNSAFE("callers do not use the returned pointer after the slot is committed or the buffer is destroyed") {
      static_assert(std::is_trivially_copyable_v<U>, "Object must be trivially copyable");
      static_assert(sizeof(U) % sizeof(T) == 0, "Size must align");

      const std::size_t req_elems = sizeof(U) / sizeof(T);
      auto tx = begin_write(req_elems); // Force cache refresh if needed!

      auto chunk1 = tx.chunk1();

      if (chunk1.size() < req_elems) {
        return reloco::unexpected(error::capacity_exceeded);
      }

      U *obj = new (chunk1.data()) U{std::forward<Args>(args)...};
      std::move(tx).commit(req_elems);
      return obj;
    }
  }

  // ---- Math Helpers for Derived Classes ----
  static constexpr std::size_t round_down_power_of_2(std::size_t v) noexcept {
    if (v == 0)
      return 0;
    for (unsigned shift = 1; shift < sizeof(std::size_t) * 8; shift <<= 1)
      v |= v >> shift;
    return v - (v >> 1);
  }

  [[nodiscard]] size_type capacity() const noexcept { return cap_; }

  /**
   * @brief Splits the ring into its two sides, for two threads (Rust's `rtrb::RingBuffer::split`): the producer
   * pushes, the consumer pops, and each may move to its own thread. Both borrow the ring exclusively, so no third
   * party can push or pop while they live, and there is one producer and one consumer by construction.
   */
  [[nodiscard]] std::pair<spsc_producer<T>, spsc_consumer<T>> split() & noexcept RELOCO_LIFETIMEBOUND;

  // =========================================================================
  // PRODUCER API (Only call from the Writer Thread)
  // =========================================================================

  [[nodiscard]] std::pair<span<T>, span<T>> write_slices(size_type min_space = 1) & noexcept RELOCO_LIFETIMEBOUND {
    const size_type w = write_idx_.load(std::memory_order_relaxed);
    size_type r = cached_read_idx_;

    // Demand-driven cache refresh!
    if (cap_ - (w - r) < min_space) {
      r = read_idx_.load(std::memory_order_acquire);
      cached_read_idx_ = r;
    }

    const size_type available = cap_ - (w - r);
    RELOCO_FAULT_POINT(fault::spsc_producer_reserve);
    if (available == 0)
      return {};

    const size_type physical_w = w & mask_;
    const size_type first_chunk = std::min(available, cap_ - physical_w);

    span<T> s1;
    span<T> s2;
    RELOCO_UNSAFE("the parts are within the ring: up to its end, then from its start") {
      s1 = span<T>(data_ + physical_w, first_chunk);
      if (first_chunk < available)
        s2 = span<T>(data_, available - first_chunk);
    }
    return {s1, s2};
  }

  void commit(const size_type count) & noexcept {
    RELOCO_FAULT_POINT(fault::spsc_producer_commit);
    const size_type w = write_idx_.load(std::memory_order_relaxed);
    write_idx_.store(w + count, std::memory_order_release);
  }

  [[nodiscard]] result<void> try_write(span<const T> data) & noexcept {
    RELOCO_UNSAFE("Raw memcpy over the ring's storage; ranges are bounded by the reserved capacity before use.") {
      if (data.empty())
        return {}; // nothing to copy: the slices (and the data) may be null, which memcpy must not be given
      auto [s1, s2] = write_slices(data.size()); // Request exact size!
      if (s1.size() + s2.size() < data.size()) {
        return reloco::unexpected(error::capacity_exceeded);
      }

      size_type s1_write = std::min(s1.size(), data.size());
      std::memcpy(s1.data(), data.data(), s1_write * sizeof(T));

      if (s1_write < data.size()) {
        std::memcpy(s2.data(), data.data() + s1_write, (data.size() - s1_write) * sizeof(T));
      }

      commit(data.size());
      return {};
    }
  }

  /**
   * @brief Single-element push (Rust: `push`). Fails if queue is full.
   */
  [[nodiscard]] result<void> try_push(T value) & noexcept {
    auto [s1, s2] = write_slices(1);
    if (s1.empty())
      return reloco::unexpected(error::capacity_exceeded);
    s1[0] = value;
    commit(1);
    return {};
  }

  /**
   * @brief Writes a trivially copyable struct zero-copy.
   */

  template <typename U> [[nodiscard]] result<void> try_write_object(const U &obj) & noexcept {
    // Raw memcpy over the ring's storage; ranges are bounded by the reserved capacity before use.

    static_assert(std::is_trivially_copyable_v<U>, "Object must be trivially copyable");
    static_assert(sizeof(U) % sizeof(T) == 0, "Size must align");
    RELOCO_UNSAFE("U is trivially copyable and a whole number of T long (static_asserts above), so its bytes read as "
                  "sizeof(U)/sizeof(T) Ts of a trivially copyable type") {
      return try_write(span<const T>(reinterpret_cast<const T *>(&obj), sizeof(U) / sizeof(T)));
    }
  }

  // ---- RAII Zero-Copy Write Transaction (Typestate Protected) ----

  class RELOCO_POINTER write_tx {
    spsc_ring_buffer *buf_;
    std::pair<span<T>, span<T>> spans_;

    friend class spsc_ring_buffer;
    RELOCO_UNSAFE("callers pass the ring starting the transaction, which outlives it")
    write_tx(spsc_ring_buffer *buf, size_type min_space) noexcept : buf_(buf) {
      RELOCO_UNSAFE("the caller passes the ring starting the transaction, which outlives it") {
        spans_ = buf->write_slices(min_space);
      }
    }

  public:
    write_tx(const write_tx &) = delete;
    write_tx &operator=(const write_tx &) = delete;

    write_tx(write_tx &&other) noexcept : buf_(other.buf_), spans_(other.spans_) { other.buf_ = nullptr; }

    [[nodiscard]] constexpr explicit operator bool() const noexcept {
      return buf_ != nullptr && (spans_.first.size() > 0);
    }

    [[nodiscard]] span<T> chunk1() const noexcept RELOCO_LIFETIMEBOUND { return spans_.first; }
    [[nodiscard]] span<T> chunk2() const noexcept RELOCO_LIFETIMEBOUND { return spans_.second; }
    [[nodiscard]] std::size_t available() const noexcept { return spans_.first.size() + spans_.second.size(); }

    void commit(size_type count) && noexcept {
      if (buf_) {
        RELOCO_UNSAFE(
            "buf_ is not null (checked above) and is the ring this transaction was begun on, which it borrows") {
          buf_->commit(count);
        }
        buf_ = nullptr;
      }
    }
  };

  /**
   * @brief Begins a safe, rollback-ready scatter-gather write transaction.
   */
  [[nodiscard]] write_tx begin_write(size_type min_space = 1) & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("the transaction borrows this ring (begin_write is lifetimebound), and its constructor takes the "
                  "ring by pointer") {
      return write_tx(this, min_space);
    }
  }

  /**
   * @brief Rust-like closure injection. The callable is provided the two writable spans.
   * It must return the number of elements it successfully wrote.
   * @param func A callable matching signature: `size_type(span<T>, span<T>)`
   */
  template <typename Func> void write_with(Func &&func) & noexcept(noexcept(func(span<T>{}, span<T>{}))) {
    auto tx = begin_write();
    if (!tx)
      return;
    size_type written = func(tx.chunk1(), tx.chunk2());
    std::move(tx).commit(written);
  }

  // =========================================================================
  // CONSUMER API (Only call from the Reader Thread)
  // =========================================================================

  /**
   * @param min_elements The minimum data required. Updates the atomic cache if needed.
   */
  [[nodiscard]] std::pair<span<const T>, span<const T>>
  read_slices(size_type min_elements = 1) & noexcept RELOCO_LIFETIMEBOUND {
    const size_type r = read_idx_.load(std::memory_order_relaxed);
    size_type w = cached_write_idx_;

    // Demand-driven cache refresh!
    if (w - r < min_elements) {
      w = write_idx_.load(std::memory_order_acquire);
      cached_write_idx_ = w;
    }

    const size_type available = w - r;
    RELOCO_FAULT_POINT(fault::spsc_consumer_acquire);
    if (available == 0)
      return {};

    const size_type physical_r = r & mask_;
    const size_type first_chunk = std::min(available, cap_ - physical_r);

    span<const T> s1;
    span<const T> s2;
    RELOCO_UNSAFE("the parts are within the ring: up to its end, then from its start") {
      s1 = span<const T>(data_ + physical_r, first_chunk);
      if (first_chunk < available)
        s2 = span<const T>(data_, available - first_chunk);
    }
    return {s1, s2};
  }

  void consume(size_type count) & noexcept {
    RELOCO_FAULT_POINT(fault::spsc_consumer_release);
    const size_type r = read_idx_.load(std::memory_order_relaxed);
    read_idx_.store(r + count, std::memory_order_release);
  }

  size_type read(span<T> dest) & noexcept {
    RELOCO_UNSAFE("Raw memcpy over the ring's storage; ranges are bounded by the reserved capacity before use.") {
      if (dest.empty())
        return 0; // nothing to copy into: the destination may be null, which memcpy must not be given
      auto [s1, s2] = read_slices(dest.size()); // Request exact size!
      if (s1.empty())
        return 0;

      size_type total_read = std::min(dest.size(), s1.size() + s2.size());
      size_type s1_read = std::min(s1.size(), total_read);

      std::memcpy(dest.data(), s1.data(), s1_read * sizeof(T));

      if (s1_read < total_read) {
        std::memcpy(dest.data() + s1_read, s2.data(), (total_read - s1_read) * sizeof(T));
      }

      consume(total_read);
      return total_read;
    }
  }

  /**
   * @brief Single-element pop (Rust: `pop`). Fails if queue is empty.
   */
  [[nodiscard]] result<T> try_pop() & noexcept {
    auto [s1, s2] = read_slices(1);
    if (s1.empty())
      return reloco::unexpected(error::container_empty);

    T val = s1[0];
    consume(1);
    return val;
  }

  /**
   * @brief Safely reads a trivially copyable object, consuming it.
   */

  template <typename U> [[nodiscard]] result<U> try_read_object() & noexcept {
    RELOCO_UNSAFE("Raw memcpy over the ring's storage; ranges are bounded by the reserved capacity before use.") {
      static_assert(std::is_trivially_copyable_v<U>, "Object must be trivially copyable");
      static_assert(sizeof(U) % sizeof(T) == 0, "Size must align");

      const std::size_t req_elems = sizeof(U) / sizeof(T);
      auto [s1, s2] = read_slices(req_elems); // Force cache refresh!

      if (s1.size() + s2.size() < req_elems) {
        return reloco::unexpected(error::out_of_bounds);
      }

      U obj;
      char *dest = reinterpret_cast<char *>(&obj);
      size_type s1_read = std::min(s1.size(), req_elems);

      std::memcpy(dest, s1.data(), s1_read * sizeof(T));
      if (s1_read < req_elems) {
        std::memcpy(dest + (s1_read * sizeof(T)), s2.data(), (req_elems - s1_read) * sizeof(T));
      }

      consume(req_elems);
      return obj;
    }
  }

  /**
   * @brief Safely reads a struct WITHOUT consuming it.
   * Perfect for checking packet headers safely over the wrap boundary.
   */

  template <typename U> [[nodiscard]] result<U> try_peek_object(size_type offset = 0) & noexcept {
    RELOCO_UNSAFE("Raw memcpy over the ring's storage; ranges are bounded by the reserved capacity before use.") {
      static_assert(std::is_trivially_copyable_v<U>, "Object must be trivially copyable");
      static_assert(sizeof(U) % sizeof(T) == 0, "Size must align");

      const std::size_t req_elems = sizeof(U) / sizeof(T);
      // Saturated: a huge offset must not wrap around to a small request (and then pass the check below).
      const std::size_t wanted =
          offset > static_cast<std::size_t>(-1) - req_elems ? static_cast<std::size_t>(-1) : offset + req_elems;
      auto [s1, s2] = read_slices(wanted); // Ensure data is present!

      const std::size_t total_avail = s1.size() + s2.size();
      if (req_elems > total_avail || offset > total_avail - req_elems) {
        return reloco::unexpected(error::out_of_bounds);
      }

      U obj;
      char *dest = reinterpret_cast<char *>(&obj);

      if (offset < s1.size()) {
        size_type s1_avail = s1.size() - offset;
        size_type s1_read = std::min(s1_avail, req_elems);

        std::memcpy(dest, s1.data() + offset, s1_read * sizeof(T));
        if (s1_read < req_elems) {
          std::memcpy(dest + (s1_read * sizeof(T)), s2.data(), (req_elems - s1_read) * sizeof(T));
        }
      } else {
        std::memcpy(dest, s2.data() + (offset - s1.size()), req_elems * sizeof(T));
      }
      return obj;
    }
  }

  /**
   * @brief Decodes a structured frame atomically from the lock-free queue.
   *
   * @param validator Evaluates the peeked header. Returns {is_valid, total_size}.
   * @param processor Executes if the full frame is ready.
   * @return true if a frame was consumed, false if waiting for data.
   */
  template <typename Header, typename Validator, typename Processor>
  [[nodiscard]] result<bool> try_consume_frame(Validator &&validator, Processor &&processor) & noexcept {
    static_assert(std::is_trivially_copyable_v<Header>, "Header must be trivially copyable");
    const std::size_t header_elems = sizeof(Header) / sizeof(T);

    auto hdr_res = try_peek_object<Header>();
    if (!hdr_res)
      return false;

    auto [is_valid, total_size] = validator(*hdr_res);

    if (!is_valid || total_size < header_elems) {
      return reloco::unexpected(error::invalid_argument);
    }

    // Explicitly demand the FULL frame from the cache!
    auto [s1, s2] = read_slices(total_size);
    if (s1.size() + s2.size() < total_size) {
      return false; // Still waiting for payload
    }

    std::size_t payload_elems = total_size - header_elems;
    span<const T> p1, p2;
    if (payload_elems > 0) {
      if (header_elems < s1.size()) {
        std::size_t p1_avail = s1.size() - header_elems;
        std::size_t p1_read = std::min(p1_avail, payload_elems);
        p1 = span<const T>(s1).subspan(header_elems, p1_read);
        if (p1_read < payload_elems) {
          p2 = span<const T>(s2).first(payload_elems - p1_read);
        }
      } else {
        std::size_t s2_offset = header_elems - s1.size();
        p1 = span<const T>(s2).subspan(s2_offset, payload_elems);
      }
    }

    processor(*hdr_res, p1, p2);
    consume(total_size);
    return true;
  }

  // ---- RAII Zero-Copy Read Transaction (Typestate Protected) ----

  class RELOCO_POINTER read_tx {
    spsc_ring_buffer *buf_;
    std::pair<span<const T>, span<const T>> spans_;

    friend class spsc_ring_buffer;
    RELOCO_UNSAFE("callers pass the ring starting the transaction, which outlives it")
    explicit read_tx(spsc_ring_buffer *buf, size_type min_elements) noexcept : buf_(buf) {
      RELOCO_UNSAFE("the caller passes the ring starting the transaction, which outlives it") {
        spans_ = buf->read_slices(min_elements);
      }
    }

  public:
    read_tx(const read_tx &) = delete;
    read_tx &operator=(const read_tx &) = delete;

    read_tx(read_tx &&other) noexcept : buf_(other.buf_), spans_(other.spans_) { other.buf_ = nullptr; }

    ~read_tx() = default;

    [[nodiscard]] constexpr explicit operator bool() const noexcept {
      return buf_ != nullptr && (!spans_.first.empty());
    }

    [[nodiscard]] span<const T> chunk1() const noexcept RELOCO_LIFETIMEBOUND { return spans_.first; }
    [[nodiscard]] span<const T> chunk2() const noexcept RELOCO_LIFETIMEBOUND { return spans_.second; }
    [[nodiscard]] std::size_t available() const noexcept { return spans_.first.size() + spans_.second.size(); }

    void consume(size_type count) && noexcept {
      if (buf_) {
        RELOCO_UNSAFE(
            "buf_ is not null (checked above) and is the ring this transaction was begun on, which it borrows") {
          buf_->consume(count);
        }
        buf_ = nullptr;
      }
    }
  };

  /**
   * @brief Begins a safe, rollback-ready scatter-gather read transaction.
   */
  [[nodiscard]] read_tx begin_read(size_type min_elements = 1) & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("the transaction borrows this ring (begin_read is lifetimebound), and its constructor takes the ring "
                  "by pointer") {
      return read_tx(this, min_elements);
    }
  }

  /**
   * @brief Rust-like closure extraction. The callable is provided the two readable spans.
   * It must return the number of elements it successfully consumed.
   */
  template <typename Func> void read_with(Func &&func) & noexcept(noexcept(func(span<const T>{}, span<const T>{}))) {
    auto tx = begin_read();
    if (!tx)
      return;
    size_type consumed = func(tx.chunk1(), tx.chunk2());
    std::move(tx).consume(consumed);
  }

  /**
   * @brief Drops elements from the front of the queue as long as the predicate returns true.
   * The first element that fails the predicate stops the consumption.
   * @param pred A callable `bool(const T&)`
   * @return Number of elements dropped.
   */
  template <typename Predicate> size_type consume_while(Predicate &&pred) & noexcept {
    auto tx = begin_read();
    if (!tx)
      return 0;

    size_type dropped = 0;
    for (const auto &elem : tx.chunk1()) {
      if (!pred(elem)) {
        std::move(tx).consume(dropped);
        return dropped;
      }
      ++dropped;
    }
    for (const auto &elem : tx.chunk2()) {
      if (!pred(elem))
        break;
      ++dropped;
    }
    std::move(tx).consume(dropped);
    return dropped;
  }
};

/**
 * @brief The producer side of a split `spsc_ring_buffer` (see `split()`). Send when `T` is, never Sync: one thread
 * pushes at a time.
 */
template <typename T> class RELOCO_POINTER spsc_producer {
public:
  using size_type = typename spsc_ring_buffer<T>::size_type;
  using write_tx = typename spsc_ring_buffer<T>::write_tx;

  spsc_producer(spsc_producer &&) noexcept = default;
  spsc_producer &operator=(spsc_producer &&) noexcept = default;
  spsc_producer(const spsc_producer &) = delete;
  spsc_producer &operator=(const spsc_producer &) = delete;
  ~spsc_producer() = default;

  [[nodiscard]] size_type capacity() const noexcept { return ring().capacity(); }
  [[nodiscard]] std::pair<span<T>, span<T>> write_slices(size_type min_space = 1) & noexcept RELOCO_LIFETIMEBOUND {
    return ring().write_slices(min_space);
  }
  void commit(size_type count) & noexcept { ring().commit(count); }
  [[nodiscard]] result<void> try_write(span<const T> data) & noexcept { return ring().try_write(data); }
  [[nodiscard]] result<void> try_push(T value) & noexcept { return ring().try_push(std::move(value)); }
  [[nodiscard]] write_tx begin_write(size_type min_space = 1) & noexcept RELOCO_LIFETIMEBOUND {
    return ring().begin_write(min_space);
  }
  template <typename Func> void write_with(Func &&func) & noexcept(noexcept(func(span<T>{}, span<T>{}))) {
    ring().write_with(std::forward<Func>(func));
  }

private:
  friend class spsc_ring_buffer<T>;
  explicit spsc_producer(spsc_ring_buffer<T> &ring RELOCO_LIFETIMEBOUND) noexcept : ring_(&ring) {}

  spsc_ring_buffer<T> &ring() const noexcept {
    RELOCO_UNSAFE("ring_ is the ring split() borrowed exclusively, which outlives this handle; only this handle "
                  "uses the producer's fields, and the consumer's only through their atomics") {
      return *ring_;
    }
  }

  spsc_ring_buffer<T> *ring_;
};

/**
 * @brief The consumer side of a split `spsc_ring_buffer` (see `split()`). Send when `T` is, never Sync: one thread
 * pops at a time.
 */
template <typename T> class RELOCO_POINTER spsc_consumer {
public:
  using size_type = typename spsc_ring_buffer<T>::size_type;
  using read_tx = typename spsc_ring_buffer<T>::read_tx;

  spsc_consumer(spsc_consumer &&) noexcept = default;
  spsc_consumer &operator=(spsc_consumer &&) noexcept = default;
  spsc_consumer(const spsc_consumer &) = delete;
  spsc_consumer &operator=(const spsc_consumer &) = delete;
  ~spsc_consumer() = default;

  [[nodiscard]] size_type capacity() const noexcept { return ring().capacity(); }
  [[nodiscard]] std::pair<span<const T>, span<const T>>
  read_slices(size_type min_elements = 1) & noexcept RELOCO_LIFETIMEBOUND {
    return ring().read_slices(min_elements);
  }
  void consume(size_type count) & noexcept { ring().consume(count); }
  size_type read(span<T> dest) & noexcept { return ring().read(dest); }
  [[nodiscard]] result<T> try_pop() & noexcept { return ring().try_pop(); }
  template <typename Header, typename Validator, typename Processor>
  [[nodiscard]] result<bool> try_consume_frame(Validator &&validator, Processor &&processor) & noexcept {
    return ring().template try_consume_frame<Header>(std::forward<Validator>(validator),
                                                     std::forward<Processor>(processor));
  }
  [[nodiscard]] read_tx begin_read(size_type min_elements = 1) & noexcept RELOCO_LIFETIMEBOUND {
    return ring().begin_read(min_elements);
  }
  template <typename Func> void read_with(Func &&func) & noexcept(noexcept(func(span<const T>{}, span<const T>{}))) {
    ring().read_with(std::forward<Func>(func));
  }
  template <typename Predicate> size_type consume_while(Predicate &&pred) & noexcept {
    return ring().consume_while(std::forward<Predicate>(pred));
  }

private:
  friend class spsc_ring_buffer<T>;
  explicit spsc_consumer(spsc_ring_buffer<T> &ring RELOCO_LIFETIMEBOUND) noexcept : ring_(&ring) {}

  spsc_ring_buffer<T> &ring() const noexcept {
    RELOCO_UNSAFE("ring_ is the ring split() borrowed exclusively, which outlives this handle; only this handle "
                  "uses the consumer's fields, and the producer's only through their atomics") {
      return *ring_;
    }
  }

  spsc_ring_buffer<T> *ring_;
};

template <typename T> std::pair<spsc_producer<T>, spsc_consumer<T>> spsc_ring_buffer<T>::split() & noexcept {
  return {spsc_producer<T>(*this), spsc_consumer<T>(*this)};
}

template <typename T>
struct RELOCO_UNSAFE("it pushes into a ring only it produces for; the elements it hands over are Send")
    is_send<spsc_producer<T>> : is_send<T> {};
/** @brief One thread pushes at a time. */
template <typename T> struct is_sync<spsc_producer<T>> : std::false_type {};
template <typename T>
struct RELOCO_UNSAFE("it pops from a ring only it consumes from; the elements it takes are Send")
    is_send<spsc_consumer<T>> : is_send<T> {};
/** @brief One thread pops at a time. */
template <typename T> struct is_sync<spsc_consumer<T>> : std::false_type {};

/**
 * @brief An SPSC queue allocated entirely on the stack (zero-allocation).
 * The requested capacity MUST be a power of 2, enforced at compile time.
 */

template <typename T, std::size_t Capacity> class inline_spsc_ring_buffer : public spsc_ring_buffer<T> {
  static_assert((Capacity >= 2) && ((Capacity & (Capacity - 1)) == 0), "Inline SPSC capacity must be a power of 2");

  RELOCO_UNSAFE("raw storage: a slot holds an object only between the producer's publish and the consumer's take")
  alignas(T) std::byte storage_[Capacity * sizeof(T)];

public:
  // ReSharper disable once CppPossiblyUninitializedMember
  constexpr inline_spsc_ring_buffer() noexcept // NOLINT(*-pro-type-member-init)
      : spsc_ring_buffer<T>(slots(*this), Capacity) {}

  // STRICTLY DELETED: Moving stack arrays / atomics destroys thread safety.
  inline_spsc_ring_buffer(const inline_spsc_ring_buffer &) = delete;
  inline_spsc_ring_buffer &operator=(const inline_spsc_ring_buffer &) = delete;
  inline_spsc_ring_buffer(inline_spsc_ring_buffer &&) = delete;
  inline_spsc_ring_buffer &operator=(inline_spsc_ring_buffer &&) = delete;

private:
  // Static: the mem-initializer passes the slots' address to the base before storage_'s (trivial) initialization.
  [[nodiscard]] static T *slots(inline_spsc_ring_buffer &self RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("only the address is taken: storage_ is aligned for T and spans Capacity slots, and the ring "
                  "constructs a T in a slot before reading it") {
      return reinterpret_cast<T *>(self.storage_);
    }
  }
};

/**
 * @brief An SPSC queue mapped over raw, unowned external memory (e.g. DMA, IPC).
 * Automatically rounds the byte length DOWN to the nearest power of 2 for safety.
 */

template <typename T> class outline_spsc_ring_buffer : public spsc_ring_buffer<T> {
public:
  /** @pre `memory` is aligned for `T` (checked by `RELOCO_ASSERT`) and outlives `*this`. */
  template <typename U>
  constexpr explicit outline_spsc_ring_buffer(
      span<U> memory RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept
      : spsc_ring_buffer<T>(storage_of(memory),
                            spsc_ring_buffer<T>::round_down_power_of_2((memory.size() * sizeof(U)) / sizeof(T))) {}

  // STRICTLY DELETED: Moving control blocks destroys thread safety.
  outline_spsc_ring_buffer(const outline_spsc_ring_buffer &) = delete;
  outline_spsc_ring_buffer &operator=(const outline_spsc_ring_buffer &) = delete;
  outline_spsc_ring_buffer(outline_spsc_ring_buffer &&) = delete;
  outline_spsc_ring_buffer &operator=(outline_spsc_ring_buffer &&) = delete;

private:
  template <typename U> static T *storage_of(const span<U> &memory) noexcept {
    static_assert(!std::is_const_v<U>, "Requires a mutable span for writing");
    static_assert(std::is_trivially_destructible_v<U>,
                  "the ring reuses the memory: its old objects are never destroyed");
    RELOCO_ASSERT(reinterpret_cast<std::uintptr_t>(memory.data()) % alignof(T) == 0,
                  "outline_spsc_ring_buffer: memory is not aligned for T");
    RELOCO_UNSAFE("memory is mutable, aligned for T (asserted above) and holds only trivially destructible objects; "
                  "the ring constructs a T in a slot before reading it and stays within the rounded-down capacity") {
      return reinterpret_cast<T *>(memory.data());
    }
  }
};

/**
 * @brief An SPSC queue dynamically allocated on the heap.
 * Capacity is automatically rounded up to the nearest power of 2.
 */
template <typename T> class RELOCO_OWNER heap_spsc_ring_buffer : public spsc_ring_buffer<T> {
  allocator_ref alloc_;

  // Private constructor invoked ONLY when allocation succeeds
  constexpr heap_spsc_ring_buffer(T *data, std::size_t cap, allocator_ref alloc) noexcept
      : spsc_ring_buffer<T>(data, cap), alloc_(alloc) {}

public:
  using size_type = typename spsc_ring_buffer<T>::size_type;

  // ---- Fallible Allocation Factories ----

  /**
   * @brief Constructs an uninitialized, inert lock-free queue.
   * You MUST call `try_initialize` before using it.
   */
  constexpr explicit heap_spsc_ring_buffer(allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept
      : spsc_ring_buffer<T>(nullptr, 0), alloc_(alloc) {}

  /**
   * @brief Fallibly allocates the internal memory for the queue.
   * @param requested_capacity The minimum capacity required. Will round up to power of 2.
   * @return error::invalid_argument if already initialized, error::integer_overflow if the size does not fit, or
   * allocation error.
   */
  [[nodiscard]] result<void> try_initialize(size_type requested_capacity) noexcept {
    RELOCO_UNSAFE(
        "Allocates the block this owner will hold and constructs into it; a failure frees it before returning.") {
      if (this->data_ != nullptr) {
        return reloco::unexpected(error::invalid_argument); // Prevent double initialization
      }

      const auto rounded = next_power_of_two<size_type>(std::max<size_type>(requested_capacity, 2));
      if (!rounded) {
        return reloco::unexpected(rounded.error());
      }
      const size_type cap = *rounded;
      const auto bytes = checked_mul<size_type>(cap, sizeof(T));
      if (!bytes) {
        return reloco::unexpected(bytes.error());
      }

      auto res = alloc_.allocate(*bytes, alignof(T));
      if (!res) {
        return reloco::unexpected(res.error());
      }

      // Safely write the immutable state
      this->data_ = static_cast<T *>(res->ptr);
      this->cap_ = cap;
      this->mask_ = cap - 1;

      return {};
    }
  }

  // ---- Lifecycle ----

  ~heap_spsc_ring_buffer() noexcept {
    RELOCO_UNSAFE("Ends what this owner holds, once: nothing refers to it afterwards.") {
      if (this->data_) {
        alloc_.deallocate(this->data_, this->cap_ * sizeof(T));
      }
    }
  }

  // STRICTLY DELETED: Moving control blocks destroys thread safety.
  heap_spsc_ring_buffer(const heap_spsc_ring_buffer &) = delete;
  heap_spsc_ring_buffer &operator=(const heap_spsc_ring_buffer &) = delete;
  heap_spsc_ring_buffer(heap_spsc_ring_buffer &&) = delete;
  heap_spsc_ring_buffer &operator=(heap_spsc_ring_buffer &&) = delete;
};

} // namespace reloco
