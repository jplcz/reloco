// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

// The map containers driven by fuzzer-chosen operations and compared with std::map after each one.
//
// Input: [container] then operations of two bytes each: [opcode] [key]. Opcode bit 7 makes the operation's first
// allocation fail. Containers: map (red-black), tree_map, btree_map with B = 2 and the default B, flat_map,
// sso_flat_map (4 entries inline), flat_hash_map, inline_flat_map (16 entries, capacity_exceeded beyond). Checked after
// every operation: the same entries as the model (in key order for the ordered maps), a failed operation changes
// nothing, and at the end no element is alive and nothing is allocated.

#include "fuzz_alloc.hpp"

#include <reloco/btree_map.hpp>
#include <reloco/flat_hash_map.hpp>
#include <reloco/flat_map.hpp>
#include <reloco/inline_flat_map.hpp>
#include <reloco/map.hpp>
#include <reloco/sso_flat_map.hpp>
#include <reloco/tree_map.hpp>

#include <functional>
#include <map>
#include <type_traits>
#include <utility>

namespace {

using reloco::error;
using reloco_fuzz::alloc_state;
using reloco_fuzz::input;
using reloco_fuzz::tracked;

using key_type = std::uint8_t;
using model = std::map<key_type, std::uint32_t>;

reloco::allocator<reloco_fuzz::failing_allocator_tag> alloc;

template <typename M, typename = void> struct has_bounds : std::false_type {};
template <typename M>
struct has_bounds<M, std::void_t<decltype(std::declval<M &>().lower_bound(key_type{}))>> : std::true_type {};

template <typename M, typename = void> struct has_pop : std::false_type {};
template <typename M> struct has_pop<M, std::void_t<decltype(std::declval<M &>().try_pop_first())>> : std::true_type {};

template <typename M, typename = void> struct has_retain : std::false_type {};
template <typename M>
struct has_retain<M, std::void_t<decltype(std::declval<M &>().retain(
                         std::declval<bool (*)(const key_type &, tracked &) noexcept>()))>> : std::true_type {};

template <typename M, typename = void> struct has_upper_bound : std::false_type {};
template <typename M>
struct has_upper_bound<M, std::void_t<decltype(std::declval<M &>().upper_bound(key_type{}))>> : std::true_type {};

template <bool Ordered, typename M> void check_equal(const M &m, const model &ref) {
  RELOCO_FUZZ_CHECK(m.size() == ref.size());
  RELOCO_FUZZ_CHECK(m.empty() == ref.empty());
  if constexpr (Ordered) {
    auto it = ref.begin();
    for (const auto &entry : m) {
      RELOCO_FUZZ_CHECK(it != ref.end());
      RELOCO_FUZZ_CHECK(entry.first == it->first && entry.second.value == it->second);
      ++it;
    }
    RELOCO_FUZZ_CHECK(it == ref.end());
  } else {
    std::size_t n = 0;
    for (const auto &entry : m) {
      const auto it = ref.find(entry.first);
      RELOCO_FUZZ_CHECK(it != ref.end() && it->second == entry.second.value);
      ++n;
    }
    RELOCO_FUZZ_CHECK(n == ref.size());
  }
}

/** @brief The fixed capacity of an inline map; 0 for the growable ones. */
template <typename M> struct inline_capacity : std::integral_constant<std::size_t, 0> {};
template <typename K, typename V, std::size_t N, typename C>
struct inline_capacity<reloco::inline_flat_map<K, V, N, C>> : std::integral_constant<std::size_t, N> {};

template <typename M, bool Ordered> void run_on(M &m, input &in);

template <typename M, bool Ordered> void run(input &in) {
  if constexpr (inline_capacity<M>::value != 0) {
    M m; // no allocator: the capacity is part of the type
    run_on<M, Ordered>(m, in);
  } else {
    auto made = M::try_allocate(alloc.ref());
    if (made) {
      run_on<M, Ordered>(*made, in);
    }
  }
}

/** @brief An insert's failure other than already_exists: memory, or a full inline map. */
template <typename M> bool insert_error(error e, std::size_t size) {
  if constexpr (inline_capacity<M>::value != 0) {
    return e == error::capacity_exceeded && size == inline_capacity<M>::value;
  } else {
    return e == error::allocation_failed;
  }
}

template <typename M, bool Ordered> void run_on(M &m, input &in) {
  model ref;
  std::uint32_t counter = 0;

  while (in.size() >= 2) {
    const std::uint8_t op = in.take_byte();
    const key_type key = in.take_byte();
    alloc_state.fail_next = (op & 0x80U) != 0;
    switch (op % 10U) {
    case 0:
    case 1:
    case 2: {
      const std::uint32_t value = ++counter;
      auto r = m.try_insert(key, tracked(value));
      if (r) {
        RELOCO_FUZZ_CHECK(ref.emplace(key, value).second);
      } else if (r.error() == error::already_exists) {
        RELOCO_FUZZ_CHECK(ref.count(key) == 1);
      } else {
        RELOCO_FUZZ_CHECK(insert_error<M>(r.error(), ref.size()));
      }
      break;
    }
    case 3:
    case 4: {
      auto r = m.try_remove(key);
      RELOCO_FUZZ_CHECK(r.has_value() == (ref.erase(key) == 1));
      break;
    }
    case 5: {
      auto r = m.try_at(key);
      const auto it = ref.find(key);
      RELOCO_FUZZ_CHECK(r.has_value() == (it != ref.end()));
      if (r) {
        RELOCO_FUZZ_CHECK(r->get().value == it->second);
        // Mapped values are mutable in place.
        r->get().value = ++counter;
        it->second = counter;
      } else {
        RELOCO_FUZZ_CHECK(r.error() == error::not_found);
      }
      break;
    }
    case 6:
      if constexpr (has_bounds<M>::value) {
        auto lb = m.lower_bound(key);
        auto rlb = ref.lower_bound(key);
        RELOCO_FUZZ_CHECK((lb == m.end()) == (rlb == ref.end()));
        if (rlb != ref.end()) {
          RELOCO_FUZZ_CHECK(lb->first == rlb->first);
        }
      }
      if constexpr (has_upper_bound<M>::value) {
        auto ub = m.upper_bound(key);
        auto rub = ref.upper_bound(key);
        RELOCO_FUZZ_CHECK((ub == m.end()) == (rub == ref.end()));
        if (rub != ref.end()) {
          RELOCO_FUZZ_CHECK(ub->first == rub->first);
        }
      }
      break;
    case 7:
      if constexpr (has_pop<M>::value) {
        auto r = (key & 1U) != 0 ? m.try_pop_first() : m.try_pop_last();
        RELOCO_FUZZ_CHECK(r.has_value() == !ref.empty());
        if (r) {
          const auto it = (key & 1U) != 0 ? ref.begin() : std::prev(ref.end());
          RELOCO_FUZZ_CHECK(r->first == it->first && r->second.value == it->second);
          ref.erase(it);
        }
      }
      break;
    case 8: {
      // Clone, compare, and make the clone the container under test, so the clone's own state is fuzzed too.
      auto c = m.try_clone();
      if (c) {
        check_equal<Ordered>(*c, ref);
        m = std::move(*c);
      } else {
        RELOCO_FUZZ_CHECK(c.error() == error::allocation_failed);
      }
      break;
    }
    default:
      if constexpr (has_retain<M>::value) {
        // Keep the keys sharing the low bits of `key` with the operand.
        static key_type mask;
        mask = key;
        m.retain([](const key_type &k, tracked &) noexcept { return (k & 3U) != (mask & 3U); });
        for (auto it = ref.begin(); it != ref.end();) {
          it = (it->first & 3U) != (mask & 3U) ? std::next(it) : ref.erase(it);
        }
      } else if (key == 0) {
        m.clear();
        ref.clear();
      }
      break;
    }
    alloc_state.fail_next = false;
    check_equal<Ordered>(m, ref);
    RELOCO_FUZZ_CHECK(tracked::live >= static_cast<long>(ref.size()));
  }
}

template <typename M, bool Ordered> void run_and_check(input &in) {
  alloc_state = {};
  tracked::live = 0;
  run<M, Ordered>(in);
  RELOCO_FUZZ_CHECK(tracked::live == 0);
  RELOCO_FUZZ_CHECK(alloc_state.outstanding == 0);
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  input in(data, size);
  switch (in.take_byte() % 8U) {
  case 0:
    run_and_check<reloco::map<key_type, tracked>, true>(in);
    break;
  case 1:
    run_and_check<reloco::tree_map<key_type, tracked>, true>(in);
    break;
  case 2:
    run_and_check<reloco::btree_map<key_type, tracked, std::less<key_type>, 2>, true>(in);
    break;
  case 3:
    run_and_check<reloco::btree_map<key_type, tracked>, true>(in);
    break;
  case 4:
    run_and_check<reloco::flat_map<key_type, tracked>, true>(in);
    break;
  case 5:
    run_and_check<reloco::sso_flat_map<key_type, tracked, 4>, true>(in);
    break;
  case 6:
    run_and_check<reloco::flat_hash_map<key_type, tracked>, false>(in);
    break;
  default:
    run_and_check<reloco::inline_flat_map<key_type, tracked, 16>, true>(in);
    break;
  }
  return 0;
}
