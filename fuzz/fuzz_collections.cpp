// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// binary_heap, lru_cache, slot_map, sparse_set/inline_sparse_set, bloom_filter and string_interner against models.
//
// Input: [container] then operations; opcode bit 7 makes the operation's first allocation fail.
// - binary_heap: against a multiset. Pops and peeks give the maximum; into_sorted_vec is ascending.
// - lru_cache: against a most-recently-used list. put evicts the least recently used entry when full and promotes an
//   existing key; get promotes, peek and contains do not; iteration runs from most to least recently used.
// - slot_map: against the live keys. A removed or cleared key is stale for good: lookups fail and keys are never
//   issued twice; key_at(position) names the value at that position.
// - sparse_set (heap, 16-bit keys) and inline_sparse_set<64>: against a vector with swap-remove: dense() order,
//   position(), and the erase result's from/to.
// - bloom_filter: never a false negative, also after merging two filters; merging filters of different shapes fails.
// - string_interner: the same text gives the same symbol; symbols are dense; resolve gives the text back.
// Everywhere: a failed operation changes nothing, and at the end no element is alive and nothing is allocated.

#include "fuzz_alloc.hpp"

#include <reloco/binary_heap.hpp>
#include <reloco/bloom_filter.hpp>
#include <reloco/lru_cache.hpp>
#include <reloco/slot_map.hpp>
#include <reloco/sparse_set.hpp>
#include <reloco/string_interner.hpp>

#include <algorithm>
#include <list>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace {

using reloco::error;
using reloco_fuzz::alloc_state;
using reloco_fuzz::input;
using reloco_fuzz::tracked;

reloco::allocator<reloco_fuzz::failing_allocator_tag> heap;

// ---- binary_heap ---------------------------------------------------------------------------------------------------

struct prio {
  std::uint16_t v = 0;
  tracked life{0};
  explicit prio(std::uint16_t value) noexcept : v(value), life(value) {}
  friend bool operator<(const prio &a, const prio &b) noexcept { return a.v < b.v; }
};

void run_heap(input &in) {
  auto made = reloco::binary_heap<prio>::try_allocate(heap.ref());
  if (!made) {
    return;
  }
  reloco::binary_heap<prio> h = std::move(*made);
  std::multiset<std::uint16_t> ref;
  while (in.size() >= 3) {
    const std::uint8_t op = in.take_byte();
    const auto v = static_cast<std::uint16_t>(in.take_byte() | in.take_byte() << 8U);
    alloc_state.fail_next = (op & 0x80U) != 0;
    switch (op % 6U) {
    case 0:
    case 1:
    case 2: {
      auto r = h.try_push(prio(v % 64U));
      if (r) {
        ref.insert(v % 64U);
      } else {
        RELOCO_FUZZ_CHECK(r.error() == error::allocation_failed);
      }
      break;
    }
    case 3: {
      auto r = h.try_pop();
      RELOCO_FUZZ_CHECK(r.has_value() == !ref.empty());
      if (r) {
        RELOCO_FUZZ_CHECK(r->v == *ref.rbegin());
        ref.erase(std::prev(ref.end()));
      } else {
        RELOCO_FUZZ_CHECK(r.error() == error::container_empty);
      }
      break;
    }
    case 4: {
      auto c = h.try_clone();
      if (c) {
        h = std::move(*c);
      } else {
        RELOCO_FUZZ_CHECK(c.error() == error::allocation_failed);
      }
      break;
    }
    default:
      if (v % 8U == 0) {
        h.clear();
        ref.clear();
      }
      break;
    }
    alloc_state.fail_next = false;
    RELOCO_FUZZ_CHECK(h.size() == ref.size());
    const auto top = h.try_peek();
    RELOCO_FUZZ_CHECK(top.has_value() == !ref.empty() && (!top || top->get().v == *ref.rbegin()));
    std::multiset<std::uint16_t> seen;
    for (const prio &p : h) {
      seen.insert(p.v);
    }
    RELOCO_FUZZ_CHECK(seen == ref);
    RELOCO_FUZZ_CHECK(tracked::live == static_cast<long>(ref.size()));
  }
  const reloco::vector<prio> sorted = std::move(h).into_sorted_vec();
  RELOCO_FUZZ_CHECK(sorted.size() == ref.size());
  auto it = ref.begin();
  for (const prio &p : sorted) {
    RELOCO_FUZZ_CHECK(p.v == *it++);
  }
}

// ---- lru_cache -----------------------------------------------------------------------------------------------------

void run_lru(input &in) {
  const std::size_t capacity = 1U + in.take_byte() % 16U;
  auto made = reloco::lru_cache<std::uint8_t, tracked>::try_create(capacity, heap.ref());
  if (!made) {
    return;
  }
  auto &cache = *made;
  std::list<std::pair<std::uint8_t, std::uint32_t>> ref; // most recently used first
  std::uint32_t counter = 0;
  auto find = [&](std::uint8_t k) {
    return std::find_if(ref.begin(), ref.end(), [k](const auto &e) { return e.first == k; });
  };

  while (in.size() >= 2) {
    const std::uint8_t op = in.take_byte();
    const std::uint8_t key = in.take_byte() % 24U;
    alloc_state.fail_next = (op & 0x80U) != 0;
    switch (op % 8U) {
    case 0:
    case 1: {
      const std::uint32_t value = ++counter;
      auto r = cache.try_put(key, tracked(value));
      RELOCO_FUZZ_CHECK_OK(r); // infallible once created (documented)
      auto it = find(key);
      if (it != ref.end()) {
        ref.erase(it);
      } else if (ref.size() == capacity) {
        ref.pop_back();
      }
      ref.emplace_front(key, value);
      break;
    }
    case 2: {
      auto r = cache.try_get(key);
      auto it = find(key);
      RELOCO_FUZZ_CHECK(r.has_value() == (it != ref.end()));
      if (r) {
        RELOCO_FUZZ_CHECK(r->get().value == it->second);
        ref.splice(ref.begin(), ref, it);
      } else {
        RELOCO_FUZZ_CHECK(r.error() == error::not_found);
      }
      break;
    }
    case 3: {
      auto r = cache.try_peek(key);
      auto it = find(key);
      RELOCO_FUZZ_CHECK(r.has_value() == (it != ref.end()) && (!r || r->get().value == it->second));
      RELOCO_FUZZ_CHECK(cache.contains(key) == (it != ref.end()));
      break;
    }
    case 4: {
      auto r = cache.try_remove(key);
      auto it = find(key);
      RELOCO_FUZZ_CHECK(r.has_value() == (it != ref.end()));
      if (r) {
        RELOCO_FUZZ_CHECK(r->value == it->second);
        ref.erase(it);
      }
      break;
    }
    case 5: {
      auto c = cache.try_clone();
      if (c) {
        cache = std::move(*c);
      } else {
        RELOCO_FUZZ_CHECK(c.error() == error::allocation_failed);
      }
      break;
    }
    default:
      if (key == 0) {
        cache.clear();
        ref.clear();
      }
      break;
    }
    alloc_state.fail_next = false;
    RELOCO_FUZZ_CHECK(cache.size() == ref.size() && cache.capacity() == capacity);
    RELOCO_FUZZ_CHECK(cache.is_full() == (ref.size() == capacity));
    auto it = ref.begin();
    for (const auto &entry : cache) {
      RELOCO_FUZZ_CHECK(it != ref.end() && entry.first == it->first && entry.second.value == it->second);
      ++it;
    }
    RELOCO_FUZZ_CHECK(it == ref.end());
  }
}

// ---- slot_map ------------------------------------------------------------------------------------------------------

void run_slot_map(input &in) {
  reloco::slot_map<tracked> m(heap.ref());
  std::map<reloco::slot_key, std::uint32_t> live;
  std::vector<reloco::slot_key> issued;
  std::uint32_t counter = 0;

  while (in.size() >= 2) {
    const std::uint8_t op = in.take_byte();
    const std::uint8_t pick = in.take_byte();
    alloc_state.fail_next = (op & 0x80U) != 0;
    const reloco::slot_key key = issued.empty() ? reloco::slot_key{} : issued[pick % issued.size()];
    switch (op % 6U) {
    case 0:
    case 1: {
      const std::uint32_t value = ++counter;
      auto r = m.try_insert(tracked(value));
      if (r) {
        RELOCO_FUZZ_CHECK(!r->is_null());
        RELOCO_FUZZ_CHECK(std::find(issued.begin(), issued.end(), *r) == issued.end()); // never issued twice
        issued.push_back(*r);
        live.emplace(*r, value);
      } else {
        RELOCO_FUZZ_CHECK(r.error() == error::allocation_failed);
      }
      break;
    }
    case 2: {
      auto r = m.try_get(key);
      const auto it = live.find(key);
      RELOCO_FUZZ_CHECK(r.has_value() == (it != live.end()) && m.contains(key) == (it != live.end()));
      RELOCO_FUZZ_CHECK(!r || r->get().value == it->second);
      break;
    }
    case 3: {
      auto r = m.remove(key);
      const auto it = live.find(key);
      RELOCO_FUZZ_CHECK(r.has_value() == (it != live.end()));
      if (r) {
        RELOCO_FUZZ_CHECK(r->value == it->second);
        live.erase(it);
      }
      break;
    }
    case 4: {
      const bool erased = m.erase(key);
      RELOCO_FUZZ_CHECK(erased == (live.erase(key) == 1));
      break;
    }
    default:
      if (pick % 16U == 0) {
        m.clear();
        live.clear();
      } else {
        RELOCO_FUZZ_CHECK(!m.contains(reloco::slot_key{}));
      }
      break;
    }
    alloc_state.fail_next = false;
    RELOCO_FUZZ_CHECK(m.size() == live.size());
    const auto values = m.values();
    for (std::size_t p = 0; p < values.size(); ++p) {
      const reloco::slot_key k = m.key_at(p);
      const auto it = live.find(k);
      RELOCO_FUZZ_CHECK(it != live.end() && values[p].value == it->second);
    }
    RELOCO_FUZZ_CHECK(tracked::live == static_cast<long>(live.size()));
  }
}

// ---- sparse sets ---------------------------------------------------------------------------------------------------

template <typename S, std::size_t Universe> void run_sparse(S &s, input &in) {
  std::vector<std::size_t> dense;
  while (in.size() >= 3) {
    const std::uint8_t op = in.take_byte();
    const std::size_t key = (in.take_byte() | static_cast<std::size_t>(in.take_byte()) << 8U) % (Universe + 8U);
    using index = typename S::index_type;
    const auto k = static_cast<index>(key);
    alloc_state.fail_next = (op & 0x80U) != 0;
    const auto at = std::find(dense.begin(), dense.end(), static_cast<std::size_t>(k));
    switch (op % 4U) {
    case 0:
    case 1: {
      auto r = s.try_insert(k);
      if (r) {
        RELOCO_FUZZ_CHECK(*r == (at == dense.end()));
        if (*r) {
          dense.push_back(k);
        }
      } else if (r.error() == error::out_of_range) {
        RELOCO_FUZZ_CHECK(static_cast<std::size_t>(k) >= Universe);
      } else {
        RELOCO_FUZZ_CHECK(r.error() == error::allocation_failed);
      }
      break;
    }
    case 2: {
      auto r = s.erase(k);
      RELOCO_FUZZ_CHECK(r.has_value() == (at != dense.end()));
      if (r) {
        const auto to = static_cast<std::size_t>(at - dense.begin());
        RELOCO_FUZZ_CHECK(r->to == to && r->from == dense.size() - 1);
        *at = dense.back();
        dense.pop_back();
      }
      break;
    }
    default: {
      const auto p = s.position(k);
      RELOCO_FUZZ_CHECK(p.has_value() == (at != dense.end()) && s.contains(k) == (at != dense.end()));
      RELOCO_FUZZ_CHECK(!p || *p == static_cast<std::size_t>(at - dense.begin()));
      if (key % 64U == 63U) {
        s.clear();
        dense.clear();
      }
      break;
    }
    }
    alloc_state.fail_next = false;
    RELOCO_FUZZ_CHECK(s.size() == dense.size());
    const auto d = s.dense();
    RELOCO_FUZZ_CHECK(d.size() == dense.size());
    for (std::size_t i = 0; i < d.size(); ++i) {
      RELOCO_FUZZ_CHECK(static_cast<std::size_t>(d[i]) == dense[i]);
    }
  }
}

// ---- bloom_filter --------------------------------------------------------------------------------------------------

void run_bloom(input &in) {
  const std::size_t bits = 1U + (in.take_byte() | static_cast<std::size_t>(in.take_byte()) << 8U) % 4096U;
  const std::uint32_t hashes = 1U + in.take_byte() % 8U;
  auto a = reloco::bloom_filter<std::uint32_t>::try_create_with(bits, hashes, heap.ref());
  auto b = reloco::bloom_filter<std::uint32_t>::try_create_with(bits, hashes, heap.ref());
  if (!a || !b) {
    return;
  }
  std::vector<std::uint32_t> in_a;
  std::vector<std::uint32_t> in_b;
  std::size_t last_bits = 0;
  while (in.size() >= 3) {
    const std::uint8_t op = in.take_byte();
    const auto v = static_cast<std::uint32_t>(in.take_byte() | in.take_byte() << 8U);
    switch (op % 5U) {
    case 0:
    case 1:
      a->insert(v);
      in_a.push_back(v);
      RELOCO_FUZZ_CHECK(a->bits_set() >= last_bits); // bits are only ever set
      break;
    case 2:
      b->insert(v);
      in_b.push_back(v);
      break;
    case 3:
      RELOCO_FUZZ_CHECK_OK(a->try_merge(*b));
      in_a.insert(in_a.end(), in_b.begin(), in_b.end());
      break;
    default:
      if (v % 16U == 0) {
        a->clear();
        in_a.clear();
        RELOCO_FUZZ_CHECK(a->bits_set() == 0);
      }
      break;
    }
    last_bits = a->bits_set();
    RELOCO_FUZZ_CHECK(last_bits <= a->bit_count());
    for (const std::uint32_t x : in_a) {
      RELOCO_FUZZ_CHECK(a->might_contain(x)); // never a false negative
    }
  }
  // A filter of another shape cannot be merged (sizes round up to 64 bits: one word more is another shape).
  auto other = reloco::bloom_filter<std::uint32_t>::try_create_with(bits + 64, hashes, heap.ref());
  if (other) {
    RELOCO_FUZZ_CHECK(!a->try_merge(*other));
  }
}

// ---- string_interner -----------------------------------------------------------------------------------------------

void run_interner(input &in) {
  reloco::string_interner names(heap.ref());
  std::map<std::string, std::uint32_t> ref;
  std::vector<std::string> by_symbol;
  while (in.size() >= 2) {
    const std::uint8_t op = in.take_byte();
    const std::size_t len = in.take_byte() % 12U;
    std::string text;
    for (std::size_t i = 0; i < len && in.size() > 0; ++i) {
      text.push_back(static_cast<char>('a' + in.take_byte() % 4U)); // a small alphabet: many repeats
    }
    const reloco::string_view view(text.data(), text.size());
    alloc_state.fail_next = (op & 0x80U) != 0;
    switch (op % 4U) {
    case 0:
    case 1: {
      auto s = names.try_intern(view);
      const auto it = ref.find(text);
      if (s) {
        if (it != ref.end()) {
          RELOCO_FUZZ_CHECK(s->index == it->second);
        } else {
          RELOCO_FUZZ_CHECK(s->index == by_symbol.size()); // dense, in interning order
          ref.emplace(text, s->index);
          by_symbol.push_back(text);
        }
      } else {
        RELOCO_FUZZ_CHECK(s.error() == error::allocation_failed && it == ref.end());
      }
      break;
    }
    case 2: {
      const auto f = names.find(view);
      const auto it = ref.find(text);
      RELOCO_FUZZ_CHECK(f.has_value() == (it != ref.end()) && (!f || f->index == it->second));
      break;
    }
    default:
      if (len == 0) {
        names.clear();
        ref.clear();
        by_symbol.clear();
      }
      break;
    }
    alloc_state.fail_next = false;
    RELOCO_FUZZ_CHECK(names.size() == by_symbol.size());
    for (std::uint32_t i = 0; i < by_symbol.size(); ++i) {
      const reloco::string_interner::symbol s{i};
      RELOCO_FUZZ_CHECK(names.contains(s));
      const reloco::string_view r = names.resolve(s);
      RELOCO_FUZZ_CHECK(std::string(r.data(), r.size()) == by_symbol[i]);
    }
    RELOCO_FUZZ_CHECK(!names.contains(reloco::string_interner::symbol{static_cast<std::uint32_t>(by_symbol.size())}));
  }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  input in(data, size);
  alloc_state = {};
  tracked::live = 0;
  switch (in.take_byte() % 7U) {
  case 0:
    run_heap(in);
    break;
  case 1:
    run_lru(in);
    break;
  case 2:
    run_slot_map(in);
    break;
  case 3: {
    reloco::sparse_set<std::uint16_t> s(heap.ref());
    run_sparse<reloco::sparse_set<std::uint16_t>, 600>(s, in);
    break;
  }
  case 4: {
    reloco::inline_sparse_set<64, std::uint8_t> s;
    run_sparse<reloco::inline_sparse_set<64, std::uint8_t>, 64>(s, in);
    break;
  }
  case 5:
    run_bloom(in);
    break;
  default:
    run_interner(in);
    break;
  }
  RELOCO_FUZZ_CHECK(tracked::live == 0);
  RELOCO_FUZZ_CHECK(alloc_state.outstanding == 0);
  return 0;
}
