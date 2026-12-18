// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// The owning linked lists (list, slist, tailq, stailq, circular_list) against std::vector models.
//
// Input: [list type] [allocator of the second list] then operations of three bytes: [opcode] [position] [value].
// Two lists take part; opcode bit 6 swaps their roles, bit 7 makes the operation's allocation fail. The second list
// may use another allocator: relinking a node into a non-empty list of another allocator must fail with
// invalid_argument and change nothing, and an empty list adopts the allocator of the nodes it receives.
// Covered: emplace at the front, back and a cursor (before it on doubly linked lists, after it on singly linked
// ones), pop at both ends, cursor removal, front/back, append, prepend, cursor splices of a whole list, of one
// element (removed as a list) and of a range (split off), reverse, retain, clone and clear. A position equal to the
// size is the cursor's ghost.
// After every operation both lists hold exactly their model's values, and only those elements are alive.

#include "fuzz_alloc.hpp"

#include <reloco/circular_list.hpp>
#include <reloco/list.hpp>
#include <reloco/malloc_allocator.hpp>
#include <reloco/slist.hpp>
#include <reloco/stailq.hpp>
#include <reloco/tailq.hpp>

#include <algorithm>
#include <array>
#include <iterator>
#include <utility>
#include <vector>

namespace {

using reloco::error;
using reloco_fuzz::alloc_state;
using reloco_fuzz::input;
using reloco_fuzz::tracked;

reloco::allocator<reloco_fuzz::failing_allocator_tag> heap;

template <typename C> struct side {
  C list;
  std::vector<std::uint32_t> model;
  int alloc_id; ///< 0: the failing heap, 1: the foreign allocator.
};

/** @brief A cursor at element @p i, or at the ghost when @p i is the size. */
template <typename C> auto cursor_at(C &c, std::size_t i) {
  auto cur = c.cursor_front();
  for (std::size_t k = 0; k < i; ++k)
    cur.move_next();
  return cur;
}

template <typename C> void check_same(const side<C> &s) {
  RELOCO_FUZZ_CHECK(s.list.size() == s.model.size() && s.list.empty() == s.model.empty());
  auto it = s.model.begin();
  for (const tracked &t : s.list) {
    RELOCO_FUZZ_CHECK(it != s.model.end() && t.value == *it);
    ++it;
  }
  RELOCO_FUZZ_CHECK(it == s.model.end());
}

/** @brief The precondition shared by every relinking operation: another object, and an allocator it may take. */
template <typename C> bool may_relink(const side<C> &to, const side<C> &from) {
  return to.alloc_id == from.alloc_id || to.model.empty();
}

template <typename C> void relinked(side<C> &to, const side<C> &from) {
  to.alloc_id = from.alloc_id; // an empty list adopts the source's allocator
}

/** @brief Moves model elements [first, last) of @p from into @p to before position @p pos. */
void move_range(std::vector<std::uint32_t> &to, std::size_t pos, std::vector<std::uint32_t> &from, std::size_t first,
                std::size_t last) {
  const auto b = from.begin() + static_cast<std::ptrdiff_t>(first);
  const auto e = from.begin() + static_cast<std::ptrdiff_t>(last);
  to.insert(to.begin() + static_cast<std::ptrdiff_t>(pos), b, e);
  from.erase(b, e);
}

template <typename C, bool Doubly, bool HasBack> void run(input &in, reloco::allocator_ref foreign) {
  const bool second_foreign = (in.take_byte() & 1U) != 0;
  auto made_a = C::try_allocate(heap.ref());
  auto made_b = C::try_allocate(second_foreign ? foreign : heap.ref());
  RELOCO_FUZZ_CHECK_OK(made_a);
  RELOCO_FUZZ_CHECK_OK(made_b);
  std::array<side<C>, 2> sides = {{{std::move(*made_a), {}, 0}, {std::move(*made_b), {}, second_foreign ? 1 : 0}}};
  std::uint32_t counter = 0;

  while (in.size() >= 3 && sides[0].model.size() + sides[1].model.size() < 512) {
    const std::uint8_t op = in.take_byte();
    const std::uint8_t pos_byte = in.take_byte();
    const std::uint8_t arg = in.take_byte();
    side<C> &me = sides[(op >> 6U) & 1U];
    side<C> &other = sides[((op >> 6U) & 1U) ^ 1U];
    const std::size_t n = me.model.size();
    const std::size_t pos = pos_byte % (n + 1); // n means end()
    const std::size_t on = other.model.size();
    const std::size_t opos = arg % (on + 1);
    const bool fail = (op & 0x80U) != 0;
    const bool will_fail = fail && me.alloc_id == 0;
    alloc_state.fail_next = fail;

    auto created = [&](const auto &r, std::size_t where, std::uint32_t value) {
      if (r) {
        RELOCO_FUZZ_CHECK(!will_fail && r->get().value == value);
        me.model.insert(me.model.begin() + static_cast<std::ptrdiff_t>(where), value);
      } else {
        RELOCO_FUZZ_CHECK(will_fail && r.error() == error::allocation_failed);
      }
    };

    switch (op % 16U) {
    case 0: {
      const std::uint32_t v = ++counter;
      created(me.list.try_emplace_front(v), 0, v);
      break;
    }
    case 1:
      if constexpr (HasBack) {
        const std::uint32_t v = ++counter;
        created(me.list.try_emplace_back(v), n, v);
      }
      break;
    case 2: {
      const std::uint32_t v = ++counter;
      auto cur = cursor_at(me.list, pos);
      if constexpr (Doubly) {
        auto r = cur.try_emplace_before(v);
        if (pos == n && !HasBack) {
          RELOCO_FUZZ_CHECK(!r && r.error() == error::invalid_argument);
        } else {
          created(r, pos, v);
        }
      } else {
        auto r = cur.try_emplace_after(v); // from the ghost: at the front
        created(r, pos == n ? 0 : pos + 1, v);
      }
      break;
    }
    case 3: {
      auto r = me.list.try_pop_front();
      RELOCO_FUZZ_CHECK(r.has_value() == (n > 0));
      if (r) {
        RELOCO_FUZZ_CHECK(r->value == me.model.front());
        me.model.erase(me.model.begin());
      } else {
        RELOCO_FUZZ_CHECK(r.error() == error::container_empty);
      }
      break;
    }
    case 4:
      if constexpr (Doubly && HasBack) {
        auto r = me.list.try_pop_back();
        RELOCO_FUZZ_CHECK(r.has_value() == (n > 0));
        if (r) {
          RELOCO_FUZZ_CHECK(r->value == me.model.back());
          me.model.pop_back();
        }
      }
      break;
    case 5: {
      auto cur = cursor_at(me.list, pos);
      if constexpr (Doubly) {
        auto r = cur.try_remove_current();
        if (pos == n) {
          RELOCO_FUZZ_CHECK(!r && r.error() == error::out_of_bounds);
        } else {
          RELOCO_FUZZ_CHECK_OK(r);
          RELOCO_FUZZ_CHECK(r->value == me.model[pos]);
          me.model.erase(me.model.begin() + static_cast<std::ptrdiff_t>(pos));
          RELOCO_FUZZ_CHECK(cur.at_ghost() == (pos == me.model.size())); // moved to the element that followed
          RELOCO_FUZZ_CHECK(cur.at_ghost() || cur.current().value().get().value == me.model[pos]);
        }
      } else {
        auto r = cur.try_remove_next(); // from the ghost: the front
        const std::size_t removed = pos == n ? 0 : pos + 1;
        if (removed >= n) {
          RELOCO_FUZZ_CHECK(!r && r.error() == error::out_of_bounds);
        } else {
          RELOCO_FUZZ_CHECK_OK(r);
          RELOCO_FUZZ_CHECK(r->value == me.model[removed]);
          me.model.erase(me.model.begin() + static_cast<std::ptrdiff_t>(removed));
        }
      }
      break;
    }
    case 6: {
      auto f = me.list.try_front();
      RELOCO_FUZZ_CHECK(f.has_value() == (n > 0) && (!f || f->get().value == me.model.front()));
      if constexpr (HasBack) {
        auto b = me.list.try_back();
        RELOCO_FUZZ_CHECK(b.has_value() == (n > 0) && (!b || b->get().value == me.model.back()));
      }
      break;
    }
    case 7: {
      auto r = me.list.try_append(std::move(other.list));
      if (may_relink(me, other)) {
        RELOCO_FUZZ_CHECK_OK(r);
        relinked(me, other);
        move_range(me.model, n, other.model, 0, on);
      } else {
        RELOCO_FUZZ_CHECK(!r && r.error() == error::invalid_argument);
      }
      break;
    }
    case 8: {
      auto r = me.list.try_prepend(other.list);
      if (may_relink(me, other)) {
        RELOCO_FUZZ_CHECK_OK(r);
        relinked(me, other);
        move_range(me.model, 0, other.model, 0, on);
      } else {
        RELOCO_FUZZ_CHECK(!r && r.error() == error::invalid_argument);
      }
      break;
    }
    case 9: {
      auto cur = cursor_at(me.list, pos);
      if constexpr (Doubly) {
        auto r = cur.try_splice_before(std::move(other.list));
        if ((pos == n && !HasBack) || !may_relink(me, other)) {
          RELOCO_FUZZ_CHECK(!r && r.error() == error::invalid_argument);
        } else {
          RELOCO_FUZZ_CHECK_OK(r);
          relinked(me, other);
          move_range(me.model, pos, other.model, 0, on);
        }
      } else {
        auto r = cur.try_splice_after(std::move(other.list)); // from the ghost: at the front
        if (!may_relink(me, other)) {
          RELOCO_FUZZ_CHECK(!r && r.error() == error::invalid_argument);
        } else {
          RELOCO_FUZZ_CHECK_OK(r);
          relinked(me, other);
          move_range(me.model, pos == n ? 0 : pos + 1, other.model, 0, on);
        }
      }
      break;
    }
    case 10: {
      // One element of other, removed as a one-element list (its node kept), then spliced in. A splice that would
      // be rejected is left to case 9.
      if constexpr (Doubly) {
        if ((pos == n && !HasBack) || !may_relink(me, other))
          break;
        auto from = cursor_at(other.list, opos);
        auto one = from.try_remove_current_as_list();
        if (opos == on) {
          RELOCO_FUZZ_CHECK(!one && one.error() == error::out_of_bounds);
          break;
        }
        RELOCO_FUZZ_CHECK_OK(one);
        RELOCO_FUZZ_CHECK(one->size() == 1 && one->front().value == other.model[opos]);
        auto cur = cursor_at(me.list, pos);
        RELOCO_FUZZ_CHECK_OK(cur.try_splice_before(std::move(*one)));
        relinked(me, other);
        move_range(me.model, pos, other.model, opos, opos + 1);
      } else {
        if (!may_relink(me, other))
          break;
        auto from = cursor_at(other.list, opos);
        auto one = from.try_remove_next_as_list(); // from the ghost: the front
        const std::size_t taken = opos == on ? 0 : opos + 1;
        if (taken >= on) {
          RELOCO_FUZZ_CHECK(!one && one.error() == error::out_of_bounds);
          break;
        }
        RELOCO_FUZZ_CHECK_OK(one);
        RELOCO_FUZZ_CHECK(one->size() == 1 && one->front().value == other.model[taken]);
        auto cur = cursor_at(me.list, pos);
        RELOCO_FUZZ_CHECK_OK(cur.try_splice_after(std::move(*one)));
        relinked(me, other);
        move_range(me.model, pos == n ? 0 : pos + 1, other.model, taken, taken + 1);
      }
      break;
    }
    case 11: {
      // A range of other, split off, then spliced in. A splice that would be rejected is left to case 9.
      const std::size_t last = std::min(on, opos + arg % 5U);
      if constexpr (Doubly) {
        if ((pos == n && !HasBack) || !may_relink(me, other))
          break;
        // [opos, last): split off what comes before it, then the range itself, then rejoin the two outer parts.
        auto from = cursor_at(other.list, opos);
        auto head = from.split_before();
        for (std::size_t k = opos; k < last; ++k)
          from.move_next();
        auto range = from.split_before();
        RELOCO_FUZZ_CHECK(range.size() == last - opos);
        RELOCO_FUZZ_CHECK_OK(head.try_append(std::move(other.list)));
        other.list = std::move(head);
        auto cur = cursor_at(me.list, pos);
        RELOCO_FUZZ_CHECK_OK(cur.try_splice_before(std::move(range)));
        relinked(me, other);
        move_range(me.model, pos, other.model, opos, last);
      } else {
        if (!may_relink(me, other) || opos == on)
          break;
        // The open range (opos, end_at): split off everything after opos, then give back what follows the range.
        const std::size_t end_at = std::max(last, std::min(on, opos + 1));
        auto from = cursor_at(other.list, opos);
        auto range = from.split_after();
        RELOCO_FUZZ_CHECK(range.size() == on - opos - 1);
        const std::size_t keep = end_at - opos - 1; // the range's length
        if (keep == 0) {
          RELOCO_FUZZ_CHECK_OK(from.try_splice_after(std::move(range))); // an empty range: give it all back
          break;
        }
        auto range_end = cursor_at(range, keep - 1);
        RELOCO_FUZZ_CHECK_OK(from.try_splice_after(range_end.split_after()));
        RELOCO_FUZZ_CHECK(range.size() == end_at - opos - 1);
        auto cur = cursor_at(me.list, pos);
        RELOCO_FUZZ_CHECK_OK(cur.try_splice_after(std::move(range)));
        relinked(me, other);
        move_range(me.model, pos == n ? 0 : pos + 1, other.model, opos + 1, end_at);
      }
      break;
    }
    case 12:
      me.list.reverse();
      std::reverse(me.model.begin(), me.model.end());
      break;
    case 13: {
      const std::uint32_t k = 2U + arg % 3U;
      me.list.retain([k](const tracked &t) { return t.value % k != 0; });
      me.model.erase(std::remove_if(me.model.begin(), me.model.end(), [k](std::uint32_t v) { return v % k == 0; }),
                     me.model.end());
      break;
    }
    case 14: {
      auto c = me.list.try_clone();
      if (c) {
        RELOCO_FUZZ_CHECK(!will_fail || n == 0);
        me.list = std::move(*c);
      } else {
        RELOCO_FUZZ_CHECK(will_fail && c.error() == error::allocation_failed);
      }
      break;
    }
    default:
      if (arg % 4U == 0) {
        me.list.clear();
        me.model.clear();
      }
      break;
    }
    alloc_state.fail_next = false;
    check_same(sides[0]);
    check_same(sides[1]);
    RELOCO_FUZZ_CHECK(tracked::live == static_cast<long>(sides[0].model.size() + sides[1].model.size()));
  }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  input in(data, size);
  alloc_state = {};
  tracked::live = 0;
  {
    reloco::malloc_allocator<> foreign(reloco::default_allocator(), 1U << 20U);
    switch (in.take_byte() % 5U) {
    case 0:
      run<reloco::list<tracked>, true, false>(in, foreign.ref());
      break;
    case 1:
      run<reloco::slist<tracked>, false, false>(in, foreign.ref());
      break;
    case 2:
      run<reloco::tailq<tracked>, true, true>(in, foreign.ref());
      break;
    case 3:
      run<reloco::stailq<tracked>, false, true>(in, foreign.ref());
      break;
    default:
      run<reloco::circular_list<tracked>, true, true>(in, foreign.ref());
      break;
    }
  }
  RELOCO_FUZZ_CHECK(tracked::live == 0);
  RELOCO_FUZZ_CHECK(alloc_state.outstanding == 0);
  return 0;
}
