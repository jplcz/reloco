// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause
#pragma once

/** @file quic_buffers.hpp
 * @brief Both ends of a stream of `quic.hpp`: what came in any order, and what is kept until it is acknowledged. */

#include "../array.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../span.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco::quic::detail {

/** @brief Numbers from `begin` up to but not `end`. */
struct range {
  std::uint64_t begin{0};
  std::uint64_t end{0};
};

/** @brief Up to @p N ranges in order that do not touch. */
template <std::size_t N> class range_set {
public:
  [[nodiscard]] std::size_t size() const noexcept { return size_; }
  [[nodiscard]] bool empty() const noexcept { return size_ == 0; }
  [[nodiscard]] range operator[](std::size_t i) const noexcept { return ranges_[i]; }
  void clear() noexcept { size_ = 0; }

  [[nodiscard]] bool has(std::uint64_t v) const noexcept {
    for (const range &r : ranges_.as_span().first(size_)) {
      if (v >= r.begin && v < r.end) {
        return true;
      }
    }
    return false;
  }
  /** @brief False if that would be one too many; nothing changes then. */
  [[nodiscard]] bool add(range r) noexcept {
    if (r.begin >= r.end) {
      return true;
    }
    std::size_t from = 0;
    while (from < size_ && ranges_[from].end < r.begin) {
      ++from;
    }
    std::size_t to = from;
    while (to < size_ && ranges_[to].begin <= r.end) {
      r.begin = ranges_[to].begin < r.begin ? ranges_[to].begin : r.begin;
      r.end = ranges_[to].end > r.end ? ranges_[to].end : r.end;
      ++to;
    }
    if (from == to) {
      if (size_ == N) {
        return false;
      }
      for (std::size_t i = size_; i > from; --i) {
        ranges_[i] = ranges_[i - 1U];
      }
      ++size_;
    } else {
      for (std::size_t i = to; i < size_; ++i) {
        ranges_[from + 1U + (i - to)] = ranges_[i];
      }
      size_ -= to - from - 1U;
    }
    ranges_[from] = r;
    return true;
  }
  /** @brief The same, but if there is no place, a neighbour grows over the gap. */
  void add_or_cover(range r) noexcept {
    if (!add(r) && size_ != 0) {
      std::size_t i = 0;
      while (i + 1U < size_ && ranges_[i].end < r.begin) {
        ++i;
      }
      (void)add(
          {ranges_[i].begin < r.begin ? ranges_[i].begin : r.begin, ranges_[i].end > r.end ? ranges_[i].end : r.end});
    }
  }
  void remove_below(std::uint64_t v) noexcept {
    std::size_t kept = 0;
    for (std::size_t i = 0; i < size_; ++i) {
      if (ranges_[i].end > v) {
        ranges_[kept] = {ranges_[i].begin < v ? v : ranges_[i].begin, ranges_[i].end};
        ++kept;
      }
    }
    size_ = kept;
  }
  /** @brief Without the lowest one. */
  void drop_first() noexcept {
    if (size_ != 0) {
      remove_below(ranges_[0].end);
    }
  }

private:
  array<range, N> ranges_{};
  std::size_t size_{0};
};

/** @brief What came of a stream. */
class RELOCO_POINTER receive_half {
public:
  receive_half() noexcept = default;
  explicit receive_half(span<std::byte> room RELOCO_LIFETIMEBOUND) noexcept : room_(room) {}

  /** @brief How far the other side may send. */
  [[nodiscard]] std::uint64_t limit() const noexcept { return base_ + room_.size(); }
  [[nodiscard]] std::uint64_t base() const noexcept { return base_; }
  /** @brief The highest number that came, and one. */
  [[nodiscard]] std::uint64_t highest() const noexcept { return highest_; }

  /** @brief False if there are too many gaps: it has to come again. Nothing may be beyond `limit`. */
  [[nodiscard]] bool put(std::uint64_t offset, span<const std::byte> data) noexcept {
    if (offset > limit() || data.size() > limit() - offset) {
      return false;
    }
    const std::uint64_t end = offset + data.size();
    if (end > base_) {
      const std::uint64_t from = offset < base_ ? base_ : offset;
      if (!came_.add({from, end})) {
        return false;
      }
      room_.subspan(static_cast<std::size_t>(from - base_))
          .first(static_cast<std::size_t>(end - from))
          .copy_from(data.last(static_cast<std::size_t>(end - from)));
    }
    highest_ = end > highest_ ? end : highest_;
    return true;
  }
  /** @brief What can be read. */
  [[nodiscard]] span<const std::byte> ready() const noexcept {
    const bool begins = !came_.empty() && came_[0].begin == base_;
    return room_.first(begins ? static_cast<std::size_t>(came_[0].end - base_) : 0U);
  }
  void consume(std::size_t n) noexcept {
    const std::size_t have = ready().size();
    n = n < have ? n : have;
    const std::size_t used = static_cast<std::size_t>(highest_ - base_);
    if (n != 0) {
      room_.copy_within(n, used - n, 0);
      base_ += n;
      came_.remove_below(base_);
    }
  }

private:
  span<std::byte> room_{};
  std::uint64_t base_{0};
  std::uint64_t highest_{0};
  range_set<16> came_{};
};

/** @brief What is sent of a stream, and kept until it has arrived. */
class RELOCO_POINTER send_half {
public:
  struct RELOCO_POINTER piece {
    std::uint64_t offset{0};
    span<const std::byte> data{};
    bool end{false};
  };

  send_half() noexcept = default;
  explicit send_half(span<std::byte> room RELOCO_LIFETIMEBOUND) noexcept : room_(room) {}

  /** @brief How much there is room for. */
  [[nodiscard]] std::size_t free() const noexcept { return room_.size() - size_; }
  [[nodiscard]] bool ended() const noexcept { return ended_; }
  /** @brief Everything has arrived, with its end. */
  [[nodiscard]] bool done() const noexcept { return ended_ && end_arrived_ && size_ == 0; }
  /** @brief The highest number that was sent, and one. */
  [[nodiscard]] std::uint64_t sent() const noexcept { return next_; }

  [[nodiscard]] std::size_t write(span<const std::byte> data, bool end) noexcept {
    if (ended_) {
      return 0;
    }
    const std::size_t n = data.size() < free() ? data.size() : free();
    room_.subspan(size_).first(n).copy_from(data.first(n));
    size_ += n;
    ended_ = end && n == data.size();
    end_due_ = ended_;
    return n;
  }
  /** @brief Whether `take` has something, when nothing at or above @p limit may be sent. */
  [[nodiscard]] bool wants(std::uint64_t limit) const noexcept {
    return !lost_.empty() || (next_ < base_ + size_ && next_ < limit) || (end_due_ && next_ == base_ + size_);
  }
  /** @brief The next @p most bytes to send: first what was lost. */
  [[nodiscard]] piece take(std::size_t most, std::uint64_t limit) noexcept {
    piece p;
    if (!lost_.empty()) {
      const range r = lost_[0];
      const std::uint64_t n = r.end - r.begin < most ? r.end - r.begin : most;
      p.offset = r.begin;
      p.data = view(r.begin, static_cast<std::size_t>(n));
      lost_.remove_below(r.begin + n);
    } else {
      const std::uint64_t end = base_ + size_ < limit ? base_ + size_ : limit;
      const std::uint64_t left = end > next_ ? end - next_ : 0U;
      const std::uint64_t n = left < most ? left : most;
      p.offset = next_;
      p.data = view(next_, static_cast<std::size_t>(n));
      next_ += n;
    }
    p.end = ended_ && p.offset + p.data.size() == base_ + size_;
    end_due_ = end_due_ && !p.end;
    return p;
  }
  void arrived(range r, bool end) noexcept {
    end_arrived_ = end_arrived_ || end;
    r.begin = r.begin < base_ ? base_ : r.begin;
    if (!arrived_.add(r)) {
      lost_.add_or_cover(r); // no place to remember it: once more
      return;
    }
    if (!arrived_.empty() && arrived_[0].begin == base_) {
      const auto n = static_cast<std::size_t>(arrived_[0].end - base_);
      room_.copy_within(n, size_ - n, 0);
      size_ -= n;
      base_ += n;
      arrived_.remove_below(base_);
      lost_.remove_below(base_);
    }
  }
  void lost(range r, bool end) noexcept {
    end_due_ = end_due_ || (end && !end_arrived_);
    r.begin = r.begin < base_ ? base_ : r.begin;
    // Without the parts that came by another packet.
    for (std::size_t i = 0; i < arrived_.size() && r.begin < r.end; ++i) {
      const range a = arrived_[i];
      if (a.end <= r.begin || a.begin >= r.end) {
        continue;
      }
      lost_.add_or_cover({r.begin, a.begin});
      r.begin = a.end;
    }
    lost_.add_or_cover(r);
  }
  /** @brief Everything from the start again, as after a retry. */
  void again() noexcept {
    lost_.clear();
    next_ = base_;
    end_due_ = ended_;
  }

private:
  [[nodiscard]] span<const std::byte> view(std::uint64_t from, std::size_t n) const noexcept {
    return room_.subspan(static_cast<std::size_t>(from - base_)).first(n);
  }

  span<std::byte> room_{};
  std::uint64_t base_{0}; // of what is in the room
  std::size_t size_{0};
  std::uint64_t next_{0}; // not sent yet
  range_set<16> arrived_{};
  range_set<8> lost_{};
  bool ended_{false};
  bool end_due_{false};
  bool end_arrived_{false};
};

} // namespace reloco::quic::detail
