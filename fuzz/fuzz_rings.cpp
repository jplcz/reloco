// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// The trivial ring buffers (ring_buffer, inline_ring_buffer, outline_ring_buffer, sso_ring_buffer) of bytes and of
// 32-bit elements against std::deque.
//
// Input: [kind] then operations of three bytes: [opcode] [a] [b]; opcode bit 7 makes the next allocation fail.
// Operations: push/pop at either end (growing, and overwriting when full), bulk try_write, write_overwrite, read,
// consume, truncate, unwrite, try_reserve, try_resize, make_contiguous, read_slices, write_slices + commit, indexing,
// find, clear, reading through a ring_buffer_ref, and for byte rings writing and reading a 32-bit object. Rings start
// empty: the heap one with no capacity at all. Checked after every operation: the contents and size match the model,
// capacity never shrinks below the size, and a failed operation changed nothing.

#include "fuzz_alloc.hpp"

#include <reloco/ring_buffer.hpp>

#include <array>
#include <cstdint>
#include <cstring>
#include <deque>
#include <type_traits>
#include <vector>

namespace {

using reloco::error;
using reloco_fuzz::alloc_state;
using reloco_fuzz::input;

reloco::allocator<reloco_fuzz::failing_allocator_tag> heap;

// Raw element access against the models.
RELOCO_BEGIN_UNSAFE_BUFFER_USAGE

template <typename T, typename R> std::vector<T> contents(const R &r) {
  std::vector<T> out;
  auto slices = r.read_slices();
  out.insert(out.end(), slices.first.begin(), slices.first.end());
  out.insert(out.end(), slices.second.begin(), slices.second.end());
  return out;
}

template <typename T> bool same(const std::vector<T> &v, const std::deque<T> &m) {
  return v.size() == m.size() && std::equal(v.begin(), v.end(), m.begin());
}

template <typename T, typename R> void run_on(R &r, input &in, bool growable) {
  std::deque<T> m;
  T counter = 0;
  auto next = [&counter]() { return ++counter; };

  while (in.size() >= 3) {
    const std::uint8_t op = in.take_byte();
    const std::uint8_t a = in.take_byte();
    const std::uint8_t b = in.take_byte();
    const std::size_t cap = r.capacity();
    alloc_state.fail_next = (op & 0x80U) != 0;
    switch (op % 23U) {
    case 0:
    case 1: {
      const T v = next();
      const bool back = op % 23U == 0;
      auto res = back ? r.try_push_back(v) : r.try_push_front(v);
      if (res) {
        back ? m.push_back(v) : m.push_front(v);
      } else {
        RELOCO_FUZZ_CHECK(m.size() == cap); // only a full ring needs to grow
        RELOCO_FUZZ_CHECK(growable ? res.error() == error::allocation_failed : res.error() == error::capacity_exceeded);
      }
      break;
    }
    case 2: { // push_back_overwrite drops the oldest when full
      const T v = next();
      r.push_back_overwrite(v);
      if (cap != 0) {
        if (m.size() == cap) {
          m.pop_front();
        }
        m.push_back(v);
      }
      break;
    }
    case 3: { // push_front_overwrite drops the newest when full
      const T v = next();
      r.push_front_overwrite(v);
      if (cap != 0) {
        if (m.size() == cap) {
          m.pop_back();
        }
        m.push_front(v);
      }
      break;
    }
    case 4: {
      const bool front = (op & 0x40U) != 0;
      auto res = front ? r.try_pop_front() : r.try_pop_back();
      RELOCO_FUZZ_CHECK(res.has_value() == !m.empty());
      if (res) {
        RELOCO_FUZZ_CHECK(*res == (front ? m.front() : m.back()));
        front ? m.pop_front() : m.pop_back();
      } else {
        RELOCO_FUZZ_CHECK(res.error() == error::container_empty);
      }
      break;
    }
    case 5: { // bulk write: all or nothing
      std::vector<T> data(a % 40U);
      for (T &x : data) {
        x = next();
      }
      auto res = r.try_write(reloco::span<const T>(data.data(), data.size()));
      RELOCO_FUZZ_CHECK(res.has_value() == (m.size() + data.size() <= cap));
      if (res) {
        m.insert(m.end(), data.begin(), data.end());
      } else {
        RELOCO_FUZZ_CHECK(res.error() == error::capacity_exceeded);
      }
      break;
    }
    case 6: { // overwriting bulk write keeps the newest `capacity` elements
      std::vector<T> data(a % 60U);
      for (T &x : data) {
        x = next();
      }
      r.write_overwrite(reloco::span<const T>(data.data(), data.size()));
      if (cap != 0) {
        m.insert(m.end(), data.begin(), data.end());
        while (m.size() > cap) {
          m.pop_front();
        }
      }
      break;
    }
    case 7: {
      std::vector<T> dest(a % 40U);
      const std::size_t n = r.read(reloco::span<T>(dest.data(), dest.size()));
      RELOCO_FUZZ_CHECK(n == std::min(dest.size(), m.size()));
      for (std::size_t i = 0; i < n; ++i) {
        RELOCO_FUZZ_CHECK(dest[i] == m.front());
        m.pop_front();
      }
      break;
    }
    case 8:
      r.consume(a % 40U);
      m.erase(m.begin(), m.begin() + static_cast<std::ptrdiff_t>(std::min<std::size_t>(a % 40U, m.size())));
      break;
    case 9:
      r.truncate(a % 40U);
      if (a % 40U < m.size()) {
        m.resize(a % 40U);
      }
      break;
    case 10:
      r.unwrite(a % 40U);
      m.resize(m.size() - std::min<std::size_t>(a % 40U, m.size()));
      break;
    case 11: {
      const std::size_t want = a % 64U;
      auto res = r.try_reserve(want);
      if (res) {
        RELOCO_FUZZ_CHECK(r.capacity() >= want);
      } else {
        RELOCO_FUZZ_CHECK(want > cap && r.capacity() == cap);
      }
      break;
    }
    case 12: {
      const std::size_t len = a % 64U;
      const T v = next();
      auto res = r.try_resize(len, v);
      if (res) {
        if (len < m.size()) {
          m.resize(len);
        }
        while (m.size() < len) {
          m.push_back(v);
        }
      } else {
        RELOCO_FUZZ_CHECK(len > cap);
      }
      break;
    }
    case 13: {
      const reloco::span<T> all = r.make_contiguous();
      RELOCO_FUZZ_CHECK(same(std::vector<T>(all.begin(), all.end()), m));
      break;
    }
    case 14: { // read_slices with a limit
      const std::size_t limit = a % 40U;
      auto slices = r.read_slices(limit);
      std::vector<T> got(slices.first.begin(), slices.first.end());
      got.insert(got.end(), slices.second.begin(), slices.second.end());
      RELOCO_FUZZ_CHECK(got.size() == std::min(limit, m.size()));
      RELOCO_FUZZ_CHECK(std::equal(got.begin(), got.end(), m.begin()));
      break;
    }
    case 15: { // write straight into the free space, then commit part of it
      auto slices = r.write_slices();
      RELOCO_FUZZ_CHECK(slices.first.size() + slices.second.size() == cap - m.size());
      const std::size_t k = std::min<std::size_t>(a % 40U, slices.first.size() + slices.second.size());
      for (std::size_t i = 0; i < k; ++i) {
        const T v = next();
        if (i < slices.first.size()) {
          slices.first[i] = v;
        } else {
          slices.second[i - slices.first.size()] = v;
        }
        m.push_back(v);
      }
      r.commit(k);
      break;
    }
    case 16: {
      const std::size_t i = a % 48U;
      auto res = r.try_at(i);
      RELOCO_FUZZ_CHECK(res.has_value() == (i < m.size()));
      if (res) {
        RELOCO_FUZZ_CHECK(**res == m[i]);
      }
      auto f = r.try_front();
      auto l = r.try_back();
      RELOCO_FUZZ_CHECK(f.has_value() == !m.empty() && l.has_value() == !m.empty());
      if (f) {
        RELOCO_FUZZ_CHECK(**f == m.front() && **l == m.back());
      }
      break;
    }
    case 17: { // find a value present (or not), from an offset
      if (m.empty()) {
        break;
      }
      const T v = m[b % m.size()];
      const std::size_t from = a % (m.size() + 2);
      auto found = r.find(v, from);
      std::size_t expect = m.size();
      for (std::size_t i = from; i < m.size(); ++i) {
        if (m[i] == v) {
          expect = i;
          break;
        }
      }
      RELOCO_FUZZ_CHECK(found.has_value() == (expect < m.size()));
      if (found) {
        RELOCO_FUZZ_CHECK(*found == expect);
      }
      break;
    }
    case 18: { // a ring_buffer_ref reads a snapshot without moving the ring
      reloco::ring_buffer_ref<T> view(r);
      std::vector<T> got(m.size() + 1);
      const std::size_t n = view.read(reloco::span<T>(got.data(), got.size()));
      RELOCO_FUZZ_CHECK(n == m.size() && std::equal(m.begin(), m.end(), got.begin()));
      break;
    }
    case 19: { // the back-inserter push: lossy, like push_back_overwrite
      const T v = next();
      r.push_back(v);
      if (cap != 0) {
        if (m.size() == cap) {
          m.pop_front();
        }
        m.push_back(v);
      }
      break;
    }
    case 20: { // peek copies without consuming
      std::vector<T> dest(a % 40U);
      const std::size_t from = b % (m.size() + 2);
      const std::size_t n = r.peek(reloco::span<T>(dest.data(), dest.size()), from);
      const std::size_t expect = from >= m.size() ? 0 : std::min(dest.size(), m.size() - from);
      RELOCO_FUZZ_CHECK(n == expect);
      RELOCO_FUZZ_CHECK(std::equal(dest.begin(), dest.begin() + static_cast<std::ptrdiff_t>(n),
                                   m.begin() + static_cast<std::ptrdiff_t>(std::min(from, m.size()))));
      break;
    }
    case 21:
      if constexpr (sizeof(T) == 1) {
        // The expected padding: the fewest bytes after which the write position (wrapping around the storage) is
        // aligned, if there is room for them; otherwise nothing.
        const std::size_t alignment = std::size_t{1} << (a % 5U);
        const auto *base = static_cast<const std::byte *>(r.raw_data());
        std::size_t expect = 0;
        bool found = cap == 0;
        for (std::size_t k = 0; !found && k <= cap - m.size(); ++k) {
          const std::size_t index = (r.raw_head() + m.size() + k) % cap;
          if (reinterpret_cast<std::uintptr_t>(base + index) % alignment == 0) {
            expect = k;
            found = true;
          }
        }
        r.align_write_head(alignment);
        RELOCO_FUZZ_CHECK(r.size() == m.size() + (found ? expect : 0));
        while (m.size() < r.size()) { // the padding holds whatever the free space held
          auto pad = r.try_at(m.size());
          RELOCO_FUZZ_CHECK(pad.has_value());
          m.push_back(**pad);
        }
      }
      break;
    default:
      if constexpr (sizeof(T) == 1) {
        if ((op & 0x40U) != 0) {
          const std::uint32_t obj = 0x01010101U * a + b;
          auto res = r.template try_write_object<std::uint32_t>(obj);
          RELOCO_FUZZ_CHECK(res.has_value() == (m.size() + 4 <= cap));
          if (res) {
            std::array<T, 4> raw{};
            std::memcpy(raw.data(), &obj, 4);
            m.insert(m.end(), raw.begin(), raw.end());
          }
        } else {
          auto res = r.template try_read_object<std::uint32_t>();
          RELOCO_FUZZ_CHECK(res.has_value() == (m.size() >= 4));
          if (res) {
            std::array<T, 4> raw{};
            std::memcpy(raw.data(), &*res, 4);
            RELOCO_FUZZ_CHECK(std::equal(raw.begin(), raw.end(), m.begin()));
            m.erase(m.begin(), m.begin() + 4);
          }
        }
      } else {
        r.clear();
        m.clear();
      }
      break;
    }
    alloc_state.fail_next = false;
    RELOCO_FUZZ_CHECK(r.size() == m.size() && r.capacity() >= r.size());
    RELOCO_FUZZ_CHECK(growable || r.capacity() == cap);
    RELOCO_FUZZ_CHECK(same(contents<T>(r), m));
  }
}

RELOCO_END_UNSAFE_BUFFER_USAGE

template <typename T> void run(std::uint8_t kind, input &in) {
  switch (kind % 4U) {
  case 0: {
    reloco::ring_buffer<T> r(heap.ref());
    run_on<T>(r, in, true);
    break;
  }
  case 1: {
    reloco::inline_ring_buffer<T, 13> r;
    run_on<T>(r, in, false);
    break;
  }
  case 2: {
    std::array<T, 11> storage{};
    reloco::outline_ring_buffer<T> r(reloco::span<T>(storage.data(), storage.size()));
    run_on<T>(r, in, false);
    break;
  }
  default: {
    reloco::sso_ring_buffer<T, 6> r(heap.ref());
    run_on<T>(r, in, true);
    break;
  }
  }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  input in(data, size);
  alloc_state = {};
  const std::uint8_t kind = in.take_byte();
  if ((kind & 0x10U) != 0) {
    run<std::uint32_t>(kind, in);
  } else {
    run<std::uint8_t>(kind, in);
  }
  RELOCO_FUZZ_CHECK(alloc_state.outstanding == 0);
  return 0;
}
