// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file pin_list.hpp
 * @brief `pin_list<T, &T::hook>`: an intrusive doubly linked list of pinned nodes, like tokio's intrusive
 * `LinkedList` with `Pin` and `Drop`.
 *
 * A node holds a `pin_list_hook`. The hook cannot move (so neither can the node, unless it writes a move that starts
 * a fresh hook), and it unlinks itself in its destructor, as the list unlinks every node in its own. A link therefore
 * never outlives what it points at, and every operation is safe: linking a node keeps no borrow of it, and its owner
 * keeps using it while it is on a list (Rust's `Pin<&mut T>` handed to a list whose node unregisters on `Drop`).
 *
 * Walks never hold a node across the caller's code: `front`/`back`/`next`/`prev` re-read from a live node, and
 * `for_each`/`for_each_reverse` park a private marker hook in the list while the callback runs (the Linux cursor
 * technique), so the callback may unlink or destroy any node, the next one included. There are no iterators: one
 * held across a node's destruction would dangle without anything to see it.
 *
 * A hook in a base class unlinks when the base is destroyed, after the derived members are: a node whose destruction
 * walks its own list (a callback reached from a derived destructor) should unlink in its destructor body first.
 *
 * ```cpp
 * struct timer {
 *   reloco::pin_list_hook hook;
 *   int deadline = 0;
 * };
 * reloco::pin_list<timer, &timer::hook> pending;
 * timer t;
 * pending.push_back(t);  // no borrow: t unlinks itself as it goes
 * t.deadline = 5;        // still usable
 * pending.for_each([](timer &x) noexcept { ++x.deadline; });
 * ```
 */

#include "cell.hpp"
#include "detail/assert.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "optional_ref.hpp"
#include "owner_from_member.hpp"
#include "send_sync.hpp"

#include <type_traits>
#include <utility>

namespace reloco {

namespace detail {
class pin_list_base;
} // namespace detail

/**
 * @brief The link a `pin_list` node holds: immovable, and unlinked when it goes. Its links are cells (Rust: a pinned
 * node's `Cell<*mut Node>` pointers), so a node is linked and unlinked through shared access.
 */
class RELOCO_PIN_LINK pin_list_hook {
public:
  constexpr pin_list_hook() noexcept = default;
  pin_list_hook(const pin_list_hook &) = delete;
  pin_list_hook &operator=(const pin_list_hook &) = delete;
  pin_list_hook(pin_list_hook &&) = delete;
  pin_list_hook &operator=(pin_list_hook &&) = delete;
  ~pin_list_hook() { unlink(); }

  /** @brief Whether the node is on a list. */
  [[nodiscard]] bool linked() const noexcept { return list_.get() != nullptr; }

  /** @brief Takes the node off its list, if it is on one. */
  void unlink() const noexcept {
    if (list_.get() == nullptr) {
      return;
    }
    RELOCO_UNSAFE("a linked hook's neighbours are live: every hook unlinks itself as it goes, and every list unlinks "
                  "its hooks as it goes") {
      prev_.get()->next_.set(next_.get());
      next_.get()->prev_.set(prev_.get());
    }
    next_.set(nullptr);
    prev_.set(nullptr);
    list_.set(nullptr);
  }

private:
  friend class detail::pin_list_base;

  cell<const pin_list_hook *> next_{nullptr};
  cell<const pin_list_hook *> prev_{nullptr};
  cell<const detail::pin_list_base *> list_{nullptr}; // the list it is on; null when on none
  bool marker_ = false;                               // a walk's cursor, which is no node
};

namespace detail {

// The links, apart from the node type: a circular list through a sentinel hook. Every operation is shared (Rust:
// `&self` over cell links): nodes and the list are pinned, and the list is not Sync.
class pin_list_base {
public:
  pin_list_base(const pin_list_base &) = delete;
  pin_list_base &operator=(const pin_list_base &) = delete;
  pin_list_base(pin_list_base &&) = delete;
  pin_list_base &operator=(pin_list_base &&) = delete;

protected:
  // constexpr: a global list needs no code to run at the start.
  constexpr pin_list_base() noexcept {
    root_.next_.set(&root_);
    root_.prev_.set(&root_);
    root_.list_.set(this);
  }
  ~pin_list_base() { clear(); }

  [[nodiscard]] bool empty() const noexcept { return root_.next_.get() == &root_; }

  // Whether h is a node of this list (not its sentinel, nor a walk's marker).
  [[nodiscard]] bool holds(const pin_list_hook &h) const noexcept {
    return h.list_.get() == this && &h != &root_ && !h.marker_;
  }

  // Links h just before at, which is the sentinel or a hook on this list; h leaves the list it was on first.
  void link_before(const pin_list_hook &at, const pin_list_hook &h) const noexcept {
    if (&at == &h) {
      return;
    }
    h.unlink();
    RELOCO_UNSAFE("at is the sentinel or a hook on this list, whose neighbours are live while it is linked") {
      h.prev_.set(at.prev_.get());
      h.next_.set(&at);
      at.prev_.get()->next_.set(&h);
      at.prev_.set(&h);
    }
    h.list_.set(this);
  }

  // The first node at or after h (forward) or at or before it (backward), past walk markers; the sentinel when none.
  [[nodiscard]] const pin_list_hook &skip(const pin_list_hook &h RELOCO_LIFETIMEBOUND, bool forward) const noexcept {
    const pin_list_hook *at = &h;
    RELOCO_UNSAFE("every hook reached is on this list, whose links are live while they are linked") {
      while (at->marker_) {
        at = forward ? at->next_.get() : at->prev_.get();
      }
      return *at;
    }
  }

  [[nodiscard]] const pin_list_hook &after(const pin_list_hook &h) const noexcept {
    RELOCO_UNSAFE("h is the sentinel or a hook on this list, whose links are live while it is linked") {
      return skip(*h.next_.get(), true);
    }
  }
  [[nodiscard]] const pin_list_hook &before(const pin_list_hook &h) const noexcept {
    RELOCO_UNSAFE("h is the sentinel or a hook on this list, whose links are live while it is linked") {
      return skip(*h.prev_.get(), false);
    }
  }

  [[nodiscard]] const pin_list_hook &root() const noexcept RELOCO_LIFETIMEBOUND { return root_; }

  // h, unless it is the sentinel.
  [[nodiscard]] optional<const pin_list_hook &> node_hook(const pin_list_hook &h RELOCO_LIFETIMEBOUND) const noexcept {
    if (&h == &root_) {
      return nullopt;
    }
    return h;
  }
  // The hook right after h, marker or sentinel included.
  [[nodiscard]] static const pin_list_hook &raw_next(const pin_list_hook &h) noexcept {
    RELOCO_UNSAFE("h is linked into a list, whose links are live while it is linked") { return *h.next_.get(); }
  }

  // Calls visit with each node's hook, first to last (or last to first), through a marker parked after (before)
  // the node while visit runs: visit may unlink or destroy any node.
  template <typename Visit> void walk(bool forward, Visit &&visit) const noexcept {
    pin_list_hook cursor;
    cursor.marker_ = true;
    optional<const pin_list_hook &> at = node_hook(forward ? after(root_) : before(root_));
    while (at) {
      const pin_list_hook &node = *at;
      link_before(forward ? raw_next(node) : node, cursor); // the cursor follows (precedes) the node
      visit(node);
      at = node_hook(forward ? after(cursor) : before(cursor));
    }
  }

  void clear() const noexcept {
    while (!empty()) {
      RELOCO_UNSAFE("the list is not empty, so root_.next_ is a hook linked into it") { root_.next_.get()->unlink(); }
    }
  }

private:
  pin_list_hook root_;
};

} // namespace detail

/**
 * @brief Intrusive doubly linked list of nodes that hold a `pin_list_hook` at @p Hook. Linking keeps no borrow:
 * nodes unlink themselves as they go. Not copyable or movable (its nodes point at it).
 */
template <typename T, auto Hook> class pin_list : private detail::pin_list_base {
  static_assert(std::is_same_v<member_type_t<Hook>, pin_list_hook>, "pin_list: Hook must name a pin_list_hook");
  static_assert(std::is_base_of_v<member_owner_t<Hook>, T>, "pin_list: Hook must be a member of T or of its base");

public:
  constexpr pin_list() noexcept = default;
  ~pin_list() = default;
  pin_list(const pin_list &) = delete;
  pin_list &operator=(const pin_list &) = delete;
  pin_list(pin_list &&) = delete;
  pin_list &operator=(pin_list &&) = delete;

  [[nodiscard]] bool empty() const noexcept { return pin_list_base::empty(); }
  /** @brief Whether @p n is on this list. */
  [[nodiscard]] bool contains(const T &n) const noexcept { return holds(hook_of(n)); }

  /** @brief The first node, if any. */
  [[nodiscard]] optional<T &> front() const noexcept { return node_at(after(root())); }
  /** @brief The last node, if any. */
  [[nodiscard]] optional<T &> back() const noexcept { return node_at(before(root())); }
  /** @brief The node after @p n (which must be on this list), if any. */
  [[nodiscard]] optional<T &> next(const T &n) const noexcept {
    RELOCO_ASSERT(contains(n), "reloco::pin_list::next: the node is not on this list");
    return node_at(after(hook_of(n)));
  }
  /** @brief The node before @p n (which must be on this list), if any. */
  [[nodiscard]] optional<T &> prev(const T &n) const noexcept {
    RELOCO_ASSERT(contains(n), "reloco::pin_list::prev: the node is not on this list");
    return node_at(before(hook_of(n)));
  }

  // Linking is shared, on the list and on the node (Rust: `Pin<&Node>` over cell links): a node may be linked into
  // a list held by the object that holds the node.

  /** @brief Links @p n first (taking it off the list it was on). */
  void push_front(const T &n) const noexcept { link_before(after(root()), hook_of(n)); }
  /** @brief Links @p n last (taking it off the list it was on). */
  void push_back(const T &n) const noexcept { link_before(root(), hook_of(n)); }
  /** @brief Links @p n just before @p pos, which must be on this list. */
  void insert_before(const T &pos, const T &n) const noexcept {
    RELOCO_ASSERT(contains(pos), "reloco::pin_list::insert_before: the position is not on this list");
    link_before(hook_of(pos), hook_of(n));
  }
  /** @brief Links @p n just after @p pos, which must be on this list. */
  void insert_after(const T &pos, const T &n) const noexcept {
    RELOCO_ASSERT(contains(pos), "reloco::pin_list::insert_after: the position is not on this list");
    if (&pos == &n) {
      return;
    }
    hook_of(n).unlink(); // first: pos's neighbour may be n
    link_before(after(hook_of(pos)), hook_of(n));
  }
  /** @brief Takes @p n, which must be on this list, off it. */
  void remove(const T &n) const noexcept {
    RELOCO_ASSERT(contains(n), "reloco::pin_list::remove: the node is not on this list");
    hook_of(n).unlink();
  }
  /** @brief Takes every node off. */
  void clear() const noexcept { pin_list_base::clear(); }

  /** @brief Calls @p f with each node, first to last; @p f may unlink or destroy any node, or link new ones. */
  template <typename F> void for_each(F &&f) const noexcept {
    walk(true, [&f](const pin_list_hook &h) noexcept { f(owner_of(h)); });
  }
  /** @brief Calls @p f with each node, last to first; @p f may unlink or destroy any node, or link new ones. */
  template <typename F> void for_each_reverse(F &&f) const noexcept {
    walk(false, [&f](const pin_list_hook &h) noexcept { f(owner_of(h)); });
  }

private:
  [[nodiscard]] static const pin_list_hook &hook_of(const T &n) noexcept { return n.*Hook; }

  // The node a hook of this list belongs to: only its nodes are linked into it, each through Hook. The list hands
  // nodes out as its users linked them, mutably (the nodes' own accessors decide what is shared).
  [[nodiscard]] static T &owner_of(const pin_list_hook &h RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("h is a node hook of this list, which links only Hook members of live T objects, each linked by "
                  "its holder for the list to hand back") {
      return static_cast<T &>(*owner_from_member<Hook>(const_cast<pin_list_hook *>(&h)));
    }
  }
  [[nodiscard]] optional<T &> node_at(const pin_list_hook &h RELOCO_LIFETIMEBOUND) const noexcept {
    if (&h == &root()) {
      return nullopt;
    }
    return owner_of(h);
  }
};

/**
 * @brief A list is Send when its nodes are, as tokio's intrusive `LinkedList`: it reaches nothing but them, and a node
 * type is Send only when it says so (its hook's links are not), since a node unlinks itself as it goes, on whichever
 * thread that is. Not Sync: its operations change the links through shared access, unsynchronized.
 */
template <typename T, auto Hook>
struct RELOCO_UNSAFE("the list reaches only its nodes, which unlink themselves; a Send node type vouches for that")
    is_send<pin_list<T, Hook>> : is_send<T> {};
template <typename T, auto Hook> struct is_sync<pin_list<T, Hook>> : std::false_type {};

} // namespace reloco
