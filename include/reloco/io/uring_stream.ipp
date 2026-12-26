// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

#include "uring_stream.hpp"

#include <new>

#include <sys/mman.h>
#include <unistd.h>

namespace reloco::io {

// ---- uring_buffer ----

RELOCO_API span<const std::byte> uring_buffer::bytes() const & noexcept {
  if (!pool_) {
    return {};
  }
  RELOCO_UNSAFE("this holds the buffer, whose first size_ bytes the kernel filled; the pool outlives this") {
    return {pool_->data(index_), size_};
  }
}

RELOCO_API span<std::byte> uring_buffer::bytes_mut() & noexcept {
  if (!pool_) {
    return {};
  }
  RELOCO_UNSAFE("this holds the buffer alone, whose first size_ bytes the kernel filled; the pool outlives this") {
    return {pool_->data(index_), size_};
  }
}

RELOCO_API void uring_buffer::release() noexcept {
  if (pool_) {
    RELOCO_UNSAFE("pool_ is the pool the buffer is from, which outlives this") { pool_->give_back(index_); }
    pool_ = nullptr;
    size_ = 0;
  }
}

// ---- uring_buffer_pool ----

namespace detail {
/** @brief @p n rounded up to a multiple of @p to, a power of two. */
[[nodiscard]] constexpr std::size_t uring_round_up(std::size_t n, std::size_t to) noexcept {
  return (n + to - 1U) & ~(to - 1U);
}
} // namespace detail

RELOCO_API result<void> uring_buffer_pool::open_on(const detail::uring_ring &ring,
                                                   std::atomic<std::uint16_t> &next_group, std::size_t count,
                                                   std::size_t size) noexcept {
  if (ring_) {
    return reloco::unexpected(error::busy);
  }
  constexpr std::size_t max_total = ~std::size_t{0} / 4U;
  if (count == 0 || count > 32768 || (count & (count - 1U)) != 0 || size == 0 || size > 0x7FFFF000U ||
      size > max_total / count) {
    return reloco::unexpected(error::invalid_argument);
  }
  const auto page = static_cast<std::size_t>(::sysconf(_SC_PAGESIZE));
  notes_at_ = count * sizeof(io_uring_buf);
  buffers_at_ = detail::uring_round_up(notes_at_ + count * sizeof(note), page);
  map_size_ = detail::uring_round_up(buffers_at_ + count * size, page);
  RELOCO_UNSAFE("a new private mapping of map_size_ bytes; the ring of free buffers starts it, aligned to a page, and "
                "the notes, of a type whose alignment divides a ring entry's size, follow. close() unmaps it, after "
                "taking the ring back from the kernel") {
    static_assert(sizeof(io_uring_buf) % alignof(note) == 0);
    void *map = ::mmap(nullptr, map_size_, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (map == MAP_FAILED) {
      return reloco::unexpected(detail::posix::last_error());
    }
    map_ = static_cast<std::byte *>(map);
    for (std::size_t i = 0; i < count; ++i) {
      ::new (static_cast<void *>(map_ + notes_at_ + i * sizeof(note))) note{0, 0};
    }

    io_uring_buf_reg reg{};
    reg.ring_addr = reinterpret_cast<std::uintptr_t>(map_);
    reg.ring_entries = static_cast<std::uint32_t>(count);
    result<void> enrolled = reloco::unexpected(error::already_exists);
    // Numbers come round after 65536 pools: skip the ones still in use.
    for (unsigned tries = 0; !enrolled && enrolled.error() == error::already_exists && tries < 65536U; ++tries) {
      reg.bgid = next_group.fetch_add(1, std::memory_order_relaxed);
      enrolled = ring.enroll(IORING_REGISTER_PBUF_RING, &reg, 1);
    }
    if (!enrolled) {
      (void)::munmap(map_, map_size_);
      map_ = nullptr;
      return reloco::unexpected(enrolled.error() == error::invalid_argument ? error::unsupported_operation
                                                                            : enrolled.error());
    }
    group_ = reg.bgid;
    ring_ = std::addressof(ring);
    count_ = count;
    size_ = size;
    tail_ = 0;
    for (std::size_t i = 0; i < count; ++i) {
      push(static_cast<std::uint16_t>(i));
    }
  }
  return {};
}

RELOCO_API void uring_buffer_pool::close() noexcept {
  if (!ring_) {
    return;
  }
  RELOCO_ASSERT(in_use() == 0, "io: uring_buffer_pool closed while a uring_buffer of it lives");
  RELOCO_UNSAFE("ring_ is the ring open_on captured, which outlives the pool; reg is a live local; the mapping is the "
                "one open_on made, which neither the kernel nor a uring_buffer uses any more") {
    if (ring_->is_open()) {
      io_uring_buf_reg reg{};
      reg.bgid = group_;
      (void)ring_->enroll(IORING_UNREGISTER_PBUF_RING, &reg, 1);
    }
    (void)::munmap(map_, map_size_);
  }
  map_ = nullptr;
  ring_ = nullptr;
  count_ = 0;
  size_ = 0;
}

RELOCO_API std::byte *uring_buffer_pool::data(std::uint16_t index) const noexcept {
  RELOCO_UNSAFE("index is below count_, so the buffer is inside the mapping") {
    return map_ + buffers_at_ + index * size_;
  }
}

RELOCO_API uring_buffer_pool::note &uring_buffer_pool::note_of(std::uint16_t index) const noexcept {
  RELOCO_UNSAFE("index is below count_, and open_on made a note at each of these places") {
    return *std::launder(static_cast<note *>(static_cast<void *>(map_ + notes_at_ + index * sizeof(note))));
  }
}

RELOCO_API void uring_buffer_pool::push(std::uint16_t index) const noexcept {
  RELOCO_UNSAFE("the ring has room for all count_ buffers, and the kernel reads an entry only once the tail has passed "
                "it. The tail shares the place of the first entry's resv, which is why entries are written by field") {
    auto *entries = static_cast<io_uring_buf *>(static_cast<void *>(map_));
    io_uring_buf &entry = entries[tail_ & (count_ - 1U)];
    entry.addr = reinterpret_cast<std::uintptr_t>(data(index));
    entry.len = static_cast<std::uint32_t>(size_);
    entry.bid = index;
    ++tail_;
    static_assert(sizeof(std::atomic<std::uint16_t>) == sizeof(entries->resv) &&
                  std::atomic<std::uint16_t>::is_always_lock_free);
    static_cast<std::atomic<std::uint16_t> *>(static_cast<void *>(&entries->resv))
        ->store(tail_, std::memory_order_release);
  }
}

RELOCO_API void uring_buffer_pool::give_back(std::uint16_t index) const noexcept {
  const detail::lock_holder<posix_sync::mutex> g(lock_);
  RELOCO_UNSAFE("lock_ is held") { push(index); }
  in_use_.fetch_sub(1, std::memory_order_relaxed);
}

// ---- uring_receive_queue ----

namespace detail {

RELOCO_API uring_stream_request uring_receive_queue::request() const noexcept {
  uring_stream_request q{IORING_OP_RECV, fd_, flags_, uring_extras()};
  q.extras.priority = IORING_RECV_MULTISHOT;
  q.extras.entry_flags = IOSQE_BUFFER_SELECT;
  RELOCO_UNSAFE("pool_ is the constructor's pool, which outlives the queue") { q.extras.buffer_group = pool_->group_; }
  return q;
}

RELOCO_API bool uring_receive_queue::push(const uring_completion &c) noexcept {
  if ((c.flags & IORING_CQE_F_BUFFER) == 0U) {
    ended_ = ended_ || c.res == 0;
    return true;
  }
  const auto index = static_cast<std::uint16_t>(c.flags >> IORING_CQE_BUFFER_SHIFT);
  RELOCO_UNSAFE("pool_ is the constructor's pool, which outlives the queue; the kernel has just taken buffer index "
                "for this request, and last_ is in this queue") {
    pool_->taken(index);
    if (c.res < 0) {
      pool_->give_back(index);
      return true;
    }
    pool_->note_of(index) = uring_buffer_pool::note{static_cast<std::uint32_t>(c.res), 0};
    if (count_ == 0) {
      first_ = index;
    } else {
      pool_->note_of(last_).next = index;
    }
  }
  last_ = index;
  ++count_;
  return true; // at most as many as the pool has buffers
}

RELOCO_API bool uring_receive_queue::passed(const uring_completion &c) const noexcept {
  RELOCO_UNSAFE("pool_ is the constructor's pool, which outlives the queue") {
    return c.res == -ENOBUFS && pool_->in_use() < pool_->buffer_count();
  }
}

RELOCO_API uring_buffer uring_receive_queue::pop() noexcept {
  if (count_ == 0) {
    ended_ = false; // the next request says so again
    return uring_buffer();
  }
  RELOCO_UNSAFE("pool_ is the constructor's pool, which outlives the queue and the buffer; first_ is in this queue") {
    const uring_buffer_pool::note n = pool_->note_of(first_);
    const std::uint16_t index = first_;
    first_ = n.next;
    --count_;
    return uring_buffer(*pool_, index, n.size);
  }
}

} // namespace detail

} // namespace reloco::io
