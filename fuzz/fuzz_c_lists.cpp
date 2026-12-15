// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// The sys/queue.h-compatible intrusive lists (c_list, c_slist, c_stailq, c_tailq) against vector models.
//
// Input: [kind] then operations of four bytes: [opcode] [x] [y] [z]. Two lists share a pool of 24 nodes; every
// operation is given arguments that meet its preconditions (a free node to insert, a position in the target list, a
// contiguous range of the source list, two different lists for a splice), chosen from the model.
// Operations: push front/back, insert after/before, remove, pop_front, clear, every range and whole-list splice
// overload, and moving a list (construction and assignment). Checked after every operation: walking each list's
// links gives the model's order; every `prev` points at the slot that points to its node (the head's `first` for
// the first node); `front`/`back` are the model's ends; `empty` agrees.

#include "fuzz_common.hpp"

#include <reloco/intrusive_c_list.hpp>
#include <reloco/intrusive_c_slist.hpp>
#include <reloco/intrusive_c_stailq.hpp>
#include <reloco/intrusive_c_tailq.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <utility>
#include <vector>

namespace {

using reloco_fuzz::input;

struct node {
  std::uint32_t id = 0;
  struct {
    node *next = nullptr;
    node **prev = nullptr;
  } list_link, tailq_link;
  struct {
    node *next = nullptr;
  } slist_link, stailq_link;
};

using list_t = reloco::c_list<node, &node::list_link>;
using slist_t = reloco::c_slist<node, &node::slist_link>;
using stailq_t = reloco::c_stailq<node, &node::stailq_link>;
using tailq_t = reloco::c_tailq<node, &node::tailq_link>;

constexpr std::size_t pool_size = 24;

/** @brief The two lists' contents as node ids, and which nodes are in neither. */
struct model {
  std::array<std::vector<std::uint32_t>, 2> lists;
  std::array<node, pool_size> pool{};

  model() {
    for (std::size_t i = 0; i < pool_size; ++i) {
      pool[i].id = static_cast<std::uint32_t>(i);
    }
  }

  [[nodiscard]] bool is_free(std::uint32_t id) const {
    return std::find(lists[0].begin(), lists[0].end(), id) == lists[0].end() &&
           std::find(lists[1].begin(), lists[1].end(), id) == lists[1].end();
  }

  /** @brief A node in neither list, or nullptr if all are taken. */
  node *free_node(std::uint8_t pick) {
    for (std::size_t k = 0; k < pool_size; ++k) {
      const auto id = static_cast<std::uint32_t>((pick + k) % pool_size);
      if (is_free(id)) {
        return &pool[id];
      }
    }
    return nullptr;
  }

  [[nodiscard]] std::size_t index_in(std::size_t l, const node &n) const {
    return static_cast<std::size_t>(std::find(lists[l].begin(), lists[l].end(), n.id) - lists[l].begin());
  }
};

/** @brief The structure read from the links matches the model. */
template <typename List, auto Hook, bool HasPrev, bool HasBack>
void check(const List &l, const std::vector<std::uint32_t> &m) {
  std::size_t i = 0;
  const node *prev_node = nullptr;
  for (const node &n : l) {
    RELOCO_FUZZ_CHECK(i < m.size() && n.id == m[i]);
    if constexpr (HasPrev) {
      RELOCO_FUZZ_CHECK((n.*Hook).prev != nullptr && *(n.*Hook).prev == &n); // the slot that points here
      if (prev_node != nullptr) {
        RELOCO_FUZZ_CHECK((n.*Hook).prev == &(prev_node->*Hook).next);
      }
    }
    prev_node = &n;
    ++i;
  }
  RELOCO_FUZZ_CHECK(i == m.size() && l.empty() == m.empty());
  RELOCO_FUZZ_CHECK(m.empty() ? l.front() == nullptr : l.front()->id == m.front());
  if constexpr (HasBack) {
    RELOCO_FUZZ_CHECK(m.empty() ? l.back() == nullptr : l.back()->id == m.back());
  }
}

/** @brief Moves model ids [from, to] (inclusive) of list `src` to before index `at` of list `dst`. */
void move_range(model &m, std::size_t src, std::size_t from, std::size_t to, std::size_t dst, std::size_t at) {
  std::vector<std::uint32_t> range(m.lists[src].begin() + static_cast<std::ptrdiff_t>(from),
                                   m.lists[src].begin() + static_cast<std::ptrdiff_t>(to + 1));
  m.lists[src].erase(m.lists[src].begin() + static_cast<std::ptrdiff_t>(from),
                     m.lists[src].begin() + static_cast<std::ptrdiff_t>(to + 1));
  m.lists[dst].insert(m.lists[dst].begin() + static_cast<std::ptrdiff_t>(at), range.begin(), range.end());
}

node &at(model &m, std::size_t l, std::size_t i) { return m.pool[m.lists[l][i]]; }

/** @brief A random inclusive range [from, to] of a non-empty list. */
std::pair<std::size_t, std::size_t> pick_range(const model &m, std::size_t l, std::uint8_t y, std::uint8_t z) {
  const std::size_t n = m.lists[l].size();
  const std::size_t from = y % n;
  const std::size_t to = from + z % (n - from);
  return {from, to};
}

// ---- operations shared by every kind -------------------------------------------------------------------------------

template <typename List>
bool common_op(std::uint8_t op, std::array<List, 2> &q, model &m, std::uint8_t x, std::uint8_t y) {
  const std::size_t l = x % 2U;
  switch (op) {
  case 0:
    if (node *n = m.free_node(y)) {
      q[l].push_front(*n);
      m.lists[l].insert(m.lists[l].begin(), n->id);
    }
    return true;
  case 1: // insert after a node
    if (node *n = m.free_node(y); n != nullptr && !m.lists[l].empty()) {
      const std::size_t i = x / 2U % m.lists[l].size();
      q[l].insert_after(at(m, l, i), *n);
      m.lists[l].insert(m.lists[l].begin() + static_cast<std::ptrdiff_t>(i + 1), n->id);
    }
    return true;
  case 2:
    if (!m.lists[l].empty()) {
      const std::size_t i = y % m.lists[l].size();
      q[l].remove(at(m, l, i));
      m.lists[l].erase(m.lists[l].begin() + static_cast<std::ptrdiff_t>(i));
    }
    return true;
  case 3: {
    node *n = q[l].pop_front();
    RELOCO_FUZZ_CHECK((n == nullptr) == m.lists[l].empty());
    if (n != nullptr) {
      RELOCO_FUZZ_CHECK(n->id == m.lists[l].front());
      m.lists[l].erase(m.lists[l].begin());
    }
    return true;
  }
  case 4:
    q[l].clear();
    m.lists[l].clear();
    return true;
  case 5: { // move the list out and back (construction, then assignment)
    List tmp(std::move(q[l]));
    RELOCO_FUZZ_CHECK(q[l].empty());
    q[l] = std::move(tmp);
    RELOCO_FUZZ_CHECK(tmp.empty());
    return true;
  }
  case 6: // move-assign one list over the other: the target's nodes become free
    if ((y & 1U) != 0) {
      q[1 - l] = std::move(q[l]);
      m.lists[1 - l] = std::move(m.lists[l]);
      m.lists[l].clear();
    }
    return true;
  default:
    return false;
  }
}

// ---- per kind ------------------------------------------------------------------------------------------------------

void run_list(input &in) {
  std::array<list_t, 2> q;
  model m;
  while (in.size() >= 4) {
    const std::uint8_t op = in.take_byte() % 13U;
    const std::uint8_t x = in.take_byte();
    const std::uint8_t y = in.take_byte();
    const std::uint8_t z = in.take_byte();
    const std::size_t src = x % 2U;
    const std::size_t dst = 1 - src;
    if (!common_op(op, q, m, x, y)) {
      switch (op) {
      case 7: // insert before
        if (node *n = m.free_node(y); n != nullptr && !m.lists[src].empty()) {
          const std::size_t i = z % m.lists[src].size();
          q[src].insert_before(at(m, src, i), *n);
          m.lists[src].insert(m.lists[src].begin() + static_cast<std::ptrdiff_t>(i), n->id);
        }
        break;
      case 8:
      case 9:
      case 10: // range splices: after a node, before a node, to the front
        if (!m.lists[src].empty() && (op == 10 || !m.lists[dst].empty())) {
          const auto [from, to] = pick_range(m, src, y, z);
          const std::size_t pos = op == 10 ? 0 : x / 2U % m.lists[dst].size();
          node &first = at(m, src, from);
          node &last = at(m, src, to);
          if (op == 8) {
            q[dst].splice_after(at(m, dst, pos), q[src], first, last);
            move_range(m, src, from, to, dst, pos + 1);
          } else if (op == 9) {
            q[dst].splice_before(at(m, dst, pos), q[src], first, last);
            move_range(m, src, from, to, dst, pos);
          } else {
            q[dst].splice_front(q[src], first, last);
            move_range(m, src, from, to, dst, 0);
          }
        }
        break;
      default: // whole-list splices
        if (!m.lists[src].empty()) {
          const std::size_t n = m.lists[src].size();
          const unsigned how = z % 4U;
          if (how <= 1 && !m.lists[dst].empty()) {
            const std::size_t pos = y % m.lists[dst].size();
            if (how == 0) {
              q[dst].slow_splice_after(at(m, dst, pos), q[src]);
              move_range(m, src, 0, n - 1, dst, pos + 1);
            } else {
              q[dst].slow_splice_before(at(m, dst, pos), q[src]);
              move_range(m, src, 0, n - 1, dst, pos);
            }
          } else if (how == 2) {
            q[dst].slow_splice_front(q[src]);
            move_range(m, src, 0, n - 1, dst, 0);
          } else if (how == 3) {
            q[dst].slow_splice_back(q[src]);
            move_range(m, src, 0, n - 1, dst, m.lists[dst].size());
          }
        }
        break;
      }
    }
    for (std::size_t i = 0; i < 2; ++i) {
      check<list_t, &node::list_link, true, false>(q[i], m.lists[i]);
    }
  }
}

/** @brief slist and stailq: ranges are (before_first, last], or the front through last. */
template <typename List, auto Hook, bool IsStailq> void run_singly(input &in) {
  std::array<List, 2> q;
  model m;
  while (in.size() >= 4) {
    const std::uint8_t op = in.take_byte() % 13U;
    const std::uint8_t x = in.take_byte();
    const std::uint8_t y = in.take_byte();
    const std::uint8_t z = in.take_byte();
    const std::size_t src = x % 2U;
    const std::size_t dst = 1 - src;
    if (!common_op(op, q, m, x, y)) {
      switch (op) {
      case 7:
        if constexpr (IsStailq) {
          if (node *n = m.free_node(y)) {
            q[src].push_back(*n);
            m.lists[src].push_back(n->id);
          }
        }
        break;
      case 8:
      case 9:
      case 10: { // range splices: after a node, to the front, (stailq) to the back
        if (m.lists[src].empty() || (op == 8 && m.lists[dst].empty())) {
          break;
        }
        // (before_first, last] when the range does not start at the front, else the front through last.
        const auto [from, to] = pick_range(m, src, y, z);
        node &last = at(m, src, to);
        const std::size_t pos = op == 8 ? x / 2U % m.lists[dst].size() : 0;
        const std::size_t insert_at = op == 8 ? pos + 1 : (op == 9 ? 0 : m.lists[dst].size());
        if (from == 0) {
          if (op == 8) {
            q[dst].splice_after(at(m, dst, pos), q[src], last);
          } else if (op == 9) {
            q[dst].splice_front(q[src], last);
          } else if constexpr (IsStailq) {
            q[dst].splice_back(q[src], last);
          } else {
            break;
          }
        } else {
          node &before_first = at(m, src, from - 1);
          if (op == 8) {
            q[dst].splice_after(at(m, dst, pos), q[src], before_first, last);
          } else if (op == 9) {
            q[dst].splice_front(q[src], before_first, last);
          } else if constexpr (IsStailq) {
            q[dst].splice_back(q[src], before_first, last);
          } else {
            break;
          }
        }
        move_range(m, src, from, to, dst, insert_at);
        break;
      }
      default: { // whole-list splices
        if (m.lists[src].empty()) {
          break;
        }
        const std::size_t n = m.lists[src].size();
        const unsigned how = z % 3U;
        if (how == 0 && !m.lists[dst].empty()) {
          const std::size_t pos = y % m.lists[dst].size();
          if constexpr (IsStailq) {
            q[dst].splice_after(at(m, dst, pos), q[src]);
          } else {
            q[dst].slow_splice_after(at(m, dst, pos), q[src]);
          }
          move_range(m, src, 0, n - 1, dst, pos + 1);
        } else if (how == 1) {
          if constexpr (IsStailq) {
            q[dst].splice_front(q[src]);
          } else {
            q[dst].slow_splice_front(q[src]);
          }
          move_range(m, src, 0, n - 1, dst, 0);
        } else if (how == 2) {
          if constexpr (IsStailq) {
            q[dst].splice_back(q[src]);
          } else {
            q[dst].slow_splice_back(q[src]);
          }
          move_range(m, src, 0, n - 1, dst, m.lists[dst].size());
        }
        break;
      }
      }
    }
    for (std::size_t i = 0; i < 2; ++i) {
      check<List, Hook, false, IsStailq>(q[i], m.lists[i]);
    }
  }
}

void run_tailq(input &in) {
  std::array<tailq_t, 2> q;
  model m;
  while (in.size() >= 4) {
    const std::uint8_t op = in.take_byte() % 14U;
    const std::uint8_t x = in.take_byte();
    const std::uint8_t y = in.take_byte();
    const std::uint8_t z = in.take_byte();
    const std::size_t src = x % 2U;
    const std::size_t dst = 1 - src;
    if (!common_op(op, q, m, x, y)) {
      switch (op) {
      case 7:
        if (node *n = m.free_node(y)) {
          q[src].push_back(*n);
          m.lists[src].push_back(n->id);
        }
        break;
      case 8:
        if (node *n = m.free_node(y); n != nullptr && !m.lists[src].empty()) {
          const std::size_t i = z % m.lists[src].size();
          q[src].insert_before(at(m, src, i), *n);
          m.lists[src].insert(m.lists[src].begin() + static_cast<std::ptrdiff_t>(i), n->id);
        }
        break;
      case 9:
      case 10:
      case 11:
      case 12: { // range splices: after, before, front, back
        if (m.lists[src].empty() || (op <= 10 && m.lists[dst].empty())) {
          break;
        }
        const auto [from, to] = pick_range(m, src, y, z);
        node &first = at(m, src, from);
        node &last = at(m, src, to);
        const std::size_t pos = op <= 10 ? x / 2U % m.lists[dst].size() : 0;
        if (op == 9) {
          q[dst].splice_after(at(m, dst, pos), q[src], first, last);
          move_range(m, src, from, to, dst, pos + 1);
        } else if (op == 10) {
          q[dst].splice_before(at(m, dst, pos), q[src], first, last);
          move_range(m, src, from, to, dst, pos);
        } else if (op == 11) {
          q[dst].splice_front(q[src], first, last);
          move_range(m, src, from, to, dst, 0);
        } else {
          q[dst].splice_back(q[src], first, last);
          move_range(m, src, from, to, dst, m.lists[dst].size());
        }
        break;
      }
      default: { // whole-list splices
        const std::size_t n = m.lists[src].size();
        const unsigned how = z % 4U;
        if (how <= 1) {
          if (m.lists[dst].empty()) {
            break;
          }
          const std::size_t pos = y % m.lists[dst].size();
          if (how == 0) {
            q[dst].splice_after(at(m, dst, pos), q[src]);
          } else {
            q[dst].splice_before(at(m, dst, pos), q[src]);
          }
          if (n != 0) {
            move_range(m, src, 0, n - 1, dst, how == 0 ? pos + 1 : pos);
          }
        } else if (how == 2) {
          q[dst].splice_front(q[src]);
          if (n != 0) {
            move_range(m, src, 0, n - 1, dst, 0);
          }
        } else {
          q[dst].splice_back(q[src]);
          if (n != 0) {
            move_range(m, src, 0, n - 1, dst, m.lists[dst].size());
          }
        }
        break;
      }
      }
    }
    for (std::size_t i = 0; i < 2; ++i) {
      check<tailq_t, &node::tailq_link, true, true>(q[i], m.lists[i]);
    }
  }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  input in(data, size);
  switch (in.take_byte() % 4U) {
  case 0:
    run_list(in);
    break;
  case 1:
    run_singly<slist_t, &node::slist_link, false>(in);
    break;
  case 2:
    run_singly<stailq_t, &node::stailq_link, true>(in);
    break;
  default:
    run_tailq(in);
    break;
  }
  return 0;
}
