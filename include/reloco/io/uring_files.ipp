// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

#include "uring_files.hpp"

namespace reloco::io {

RELOCO_API void uring_file::reset() noexcept {
  if (table_) {
    RELOCO_UNSAFE("table_ is the table this slot was taken from, which outlives it") { table_->remove(index_); }
    table_ = nullptr;
  }
}

RELOCO_API result<void> uring_file_table::open_on(const detail::uring_ring &ring, unsigned slots) noexcept {
  if (ring_) {
    return reloco::unexpected(error::busy);
  }
  if (slots == 0 || slots > max_files) {
    return reloco::unexpected(error::invalid_argument);
  }
  io_uring_rsrc_register how{};
  how.nr = slots;
  how.flags = IORING_RSRC_REGISTER_SPARSE;
  RELOCO_UNSAFE("how is a live local; for this operation the count is its size") {
    if (auto r = ring.enroll(IORING_REGISTER_FILES2, &how, sizeof(how)); !r) {
      return reloco::unexpected(r.error() == error::invalid_argument ? error::unsupported_operation : r.error());
    }
  }
  ring_ = std::addressof(ring);
  slots_ = slots;
  return {};
}

RELOCO_API void uring_file_table::close() noexcept {
  if (!ring_) {
    return;
  }
  for (const std::uint64_t word : used_.words) {
    RELOCO_ASSERT(word == 0, "io: uring_file_table closed while a uring_file of it lives");
  }
  RELOCO_UNSAFE("ring_ is the ring open_on captured, which outlives the table; the operation takes no argument") {
    if (ring_->is_open()) {
      (void)ring_->enroll(IORING_UNREGISTER_FILES, nullptr, 0);
    }
  }
  ring_ = nullptr;
  slots_ = 0;
}

RELOCO_API result<void> uring_file_table::put(unsigned index, int fd) const noexcept {
  io_uring_files_update update{};
  update.offset = index;
  RELOCO_UNSAFE("fd and update are live locals the call only reads; ring_ is the ring open_on captured, which outlives "
                "the table") {
    update.fds = reinterpret_cast<std::uintptr_t>(&fd);
    return ring_->enroll(IORING_REGISTER_FILES_UPDATE, &update, 1);
  }
}

RELOCO_API result<uring_file> uring_file_table::add(int fd) const noexcept {
  if (!ring_) {
    return reloco::unexpected(error::not_initialized);
  }
  if (fd < 0) {
    return reloco::unexpected(error::bad_file_descriptor);
  }
  const detail::lock_holder<posix_sync::mutex> g(lock_);
  for (unsigned index = 0; index < slots_; ++index) {
    std::uint64_t &word = used_.words[index / word_bits];
    const std::uint64_t bit = std::uint64_t{1} << (index % word_bits);
    if (word == ~std::uint64_t{0}) {
      index |= word_bits - 1U; // the whole word is taken
      continue;
    }
    if ((word & bit) == 0) {
      if (auto r = put(index, fd); !r) {
        return reloco::unexpected(r.error());
      }
      word |= bit;
      return uring_file(*this, index);
    }
  }
  return reloco::unexpected(error::capacity_exceeded);
}

RELOCO_API void uring_file_table::remove(unsigned index) const noexcept {
  const detail::lock_holder<posix_sync::mutex> g(lock_);
  (void)put(index, -1); // empties the slot; a request in progress keeps the file
  used_.words[index / word_bits] &= ~(std::uint64_t{1} << (index % word_bits));
}

} // namespace reloco::io
