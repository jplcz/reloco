#pragma once
#include <atomic>
#include <cstring>
#include <reloco/guarded_mutex.hpp>
#include <reloco/hint.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/sync_atomic.hpp>
#include <type_traits>

namespace reloco {

/**
 * @class guarded_seqlock
 * @brief Fuses `guarded_mutex` ownership with `seqlock` lock-free reads.
 *
 * @details
 * - Writers acquire the hardware `MutexT`, blocking other writers, and automatically
 *   bump a sequence counter to warn readers.
 * - Readers bypass the `MutexT` entirely, spinning lock-free on the sequence counter
 *   using read transactions that are verified before their snapshot is trusted.
 */
template <typename T, typename MutexT = mutex> class RELOCO_CAPABILITY("mutex") guarded_seqlock {
  static_assert(std::is_trivially_copyable_v<T>, "Seqlock payload must be trivially copyable");
  static_assert(std::is_default_constructible_v<T>,
                "Seqlock payload must be default-constructible: a failed read hands out a value-initialized T");
  static_assert(is_send_v<T>, "T must be Send (safe to transfer across threads)");

public:
  // ==========================================================================
  // WRITER API (Hardware Exclusion + Sequence Signaling)
  // ==========================================================================
  /** @brief Exclusive writer guard for a guarded seqlock. */
  class RELOCO_POINTER RELOCO_SCOPED_CAPABILITY write_guard {
  public:
    write_guard(write_guard &&other) noexcept RELOCO_NO_THREAD_SAFETY_ANALYSIS : cell_(other.cell_) {
      other.cell_ = nullptr;
    }

    write_guard(const write_guard &) = delete;
    write_guard &operator=(write_guard &&) = delete;
    write_guard &operator=(const write_guard &) = delete;

    ~write_guard() noexcept RELOCO_RELEASE() RELOCO_NO_THREAD_SAFETY_ANALYSIS {
      if (cell_ != nullptr) {
        // Release seqlock: Publish payload to readers and transition seq to EVEN
        RELOCO_UNSAFE("cell_ is not null (checked above) and is the seqlock whose mutex this guard holds; the sequence "
                      "goes back to even, then the mutex is released once") {
          cell_->seq_.fetch_add(1, std::memory_order_release);
          // Release hardware mutex: Allow the next writer to proceed
          cell_->mutex_.unlock();
        }
      }
    }

    [[nodiscard]] T &operator*() const & noexcept RELOCO_LIFETIMEBOUND {
      RELOCO_ASSERT(cell_ != nullptr, "guard used after being moved from");
      RELOCO_UNSAFE("cell_ is not null (asserted above, never disabled) and is the seqlock this guard holds for "
                    "writing, so no other writer reaches the payload") {
        return cell_->payload_;
      }
    }

    [[nodiscard]] T *operator->() const & noexcept RELOCO_LIFETIMEBOUND {
      RELOCO_ASSERT(cell_ != nullptr, "guard used after being moved from");
      RELOCO_UNSAFE("cell_ is not null (asserted above, never disabled) and is the seqlock this guard holds for "
                    "writing, so no other writer reaches the payload") {
        return &cell_->payload_;
      }
    }

  private:
    friend class guarded_seqlock;
    explicit write_guard(const guarded_seqlock *cell RELOCO_LIFETIMEBOUND) noexcept : cell_(cell) {}
    const guarded_seqlock *cell_;
  };

  /**
   * @brief Blocks until the mutex is acquired, then initiates a write transaction.
   */
  [[nodiscard]] write_guard write_lock() const & noexcept RELOCO_LIFETIMEBOUND RELOCO_ACQUIRE() {
    mutex_.lock();
    begin_write();
    return write_guard(this);
  }

  /**
   * @brief Attempts to acquire the write lock without blocking.
   */
  [[nodiscard]] result<write_guard> try_write_lock() const & noexcept RELOCO_LIFETIMEBOUND RELOCO_TRY_ACQUIRE(true) {
    if (!mutex_.try_lock())
      return reloco::unexpected(error::busy);
    begin_write();
    return write_guard(this);
  }

  // ==========================================================================
  // READER API (Lock-Free Typestate Transactions)
  // ==========================================================================
  /** @brief Lock-free reader transaction for a guarded seqlock snapshot. */
  class RELOCO_POINTER read_tx {
  public:
    // TSA is explicitly disabled here because readers mathematically bypass the mutex.
    explicit read_tx(const guarded_seqlock &lock RELOCO_LIFETIMEBOUND) noexcept RELOCO_NO_THREAD_SAFETY_ANALYSIS
        : cell_(&lock) {
      RELOCO_UNSAFE("cell_ was just set from lock, a live reference this transaction borrows") {
        start_seq_ = cell_->seq_.load(std::memory_order_acquire);
      }

      // Early bailout: Only copy if the sequence is EVEN (no writer is active)
      if (start_seq_ % 2 == 0) {

        // Trivially-copyable payload copied as raw bytes by design.
        RELOCO_UNSAFE(
            "T is trivially copyable, and the copy is checked against the sequence number before it is used") {
          std::memcpy(&snapshot_, &cell_->payload_, sizeof(T));
        }
      }
    }

    [[nodiscard]] bool verify() const noexcept {
      if (start_seq_ % 2 != 0)
        return false; // Writer was active when we started

      sync_fence(std::memory_order_acquire);

      // Did a writer acquire the lock while we were copying?
      RELOCO_UNSAFE("cell_ is the seqlock this transaction was built from, which it borrows for its life") {
        return start_seq_ == cell_->seq_.load(std::memory_order_relaxed);
      }
    }

    [[nodiscard]] T extract() const noexcept { return snapshot_; }

  private:
    const guarded_seqlock *cell_;
    uint32_t start_seq_ = 0;
    T snapshot_{}; // stays value-initialized when a writer was active: extract() never reads indeterminate bytes
  };

  /**
   * @brief High-level spin-read API. Automatically spins until a clean read is acquired.
   */
  [[nodiscard]] T read() const & noexcept {
    while (true) {
      if (read_tx tx(*this); tx.verify()) {
        return tx.extract();
      }
      reloco::hint::spin_loop(); // Safe CPU/Compiler yield
    }
  }

private:
  // Tells readers that a write goes on, before any of it can be seen. The fence does that: an acquire on the addition
  // would let the payload become visible before the odd sequence (on Arm and RISC-V), and a reader take a torn copy.
  void begin_write() const noexcept {
    seq_.fetch_add(1, std::memory_order_relaxed);
    sync_fence(std::memory_order_release);
  }

  // Payload is TSA-guarded to ensure WRITERS never access it without the mutex.
  // Readers bypass this statically via NO_THREAD_SAFETY_ANALYSIS.
  RELOCO_UNSAFE("written only under mutex_ with seq_ odd; readers copy it and keep the copy only if seq_ was even and "
                "unchanged around the read")
  mutable T payload_ RELOCO_GUARDED_BY(this);

  mutable sync_atomic<uint32_t> seq_{0};
  RELOCO_UNSAFE("a lock: the guards lock and unlock it through shared access, and its own operations synchronize")
  mutable MutexT mutex_;
};

/** @brief Moves to another thread with its value and its lock. */
template <typename T, typename MutexT>
struct RELOCO_UNSAFE("it owns its value and its lock; moved to another thread, only that thread reaches them")
    is_send<guarded_seqlock<T, MutexT>> : std::bool_constant<is_send_v<T> && is_send_v<MutexT>> {};

/** @brief Shared between threads when its value may move between them: writers hold the lock, and readers copy
 * the trivially copyable value, keeping the copy only when no write overlapped it. */
template <typename T, typename MutexT>
struct RELOCO_UNSAFE("writers change the value only under the lock; readers keep a copy only when the sequence "
                     "shows no write overlapped it, and the copy is theirs: T is Send")
    is_sync<guarded_seqlock<T, MutexT>> : std::bool_constant<is_send_v<T> && is_sync_v<MutexT>> {};

} // namespace reloco