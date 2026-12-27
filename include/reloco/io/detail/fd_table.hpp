// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file fd_table.hpp
 * @brief The watch table behind `poll_platform` and `select_platform`: a fixed array of (descriptor, interest,
 * watch) entries in the reactor, rebuilt into the kernel's format on every wait. Removal swaps the last entry
 * into the hole, so the table stays dense; each watch remembers its slot.
 */

#include "../../array.hpp"
#include "../../error.hpp"
#include "../../value_ptr.hpp"
#include "../events.hpp"
#include "../reactor.hpp"

#include <cstddef>

namespace reloco::io::detail {

/** @brief Per-watch state for table platforms: where the watch sits. The table reaches it until the watch leaves. */
struct RELOCO_PIN_LINK fd_slot {
  static constexpr std::size_t none = ~std::size_t{0};
  std::size_t index{none};

  fd_slot() noexcept = default;
  fd_slot(const fd_slot &) = delete;
  fd_slot &operator=(const fd_slot &) = delete;
  ~fd_slot() { RELOCO_ASSERT(index == none, "io: a watch destroyed while the table still has it"); }
};

template <std::size_t Capacity> class fd_table {
public:
  static_assert(Capacity > 0, "io: a watch table needs room for one watch");

  struct RELOCO_POINTER entry {
    int fd{-1};
    interest wanted{};
    bool enabled{false};
    bool oneshot{false};
    value_ptr<watch_base> watch{};
    value_ptr<fd_slot> slot{};
  };

  template <typename Watch> [[nodiscard]] result<void> add(Watch &w, int fd, interest what, trigger how) noexcept {
    if (how == trigger::edge) {
      return reloco::unexpected(error::unsupported_operation); // poll and select only know levels
    }
    if (count_ == Capacity) {
      return reloco::unexpected(error::capacity_exceeded);
    }

    // Everything done through w comes before the table keeps pointers to it.
    fd_slot &slot = w.platform_data();
    slot.index = count_;
    entry &e = entries_[count_++];
    e.fd = fd;
    e.wanted = what;
    e.enabled = true;
    e.oneshot = how == trigger::oneshot;
    e.slot = std::addressof(slot);
    e.watch = std::addressof(static_cast<watch_base &>(w));
    return {};
  }

  [[nodiscard]] result<void> modify(const fd_slot &slot, interest what, trigger how) noexcept {
    if (how == trigger::edge) {
      return reloco::unexpected(error::unsupported_operation);
    }
    entry &e = at(slot);
    e.wanted = what;
    e.enabled = true;
    e.oneshot = how == trigger::oneshot;
    return {};
  }

  void remove(fd_slot &slot) noexcept {
    if (slot.index == fd_slot::none) {
      return;
    }
    const std::size_t i = slot.index;
    const std::size_t last = --count_;
    if (i != last) {

      const entry moved = entries_[last]; // i != last, but the copy keeps the two element accesses apart
      entries_[i] = moved;
      RELOCO_UNSAFE(
          "entries_[i] now holds the moved entry, whose slot points at the live fd_slot of a registered watch") {
        entries_[i].slot->index = i;
      }
    }
    entries_[last] = entry{};
    slot.index = fd_slot::none;
  }

  /** @brief Reports @p events for entry @p i; a oneshot entry stops being asked for until `modify`. */
  void deliver(std::size_t i, io_events events) noexcept {

    entry &e = entries_[i];
    if (events.empty() || !e.enabled) {
      return;
    }
    if (e.oneshot) {
      e.enabled = false;
    }
    RELOCO_UNSAFE("e is enabled, so e.watch is a registered watch, alive until it is removed from this table") {
      e.watch->deliver(events);
    }
  }

  [[nodiscard]] std::size_t size() const noexcept { return count_; }
  /** @brief The @p i th watch, `i < size()`. */
  [[nodiscard]] const entry &entry_at(std::size_t i) const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(i < count_, "io: watch table index out of range");
    return entries_[i];
  }
  const entry &entry_at(std::size_t) const && = delete;

private:
  [[nodiscard]] entry &at(const fd_slot &slot) & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(slot.index < count_, "io: watch is not in the table");
    return entries_[slot.index];
  }

  array<entry, Capacity> entries_{};
  std::size_t count_{0};
};

} // namespace reloco::io::detail
