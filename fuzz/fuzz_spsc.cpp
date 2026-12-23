// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// spsc_ring_buffer under a simulated second thread: its fault points let the consumer run in the middle of a
// producer operation (after it sized the free space, before it publishes) and the producer in the middle of a
// consumer operation (after it sized the readable data, before it releases it). One input is one interleaving.
//
// Input: [ring kind] then a program. At top level each step is one byte: a producer or a consumer operation. At
// every fault point the hook takes one byte: nothing, or an operation of the other side.
// Producer: try_push, try_write, a write transaction (begin_write + partial commit), write_with, try_write_object.
// Consumer: try_pop, read, a read transaction (begin_read + partial consume), try_read_object, try_peek_object at
// offsets up to SIZE_MAX, try_consume_frame with a length header.
// The model is the sequence of published, unconsumed values. Checked: the consumer reads exactly the published
// values in order; a failure means the space or data was missing when the operation started (concurrency can only
// add to what the other side sees); data a consumer holds but has not released is never overwritten while it holds
// it; the ring's storage is freed at the end.

#define RELOCO_ENABLE_FAULT_INJECTION

#include "fuzz_alloc.hpp"

#include <reloco/atomic_ring_buffer.hpp>
#include <reloco/fault_injection.hpp>

#include <array>
#include <cstdint>
#include <cstring>
#include <deque>
#include <vector>

namespace {

using reloco::error;
using reloco_fuzz::alloc_state;
using reloco_fuzz::input;

using value = std::uint32_t;
using ring = reloco::spsc_ring_buffer<value>;

reloco::allocator<reloco_fuzz::failing_allocator_tag> heap;

struct world {
  input *in = nullptr;
  ring *r = nullptr;
  std::size_t capacity = 0;
  bool producing = false;
  bool consuming = false;
  value next = 0;
  std::deque<value> published; ///< Published and not yet consumed, oldest first.

  // A read transaction in progress: what its spans must keep holding until it releases them.
  reloco::span<const value> held1;
  reloco::span<const value> held2;
  std::vector<value> held_values;
};

world w;

void producer_op(std::uint8_t choice);
void consumer_op(std::uint8_t choice);

void check_held() {
  std::size_t i = 0;
  for (const value v : w.held1) {
    RELOCO_FUZZ_CHECK(v == w.held_values[i++]);
  }
  for (const value v : w.held2) {
    RELOCO_FUZZ_CHECK(v == w.held_values[i++]);
  }
}

void interleave_consumer() {
  if (w.consuming || w.in->size() == 0) {
    return;
  }
  const std::uint8_t b = w.in->take_byte();
  if (b % 2U != 0) {
    consumer_op(b >> 1U);
  }
}

void interleave_producer() {
  if (w.producing || w.in->size() == 0) {
    return;
  }
  const std::uint8_t b = w.in->take_byte();
  if (b % 2U != 0) {
    producer_op(b >> 1U);
  }
  check_held(); // the producer never writes into data the consumer still holds
}

std::vector<value> fresh(std::size_t n) {
  std::vector<value> v(n);
  for (value &x : v) {
    x = ++w.next;
  }
  return v;
}

void producer_op(std::uint8_t choice) {
  w.producing = true;
  const std::size_t free_at_start = w.capacity - w.published.size();
  std::vector<value> wrote;
  bool ok = false;
  std::size_t needed = 0;
  switch (choice % 5U) {
  case 0: {
    wrote = fresh(1);
    needed = 1;
    auto res = w.r->try_push(wrote[0]);
    ok = res.has_value();
    RELOCO_FUZZ_CHECK(ok || res.error() == error::capacity_exceeded);
    break;
  }
  case 1: {
    wrote = fresh((choice >> 3U) % 7U);
    needed = wrote.size();
    auto res = w.r->try_write(reloco::span<const value>(wrote.data(), wrote.size()));
    ok = res.has_value();
    RELOCO_FUZZ_CHECK(ok || res.error() == error::capacity_exceeded);
    break;
  }
  case 2: { // write transaction, partly committed
    auto tx = w.r->begin_write(1);
    const std::size_t avail = tx.available();
    RELOCO_FUZZ_CHECK(avail <= w.capacity - w.published.size()); // never more than is really free
    const std::size_t k = std::min<std::size_t>((choice >> 3U) % 6U, avail);
    wrote = fresh(k);
    const reloco::span<value> c1 = tx.chunk1();
    const reloco::span<value> c2 = tx.chunk2();
    const reloco::span<const value> src(wrote);
    const std::size_t n1 = std::min(k, c1.size());
    c1.first(n1).copy_from(src.first(n1));
    c2.first(k - n1).copy_from(src.subspan(n1, k - n1));
    std::move(tx).commit(k);
    ok = true;
    break;
  }
  case 3: { // write_with: the callable reports how much it wrote
    const std::size_t want = (choice >> 3U) % 6U;
    w.r->write_with([&](reloco::span<value> s1, reloco::span<value> s2) noexcept {
      const std::size_t k = std::min(want, s1.size() + s2.size());
      wrote = fresh(k);
      for (std::size_t i = 0; i < k; ++i) {
        (i < s1.size() ? s1[i] : s2[i - s1.size()]) = wrote[i];
      }
      return k;
    });
    ok = true;
    break;
  }
  default: { // a two-element object
    std::array<value, 2> halves{++w.next, ++w.next};
    std::uint64_t obj = 0;
    std::memcpy(&obj, halves.data(), sizeof(obj));
    needed = 2;
    auto res = w.r->try_write_object(obj);
    ok = res.has_value();
    RELOCO_FUZZ_CHECK(ok || res.error() == error::capacity_exceeded);
    if (ok) {
      wrote.assign(halves.begin(), halves.end());
    }
    break;
  }
  }
  if (ok) {
    w.published.insert(w.published.end(), wrote.begin(), wrote.end());
  } else {
    // The consumer only frees space, so a failure means it was short when the operation began.
    RELOCO_FUZZ_CHECK(free_at_start < needed);
  }
  w.producing = false;
}

/** @brief Takes `n` values off the model, checking they are what was read. */
void take(const value *got, std::size_t n) {
  RELOCO_FUZZ_CHECK(n <= w.published.size());
  for (std::size_t i = 0; i < n; ++i) {
    RELOCO_FUZZ_CHECK(got[i] == w.published.front());
    w.published.pop_front();
  }
}

void consumer_op(std::uint8_t choice) {
  w.consuming = true;
  const std::size_t have_at_start = w.published.size();
  switch (choice % 6U) {
  case 0: {
    auto res = w.r->try_pop();
    if (res) {
      take(&*res, 1);
    } else {
      RELOCO_FUZZ_CHECK(res.error() == error::container_empty && have_at_start == 0);
    }
    break;
  }
  case 1: {
    std::vector<value> dest((choice >> 3U) % 7U);
    const std::size_t n = w.r->read(reloco::span<value>(dest.data(), dest.size()));
    // At least what was there at the start (up to the request), never more than is published.
    RELOCO_FUZZ_CHECK(n >= std::min(dest.size(), have_at_start) || n == 0);
    take(dest.data(), n);
    if (n == 0) {
      RELOCO_FUZZ_CHECK(dest.empty() || have_at_start == 0);
    }
    break;
  }
  case 2: { // read transaction: hold the spans across the release point, then consume part
    auto tx = w.r->begin_read(1);
    const std::size_t avail = tx.available();
    RELOCO_FUZZ_CHECK(avail <= w.published.size());
    w.held1 = tx.chunk1();
    w.held2 = tx.chunk2();
    w.held_values.assign(w.published.begin(), w.published.begin() + static_cast<std::ptrdiff_t>(avail));
    check_held();
    const std::size_t k = std::min<std::size_t>((choice >> 3U) % 6U, avail);
    std::move(tx).consume(k); // the release point: the producer may run inside, and must not touch what is held
    w.held1 = {};
    w.held2 = {};
    const std::vector<value> got = w.held_values;
    w.held_values.clear();
    take(got.data(), k);
    break;
  }
  case 3: {
    auto res = w.r->try_read_object<std::uint64_t>();
    if (res) {
      std::array<value, 2> halves{};
      std::memcpy(halves.data(), &*res, sizeof(*res));
      take(halves.data(), 2);
    } else {
      RELOCO_FUZZ_CHECK(res.error() == error::out_of_bounds && have_at_start < 2);
    }
    break;
  }
  case 4: { // peek at an offset, sometimes far past the end
    const std::uint8_t pick = choice >> 3U;
    std::size_t offset = pick % 8U;
    if (pick >= 12U) {
      offset = static_cast<std::size_t>(-1) - (pick % 4U); // wraps around if added carelessly
    }
    auto res = w.r->try_peek_object<std::uint64_t>(offset);
    if (res) {
      RELOCO_FUZZ_CHECK(offset < w.published.size() && w.published.size() - offset >= 2);
      std::array<value, 2> halves{};
      std::memcpy(halves.data(), &*res, sizeof(*res));
      RELOCO_FUZZ_CHECK(halves[0] == w.published[offset] && halves[1] == w.published[offset + 1]);
    } else {
      RELOCO_FUZZ_CHECK(res.error() == error::out_of_bounds);
      RELOCO_FUZZ_CHECK(have_at_start < 2 || offset > have_at_start - 2);
    }
    break;
  }
  default: { // a frame: a header holding a length, then that many payload values
    auto validator = [](const value &hdr) noexcept {
      struct verdict {
        bool valid;
        std::size_t total;
      };
      return verdict{hdr % 7U != 0, 1U + hdr % 4U};
    };
    std::vector<value> payload;
    auto processor = [&payload](const value &, reloco::span<const value> p1, reloco::span<const value> p2) noexcept {
      payload.assign(p1.begin(), p1.end());
      payload.insert(payload.end(), p2.begin(), p2.end());
    };
    auto res = w.r->try_consume_frame<value>(validator, processor);
    if (!res) {
      RELOCO_FUZZ_CHECK(res.error() == error::invalid_argument && !w.published.empty() &&
                        w.published.front() % 7U == 0);
    } else if (*res) {
      const value hdr = w.published.front();
      const std::size_t total = 1U + hdr % 4U;
      RELOCO_FUZZ_CHECK(hdr % 7U != 0 && payload.size() == total - 1);
      take(&hdr, 1);
      take(payload.data(), payload.size());
    } else {
      // Waiting: the header or the payload was not all there when it looked.
      RELOCO_FUZZ_CHECK(have_at_start == 0 || have_at_start < 1U + w.published.front() % 4U);
    }
    break;
  }
  }
  w.consuming = false;
}

void run(ring &r, input &in) {
  w = world{};
  w.in = &in;
  w.r = &r;
  w.capacity = r.capacity();
  RELOCO_FAULT_INJECTOR(reserve, reloco::fault::spsc_producer_reserve, []() { interleave_consumer(); });
  RELOCO_FAULT_INJECTOR(commit, reloco::fault::spsc_producer_commit, []() { interleave_consumer(); });
  RELOCO_FAULT_INJECTOR(acquire, reloco::fault::spsc_consumer_acquire, []() { interleave_producer(); });
  RELOCO_FAULT_INJECTOR(release, reloco::fault::spsc_consumer_release, []() { interleave_producer(); });

  while (in.size() > 0) {
    const std::uint8_t op = in.take_byte();
    if (op % 2U == 0) {
      producer_op(op >> 1U);
    } else {
      consumer_op(op >> 1U);
    }
    RELOCO_FUZZ_CHECK(!w.producing && !w.consuming);
  }
  // Drain: exactly the published values come out, in order.
  std::array<value, 1> one{};
  while (r.read(reloco::span<value>(one.data(), one.size())) == 1) {
    RELOCO_FUZZ_CHECK(!w.published.empty() && one[0] == w.published.front());
    w.published.pop_front();
  }
  RELOCO_FUZZ_CHECK(w.published.empty());
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  input in(data, size);
  alloc_state = {};
  const std::uint8_t kind = in.take_byte();
  {
    switch (kind % 4U) {
    case 0: {
      reloco::inline_spsc_ring_buffer<value, 2> r;
      run(r, in);
      break;
    }
    case 1: {
      reloco::inline_spsc_ring_buffer<value, 8> r;
      run(r, in);
      break;
    }
    case 2: {
      std::array<value, 4> storage{};
      reloco::outline_spsc_ring_buffer<value> r(reloco::span<value>(storage.data(), storage.size()));
      run(r, in);
      break;
    }
    default: {
      reloco::heap_spsc_ring_buffer<value> r(heap.ref());
      alloc_state.fail_next = (kind & 0x20U) != 0;
      auto init = r.try_initialize(kind >> 6U); // 0..3, rounded up to at least 2
      alloc_state.fail_next = false;
      if (!init) {
        RELOCO_FUZZ_CHECK(init.error() == error::allocation_failed);
      }
      run(r, in); // an uninitialized ring has no room and no data
      break;
    }
    }
  }
  RELOCO_FUZZ_CHECK(alloc_state.outstanding == 0);
  return 0;
}
