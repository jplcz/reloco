// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// The single-owner and type-erased owners against models: unique_ptr, unique_polymorphic_ptr, intrusive_ptr,
// boxed_slice, any, function and cow.
//
// Input: [owner] then operations of three bytes: [opcode] [slot] [argument]; opcode bit 7 makes the operation's
// allocation fail. Four slots per run. Values count their live instances (reloco_fuzz::tracked), so a leak or a
// double destruction shows; ASan reports a use after free or a free of the wrong size.
// - unique_ptr, unique_polymorphic_ptr (two derived types, one small and one large, destroyed through the base):
//   create, move, swap, reset; each slot holds the model's value.
// - intrusive_ptr: create, copy, move, swap, reset, intrusive_from_this; use_count matches the model, an object dies
//   with its last pointer.
// - boxed_slice: create (default, filled, from a span), write an element, move; the elements match the model.
// - any and function: small (inline) and large (heap) payloads; create, clone, move, swap, reset, typed get with
//   the right and the wrong type, call.
// - cow over a vector: borrow, own, to_mut (clones a borrowed value), into_owned, try_clone; the borrowed source is
//   never changed.
// - inplace_function: small and large captures (relocated, never heap-allocated); move, move-assign, swap (both,
//   one or neither engaged), reset, call.
// - optional: emplace, insert, replace, take, take_if, get_or_insert, swap, copy and move (Rust-style: moving
//   empties the source) construction and assignment.
// Checked after every operation: exactly the model's values are alive; at the end nothing is alive or allocated.

#include "fuzz_alloc.hpp"

#include <reloco/any.hpp>
#include <reloco/boxed_slice.hpp>
#include <reloco/cow.hpp>
#include <reloco/function.hpp>
#include <reloco/inplace_function.hpp>
#include <reloco/intrusive_ptr.hpp>
#include <reloco/optional.hpp>
#include <reloco/unique_polymorphic_ptr.hpp>
#include <reloco/unique_ptr.hpp>
#include <reloco/vector.hpp>

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <utility>
#include <vector>

namespace {

using reloco::error;
using reloco_fuzz::alloc_state;
using reloco_fuzz::input;
using reloco_fuzz::tracked;

reloco::allocator<reloco_fuzz::failing_allocator_tag> heap;

constexpr std::size_t slots = 4;

bool memory_error(error e) { return e == error::allocation_failed; }

long live_of(const std::array<std::uint32_t, slots> &m) {
  long n = 0;
  for (const std::uint32_t v : m) {
    n += v != 0 ? 1 : 0;
  }
  return n;
}

// ---- unique_ptr -----------------------------------------------------------------------------------------------------

void run_unique(input &in) {
  std::array<reloco::unique_ptr<tracked>, slots> s{};
  std::array<std::uint32_t, slots> m{};
  std::uint32_t counter = 0;
  while (in.size() >= 3) {
    const std::uint8_t op = in.take_byte();
    const std::size_t a = in.take_byte() % slots;
    const std::size_t b = in.take_byte() % slots;
    alloc_state.fail_next = (op & 0x80U) != 0;
    switch (op % 4U) {
    case 0: {
      const std::uint32_t v = ++counter;
      auto r = reloco::unique_ptr<tracked>::try_allocate(heap.ref(), v);
      if (r) {
        s[a] = std::move(*r);
        m[a] = v;
      } else {
        RELOCO_FUZZ_CHECK(memory_error(r.error()));
      }
      break;
    }
    case 1:
      if (a != b) {
        s[b] = std::move(s[a]);
        m[b] = std::exchange(m[a], 0);
      }
      break;
    case 2:
      std::swap(s[a], s[b]);
      std::swap(m[a], m[b]);
      break;
    default:
      s[a].reset();
      m[a] = 0;
      break;
    }
    alloc_state.fail_next = false;
    for (std::size_t i = 0; i < slots; ++i) {
      RELOCO_FUZZ_CHECK(static_cast<bool>(s[i]) == (m[i] != 0) && (!s[i] || s[i].get()->value == m[i]));
    }
    RELOCO_FUZZ_CHECK(tracked::live == live_of(m));
  }
}

// ---- unique_polymorphic_ptr -----------------------------------------------------------------------------------------

struct base {
  virtual ~base() = default;
  [[nodiscard]] virtual std::uint32_t value() const noexcept = 0;
  [[nodiscard]] virtual int kind() const noexcept = 0;
  base() = default;
  base(const base &) = delete;
  base &operator=(const base &) = delete;
};

struct small_derived final : base {
  tracked t;
  explicit small_derived(std::uint32_t v) noexcept : t(v) {}
  [[nodiscard]] std::uint32_t value() const noexcept override { return t.value; }
  [[nodiscard]] int kind() const noexcept override { return 1; }
};

struct large_derived final : base {
  std::array<std::uint64_t, 16> pad{};
  tracked t;
  explicit large_derived(std::uint32_t v) noexcept : t(v) { pad.fill(v); }
  [[nodiscard]] std::uint32_t value() const noexcept override {
    for (const std::uint64_t p : pad) {
      RELOCO_FUZZ_CHECK(p == t.value); // the whole object is intact
    }
    return t.value;
  }
  [[nodiscard]] int kind() const noexcept override { return 2; }
};

void run_polymorphic(input &in) {
  using ptr = reloco::unique_polymorphic_ptr<base>;
  std::array<ptr, slots> s{};
  std::array<std::uint32_t, slots> m{};
  std::array<int, slots> kinds{};
  std::uint32_t counter = 0;
  while (in.size() >= 3) {
    const std::uint8_t op = in.take_byte();
    const std::size_t a = in.take_byte() % slots;
    const std::size_t b = in.take_byte() % slots;
    alloc_state.fail_next = (op & 0x80U) != 0;
    switch (op % 4U) {
    case 0: {
      const std::uint32_t v = ++counter;
      const bool large = (op & 0x40U) != 0;
      auto r =
          large ? ptr::try_allocate<large_derived>(heap.ref(), v) : ptr::try_allocate<small_derived>(heap.ref(), v);
      if (r) {
        s[a] = std::move(*r);
        m[a] = v;
        kinds[a] = large ? 2 : 1;
      } else {
        RELOCO_FUZZ_CHECK(memory_error(r.error()));
      }
      break;
    }
    case 1:
      if (a != b) {
        s[b] = std::move(s[a]);
        m[b] = std::exchange(m[a], 0);
        kinds[b] = kinds[a];
      }
      break;
    case 2:
      std::swap(s[a], s[b]);
      std::swap(m[a], m[b]);
      std::swap(kinds[a], kinds[b]);
      break;
    default:
      s[a].reset();
      m[a] = 0;
      break;
    }
    alloc_state.fail_next = false;
    for (std::size_t i = 0; i < slots; ++i) {
      RELOCO_FUZZ_CHECK(static_cast<bool>(s[i]) == (m[i] != 0));
      if (s[i]) {
        RELOCO_FUZZ_CHECK(s[i].get()->value() == m[i] && s[i].get()->kind() == kinds[i]);
      }
    }
    RELOCO_FUZZ_CHECK(tracked::live == live_of(m));
  }
}

// ---- intrusive_ptr --------------------------------------------------------------------------------------------------

struct counted : reloco::intrusive_ref_counted<counted, reloco::local_refcount> {
  tracked t;
  explicit counted(std::uint32_t v) noexcept : t(v) {}
};

void run_intrusive(input &in) {
  using ptr = reloco::intrusive_ptr<counted>;
  std::array<ptr, slots> s{};
  std::array<std::uint32_t, slots> m{};
  std::map<std::uint32_t, std::size_t> refs;
  std::uint32_t counter = 0;
  auto drop = [&refs](std::uint32_t v) {
    if (v != 0 && --refs.at(v) == 0) {
      refs.erase(v);
    }
  };
  while (in.size() >= 3) {
    const std::uint8_t op = in.take_byte();
    const std::size_t a = in.take_byte() % slots;
    const std::size_t b = in.take_byte() % slots;
    alloc_state.fail_next = (op & 0x80U) != 0;
    switch (op % 6U) {
    case 0: {
      const std::uint32_t v = ++counter;
      auto r = reloco::try_allocate_intrusive<counted>(heap.ref(), v);
      if (r) {
        drop(m[a]);
        s[a] = std::move(*r);
        m[a] = v;
        refs[v] = 1;
      } else {
        RELOCO_FUZZ_CHECK(memory_error(r.error()));
      }
      break;
    }
    case 1: // copy
      if (m[a] != 0) {
        ++refs.at(m[a]);
      }
      drop(m[b]);
      s[b] = s[a];
      m[b] = m[a];
      break;
    case 2: // move
      if (a != b) {
        drop(m[b]);
        s[b] = std::move(s[a]);
        m[b] = std::exchange(m[a], 0);
      }
      break;
    case 3:
      s[a].swap(s[b]);
      std::swap(m[a], m[b]);
      break;
    case 4:
      s[a].reset();
      drop(std::exchange(m[a], 0));
      break;
    default: { // a new owner from the object itself
      auto raw = s[a].try_get();
      RELOCO_FUZZ_CHECK(raw.has_value() == (m[a] != 0));
      if (raw) {
        auto r = (*raw)->intrusive_from_this();
        RELOCO_FUZZ_CHECK_OK(r);
        ++refs.at(m[a]);
        drop(m[b]);
        s[b] = std::move(*r);
        m[b] = m[a];
      }
      break;
    }
    }
    alloc_state.fail_next = false;
    for (std::size_t i = 0; i < slots; ++i) {
      auto g = s[i].try_get();
      RELOCO_FUZZ_CHECK(g.has_value() == (m[i] != 0));
      if (g) {
        RELOCO_FUZZ_CHECK((*g)->t.value == m[i] && s[i].use_count() == refs.at(m[i]));
      }
    }
    RELOCO_FUZZ_CHECK(tracked::live == static_cast<long>(refs.size()));
  }
}

// ---- boxed_slice ----------------------------------------------------------------------------------------------------

struct cell {
  tracked t{7};
  cell() noexcept = default;
  explicit cell(std::uint32_t v) noexcept : t(v) {}
};

void run_boxed(input &in) {
  using box = reloco::boxed_slice<cell>;
  std::array<std::optional<box>, 2> s{};
  std::array<std::vector<std::uint32_t>, 2> m{};
  std::uint32_t counter = 100;
  while (in.size() >= 3) {
    const std::uint8_t op = in.take_byte();
    const std::size_t a = in.take_byte() % 2U;
    const std::size_t arg = in.take_byte();
    alloc_state.fail_next = (op & 0x80U) != 0;
    switch (op % 6U) {
    case 0: { // default-constructed elements
      const std::size_t n = arg % 20U;
      auto r = box::try_allocate(heap.ref(), n);
      if (r) {
        s[a] = std::move(*r);
        m[a].assign(n, 7);
      } else {
        RELOCO_FUZZ_CHECK(memory_error(r.error()) && n != 0);
      }
      break;
    }
    case 1: { // filled with one value
      const std::size_t n = arg % 20U;
      const std::uint32_t v = ++counter;
      auto r = box::try_allocate(heap.ref(), n, cell(v));
      if (r) {
        s[a] = std::move(*r);
        m[a].assign(n, v);
      } else {
        RELOCO_FUZZ_CHECK(memory_error(r.error()) && n != 0);
      }
      break;
    }
    case 2: { // copied from a span
      std::vector<cell> src;
      for (std::size_t i = 0; i < arg % 12U; ++i) {
        src.emplace_back(++counter);
      }
      auto r = box::try_allocate_from(heap.ref(), reloco::span<const cell>(src.data(), src.size()));
      if (r) {
        s[a] = std::move(*r);
        m[a].clear();
        for (const cell &c : src) {
          m[a].push_back(c.t.value);
        }
      } else {
        RELOCO_FUZZ_CHECK(memory_error(r.error()) && !src.empty());
      }
      break;
    }
    case 3:
      if (s[a]) {
        auto e = s[a]->try_at(arg);
        RELOCO_FUZZ_CHECK(e.has_value() == (arg < m[a].size()));
        if (e) {
          e->get().t.value = ++counter;
          m[a][arg] = counter;
        }
      }
      break;
    case 4:
      if (s[a] && a == 0) {
        s[1] = std::move(*s[0]); // moving leaves the source empty
        m[1] = std::move(m[0]);
        m[0].clear();
      }
      break;
    default:
      s[a].reset();
      m[a].clear();
      break;
    }
    alloc_state.fail_next = false;
    long expect = 0;
    for (std::size_t i = 0; i < 2; ++i) {
      if (s[i]) {
        RELOCO_FUZZ_CHECK(s[i]->size() == m[i].size());
        for (std::size_t k = 0; k < m[i].size(); ++k) {
          auto e = s[i]->try_at(k);
          RELOCO_FUZZ_CHECK(e.has_value() && e->get().t.value == m[i][k]);
        }
        expect += static_cast<long>(m[i].size());
      }
    }
    RELOCO_FUZZ_CHECK(tracked::live == expect);
  }
}

// ---- any and function -----------------------------------------------------------------------------------------------

struct big {
  std::array<std::uint64_t, 12> pad{};
  tracked t;
  explicit big(std::uint32_t v) noexcept : t(v) { pad.fill(v); }
  [[nodiscard]] bool intact() const noexcept {
    for (const std::uint64_t p : pad) {
      if (p != t.value) {
        return false;
      }
    }
    return true;
  }
};
static_assert(sizeof(big) > reloco::any::soo_capacity, "big must not fit the inline buffer");

struct held {
  std::uint32_t value = 0;
  bool large = false;
};

void run_any(input &in) {
  std::array<reloco::any, slots> s{};
  std::array<held, slots> m{};
  std::uint32_t counter = 0;
  while (in.size() >= 3) {
    const std::uint8_t op = in.take_byte();
    const std::size_t a = in.take_byte() % slots;
    const std::size_t b = in.take_byte() % slots;
    alloc_state.fail_next = (op & 0x80U) != 0;
    switch (op % 6U) {
    case 0: {
      const std::uint32_t v = ++counter;
      const bool large = (op & 0x40U) != 0;
      auto r =
          large ? reloco::any::try_allocate(heap.ref(), big(v)) : reloco::any::try_allocate(heap.ref(), tracked(v));
      if (r) {
        s[a] = std::move(*r);
        m[a] = held{v, large};
      } else {
        RELOCO_FUZZ_CHECK(memory_error(r.error()) && large); // a small value needs no memory
      }
      break;
    }
    case 1: {
      auto c = s[a].try_clone();
      if (c) {
        s[b] = std::move(*c);
        m[b] = m[a];
      } else {
        RELOCO_FUZZ_CHECK(memory_error(c.error()));
      }
      break;
    }
    case 2:
      if (a != b) {
        s[b] = std::move(s[a]);
        m[b] = std::exchange(m[a], held{});
      }
      break;
    case 3:
      std::swap(s[a], s[b]);
      std::swap(m[a], m[b]);
      break;
    case 4:
      s[a].reset();
      m[a] = held{};
      break;
    default: { // the wrong type is refused
      if (m[a].value != 0) {
        auto wrong = m[a].large ? s[a].try_get<tracked>().has_value() : s[a].try_get<big>().has_value();
        RELOCO_FUZZ_CHECK(!wrong);
      } else {
        auto r = s[a].try_get<tracked>();
        RELOCO_FUZZ_CHECK(!r && r.error() == error::container_empty);
      }
      break;
    }
    }
    alloc_state.fail_next = false;
    long expect = 0;
    for (std::size_t i = 0; i < slots; ++i) {
      RELOCO_FUZZ_CHECK(s[i].has_value() == (m[i].value != 0));
      if (m[i].value == 0) {
        continue;
      }
      ++expect;
      if (m[i].large) {
        auto g = s[i].try_get<big>();
        RELOCO_FUZZ_CHECK(g.has_value() && g->get().t.value == m[i].value && g->get().intact());
      } else {
        auto g = s[i].try_get<tracked>();
        RELOCO_FUZZ_CHECK(g.has_value() && g->get().value == m[i].value);
      }
    }
    RELOCO_FUZZ_CHECK(tracked::live == expect);
  }
}

void run_function(input &in) {
  using fn = reloco::function<std::uint32_t()>;
  std::array<fn, slots> s{};
  std::array<std::uint32_t, slots> m{};
  std::uint32_t counter = 0;
  while (in.size() >= 3) {
    const std::uint8_t op = in.take_byte();
    const std::size_t a = in.take_byte() % slots;
    const std::size_t b = in.take_byte() % slots;
    alloc_state.fail_next = (op & 0x80U) != 0;
    switch (op % 5U) {
    case 0: {
      const std::uint32_t v = ++counter;
      const bool large = (op & 0x40U) != 0;
      auto r = large ? fn::try_allocate(heap.ref(),
                                        [held = big(v)]() noexcept {
                                          RELOCO_FUZZ_CHECK(held.intact());
                                          return held.t.value;
                                        })
                     : fn::try_allocate(heap.ref(), [t = tracked(v)]() noexcept { return t.value; });
      if (r) {
        s[a] = std::move(*r);
        m[a] = v;
      } else {
        RELOCO_FUZZ_CHECK(memory_error(r.error()) && large);
      }
      break;
    }
    case 1: {
      auto c = s[a].try_clone();
      if (c) {
        s[b] = std::move(*c);
        m[b] = m[a];
      } else {
        RELOCO_FUZZ_CHECK(memory_error(c.error()));
      }
      break;
    }
    case 2:
      if (a != b) {
        s[b] = std::move(s[a]);
        m[b] = std::exchange(m[a], 0);
      }
      break;
    case 3:
      std::swap(s[a], s[b]);
      std::swap(m[a], m[b]);
      break;
    default:
      s[a].reset();
      m[a] = 0;
      break;
    }
    alloc_state.fail_next = false;
    for (std::size_t i = 0; i < slots; ++i) {
      RELOCO_FUZZ_CHECK(static_cast<bool>(s[i]) == (m[i] != 0));
      auto r = s[i].try_call();
      RELOCO_FUZZ_CHECK(r.has_value() == (m[i] != 0) && (!r || *r == m[i]));
    }
    RELOCO_FUZZ_CHECK(tracked::live == live_of(m));
  }
}

// ---- cow ------------------------------------------------------------------------------------------------------------

using values = reloco::vector<tracked>;

std::vector<std::uint32_t> contents(const values &v) {
  std::vector<std::uint32_t> out;
  for (std::size_t i = 0; i < v.size(); ++i) {
    const auto e = v.try_at(i);
    RELOCO_FUZZ_CHECK(e.has_value());
    out.push_back(e->get().value);
  }
  return out;
}

void run_cow(input &in) {
  // The borrowed source: built once, never to change.
  auto made = values::try_allocate(heap.ref());
  RELOCO_FUZZ_CHECK_OK(made);
  values source = std::move(*made);
  for (std::uint32_t i = 1; i <= in.take_byte() % 6U; ++i) {
    RELOCO_FUZZ_CHECK_OK(source.try_push_back(tracked(i)));
  }
  const std::vector<std::uint32_t> original = contents(source);
  const long source_live = static_cast<long>(original.size());

  std::optional<reloco::cow<values>> c;
  std::vector<std::uint32_t> m; // what the cow reads
  bool owned = false;
  std::uint32_t counter = 1000;
  while (in.size() >= 2) {
    const std::uint8_t op = in.take_byte();
    const std::uint8_t arg = in.take_byte();
    alloc_state.fail_next = (op & 0x80U) != 0;
    switch (op % 5U) {
    case 0:
      c.emplace(source, heap.ref());
      m = original;
      owned = false;
      break;
    case 1:
      if (c) {
        auto r = c->to_mut();
        if (r) {
          if (!owned || arg % 2U == 0) {
            const std::uint32_t v = ++counter;
            if (r->get().try_push_back(tracked(v))) {
              m.push_back(v);
            }
          }
          owned = true;
        } else {
          RELOCO_FUZZ_CHECK(memory_error(r.error()) && !owned);
        }
      }
      break;
    case 2:
      if (c) {
        auto r = std::move(*c).into_owned();
        if (r) {
          RELOCO_FUZZ_CHECK(contents(*r) == m);
        } else {
          RELOCO_FUZZ_CHECK(memory_error(r.error()) && !owned);
        }
        c.reset();
        m.clear();
        owned = false;
      }
      break;
    case 3:
      if (c) {
        auto r = c->try_clone();
        if (r) {
          c = std::move(*r);
        } else {
          RELOCO_FUZZ_CHECK(memory_error(r.error()));
        }
      }
      break;
    default:
      c.reset();
      m.clear();
      owned = false;
      break;
    }
    alloc_state.fail_next = false;
    RELOCO_FUZZ_CHECK(contents(source) == original); // the borrowed value is never touched
    if (c) {
      RELOCO_FUZZ_CHECK(c->is_owned() == owned || (!owned && c->is_owned())); // a clone may own a copy
      owned = c->is_owned();
      RELOCO_FUZZ_CHECK(contents(c->get()) == m);
    }
    RELOCO_FUZZ_CHECK(tracked::live == source_live + (c && owned ? static_cast<long>(m.size()) : 0));
  }
}

/** @brief `to = std::move(from)`, for self-moves (one object passed as both) the compiler would warn about. */
template <typename T> void move_assign(T &to, T &from) { to = std::move(from); }

// ---- inplace_function -----------------------------------------------------------------------------------------------

void run_inplace_function(input &in) {
  using fn = reloco::inplace_function<std::uint32_t(), 64>;
  std::array<fn, slots> s{};
  std::array<std::uint32_t, slots> m{};
  std::uint32_t counter = 0;
  while (in.size() >= 3) {
    const std::uint8_t op = in.take_byte();
    const std::size_t a = in.take_byte() % slots;
    const std::size_t b = in.take_byte() % slots;
    switch (op % 6U) {
    case 0: {
      const std::uint32_t v = ++counter;
      if ((op & 0x40U) != 0) {
        std::array<std::uint64_t, 4> pad{};
        pad.fill(v);
        s[a] = [pad, t = tracked(v)]() noexcept {
          for (const std::uint64_t p : pad) {
            RELOCO_FUZZ_CHECK(p == t.value); // the whole capture survived every relocation
          }
          return t.value;
        };
      } else {
        s[a] = [t = tracked(v)]() noexcept { return t.value; };
      }
      m[a] = v;
      break;
    }
    case 1: // move construction into a temporary, then move assignment back
      if (a != b) {
        fn tmp(std::move(s[a]));
        RELOCO_FUZZ_CHECK(!s[a]);
        s[b] = std::move(tmp);
        m[b] = std::exchange(m[a], 0);
      }
      break;
    case 2:
      s[a].swap(s[b]);
      std::swap(m[a], m[b]);
      break;
    case 3:
      s[a].reset();
      m[a] = 0;
      break;
    case 4:
      s[a] = nullptr;
      m[a] = 0;
      break;
    default:
      move_assign(s[a], s[a]); // self-move leaves it as it was
      break;
    }
    for (std::size_t i = 0; i < slots; ++i) {
      RELOCO_FUZZ_CHECK(static_cast<bool>(s[i]) == (m[i] != 0));
      if (s[i]) {
        RELOCO_FUZZ_CHECK(s[i]() == m[i]);
      }
    }
    RELOCO_FUZZ_CHECK(tracked::live == live_of(m));
  }
}

// ---- optional -------------------------------------------------------------------------------------------------------

std::uint32_t value_of(const reloco::optional<tracked> &o) {
  const auto v = o.try_value();
  RELOCO_FUZZ_CHECK(v.has_value());
  return v->get().value;
}

void run_optional(input &in) {
  using opt = reloco::optional<tracked>;
  std::array<opt, slots> s{};
  std::array<std::uint32_t, slots> m{}; // 0 = empty
  std::uint32_t counter = 0;
  while (in.size() >= 3) {
    const std::uint8_t op = in.take_byte();
    const std::size_t a = in.take_byte() % slots;
    const std::size_t b = in.take_byte() % slots;
    switch (op % 11U) {
    case 0:
      s[a].emplace(++counter);
      m[a] = counter;
      break;
    case 1:
      s[a].insert(tracked(++counter));
      m[a] = counter;
      break;
    case 2: {
      opt old = s[a].replace(tracked(++counter));
      RELOCO_FUZZ_CHECK(old.has_value() == (m[a] != 0) && (!old || value_of(old) == m[a]));
      m[a] = counter;
      break;
    }
    case 3: {
      opt taken = s[a].take();
      RELOCO_FUZZ_CHECK(taken.has_value() == (m[a] != 0) && (!taken || value_of(taken) == m[a]));
      m[a] = 0;
      break;
    }
    case 4: {
      const bool odd = (op & 0x40U) != 0;
      opt taken = s[a].take_if([odd](tracked &t) noexcept { return (t.value % 2U != 0) == odd; });
      const bool expect = m[a] != 0 && (m[a] % 2U != 0) == odd;
      RELOCO_FUZZ_CHECK(taken.has_value() == expect);
      if (expect) {
        m[a] = 0;
      }
      break;
    }
    case 5: {
      const std::uint32_t v = ++counter;
      tracked &got = s[a].get_or_insert(tracked(v));
      if (m[a] == 0) {
        m[a] = v;
      }
      RELOCO_FUZZ_CHECK(got.value == m[a]);
      break;
    }
    case 6:
      s[a].swap(s[b]);
      std::swap(m[a], m[b]);
      break;
    case 7: // copy assignment (self included)
      s[b] = s[a];
      m[b] = m[a];
      break;
    case 8: // move assignment empties the source (self-move changes nothing)
      if (a != b) {
        s[b] = std::move(s[a]);
        m[b] = std::exchange(m[a], 0);
      } else {
        move_assign(s[a], s[a]);
      }
      break;
    case 9: { // copy and move construction
      opt copy(s[a]);
      opt moved(std::move(copy));
      RELOCO_FUZZ_CHECK(!copy.has_value() && moved.has_value() == (m[a] != 0));
      break;
    }
    default:
      s[a].reset();
      m[a] = 0;
      break;
    }
    for (std::size_t i = 0; i < slots; ++i) {
      RELOCO_FUZZ_CHECK(s[i].has_value() == (m[i] != 0));
      if (s[i]) {
        RELOCO_FUZZ_CHECK(value_of(s[i]) == m[i]);
      }
    }
    RELOCO_FUZZ_CHECK(tracked::live == live_of(m));
  }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  input in(data, size);
  alloc_state = {};
  tracked::live = 0;
  switch (in.take_byte() % 9U) {
  case 0:
    run_unique(in);
    break;
  case 1:
    run_polymorphic(in);
    break;
  case 2:
    run_intrusive(in);
    break;
  case 3:
    run_boxed(in);
    break;
  case 4:
    run_any(in);
    break;
  case 5:
    run_function(in);
    break;
  case 6:
    run_cow(in);
    break;
  case 7:
    run_inplace_function(in);
    break;
  default:
    run_optional(in);
    break;
  }
  RELOCO_FUZZ_CHECK(tracked::live == 0);
  RELOCO_FUZZ_CHECK(alloc_state.outstanding == 0);
  return 0;
}
