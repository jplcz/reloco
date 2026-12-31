// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file undo_log.hpp
 * @brief Trying something and going back: `undo_log` keeps what is needed to undo changes, and `undo_vector` is a
 * vector that can return to an earlier state.
 *
 * @code
 * reloco::undo_vector<type_id> types(alloc);
 * const auto before = types.snapshot();
 * auto ok = types.try_set(3, guess);
 * if (fits()) types.commit(before);
 * else types.roll_back(before);                    // all as it was, also what was added
 *
 * // Any other structure: say what undoes a change, before making it.
 * struct change { std::uint32_t node, old_parent; };
 * reloco::undo_log<change> log(alloc);
 * RELOCO_RETURN_IF_ERROR(log.try_record({node, parent[node]}));
 * parent[node] = other;
 * log.roll_back(start, [&](const change &c) noexcept { parent[c.node] = c.old_parent; });
 * @endcode
 *
 * Snapshots are inside of each other: each ends by `commit` or `roll_back` before the ones around it. While there are
 * none nothing is recorded, so changes cost nothing then.
 */

#include "default_allocator.hpp"
#include "detail/assert.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "span.hpp"
#include "vector.hpp"

#include <cstddef>
#include <type_traits>
#include <utility>

namespace reloco {

/** @brief A state to which an `undo_log` can go back. */
class undo_snapshot {
public:
  undo_snapshot(const undo_snapshot &) = default;
  undo_snapshot &operator=(const undo_snapshot &) = default;

private:
  template <typename> friend class undo_log;
  undo_snapshot(std::size_t size, std::size_t depth) noexcept : size_(size), depth_(depth) {}
  std::size_t size_;
  std::size_t depth_;
};

/** @brief What undoes the changes since the first open snapshot, the newest last. Move-only. */
template <typename Change> class RELOCO_OWNER undo_log {
public:
  explicit undo_log(allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept : changes_(alloc) {}

  /** @brief Begins to record. */
  [[nodiscard]] undo_snapshot snapshot() noexcept {
    ++depth_;
    return undo_snapshot(changes_.size(), depth_);
  }
  /** @brief Whether there is a snapshot, and changes are recorded. */
  [[nodiscard]] bool recording() const noexcept { return depth_ != 0; }
  /** @brief Keeps what undoes a change, which is to be made after that; does nothing if there is no snapshot. */
  [[nodiscard]] result<void> try_record(Change change) noexcept {
    return depth_ == 0 ? result<void>() : changes_.try_push_back(std::move(change));
  }
  /** @brief Ends the innermost snapshot, which has to be @p s, and calls `undo(change)` for all changes since, the
   * newest first. */
  template <typename Undo> void roll_back(undo_snapshot s, Undo &&undo) noexcept {
    static_assert(std::is_nothrow_invocable_v<Undo &, const Change &>, "undo_log: undoing must not fail");
    end(s);
    while (changes_.size() > s.size_) {
      const Change last = std::move(changes_[changes_.size() - 1]);
      changes_.pop_back();
      undo(last);
    }
  }
  /** @brief Ends the innermost snapshot, which has to be @p s, and keeps the changes; those around it can still undo
   * them. */
  void commit(undo_snapshot s) noexcept {
    end(s);
    if (depth_ == 0) {
      changes_.clear();
    }
  }
  /** @brief How many changes can be undone. */
  [[nodiscard]] std::size_t size() const noexcept { return changes_.size(); }

private:
  void end(undo_snapshot s) noexcept {
    RELOCO_ASSERT(depth_ != 0 && s.depth_ == depth_ && s.size_ <= changes_.size(),
                  "undo_log: this is not the innermost snapshot");
    --depth_;
  }
  vector<Change> changes_;
  std::size_t depth_{0};
};

/** @brief A vector that can go back to an earlier state; see the file comment. Move-only. */
template <typename T> class RELOCO_OWNER undo_vector {
  static_assert(std::is_nothrow_copy_constructible_v<T>, "undo_vector: T must be copied without failing");

public:
  explicit undo_vector(allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept
      : items_(alloc), log_(alloc) {}

  [[nodiscard]] const T &operator[](std::size_t i) const & noexcept RELOCO_LIFETIMEBOUND { return items_[i]; }
  const T &operator[](std::size_t i) const && = delete;
  [[nodiscard]] std::size_t size() const noexcept { return items_.size(); }
  [[nodiscard]] bool empty() const noexcept { return items_.size() == 0; }
  [[nodiscard]] span<const T> as_span() const & noexcept RELOCO_LIFETIMEBOUND { return span<const T>(items_); }
  span<const T> as_span() const && = delete;

  /** @brief Changes an element, which has to be there. After an error nothing has changed, as with the others. */
  [[nodiscard]] result<void> try_set(std::size_t i, T value) noexcept {
    RELOCO_RETURN_IF_ERROR(log_.try_record(change{change::kind::set, i, T(items_[i])}));
    items_[i] = std::move(value);
    return {};
  }
  [[nodiscard]] result<void> try_push_back(T value) noexcept {
    RELOCO_RETURN_IF_ERROR(items_.try_push_back(T(value)));
    const auto done = log_.try_record(change{change::kind::added, items_.size() - 1, std::move(value)});
    if (!done) {
      items_.pop_back();
    }
    return done;
  }

  [[nodiscard]] undo_snapshot snapshot() noexcept { return log_.snapshot(); }
  /** @brief As it was when the innermost snapshot was made, which has to be @p s. */
  void roll_back(undo_snapshot s) noexcept {
    vector<T> &items = items_;
    log_.roll_back(s, [&items](const change &c) noexcept {
      if (c.what == change::kind::added) {
        items.pop_back();
      } else {
        items[c.at] = c.old;
      }
    });
  }
  void commit(undo_snapshot s) noexcept { log_.commit(s); }

private:
  struct change {
    enum class kind : unsigned char { set, added };
    kind what;
    std::size_t at;
    T old;
  };
  vector<T> items_;
  undo_log<change> log_;
};

} // namespace reloco
