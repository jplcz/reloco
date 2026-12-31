// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file epoch_reclaim.hpp
 * @brief Freeing memory that other threads may still be reading without a lock, after Rust's `crossbeam-epoch`.
 *
 * A thread that replaces a value other threads read without a lock cannot free the old one: someone may be looking at
 * it. Epoch reclamation puts it aside until every thread that could be has finished.
 *
 * - An `epoch_collector` is shared by all threads and keeps what is waiting to be freed.
 * - Each thread registers and gets an `epoch_thread`; `pin()` on it gives an `epoch_pin`. Nothing a thread can read
 *   while it holds a guard is freed before the guard ends.
 * - An `epoch_ptr<T>` owns a value that is read under a guard and replaced at any time.
 *
 * @code
 * reloco::epoch_collector collector;
 * auto table = reloco::epoch_ptr<routes>::try_create(collector, first);
 * // each reading thread:
 * auto handle = collector.try_register();
 * {
 *   const auto guard = handle->pin();
 *   if (const auto now = table->load(guard)) lookup(*now);   // valid until guard ends
 * }
 * // a writing thread, which needs no guard:
 * (void)table->try_store(next);
 * @endcode
 *
 * Reading costs one store to memory of the thread's own and no lock, which `arc_swap` cannot offer, but the reference
 * ends with the guard. Keep guards short: one held for long keeps everything retired since from being freed.
 *
 * There is no thread-local state: the handle is the thread's part in it, and it is not Sync. A value may be destroyed
 * on any thread that uses the collector, and at the latest with the collector, so it must be Send, and must not borrow
 * anything. The destructor runs without a lock held.
 */

#include "cache_line.hpp"
#include "cell.hpp"
#include "default_allocator.hpp"
#include "detail/assert.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "guarded_mutex.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "send_sync.hpp"
#include "sync_atomic.hpp"
#include "unique_ptr.hpp"

#include <atomic>
#include <cstddef>
#include <functional>
#include <type_traits>
#include <utility>

namespace reloco {

class epoch_collector;
class epoch_thread;
class epoch_pin;
template <typename T> class epoch_ptr;
template <typename T> class radix_map; // radix_map.hpp
template <typename K, typename V, typename Hash, typename Equal, std::size_t Shards>
class concurrent_hash_map; // concurrent_hash_map.hpp

namespace detail {

/** @brief What the collector knows of a value: how to free it, and since when it has been unreachable. */
struct epoch_retired {
  RELOCO_UNSAFE("the next retired value, linked and unlinked under the collector's lock")
  epoch_retired *next{nullptr};
  std::size_t epoch{0};
  RELOCO_UNSAFE("destroys the epoch_node this is the base of, and frees it")
  void (*destroy)(epoch_retired &, allocator_ref) noexcept {nullptr};
};

/** @brief A value with the header the collector needs, so that retiring it cannot fail. */
template <typename T> struct epoch_node : epoch_retired {
  template <typename... Args> explicit epoch_node(Args &&...args) noexcept : value(std::forward<Args>(args)...) {}
  T value;
};

/** @brief An `N`, which is an `epoch_retired`, that no other thread can reach (yet). */
template <typename N> class RELOCO_OWNER epoch_fresh {
public:
  explicit epoch_fresh(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept : alloc_(alloc) {}
  epoch_fresh(const epoch_fresh &) = delete;
  epoch_fresh &operator=(const epoch_fresh &) = delete;
  ~epoch_fresh() {
    if (made_ != nullptr) {
      RELOCO_UNSAFE("it was never linked, so nothing refers to it") { made_->destroy(*made_, alloc_); }
    }
  }

  template <typename... Args> [[nodiscard]] result<void> make(Args &&...args) noexcept {
    RELOCO_UNSAFE("a fresh block of N's size and alignment, which destroy gives back") {
      auto block = alloc_.allocate(sizeof(N), alignof(N));
      if (!block) {
        return reloco::unexpected(block.error());
      }
      made_ = ::new (block->ptr) N(std::forward<Args>(args)...);
      made_->destroy = &destroy;
    }
    return {};
  }
  /** @brief Takes one that was made in another way, if it was; it brings its `destroy`. */
  RELOCO_UNSAFE("callers pass an N from this object's allocator that nothing refers to")
  [[nodiscard]] result<void> adopt(result<N *> made) noexcept {
    if (!made) {
      return reloco::unexpected(made.error());
    }
    RELOCO_UNSAFE("this function's contract; what was here was never linked") {
      if (N *const old = std::exchange(made_, *made); old != nullptr) {
        old->destroy(*old, alloc_);
      }
    }
    return {};
  }
  [[nodiscard]] bool has() const noexcept { return made_ != nullptr; }
  [[nodiscard]] const N &peek() const noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(made_ != nullptr, "epoch_fresh: nothing was made");
    RELOCO_UNSAFE("made_ is not null, and this owns it") { return *made_; }
  }
  RELOCO_UNSAFE("callers link it where others find it, and it is then retired once") [[nodiscard]] N *take() noexcept {
    return std::exchange(made_, nullptr);
  }

private:
  RELOCO_UNSAFE("callers pass an N from alloc that nothing refers to, once")
  static void destroy(epoch_retired &retired, allocator_ref alloc) noexcept {
    RELOCO_UNSAFE("this function's contract: callers pass an N from alloc that nothing refers to, once") {
      auto *const made = static_cast<N *>(&retired);
      made->~N();
      alloc.deallocate(made, sizeof(N));
    }
  }

  allocator_ref alloc_;
  RELOCO_UNSAFE("null, or what make made, owned by this until it is taken") N *made_ { nullptr };
};

/** @brief One thread's announcement of what it may be reading. */
class RELOCO_PIN_LINK RELOCO_POINTER epoch_participant {
public:
  explicit epoch_participant(const epoch_collector &collector RELOCO_LIFETIMEBOUND) noexcept;
  ~epoch_participant();
  epoch_participant(const epoch_participant &) = delete;
  epoch_participant &operator=(const epoch_participant &) = delete;

private:
  friend class reloco::epoch_collector;
  friend class reloco::epoch_thread;
  friend class reloco::epoch_pin;

  void enter() const noexcept;
  void leave() const noexcept;

  // 0 while the thread holds no guard; otherwise the epoch it saw as it pinned, times 2, plus 1.
  alignas(cache_line_size) mutable sync_atomic<std::size_t> pinned_{0};
  cell<std::size_t> guards_{0}; // used only by the thread that has the handle
  const epoch_collector &collector_;
  RELOCO_UNSAFE("the list of participants, changed only under the collector's lock")
  epoch_participant *next_{nullptr};
  RELOCO_UNSAFE("the list of participants, changed only under the collector's lock")
  epoch_participant *prev_{nullptr};
};

} // namespace detail

/**
 * @brief The threads that read, and the values waiting until none of them can be reading them.
 *
 * Everything it frees, and all its handles and `epoch_ptr`s allocate, comes from the allocator it is made with. It
 * must outlive its handles and `epoch_ptr`s.
 */
class RELOCO_OWNER epoch_collector : private detail::requires_explicit_send_sync {
  // Why nothing is freed too early. Every step below on the epoch, on a participant's pinned_ and on an epoch_ptr's
  // pointer is seq_cst, so there is one order of them all.
  //
  // A reader announces the epoch it saw (L), then loads the pointer (P). A writer unlinks the value (X), then notes the
  // current epoch t (T). If the reader got the old value, P comes before X, so L < P < X < T, and the epoch it
  // announced is at most t. The epoch moves from t + 1 to t + 2 only after a look at every participant, which comes
  // after T and so after L: it finds the reader pinned at an epoch other than t + 1 and gives up, for as long as that
  // guard lives. A value is freed only once the epoch is t + 2 or more.
public:
  explicit epoch_collector(allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept : alloc_(alloc) {}
  epoch_collector(const epoch_collector &) = delete;
  epoch_collector &operator=(const epoch_collector &) = delete;

  ~epoch_collector() {
    auto s = state_.lock();
    RELOCO_ASSERT(s->participants == nullptr, "epoch_collector destroyed before one of its handles");
    RELOCO_UNSAFE("no participant is left, so nobody can be reading a retired value") {
      detail::epoch_retired *const all = std::exchange(s->oldest, nullptr);
      s->newest = nullptr;
      destroy_all(all);
    }
  }

  /** @brief Where its memory comes from, and that of its `epoch_ptr`s. */
  [[nodiscard]] allocator_ref get_allocator() const noexcept RELOCO_LIFETIMEBOUND { return alloc_; }

  /** @brief Adds the calling thread. The handle may move to another thread, but serves one at a time. */
  [[nodiscard]] result<epoch_thread> try_register() const & noexcept RELOCO_LIFETIMEBOUND;

  /**
   * @brief Frees what no thread can be reading any more. This happens by itself as values are retired; call it when
   * the last of them should not wait for that.
   */
  void collect() const noexcept {
    detail::epoch_retired *expired = nullptr;
    {
      const auto s = state_.lock();
      expired = take_expired(*s);
    }
    RELOCO_UNSAFE("take_expired returned values two epochs old, unlinked from the list") { destroy_all(expired); }
  }

  /** @brief How many values are waiting to be freed. */
  [[nodiscard]] std::size_t pending() const noexcept { return state_.lock()->count; }

private:
  template <typename> friend class epoch_ptr;
  template <typename> friend class radix_map;
  template <typename, typename, typename, typename, std::size_t> friend class concurrent_hash_map;
  friend class detail::epoch_participant;

  // Collecting looks at every participant, so not every retired value should start it.
  static constexpr std::size_t batch = 64;

  struct lists {
    RELOCO_UNSAFE("null or a live participant, which unlinks itself as it goes")
    detail::epoch_participant *participants{nullptr};
    RELOCO_UNSAFE("null or a retired value this list owns, in the order they were retired")
    detail::epoch_retired *oldest{nullptr};
    RELOCO_UNSAFE("null or the last value on the list from oldest") detail::epoch_retired *newest { nullptr };
    std::size_t count{0};
    std::size_t collect_at{batch};
  };

  // Moves to the next epoch, unless a thread is still pinned in an earlier one.
  bool try_advance(const lists &s) const noexcept {
    const std::size_t now = epoch_.load(std::memory_order_seq_cst);
    RELOCO_UNSAFE("the participants on the list are live, and leave it only under the lock the caller holds") {
      for (const detail::epoch_participant *p = s.participants; p != nullptr; p = p->next_) {
        const std::size_t pinned = p->pinned_.load(std::memory_order_seq_cst);
        if (pinned != 0 && pinned != now * 2 + 1) {
          return false;
        }
      }
    }
    epoch_.store(now + 1, std::memory_order_seq_cst);
    return true;
  }

  // Unlinks the values that have been unreachable for two epochs.
  [[nodiscard]] detail::epoch_retired *take_expired(lists &s) const noexcept {
    if (try_advance(s)) {
      (void)try_advance(s);
    }
    const std::size_t now = epoch_.load(std::memory_order_seq_cst);
    detail::epoch_retired *const first = s.oldest;
    detail::epoch_retired *last = nullptr;
    RELOCO_UNSAFE("the list links live retired values, and the caller holds its lock") {
      while (s.oldest != nullptr && now - s.oldest->epoch >= 2) {
        last = s.oldest;
        s.oldest = last->next;
        --s.count;
      }
      if (s.oldest == nullptr) {
        s.newest = nullptr;
      }
      s.collect_at = s.count + batch;
      if (last == nullptr) {
        return nullptr;
      }
      last->next = nullptr;
    }
    return first;
  }

  RELOCO_UNSAFE("callers pass an epoch_node from alloc_ that no thread can reach any more, except those pinned now")
  void retire(detail::epoch_retired &node RELOCO_LIFETIME_CAPTURE_BY_THIS) const noexcept {
    RELOCO_UNSAFE("this function's contract: callers pass an epoch_node from alloc_ that no thread can reach any more, "
                  "except those pinned now") {
      detail::epoch_retired *expired = nullptr;
      {
        const auto s = state_.lock();
        node.next = nullptr;
        node.epoch = epoch_.load(std::memory_order_seq_cst);
        if (s->newest != nullptr) {
          s->newest->next = &node;
        } else {
          s->oldest = &node;
        }
        s->newest = &node;
        ++s->count;
        if (s->count >= s->collect_at) {
          expired = take_expired(*s);
        }
      }
      destroy_all(expired);
    }
  }

  RELOCO_UNSAFE("callers own the list from first, and no thread can reach its values")
  void destroy_all(detail::epoch_retired *first) const noexcept {
    RELOCO_UNSAFE("this function's contract: callers own the list from first, and no thread can reach its values") {
      while (first != nullptr) {
        detail::epoch_retired &node = *first;
        first = node.next;
        node.destroy(node, alloc_);
      }
    }
  }

  void add(detail::epoch_participant &p) const noexcept {
    const auto s = state_.lock();
    RELOCO_UNSAFE("p is a pinned link that takes itself off the list as it goes; the lock is held") {
      p.next_ = s->participants;
      if (p.next_ != nullptr) {
        p.next_->prev_ = &p;
      }
      s->participants = &p;
    }
  }
  void remove(detail::epoch_participant &p) const noexcept {
    const auto s = state_.lock();
    RELOCO_UNSAFE("p is on the list, so its neighbours are live participants; the lock is held") {
      if (p.next_ != nullptr) {
        p.next_->prev_ = p.prev_;
      }
      if (p.prev_ != nullptr) {
        p.prev_->next_ = p.next_;
      } else {
        s->participants = p.next_;
      }
    }
  }

  alignas(cache_line_size) mutable sync_atomic<std::size_t> epoch_{0}; // changed only under the lock
  alignas(cache_line_size) guarded_mutex<lists> state_{lists{}};
  allocator_ref alloc_;
};

/** @brief Proof that the thread is pinned: what it loads under this guard stays valid until the guard ends. */
class [[nodiscard]] RELOCO_POINTER epoch_pin : private detail::requires_explicit_send_sync {
public:
  epoch_pin(epoch_pin &&other) noexcept : participant_(std::exchange(other.participant_, nullptr)) {}
  epoch_pin(const epoch_pin &) = delete;
  epoch_pin &operator=(const epoch_pin &) = delete;
  epoch_pin &operator=(epoch_pin &&) = delete;
  ~epoch_pin() {
    if (participant_ != nullptr) {
      RELOCO_UNSAFE("participant_ belongs to the handle this guard borrows") { participant_->leave(); }
    }
  }

private:
  friend class epoch_thread;
  template <typename> friend class epoch_ptr;
  template <typename> friend class radix_map;
  template <typename, typename, typename, typename, std::size_t> friend class concurrent_hash_map;

  explicit epoch_pin(const detail::epoch_participant &participant RELOCO_LIFETIMEBOUND) noexcept
      : participant_(&participant) {
    participant.enter();
  }

  [[nodiscard]] bool belongs_to(const epoch_collector &collector) const noexcept {
    RELOCO_UNSAFE("participant_ is null or belongs to the handle this guard borrows") {
      return participant_ != nullptr && &participant_->collector_ == &collector;
    }
  }

  // The value is not freed while guard lives.
  template <typename T>
  RELOCO_UNSAFE("callers pass a value that could still be reached after guard's thread was pinned")
  [[nodiscard]] static const T &keep(const epoch_pin & /*guard*/, const T &value RELOCO_LIFETIMEBOUND) noexcept {
    return value;
  }

  const detail::epoch_participant *participant_;
};

/** @brief A thread's registration with an `epoch_collector`, which it borrows. */
class RELOCO_OWNER epoch_thread : private detail::requires_explicit_send_sync {
public:
  epoch_thread(epoch_thread &&) noexcept = default;
  epoch_thread &operator=(epoch_thread &&) noexcept = default;
  epoch_thread(const epoch_thread &) = delete;
  epoch_thread &operator=(const epoch_thread &) = delete;
  ~epoch_thread() = default;

  /** @brief Starts reading. Guards may overlap; the thread is pinned until the last one ends. */
  epoch_pin pin() const & noexcept RELOCO_LIFETIMEBOUND { return epoch_pin(*participant_); }
  epoch_pin pin() const && = delete;

private:
  friend class epoch_collector;
  explicit epoch_thread(unique_ptr<detail::epoch_participant> participant) noexcept
      : participant_(std::move(participant)) {}

  unique_ptr<detail::epoch_participant> participant_;
};

/**
 * @brief A value, or nothing, that threads read under a guard while others replace it, with no lock on either side.
 *
 * Every operation is `const`: it is made to be shared. `T` must be Send and Sync, and borrow nothing.
 */
template <typename T> class RELOCO_POINTER epoch_ptr : private detail::requires_explicit_send_sync {
  static_assert(std::is_nothrow_move_constructible_v<T>, "epoch_ptr<T>: T must be nothrow move constructible");

public:
  using value_type = T;

  /** @brief Holds nothing yet. */
  explicit epoch_ptr(const epoch_collector &collector RELOCO_LIFETIMEBOUND) noexcept : collector_(collector) {
    static_assert(is_send_v<T> && is_sync_v<T>, "epoch_ptr<T>: other threads read the value and may destroy it, so T "
                                                "must be Send and Sync (see send_sync.hpp)");
  }

  /** @brief Holds @p value. */
  [[nodiscard]] static result<epoch_ptr> try_create(const epoch_collector &collector RELOCO_LIFETIMEBOUND,
                                                    T value RELOCO_REQUIRE_STATIC) noexcept {
    epoch_ptr made(collector);
    if (const auto r = made.try_store(std::move(value)); !r) {
      return reloco::unexpected(r.error());
    }
    return made;
  }

  /** @brief Moving needs the only access there is, so no thread can be reading. */
  epoch_ptr(epoch_ptr &&other) noexcept
      : collector_(other.collector_), node_(other.node_.exchange(nullptr, std::memory_order_relaxed)) {}
  epoch_ptr &operator=(epoch_ptr &&) = delete;
  epoch_ptr(const epoch_ptr &) = delete;
  epoch_ptr &operator=(const epoch_ptr &) = delete;

  /** @brief Frees the value at once: what `load` returned borrows this object, so nobody can be reading it. */
  ~epoch_ptr() {
    node_type *const last = node_.load(std::memory_order_acquire);
    if (last != nullptr) {
      RELOCO_UNSAFE("this object owns last, and no reference to it is left") { destroy(*last, collector_.alloc_); }
    }
  }

  /** @brief The current value, if any, for as long as @p guard lives. @p guard must be of the same collector. */
  [[nodiscard]] optional<const T &>
  load(const epoch_pin &guard RELOCO_LIFETIMEBOUND) const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(guard.belongs_to(collector_), "epoch_ptr::load: guard of another collector");
    const node_type *const now = node_.load(std::memory_order_seq_cst);
    if (now == nullptr) {
      return nullopt;
    }
    RELOCO_UNSAFE("the guard was there before this load") { return epoch_pin::keep(guard, now->value); }
  }
  optional<const T &> load(const epoch_pin &) const && = delete;

  /** @brief Replaces the value; the old one is freed once nobody can be reading it. Fails only to allocate. */
  result<void> try_store(T value RELOCO_REQUIRE_STATIC) const noexcept {
    result<node_type *> node = allocate(std::move(value));
    if (!node) {
      return reloco::unexpected(node.error());
    }
    replace(*node);
    return {};
  }

  /** @brief Removes the value. */
  void reset() const noexcept { replace(nullptr); }

  /**
   * @brief Replaces the value with what @p f makes of it: `f(optional<const T &>)` returns a `result<T>` whose error is
   * passed on. If someone replaces the value meanwhile, @p f runs again on the newer one.
   */
  template <typename F> result<void> try_update(const epoch_pin &guard, F &&f) const noexcept {
    RELOCO_ASSERT(guard.belongs_to(collector_), "epoch_ptr::try_update: guard of another collector");
    for (;;) {
      node_type *seen = node_.load(std::memory_order_seq_cst);
      optional<const T &> current;
      if (seen != nullptr) {
        RELOCO_UNSAFE("the thread was pinned before this load, so the value is not freed while guard lives") {
          current = seen->value;
        }
      }
      result<T> made = std::invoke(f, current);
      if (!made) {
        return reloco::unexpected(made.error());
      }
      result<node_type *> node = allocate(std::move(*made));
      if (!node) {
        return reloco::unexpected(node.error());
      }
      // seen cannot be freed and its address used again while this thread is pinned, so equal means unchanged.
      if (node_.compare_exchange_strong(seen, *node, std::memory_order_seq_cst)) {
        if (seen != nullptr) {
          RELOCO_UNSAFE("this exchange unlinked seen, which no other thread can do again") { collector_.retire(*seen); }
        }
        return {};
      }
      RELOCO_UNSAFE("the new node was never published") { destroy(**node, collector_.alloc_); }
    }
  }

private:
  using node_type = detail::epoch_node<T>;

  result<node_type *> allocate(T value) const noexcept {
    allocator_ref alloc = collector_.alloc_;
    RELOCO_UNSAFE("a fresh block of the node's size and alignment, which destroy gives back") {
      auto block = alloc.allocate(sizeof(node_type), alignof(node_type));
      if (!block) {
        return reloco::unexpected(block.error());
      }
      auto *const node = ::new (block->ptr) node_type(std::move(value));
      node->destroy = &destroy;
      return node;
    }
  }

  RELOCO_UNSAFE("callers pass an epoch_node<T> from alloc that nothing refers to, once")
  static void destroy(detail::epoch_retired &retired, allocator_ref alloc) noexcept {
    RELOCO_UNSAFE("this function's contract: callers pass an epoch_node<T> from alloc that nothing refers to, once") {
      auto *const node = static_cast<node_type *>(&retired);
      node->~node_type();
      alloc.deallocate(node, sizeof(node_type));
    }
  }

  void replace(node_type *node) const noexcept {
    node_type *const old = node_.exchange(node, std::memory_order_seq_cst);
    if (old != nullptr) {
      RELOCO_UNSAFE("the exchange unlinked old, and only one exchange returns it") { collector_.retire(*old); }
    }
  }

  const epoch_collector &collector_;
  mutable sync_atomic<node_type *> node_{nullptr};
};

inline detail::epoch_participant::epoch_participant(const epoch_collector &collector) noexcept : collector_(collector) {
  collector.add(*this);
}

inline detail::epoch_participant::~epoch_participant() {
  RELOCO_ASSERT(guards_.get() == 0, "epoch_thread destroyed before one of its guards");
  collector_.remove(*this);
}

inline void detail::epoch_participant::enter() const noexcept {
  const std::size_t guards = guards_.get();
  if (guards == 0) {
    const std::size_t now = collector_.epoch_.load(std::memory_order_seq_cst);
    pinned_.store(now * 2 + 1, std::memory_order_seq_cst);
  }
  guards_.set(guards + 1);
}

inline void detail::epoch_participant::leave() const noexcept {
  const std::size_t guards = guards_.get() - 1;
  guards_.set(guards);
  if (guards == 0) {
    pinned_.store(0, std::memory_order_seq_cst);
  }
}

inline result<epoch_thread> epoch_collector::try_register() const & noexcept {
  auto participant = unique_ptr<detail::epoch_participant>::try_allocate(alloc_, *this);
  if (!participant) {
    return reloco::unexpected(participant.error());
  }
  return epoch_thread(std::move(*participant));
}

template <>
struct RELOCO_UNSAFE("what it frees was in an epoch_ptr, whose T is Send") is_send<epoch_collector> : std::true_type {};
template <>
struct RELOCO_UNSAFE("its lists change under a lock, and its epoch is atomic")
    is_sync<epoch_collector> : std::true_type {};
template <>
struct RELOCO_UNSAFE("the participant's count is used only through the handle, which one thread has at a time")
    is_send<epoch_thread> : std::true_type {};
template <> struct is_sync<epoch_thread> : std::false_type {};
template <> struct is_send<epoch_pin> : std::false_type {};
template <> struct is_sync<epoch_pin> : std::false_type {};
template <typename T>
struct RELOCO_UNSAFE("it owns a T, and its collector is Sync")
    is_send<epoch_ptr<T>> : std::bool_constant<is_send_v<T> && is_sync_v<T>> {};
template <typename T>
struct RELOCO_UNSAFE("the pointer is atomic, and what it pointed to is freed only when no thread can read it")
    is_sync<epoch_ptr<T>> : std::bool_constant<is_send_v<T> && is_sync_v<T>> {};

} // namespace reloco
