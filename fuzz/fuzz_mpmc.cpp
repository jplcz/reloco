// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// mpmc_queue under simulated concurrency: its fault points let pushes and pops of other "threads" run in the middle
// of an operation, after it read the queue position, after it claimed a cell, before it published or released it.
// Nesting goes several levels deep, so one input is one interleaving of up to five threads, replayed exactly.
//
// Input: [queue kind] then a program. At top level each step is one byte: push or pop (or, for the heap queue, an
// injected allocation failure on initialization). At every fault point the hook takes one byte: run nothing, or a
// nested push or pop (which reaches fault points of its own).
// The model tracks positions: each push claims the next enqueue position, each pop the next dequeue position.
// Checked exactly, at any nesting depth:
// - pushes publish positions 0, 1, 2, ... in order, and pops claim them in order;
// - a pop claims only a position whose push has completed, and gets exactly that push's value;
// - a push fails (capacity_exceeded) exactly when the pop that last used its cell has not released it; a pop fails
//   (container_empty) exactly when the push for its position has not completed;
// - no element is lost, duplicated, leaked or destroyed twice, through draining or the queue's destructor.

#define RELOCO_ENABLE_FAULT_INJECTION

#include "fuzz_alloc.hpp"

#include <reloco/fault_injection.hpp>
#include <reloco/mpmc_queue.hpp>

#include <array>
#include <cstdint>
#include <map>
#include <set>
#include <vector>

namespace {

using reloco::error;
using reloco_fuzz::alloc_state;
using reloco_fuzz::input;
using reloco_fuzz::tracked;

reloco::allocator<reloco_fuzz::failing_allocator_tag> heap;

constexpr int max_depth = 4;

/** @brief The model and the program, shared with the hooks. */
struct world {
  input *in = nullptr;
  reloco::mpmc_queue<tracked> *q = nullptr;
  std::size_t capacity = 0;
  int depth = 0;
  std::uint32_t next_value = 0;

  std::size_t next_push_pos = 0;               ///< The position the next push publishes.
  std::size_t next_pop_pos = 0;                ///< The position the next pop claims.
  std::map<std::size_t, std::uint32_t> queued; ///< Completed pushes not yet claimed by a pop: position -> value.
  std::set<std::size_t> released;              ///< Positions whose pop completed (their cell is free again).

  std::vector<std::uint32_t> pushing;   ///< Values of the pushes in flight, innermost last.
  std::vector<std::size_t> push_claims; ///< Positions those pushes claimed (parallel to `pushing` once claimed).
  std::vector<std::size_t> pop_claims;  ///< Positions the pops in flight claimed, innermost last.
};

world w;

void push_op();
void pop_op();

/** @brief Where a thread could be preempted: maybe run another thread's operation here. */
void maybe_interleave() {
  if (w.depth >= max_depth || w.in->size() == 0) {
    return;
  }
  switch (w.in->take_byte() % 3U) {
  case 0:
    break;
  case 1:
    push_op();
    break;
  default:
    pop_op();
    break;
  }
}

void push_op() {
  ++w.depth;
  const std::uint32_t v = ++w.next_value;
  w.pushing.push_back(v);
  const std::size_t claims_before = w.push_claims.size();
  // At the moment this push decides, its position is the next one to publish (nested pushes before that decision
  // move it on; the claim then fails and retries).
  auto r = w.q->try_push(tracked(v));
  if (r) {
    RELOCO_FUZZ_CHECK(w.push_claims.size() == claims_before + 1);
    const std::size_t pos = w.push_claims.back();
    w.push_claims.pop_back();
    w.queued.emplace(pos, v);
  } else {
    RELOCO_FUZZ_CHECK(r.error() == error::capacity_exceeded && w.push_claims.size() == claims_before);
    // Full exactly when the cell this position maps to is still held: its previous use was not released.
    const std::size_t pos = w.next_push_pos;
    RELOCO_FUZZ_CHECK(pos >= w.capacity && w.released.count(pos - w.capacity) == 0);
  }
  w.pushing.pop_back();
  --w.depth;
}

void pop_op() {
  ++w.depth;
  const std::size_t claims_before = w.pop_claims.size();
  auto r = w.q->try_pop();
  if (r) {
    RELOCO_FUZZ_CHECK(w.pop_claims.size() == claims_before + 1);
    const std::size_t pos = w.pop_claims.back();
    w.pop_claims.pop_back();
    const auto it = w.queued.find(pos);
    RELOCO_FUZZ_CHECK(it != w.queued.end() && it->second == r->value);
    w.queued.erase(it);
    w.released.insert(pos);
  } else {
    RELOCO_FUZZ_CHECK(r.error() == error::container_empty && w.pop_claims.size() == claims_before);
    // Empty exactly when the push for the next position has not completed.
    RELOCO_FUZZ_CHECK(w.queued.count(w.next_pop_pos) == 0);
  }
  --w.depth;
}

void on_push_claim(std::size_t &pos) {
  RELOCO_FUZZ_CHECK(pos == w.next_push_pos);
  maybe_interleave();
}

void on_push_publish(std::size_t &pos) {
  // Claimed: positions are handed out in order, and the cell's previous use has been released.
  RELOCO_FUZZ_CHECK(pos == w.next_push_pos);
  RELOCO_FUZZ_CHECK(pos < w.capacity || w.released.count(pos - w.capacity) != 0);
  ++w.next_push_pos;
  w.push_claims.push_back(pos);
  maybe_interleave();
}

void on_pop_claim(std::size_t &pos) {
  RELOCO_FUZZ_CHECK(pos == w.next_pop_pos);
  maybe_interleave();
}

void on_pop_release(std::size_t &pos) {
  // Claimed only once its push completed.
  RELOCO_FUZZ_CHECK(pos == w.next_pop_pos && w.queued.count(pos) != 0);
  ++w.next_pop_pos;
  w.pop_claims.push_back(pos);
  maybe_interleave();
}

void run(reloco::mpmc_queue<tracked> &q, input &in) {
  w = world{};
  w.in = &in;
  w.q = &q;
  w.capacity = q.capacity();
  RELOCO_FAULT_INJECTOR(push_claim, reloco::fault::mpmc_push_claim, [](std::size_t &pos) { on_push_claim(pos); });
  RELOCO_FAULT_INJECTOR(push_publish, reloco::fault::mpmc_push_publish, [](std::size_t &pos) { on_push_publish(pos); });
  RELOCO_FAULT_INJECTOR(pop_claim, reloco::fault::mpmc_pop_claim, [](std::size_t &pos) { on_pop_claim(pos); });
  RELOCO_FAULT_INJECTOR(pop_release, reloco::fault::mpmc_pop_release, [](std::size_t &pos) { on_pop_release(pos); });

  while (in.size() > 0) {
    const std::uint8_t op = in.take_byte();
    if (op % 2U == 0) {
      push_op();
    } else {
      pop_op();
    }
    // Quiescent: nothing in flight, so the size is exact and every queued value is alive in the queue.
    RELOCO_FUZZ_CHECK(w.depth == 0 && w.pushing.empty() && w.push_claims.empty() && w.pop_claims.empty());
    RELOCO_FUZZ_CHECK(q.size_approx() == w.queued.size());
    RELOCO_FUZZ_CHECK(tracked::live == static_cast<long>(w.queued.size()));
  }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  input in(data, size);
  alloc_state = {};
  tracked::live = 0;
  const std::uint8_t kind = in.take_byte();
  const bool drain = (kind & 0x10U) != 0; // else the destructor destroys what is left
  {
    switch (kind % 4U) {
    case 0: {
      reloco::inline_mpmc_queue<tracked, 2> q;
      run(q, in);
      break;
    }
    case 1: {
      reloco::inline_mpmc_queue<tracked, 4> q;
      run(q, in);
      break;
    }
    case 2: {
      std::array<reloco::mpmc_queue_cell<tracked>, 8> cells{};
      reloco::outline_mpmc_queue<tracked> q(reloco::span<reloco::mpmc_queue_cell<tracked>>(cells.data(), cells.size()));
      run(q, in);
      if (drain) {
        while (q.try_pop()) {
        }
      }
      // The outline queue destroys what is left as well; its cells outlive it.
      break;
    }
    default: {
      reloco::heap_mpmc_queue<tracked> q(heap.ref());
      alloc_state.fail_next = (kind & 0x20U) != 0;
      auto init = q.try_initialize(3U + (kind >> 6U)); // rounded up to a power of two
      alloc_state.fail_next = false;
      if (!init) {
        RELOCO_FUZZ_CHECK(init.error() == error::allocation_failed);
        RELOCO_FUZZ_CHECK(!q.try_push(tracked(1)) && !q.try_pop());
        break;
      }
      run(q, in);
      break;
    }
    }
  }
  RELOCO_FUZZ_CHECK(tracked::live == 0);
  RELOCO_FUZZ_CHECK(alloc_state.outstanding == 0);
  return 0;
}
