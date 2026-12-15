// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// secure_vector against std::vector, with an allocator that checks every block it frees is all zero.
//
// Input: operations of two bytes each: [opcode] [argument]; opcode bit 7 makes the operation's allocation fail.
// Elements are never zero (secrets to be wiped). Checked after every operation: the same elements as the model; a
// failed operation changes nothing; the bytes an operation vacated (pop, erase, clear, a shrinking resize) are zero
// in the buffer; and every block given back to the allocator (growth, shrink_to_fit, a replaced buffer on move
// assignment, destruction) is all zero.

#include "fuzz_alloc.hpp"

#include <reloco/secure_vector.hpp>

#include <cstdint>
#include <utility>
#include <vector>

namespace {

using reloco::error;
using reloco_fuzz::alloc_state;
using reloco_fuzz::input;

using secret = std::uint32_t;
using model = std::vector<secret>;

reloco::allocator<reloco_fuzz::failing_allocator_tag> heap;

void check_same(const reloco::secure_vector<secret> &v, const model &ref) {
  RELOCO_FUZZ_CHECK(v.size() == ref.size() && v.capacity() >= v.size());
  for (std::size_t i = 0; i < ref.size(); ++i) {
    auto e = v.try_at(i);
    RELOCO_FUZZ_CHECK(e.has_value() && e->get() == ref[i]);
  }
  RELOCO_FUZZ_CHECK(!v.try_at(ref.size()).has_value());
}

/** @brief The elements [from, to) of @p v's buffer, past its size now, hold no secret any more. */
void check_vacated(const reloco::secure_vector<secret> &v, std::size_t from, std::size_t to) {
  if (from >= to) {
    return;
  }
  RELOCO_FUZZ_CHECK(to <= v.capacity());
  RELOCO_BEGIN_UNSAFE_BUFFER_USAGE
  // unsafe_data(): data() asserts on an empty vector, and emptying it is one of the cases checked here.
  RELOCO_FUZZ_CHECK(reloco_fuzz::all_zero(v.unsafe_data() + from, (to - from) * sizeof(secret)));
  RELOCO_END_UNSAFE_BUFFER_USAGE
}

bool memory_error(error e) { return e == error::allocation_failed; }

void run(input &in) {
  auto made = reloco::secure_vector<secret>::try_allocate(heap.ref());
  RELOCO_FUZZ_CHECK_OK(made);
  reloco::secure_vector<secret> v = std::move(*made);
  model ref;
  secret counter = 0;
  auto next = [&counter] { return (++counter << 1U) | 1U; }; // never zero

  while (in.size() >= 2) {
    const std::uint8_t op = in.take_byte();
    const std::size_t arg = in.take_byte();
    const std::size_t before = ref.size();
    alloc_state.fail_next = (op & 0x80U) != 0;
    switch (op % 12U) {
    case 0:
    case 1: {
      const secret s = next();
      auto r = v.try_push_back(s);
      if (r) {
        ref.push_back(s);
      } else {
        RELOCO_FUZZ_CHECK(memory_error(r.error()));
      }
      break;
    }
    case 2: {
      auto r = v.try_pop_back();
      RELOCO_FUZZ_CHECK(r.has_value() == !ref.empty());
      if (r) {
        ref.pop_back();
      }
      break;
    }
    case 3: {
      const std::size_t at = arg % (ref.size() + 2); // sometimes past the end
      const secret s = next();
      auto r = v.try_insert_at(at, s);
      if (r) {
        RELOCO_FUZZ_CHECK(at <= ref.size() && r->get() == s);
        ref.insert(ref.begin() + static_cast<std::ptrdiff_t>(at), s);
      } else {
        RELOCO_FUZZ_CHECK(at > ref.size() || memory_error(r.error()));
      }
      break;
    }
    case 4: {
      const std::size_t at = arg % (ref.size() + 1);
      auto r = v.try_erase_at(at);
      RELOCO_FUZZ_CHECK(r.has_value() == (at < ref.size()));
      if (r) {
        ref.erase(ref.begin() + static_cast<std::ptrdiff_t>(at));
      }
      break;
    }
    case 5: {
      const std::size_t n = arg % 48U;
      const bool with_value = (op & 0x40U) != 0;
      const secret s = next();
      auto r = with_value ? v.try_resize(n, s) : v.try_resize(n);
      if (r) {
        ref.resize(n, with_value ? s : secret{});
      } else {
        RELOCO_FUZZ_CHECK(n > ref.size() && memory_error(r.error()));
      }
      break;
    }
    case 6: {
      auto r = v.try_reserve(ref.size() + arg % 64U);
      RELOCO_FUZZ_CHECK(r.has_value() || memory_error(r.error()));
      break;
    }
    case 7: {
      auto r = v.try_shrink_to_fit();
      RELOCO_FUZZ_CHECK(r.has_value() || memory_error(r.error()));
      break;
    }
    case 8: {
      // The clone replaces the vector: the old buffer is wiped on the way out.
      auto c = v.try_clone();
      if (c) {
        check_same(*c, ref);
        v = std::move(*c);
      } else {
        RELOCO_FUZZ_CHECK(memory_error(c.error()));
      }
      break;
    }
    case 9: {
      const std::size_t at = arg % (ref.size() + 1);
      auto r = v.try_at(at);
      RELOCO_FUZZ_CHECK(r.has_value() == (at < ref.size()));
      if (r) {
        r->get() = next();
        ref[at] = r->get();
      }
      break;
    }
    case 10:
      if (arg % 4U == 0) {
        v.clear();
        ref.clear();
      }
      break;
    default: {
      // Built from a span of the model, then made the vector under test.
      auto f = reloco::secure_vector<secret>::try_allocate_from(heap.ref(),
                                                                reloco::span<const secret>(ref.data(), ref.size()));
      if (f) {
        check_same(*f, ref);
        v = std::move(*f);
      } else {
        RELOCO_FUZZ_CHECK(memory_error(f.error()));
      }
      break;
    }
    }
    alloc_state.fail_next = false;
    check_same(v, ref);
    if (ref.size() < before) {
      check_vacated(v, ref.size(), before);
    }
  }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  input in(data, size);
  alloc_state = {};
  alloc_state.expect_wiped = true;
  run(in);
  RELOCO_FUZZ_CHECK(alloc_state.outstanding == 0);
  return 0;
}
