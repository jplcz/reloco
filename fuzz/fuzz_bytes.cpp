// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// bytes_mut and bytes (shared, sliced views of one frozen buffer) against byte-vector models.
//
// Input: [allocator] then operations of three bytes: [opcode] [a] [b]; opcode bit 7 makes the next allocation fail.
// The allocator is the counting one directly (allocate only), or a malloc_allocator with small arenas over it, so
// bytes_mut grows by expanding in place, by reallocating and by copying, each of which can fail.
// One bytes_mut and four bytes slots. Operations: push, put a slice (from the input), put u16/u32/u64 in either byte
// order, reserve, clear, write through as_span, freeze into a slot, replace the bytes_mut, copy a slot from bytes,
// slice, split_to, split_off (in and out of range), copy, move and clear slots. Checked after every operation: every
// slot and the bytes_mut hold the model's bytes; a failed operation changed nothing; freezing leaves the bytes_mut
// empty and what it froze unchanged by later writes. At the end nothing is left allocated.

#include "fuzz_alloc.hpp"

#include <reloco/bytes.hpp>
#include <reloco/malloc_allocator.hpp>

#include <array>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

namespace {

// Raw byte copies and comparisons against the models.
RELOCO_BEGIN_UNSAFE_BUFFER_USAGE

using reloco::allocator_ref;
using reloco::error;
using reloco_fuzz::alloc_state;
using reloco_fuzz::input;

using model = std::vector<std::uint8_t>;

reloco::allocator<reloco_fuzz::failing_allocator_tag> upstream;

bool same(reloco::span<const std::byte> s, const model &m) {
  return s.size() == m.size() && (m.empty() || std::memcmp(s.data(), m.data(), m.size()) == 0);
}

template <typename T> void append_le(model &m, T v) {
  for (std::size_t i = 0; i < sizeof(T); ++i) {
    m.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
  }
}

template <typename T> void append_be(model &m, T v) {
  for (std::size_t i = sizeof(T); i-- > 0;) {
    m.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
  }
}

void check_failure(error e) { RELOCO_FUZZ_CHECK(e == error::allocation_failed); }

void run(allocator_ref alloc, input &in) {
  auto first = reloco::bytes_mut::try_allocate(alloc, 0);
  RELOCO_FUZZ_CHECK_OK(first);
  reloco::bytes_mut buf = std::move(*first);
  model mb;
  std::array<reloco::bytes, 4> s{};
  std::array<model, 4> ms{};
  std::uint8_t counter = 0;

  while (in.size() >= 3) {
    const std::uint8_t op = in.take_byte();
    const std::uint8_t a = in.take_byte();
    const std::uint8_t b = in.take_byte();
    const std::size_t sa = a % s.size();
    const std::size_t sb = b % s.size();
    alloc_state.fail_next = (op & 0x80U) != 0;
    switch (op % 18U) {
    case 0: {
      const auto v = static_cast<std::byte>(++counter);
      if (auto r = buf.try_push(v); r) {
        mb.push_back(static_cast<std::uint8_t>(v));
      } else {
        check_failure(r.error());
      }
      break;
    }
    case 1: { // a slice taken from the input itself
      const std::size_t n = std::min<std::size_t>(a + (b % 4U) * 256U, in.size());
      model chunk;
      for (std::size_t i = 0; i < n; ++i) {
        chunk.push_back(in.take_byte());
      }
      std::vector<std::byte> raw(chunk.size());
      if (!chunk.empty()) {
        std::memcpy(raw.data(), chunk.data(), chunk.size());
      }
      if (auto r = buf.try_put_slice(reloco::span<const std::byte>(raw.data(), raw.size())); r) {
        mb.insert(mb.end(), chunk.begin(), chunk.end());
      } else {
        check_failure(r.error());
      }
      break;
    }
    case 2: {
      const auto v = static_cast<std::uint16_t>(a | (b << 8));
      model next = mb;
      reloco::result<void> r = (op & 0x40U) != 0 ? buf.try_put_u16_be(v) : buf.try_put_u16_le(v);
      (op & 0x40U) != 0 ? append_be(next, v) : append_le(next, v);
      if (r) {
        mb = std::move(next);
      } else {
        check_failure(r.error());
      }
      break;
    }
    case 3: {
      const std::uint32_t v = 0x01020304U * a + b;
      model next = mb;
      reloco::result<void> r = (op & 0x40U) != 0 ? buf.try_put_u32_be(v) : buf.try_put_u32_le(v);
      (op & 0x40U) != 0 ? append_be(next, v) : append_le(next, v);
      if (r) {
        mb = std::move(next);
      } else {
        check_failure(r.error());
      }
      break;
    }
    case 4: {
      const std::uint64_t v = 0x0102030405060708ULL * a + b;
      model next = mb;
      reloco::result<void> r = (op & 0x40U) != 0 ? buf.try_put_u64_be(v) : buf.try_put_u64_le(v);
      (op & 0x40U) != 0 ? append_be(next, v) : append_le(next, v);
      if (r) {
        mb = std::move(next);
      } else {
        check_failure(r.error());
      }
      break;
    }
    case 5: {
      const std::size_t cap = buf.capacity();
      const std::size_t extra = static_cast<std::size_t>(a) * 8U;
      if (auto r = buf.try_reserve(extra); r) {
        RELOCO_FUZZ_CHECK(buf.capacity() >= mb.size() + extra);
      } else {
        check_failure(r.error());
        RELOCO_FUZZ_CHECK(buf.capacity() == cap);
      }
      break;
    }
    case 6:
      buf.clear();
      mb.clear();
      break;
    case 7: // write through the mutable view
      if (!mb.empty()) {
        const std::size_t i = (a | (std::size_t{b} << 8U)) % mb.size();
        buf.data()[i] = static_cast<std::byte>(b);
        mb[i] = b;
      }
      break;
    case 8: { // freeze into a slot; a failure keeps the bytes_mut as it was
      auto r = std::move(buf).try_freeze();
      if (r) {
        RELOCO_FUZZ_CHECK(buf.is_empty() && buf.capacity() == 0);
        s[sa] = std::move(*r);
        ms[sa] = std::move(mb);
        mb.clear();
      } else {
        check_failure(r.error());
      }
      break;
    }
    case 9: { // a fresh bytes_mut
      auto r = reloco::bytes_mut::try_allocate(alloc, a);
      if (r) {
        RELOCO_FUZZ_CHECK(r->is_empty() && r->capacity() >= a);
        buf = std::move(*r);
        mb.clear();
      } else {
        check_failure(r.error());
      }
      break;
    }
    case 10: { // copy the bytes_mut into a slot
      auto r = reloco::bytes::try_copy_from(static_cast<const reloco::bytes_mut &>(buf).as_span(), alloc);
      if (r) {
        s[sa] = std::move(*r);
        ms[sa] = mb;
      } else {
        check_failure(r.error());
        RELOCO_FUZZ_CHECK(!mb.empty());
      }
      break;
    }
    case 11: { // slice, sometimes out of range
      const std::size_t size = ms[sa].size();
      const std::size_t off = size == 0 ? 0 : b % (size + 2);
      const std::size_t len = a % (size + 2);
      auto r = s[sa].try_slice(off, len);
      RELOCO_FUZZ_CHECK(r.has_value() == (off <= size && len <= size - off));
      if (r) {
        model sub(ms[sa].begin() + static_cast<std::ptrdiff_t>(off),
                  ms[sa].begin() + static_cast<std::ptrdiff_t>(off + len));
        s[sb] = std::move(*r);
        ms[sb] = std::move(sub);
      } else {
        RELOCO_FUZZ_CHECK(r.error() == error::out_of_bounds);
      }
      break;
    }
    case 12:
    case 13: { // split_to / split_off; the other half goes to slot b
      if (sa == sb) {
        break;
      }
      const std::size_t size = ms[sa].size();
      const std::size_t at = b % (size + 2);
      const bool to = op % 18U == 12;
      auto r = to ? s[sa].try_split_to(at) : s[sa].try_split_off(at);
      RELOCO_FUZZ_CHECK(r.has_value() == (at <= size));
      if (r) {
        const auto mid = ms[sa].begin() + static_cast<std::ptrdiff_t>(at);
        model front(ms[sa].begin(), mid);
        model back(mid, ms[sa].end());
        s[sb] = std::move(*r);
        ms[sb] = to ? std::move(front) : std::move(back);
        ms[sa] = to ? std::move(back) : std::move(front);
      } else {
        RELOCO_FUZZ_CHECK(r.error() == error::out_of_bounds);
      }
      break;
    }
    case 14:
      s[sb] = s[sa];
      ms[sb] = ms[sa];
      break;
    case 15:
      if (sa != sb) {
        s[sb] = std::move(s[sa]);
        ms[sb] = std::exchange(ms[sa], model{});
        RELOCO_FUZZ_CHECK(s[sa].is_empty());
      }
      break;
    case 16:
      s[sa].clear();
      ms[sa].clear();
      break;
    default: { // indexing, in and out of range
      const std::size_t i = a;
      auto r = s[sa].try_at(i);
      RELOCO_FUZZ_CHECK(r.has_value() == (i < ms[sa].size()));
      if (r) {
        RELOCO_FUZZ_CHECK(static_cast<std::uint8_t>(*r) == ms[sa][i]);
      }
      break;
    }
    }
    alloc_state.fail_next = false;
    RELOCO_FUZZ_CHECK(buf.size() == mb.size() && buf.capacity() >= buf.size());
    RELOCO_FUZZ_CHECK(same(static_cast<const reloco::bytes_mut &>(buf).as_span(), mb));
    for (std::size_t i = 0; i < s.size(); ++i) {
      RELOCO_FUZZ_CHECK(same(s[i].as_span(), ms[i]));
    }
  }
}

RELOCO_END_UNSAFE_BUFFER_USAGE

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  input in(data, size);
  alloc_state = {};
  if (in.take_byte() % 2U == 0) {
    run(upstream.ref(), in);
  } else {
    reloco::malloc_allocator<> heap{upstream.ref(), 256};
    run(heap.ref(), in);
  }
  RELOCO_FUZZ_CHECK(alloc_state.outstanding == 0);
  return 0;
}
