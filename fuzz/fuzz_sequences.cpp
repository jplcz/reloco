// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

// The vector and deque containers driven by fuzzer-chosen operations and compared with std::deque after each one.
//
// Input: [container] then operations of two bytes each: [opcode] [argument]. Opcode bit 7 makes the operation's
// first allocation fail. Containers: vector, sso_vector (4 inline), inline_vector (32), vec_deque, sso_vec_deque
// (4 inline), inline_vec_deque (32), and outline_vector and outline_vec_deque over a caller's buffer of 32 elements. Elements count their live instances and are not trivially relocatable, so
// the element-by-element move paths run. Checked after every operation: the same elements as the model, a failed
// operation changes nothing, and at the end no element is alive and nothing is allocated.

#include "fuzz_alloc.hpp"

#include <reloco/inline_vec_deque.hpp>
#include <reloco/inline_vector.hpp>
#include <reloco/outline_vec_deque.hpp>
#include <reloco/outline_vector.hpp>
#include <reloco/sso_vec_deque.hpp>
#include <reloco/sso_vector.hpp>
#include <reloco/vec_deque.hpp>
#include <reloco/vector.hpp>

#include <algorithm>
#include <array>
#include <deque>
#include <type_traits>
#include <utility>

namespace {

using reloco::error;
using reloco_fuzz::alloc_state;
using reloco_fuzz::input;
using reloco_fuzz::tracked;

using model = std::deque<std::uint32_t>;

reloco::allocator<reloco_fuzz::failing_allocator_tag> alloc;

#define RELOCO_FUZZ_HAS(name, expr)                                                                                   \
  template <typename C, typename = void> struct name : std::false_type {};                                         \
  template <typename C> struct name<C, std::void_t<decltype(expr)>> : std::true_type {};

RELOCO_FUZZ_HAS(has_allocate, C::try_allocate(std::declval<reloco::allocator_ref>()))
RELOCO_FUZZ_HAS(has_push_front, std::declval<C &>().try_push_front(std::declval<tracked>()))
RELOCO_FUZZ_HAS(has_pop_front, std::declval<C &>().try_pop_front())
RELOCO_FUZZ_HAS(has_rotate, std::declval<C &>().rotate_left(std::size_t{}))
RELOCO_FUZZ_HAS(has_reserve, std::declval<C &>().try_reserve(std::size_t{}))
RELOCO_FUZZ_HAS(has_shrink, std::declval<C &>().shrink_to_fit())
RELOCO_FUZZ_HAS(has_retain, std::declval<C &>().retain(std::declval<bool (*)(const tracked &) noexcept>()))
RELOCO_FUZZ_HAS(has_clone, std::declval<const C &>().try_clone())

#undef RELOCO_FUZZ_HAS

/** @brief Errors a growing operation may report: memory, or a full inline container. */
bool growth_error(error e) noexcept { return e == error::allocation_failed || e == error::capacity_exceeded; }

template <typename C> void check_equal(const C &c, const model &ref) {
  RELOCO_FUZZ_CHECK(c.size() == ref.size());
  for (std::size_t i = 0; i < ref.size(); ++i) {
    auto e = c.try_at(i);
    RELOCO_FUZZ_CHECK(e.has_value() && e->get().value == ref[i]);
  }
  RELOCO_FUZZ_CHECK(!c.try_at(ref.size()).has_value());
}

template <typename C> void run_on(C &c, input &in);

template <typename C> struct is_outline : std::false_type {};
template <typename T> struct is_outline<reloco::outline_vector<T>> : std::true_type {};
template <typename T> struct is_outline<reloco::outline_vec_deque<T>> : std::true_type {};

template <typename C> void run(input &in) {
  if constexpr (is_outline<C>::value) {
    // The caller's buffer: 32 elements' worth, aligned for them, outliving the container.
    alignas(tracked) std::array<std::byte, 32 * sizeof(tracked)> storage{};
    C c(reloco::span<std::byte>(storage.data(), storage.size()));
    run_on(c, in);
  } else if constexpr (has_allocate<C>::value) {
    auto made = C::try_allocate(alloc.ref());
    if (made) {
      run_on(*made, in);
    }
  } else {
    C c; // inline containers have no allocator
    run_on(c, in);
  }
}

template <typename C> void run_on(C &c, input &in) {
  model ref;
  std::uint32_t counter = 0;

  while (in.size() >= 2) {
    const std::uint8_t op = in.take_byte();
    const std::size_t arg = in.take_byte();
    alloc_state.fail_next = (op & 0x80U) != 0;
    switch (op % 14U) {
    case 0:
    case 1: {
      const std::uint32_t v = ++counter;
      auto r = c.try_push_back(tracked(v));
      if (r) {
        ref.push_back(v);
      } else {
        RELOCO_FUZZ_CHECK(growth_error(r.error()));
      }
      break;
    }
    case 2:
      if constexpr (has_push_front<C>::value) {
        const std::uint32_t v = ++counter;
        auto r = c.try_push_front(tracked(v));
        if (r) {
          ref.push_front(v);
        } else {
          RELOCO_FUZZ_CHECK(growth_error(r.error()));
        }
      }
      break;
    case 3: {
      auto r = c.try_pop_back();
      RELOCO_FUZZ_CHECK(r.has_value() == !ref.empty());
      if (r) {
        ref.pop_back();
      }
      break;
    }
    case 4:
      if constexpr (has_pop_front<C>::value) {
        auto r = c.try_pop_front();
        RELOCO_FUZZ_CHECK(r.has_value() == !ref.empty());
        if (r) {
          ref.pop_front();
        }
      }
      break;
    case 5: {
      const std::size_t index = ref.empty() ? arg % 2 : arg % (ref.size() + 2); // sometimes past the end
      const std::uint32_t v = ++counter;
      auto r = c.try_insert_at(index, tracked(v));
      if (r) {
        RELOCO_FUZZ_CHECK(index <= ref.size());
        ref.insert(ref.begin() + static_cast<std::ptrdiff_t>(index), v);
      } else {
        RELOCO_FUZZ_CHECK(index > ref.size() || growth_error(r.error()));
      }
      break;
    }
    case 6: {
      const std::size_t index = arg % (ref.size() + 1);
      auto r = c.try_erase_at(index);
      RELOCO_FUZZ_CHECK(r.has_value() == (index < ref.size()));
      if (r) {
        ref.erase(ref.begin() + static_cast<std::ptrdiff_t>(index));
      }
      break;
    }
    case 7:
      if constexpr (has_rotate<C>::value) {
        if (!ref.empty()) {
          const std::size_t n = arg % ref.size();
          if ((op & 1U) != 0) {
            c.rotate_left(n);
            std::rotate(ref.begin(), ref.begin() + static_cast<std::ptrdiff_t>(n), ref.end());
          } else {
            c.rotate_right(n);
            std::rotate(ref.rbegin(), ref.rbegin() + static_cast<std::ptrdiff_t>(n), ref.rend());
          }
        }
      }
      break;
    case 8:
      if constexpr (has_reserve<C>::value) {
        auto r = c.try_reserve(ref.size() + arg);
        RELOCO_FUZZ_CHECK(r.has_value() || growth_error(r.error()));
      }
      break;
    case 9:
      if constexpr (has_shrink<C>::value) {
        auto r = c.shrink_to_fit();
        RELOCO_FUZZ_CHECK(r.has_value() || r.error() == error::allocation_failed);
      }
      break;
    case 10:
      if constexpr (has_retain<C>::value) {
        static std::size_t modulus;
        modulus = 2 + arg % 3;
        c.retain([](const tracked &t) noexcept { return t.value % modulus != 0; });
        ref.erase(std::remove_if(ref.begin(), ref.end(), [](std::uint32_t v) { return v % modulus == 0; }),
                  ref.end());
      }
      break;
    case 11:
      if constexpr (has_clone<C>::value) {
        auto copy = c.try_clone();
        if (copy) {
          check_equal(*copy, ref);
          c = std::move(*copy);
        } else {
          RELOCO_FUZZ_CHECK(growth_error(copy.error()));
        }
      }
      break;
    case 12: {
      const std::size_t index = arg % (ref.size() + 1);
      auto r = c.try_at(index);
      RELOCO_FUZZ_CHECK(r.has_value() == (index < ref.size()));
      if (r) {
        r->get().value = ++counter;
        ref[index] = counter;
      }
      break;
    }
    default:
      if (arg == 0) {
        c.clear();
        ref.clear();
      }
      break;
    }
    alloc_state.fail_next = false;
    check_equal(c, ref);
    RELOCO_FUZZ_CHECK(tracked::live >= static_cast<long>(ref.size()));
  }
}

template <typename C> void run_and_check(input &in) {
  alloc_state = {};
  tracked::live = 0;
  run<C>(in);
  RELOCO_FUZZ_CHECK(tracked::live == 0);
  RELOCO_FUZZ_CHECK(alloc_state.outstanding == 0);
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  input in(data, size);
  switch (in.take_byte() % 8U) {
  case 0:
    run_and_check<reloco::vector<tracked>>(in);
    break;
  case 1:
    run_and_check<reloco::sso_vector<tracked, 4>>(in);
    break;
  case 2:
    run_and_check<reloco::inline_vector<tracked, 32>>(in);
    break;
  case 3:
    run_and_check<reloco::vec_deque<tracked>>(in);
    break;
  case 4:
    run_and_check<reloco::sso_vec_deque<tracked, 4>>(in);
    break;
  case 5:
    run_and_check<reloco::inline_vec_deque<tracked, 32>>(in);
    break;
  case 6:
    run_and_check<reloco::outline_vector<tracked>>(in);
    break;
  default:
    run_and_check<reloco::outline_vec_deque<tracked>>(in);
    break;
  }
  return 0;
}
