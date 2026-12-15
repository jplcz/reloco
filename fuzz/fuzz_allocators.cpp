// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

// The allocator backends driven through allocator_ref by fuzzer-chosen allocate/deallocate/reallocate/
// expand_in_place sequences.
//
// Input: [backend] then operations of four bytes each: [opcode] [size low] [size high] [argument]. Opcode bit 7
// makes the upstream allocator's next allocation fail. Backends: tlsf_allocator over a fixed pool, tlsf_allocator
// growing from an upstream, pool_allocator, bucket_allocator, arena_allocator, stack_allocator, malloc_allocator
// (4 KiB arenas from an upstream), the process heap (heap_allocator), and deferred_allocator (refusing everything
// before it is bound, then forwarding to an upstream).
//
// Every live block is filled with its own byte pattern. Checked: a block is at least the size asked for and
// aligned as asked; live blocks never overlap; their contents survive every other operation; reallocate keeps the
// common prefix; expand_in_place keeps the block where it is. At the end every block is freed, the backend is
// destroyed, and nothing is left allocated from the upstream. For TLSF over a fixed pool, freeing everything must
// coalesce the pool again: the largest block that fit at the start fits again at the end.

#include "fuzz_alloc.hpp"

#include <reloco/arena_allocator.hpp>
#include <reloco/bucket_allocator.hpp>
#include <reloco/deferred_allocator.hpp>
#include <reloco/heap_allocator.hpp>
#include <reloco/malloc_allocator.hpp>
#include <reloco/pool_allocator.hpp>
#include <reloco/stack_allocator.hpp>
#include <reloco/tlsf_allocator.hpp>

#include <algorithm>
#include <cstring>

namespace {

using reloco::allocator_ref;
using reloco::mem_block;
using reloco_fuzz::alloc_state;
using reloco_fuzz::input;

reloco::allocator<reloco_fuzz::failing_allocator_tag> upstream;

constexpr std::size_t max_live = 64;
constexpr std::size_t pool_bytes = 64 * 1024;

RELOCO_BEGIN_UNSAFE_BUFFER_USAGE

struct live_block {
  std::byte *ptr = nullptr;
  std::size_t size = 0; ///< As the allocator reported it: usable, and what deallocate is given.
  std::uint8_t tag = 0;
};

std::byte pattern(std::uint8_t tag, std::size_t i) noexcept {
  return static_cast<std::byte>(tag ^ static_cast<std::uint8_t>(i * 131U));
}

void fill(const live_block &b, std::size_t from = 0) {
  for (std::size_t i = from; i < b.size; ++i) {
    b.ptr[i] = pattern(b.tag, i);
  }
}

void verify(const live_block &b, std::size_t upto) {
  for (std::size_t i = 0; i < upto && i < b.size; ++i) {
    RELOCO_FUZZ_CHECK(b.ptr[i] == pattern(b.tag, i));
  }
}

/** @brief Whether @p a shares a byte with [p, p + n). An empty block owns no bytes, so it overlaps nothing (a stack
 * or arena hands out a zero-byte block at its top, and growing the block below in place then covers that pointer). */
bool overlaps(const live_block &a, const std::byte *p, std::size_t n) {
  return a.size != 0 && n != 0 && a.ptr < p + n && p < a.ptr + a.size;
}

void check_fresh(const std::vector<live_block> &live, std::size_t skip, const std::byte *p, std::size_t n) {
  for (std::size_t i = 0; i < live.size(); ++i) {
    if (i != skip) {
      RELOCO_FUZZ_CHECK(!overlaps(live[i], p, n));
    }
  }
}

/** @brief The largest power-of-two-stepped size @p a can allocate right now (freed again before returning). */
std::size_t largest_block(allocator_ref a) {
  std::size_t lo = 0;
  std::size_t hi = pool_bytes;
  while (lo < hi) {
    const std::size_t mid = lo + (hi - lo + 1) / 2;
    auto b = a.allocate(mid, alignof(std::max_align_t));
    if (b) {
      a.deallocate(b->ptr, b->size);
      lo = mid;
    } else {
      hi = mid - 1;
    }
  }
  return lo;
}

void run(allocator_ref a, input &in, bool check_coalescing) {
  const std::size_t largest_at_start = check_coalescing ? largest_block(a) : 0;
  std::vector<live_block> live;
  std::uint8_t next_tag = 1;
  std::size_t steps = 0;

  while (in.size() >= 4) {
    const std::uint8_t op = in.take_byte();
    const std::size_t size = in.take_u16() % 6000U;
    const std::uint8_t arg = in.take_byte();
    alloc_state.fail_next = (op & 0x80U) != 0;
    switch (op % 6U) {
    case 0:
    case 1: {
      if (live.size() >= max_live) {
        break;
      }
      const std::size_t alignment = std::size_t{1} << (arg % 9U); // 1..256
      auto b = a.allocate(size, alignment);
      if (!b) {
        break;
      }
      RELOCO_FUZZ_CHECK(b->size >= size);
      RELOCO_FUZZ_CHECK(reinterpret_cast<std::uintptr_t>(b->ptr) % alignment == 0);
      auto *p = static_cast<std::byte *>(b->ptr);
      check_fresh(live, live.size(), p, b->size);
      live.push_back({p, b->size, next_tag++});
      fill(live.back());
      break;
    }
    case 2:
      if (!live.empty()) {
        const std::size_t i = arg % live.size();
        verify(live[i], live[i].size);
        a.deallocate(live[i].ptr, live[i].size);
        live.erase(live.begin() + static_cast<std::ptrdiff_t>(i));
      }
      break;
    case 3:
      if (!live.empty() && a.can_reallocate()) {
        const std::size_t i = arg % live.size();
        auto b = a.reallocate(live[i].ptr, live[i].size, size, alignof(std::max_align_t));
        if (!b) {
          verify(live[i], live[i].size); // a failed reallocate leaves the block as it was
          break;
        }
        RELOCO_FUZZ_CHECK(b->size >= size);
        live_block moved{static_cast<std::byte *>(b->ptr), b->size, live[i].tag};
        verify(moved, std::min(live[i].size, size));
        check_fresh(live, i, moved.ptr, moved.size);
        live[i] = moved;
        fill(live[i]);
      }
      break;
    case 4:
      if (!live.empty() && a.can_expand_in_place()) {
        const std::size_t i = arg % live.size();
        const std::size_t want = live[i].size + size % 512U;
        auto n = a.expand_in_place(live[i].ptr, live[i].size, want);
        if (n) {
          RELOCO_FUZZ_CHECK(*n >= want);
          check_fresh(live, i, live[i].ptr, *n);
          const std::size_t old = live[i].size;
          live[i].size = *n;
          verify(live[i], old);
          fill(live[i], old);
        } else {
          verify(live[i], live[i].size);
        }
      }
      break;
    default:
      for (const live_block &b : live) {
        verify(b, b.size);
      }
      break;
    }
    alloc_state.fail_next = false;
    // A cheap rolling check: one block per step.
    if (!live.empty()) {
      const live_block &b = live[steps++ % live.size()];
      verify(b, b.size);
    }
  }

  for (const live_block &b : live) {
    verify(b, b.size);
    a.deallocate(b.ptr, b.size);
  }
  if (check_coalescing) {
    RELOCO_FUZZ_CHECK(largest_block(a) >= largest_at_start);
  }
}

RELOCO_END_UNSAFE_BUFFER_USAGE

alignas(256) std::byte pool_memory[pool_bytes];
alignas(256) std::byte stack_memory[pool_bytes];

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  input in(data, size);
  alloc_state = {};
  const std::uint8_t backend = in.take_byte() % 9U;
  {
    switch (backend) {
    case 0: {
      reloco::tlsf_allocator heap{reloco::tlsf_allocator_context()};
      RELOCO_FUZZ_CHECK(heap.context()->add_pool(reloco::span<std::byte>(pool_memory, pool_bytes)).has_value());
      run(heap.ref(), in, true);
      break;
    }
    case 1: {
      reloco::tlsf_allocator heap{reloco::tlsf_allocator_context(upstream.ref(), 8192)};
      run(heap.ref(), in, false);
      break;
    }
    case 2: {
      reloco::pool_allocator<> pool{64, 16, upstream.ref(), 64 * 17};
      run(pool.ref(), in, false);
      break;
    }
    case 3: {
      reloco::bucket_allocator<reloco::null_mutex, 16, 32, 64, 128, 512> buckets{16, upstream.ref(), 4096};
      run(buckets.ref(), in, false);
      break;
    }
    case 4: {
      reloco::arena_allocator arena{reloco::arena_allocator_context(4096, upstream.ref())};
      run(arena.ref(), in, false);
      break;
    }
    case 5: {
      reloco::stack_allocator stack{reloco::stack_allocator_context(stack_memory, pool_bytes)};
      run(stack.ref(), in, false);
      break;
    }
    case 6: {
      reloco::malloc_allocator<> heap{upstream.ref(), 4096};
      run(heap.ref(), in, false);
      break;
    }
    case 7:
      run(reloco::allocator<reloco::heap_allocator_tag>::ref(), in, false);
      break;
    default: {
      reloco::deferred_allocator deferred;
      RELOCO_FUZZ_CHECK(!deferred.is_bound());
      RELOCO_BEGIN_UNSAFE_BUFFER_USAGE
      RELOCO_FUZZ_CHECK(!deferred.ref().allocate(16, 8).has_value()); // nothing to forward to yet
      RELOCO_END_UNSAFE_BUFFER_USAGE
      RELOCO_FUZZ_CHECK_OK(deferred.try_bind(upstream.ref()));
      RELOCO_FUZZ_CHECK(deferred.is_bound() && !deferred.try_bind(upstream.ref()).has_value()); // bound once
      run(deferred.ref(), in, false);
      break;
    }
    }
  }
  RELOCO_FUZZ_CHECK(alloc_state.outstanding == 0);
  return 0;
}
