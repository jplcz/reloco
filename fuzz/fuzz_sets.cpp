// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// The set containers driven by fuzzer-chosen operations and compared with std::set after each one.
//
// Input: [container] then operations of two bytes each: [opcode] [key]. Opcode bit 7 makes the operation's first
// allocation fail. Containers: set (red-black), tree_set, btree_set with B = 2 and the default B, flat_set,
// inline_flat_set (16 elements), sso_flat_set (4 inline), flat_hash_set. Elements count their live instances.
//
// Checked after every operation: the same elements as the model (in order, for the ordered sets); insert reports
// duplicates as already_exists and a full inline_flat_set as capacity_exceeded; a failed operation changes nothing;
// first/last, pop_first/pop_last, lower_bound/upper_bound and retain agree with the model. At the end no element is
// alive and nothing is allocated.

#include "fuzz_alloc.hpp"

#include <reloco/btree_set.hpp>
#include <reloco/flat_hash_set.hpp>
#include <reloco/flat_set.hpp>
#include <reloco/inline_flat_set.hpp>
#include <reloco/set.hpp>
#include <reloco/sso_flat_set.hpp>
#include <reloco/tree_set.hpp>

#include <functional>
#include <iterator>
#include <set>
#include <type_traits>
#include <utility>

namespace {

using reloco::error;
using reloco_fuzz::alloc_state;
using reloco_fuzz::input;
using reloco_fuzz::tracked;

using key_type = std::uint8_t;
using model = std::set<key_type>;

/** @brief A set element: ordered and hashed by its key, counting live instances through `tracked`. */
struct elem {
  key_type key = 0;
  tracked life{0};

  explicit elem(key_type k) noexcept : key(k), life(k) {}
  friend bool operator<(const elem &a, const elem &b) noexcept { return a.key < b.key; }
  friend bool operator==(const elem &a, const elem &b) noexcept { return a.key == b.key; }
};

struct elem_hash {
  std::size_t operator()(const elem &e) const noexcept { return e.key * std::size_t{2654435761U}; }
};

reloco::allocator<reloco_fuzz::failing_allocator_tag> alloc;

#define RELOCO_FUZZ_HAS(name, expr)                                                                                    \
  template <typename S, typename = void> struct name : std::false_type {};                                             \
  template <typename S> struct name<S, std::void_t<decltype(expr)>> : std::true_type {}

RELOCO_FUZZ_HAS(has_allocate, S::try_allocate(std::declval<reloco::allocator_ref>()));
RELOCO_FUZZ_HAS(has_first, std::declval<const S &>().try_first());
RELOCO_FUZZ_HAS(has_pop, std::declval<S &>().try_pop_first());
RELOCO_FUZZ_HAS(has_bounds, std::declval<const S &>().lower_bound(std::declval<const elem &>()));
RELOCO_FUZZ_HAS(has_retain, std::declval<S &>().retain(std::declval<bool (*)(const elem &) noexcept>()));
RELOCO_FUZZ_HAS(has_take, std::declval<S &>().try_take(std::declval<const elem &>()));

template <bool Ordered, typename S> void check_equal(const S &s, const model &ref) {
  RELOCO_FUZZ_CHECK(s.size() == ref.size());
  RELOCO_FUZZ_CHECK(s.empty() == ref.empty());
  if constexpr (Ordered) {
    auto it = ref.begin();
    for (const elem &e : s) {
      RELOCO_FUZZ_CHECK(it != ref.end() && e.key == *it && e.life.value == e.key);
      ++it;
    }
    RELOCO_FUZZ_CHECK(it == ref.end());
  } else {
    std::size_t n = 0;
    for (const elem &e : s) {
      RELOCO_FUZZ_CHECK(ref.count(e.key) == 1 && e.life.value == e.key);
      ++n;
    }
    RELOCO_FUZZ_CHECK(n == ref.size());
  }
}

template <typename S, bool Ordered, std::size_t Capacity> void run_on(S &s, input &in) {
  model ref;
  while (in.size() >= 2) {
    const std::uint8_t op = in.take_byte();
    const key_type key = in.take_byte();
    alloc_state.fail_next = (op & 0x80U) != 0;
    switch (op % 10U) {
    case 0:
    case 1:
    case 2: {
      auto r = s.try_insert(elem(key));
      if (r) {
        RELOCO_FUZZ_CHECK(r->get().key == key);
        RELOCO_FUZZ_CHECK(ref.insert(key).second);
      } else if (r.error() == error::already_exists) {
        RELOCO_FUZZ_CHECK(ref.count(key) == 1);
      } else if (r.error() == error::capacity_exceeded) {
        RELOCO_FUZZ_CHECK(ref.size() == Capacity && ref.count(key) == 0);
      } else {
        RELOCO_FUZZ_CHECK(r.error() == error::allocation_failed);
      }
      break;
    }
    case 3:
    case 4: {
      if constexpr (has_take<S>::value) {
        if ((op & 1U) != 0) {
          auto t = s.try_take(elem(key));
          RELOCO_FUZZ_CHECK(t.has_value() == (ref.erase(key) == 1));
          RELOCO_FUZZ_CHECK(!t || t->key == key);
          break;
        }
      }
      auto r = s.try_remove(elem(key));
      RELOCO_FUZZ_CHECK(r.has_value() == (ref.erase(key) == 1));
      RELOCO_FUZZ_CHECK(r || r.error() == error::not_found);
      break;
    }
    case 5:
      RELOCO_FUZZ_CHECK(s.contains(elem(key)) == (ref.count(key) == 1));
      if constexpr (has_first<S>::value) {
        auto f = s.try_first();
        auto l = s.try_last();
        RELOCO_FUZZ_CHECK(f.has_value() == !ref.empty() && l.has_value() == !ref.empty());
        if (f) {
          RELOCO_FUZZ_CHECK(f->get().key == *ref.begin() && l->get().key == *ref.rbegin());
        }
      }
      break;
    case 6:
      if constexpr (has_bounds<S>::value) {
        auto lb = s.lower_bound(elem(key));
        auto ub = s.upper_bound(elem(key));
        auto rlb = ref.lower_bound(key);
        auto rub = ref.upper_bound(key);
        RELOCO_FUZZ_CHECK((lb == s.end()) == (rlb == ref.end()) && (ub == s.end()) == (rub == ref.end()));
        RELOCO_FUZZ_CHECK((rlb == ref.end() || lb->key == *rlb) && (rub == ref.end() || ub->key == *rub));
      }
      break;
    case 7:
      if constexpr (has_pop<S>::value) {
        auto r = (key & 1U) != 0 ? s.try_pop_first() : s.try_pop_last();
        RELOCO_FUZZ_CHECK(r.has_value() == !ref.empty());
        if (r) {
          const auto it = (key & 1U) != 0 ? ref.begin() : std::prev(ref.end());
          RELOCO_FUZZ_CHECK(r->key == *it);
          ref.erase(it);
        } else {
          RELOCO_FUZZ_CHECK(r.error() == error::container_empty);
        }
      }
      break;
    case 8: {
      // Clone, compare, and continue with the clone, so its own state is fuzzed too.
      auto c = s.try_clone();
      if (c) {
        check_equal<Ordered>(*c, ref);
        s = std::move(*c);
      } else {
        RELOCO_FUZZ_CHECK(c.error() == error::allocation_failed);
      }
      break;
    }
    default:
      if constexpr (has_retain<S>::value) {
        static key_type mask;
        mask = key;
        s.retain([](const elem &e) noexcept { return (e.key & 3U) != (mask & 3U); });
        for (auto it = ref.begin(); it != ref.end();) {
          it = (*it & 3U) != (mask & 3U) ? std::next(it) : ref.erase(it);
        }
      } else if (key < 8) {
        s.clear();
        ref.clear();
      }
      break;
    }
    alloc_state.fail_next = false;
    check_equal<Ordered>(s, ref);
    // Live elements: exactly the container's, none left over from the operation.
    RELOCO_FUZZ_CHECK(tracked::live == static_cast<long>(ref.size()));
  }
}

template <typename S, bool Ordered, std::size_t Capacity = 0> void run(input &in) {
  alloc_state = {};
  tracked::live = 0;
  {
    if constexpr (has_allocate<S>::value) {
      auto made = S::try_allocate(alloc.ref());
      if (made) {
        run_on<S, Ordered, Capacity>(*made, in);
      }
    } else {
      S s;
      run_on<S, Ordered, Capacity>(s, in);
    }
  }
  RELOCO_FUZZ_CHECK(tracked::live == 0);
  RELOCO_FUZZ_CHECK(alloc_state.outstanding == 0);
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  input in(data, size);
  switch (in.take_byte() % 8U) {
  case 0:
    run<reloco::set<elem>, true>(in);
    break;
  case 1:
    run<reloco::tree_set<elem>, true>(in);
    break;
  case 2:
    run<reloco::btree_set<elem, std::less<elem>, 2>, true>(in);
    break;
  case 3:
    run<reloco::btree_set<elem>, true>(in);
    break;
  case 4:
    run<reloco::flat_set<elem>, true>(in);
    break;
  case 5:
    run<reloco::inline_flat_set<elem, 16>, true, 16>(in);
    break;
  case 6:
    run<reloco::sso_flat_set<elem, 4>, true>(in);
    break;
  default:
    run<reloco::flat_hash_set<elem, elem_hash>, false>(in);
    break;
  }
  return 0;
}
