// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

#include "detail/assert.hpp"
#include "detail/compat.hpp"
#include "lifetime.hpp"
#include <cstddef>
#include <iterator>
#include <type_traits>
#include <utility>

namespace reloco {

namespace detail {

// Defines the exact memory layout of FreeBSD's LIST_ENTRY(type).
/** @brief Describes the link layout used by a BSD-style C list. */
// Intrusive containers link caller-owned nodes.
template <typename T> struct c_list_hook_layout {
  T *next;
  T **prev; // address of previous next element
};

// Extracts the `next` and `prev` pointers via reinterpret_cast from ANY struct field.
/** @brief Accesses an intrusive BSD-style C-list hook in an object. */
template <typename T, auto Hook> struct c_list_hook_access {
  RELOCO_UNSAFE("callers pass a live node") [[nodiscard]] static T *&next(T *node) noexcept { RELOCO_UNSAFE("callers pass a live node") {

    // C list/queue hook layout is ABI-compatible with the sys/queue.h macros by design.
    return reinterpret_cast<c_list_hook_layout<T> *>(&(node->*Hook))->next;
  }
}

  RELOCO_UNSAFE("callers pass a live node") [[nodiscard]] static T *const &next(const T *node) noexcept {

    // C list/queue hook layout is ABI-compatible with the sys/queue.h macros by design.
    return reinterpret_cast<const c_list_hook_layout<T> *>(&(node->*Hook))->next;
  }

  RELOCO_UNSAFE("callers pass a live node") [[nodiscard]] static T **&prev(T *node) noexcept { RELOCO_UNSAFE("callers pass a live node") {

    // C list/queue hook layout is ABI-compatible with the sys/queue.h macros by design.
    return reinterpret_cast<c_list_hook_layout<T> *>(&(node->*Hook))->prev;
  }
}
};

} // namespace detail

/**
 * @brief Forward iterator over an intrusive doubly-linked list.
 * Note: Despite being doubly-linked, standard FreeBSD LISTs are only forward-iterable
 * because `prev` points to a pointer field, not the previous node structure itself.
 */
template <typename T, auto Hook, bool IsConst> class RELOCO_POINTER c_list_iterator {
public:
  using iterator_category = std::forward_iterator_tag;
  using value_type = T;
  using difference_type = std::ptrdiff_t;
  using pointer = std::conditional_t<IsConst, const T *, T *>;
  using reference = std::conditional_t<IsConst, const T &, T &>;

  constexpr c_list_iterator() noexcept = default;
  RELOCO_UNSAFE("callers pass null or a node of a list that outlives the iterator")
  explicit constexpr c_list_iterator(T *node) noexcept : current_(node) {}

  template <bool WasConst, typename = std::enable_if_t<IsConst && !WasConst>>
  // iterator/handle constructed from its position by the owning container or macro.
  constexpr c_list_iterator(const c_list_iterator<T, Hook, WasConst> &other) noexcept : current_(other.node()) {}

  [[nodiscard]] reference operator*() const noexcept {
    RELOCO_ASSERT(current_ != nullptr, "reloco::c_list_iterator: Dereference on null element");
    RELOCO_UNSAFE("current_ is not null (asserted above, never disabled) and is a node of a list that outlives the "
                  "iterator (its constructor's contract)") {
      return *current_;
    }
  }

  [[nodiscard]] pointer operator->() const noexcept {
    RELOCO_ASSERT(current_ != nullptr, "reloco::c_list_iterator: Dereference on null element");
    return current_;
  }

  c_list_iterator &operator++() & noexcept {
    RELOCO_ASSERT(current_ != nullptr, "reloco::c_list_iterator: incrementing an end() iterator");
    RELOCO_UNSAFE("current_ is not null (asserted above, never disabled) and is a live node of the list, whose hook "
                  "links the next one") {
      current_ = detail::c_list_hook_access<T, Hook>::next(current_);
    }
    return *this;
  }

  c_list_iterator operator++(int) noexcept {
    auto tmp = *this;
    ++(*this);
    return tmp;
  }

  [[nodiscard]] friend bool operator==(const c_list_iterator &lhs, const c_list_iterator &rhs) noexcept {
    return lhs.current_ == rhs.current_;
  }

  [[nodiscard]] friend bool operator!=(const c_list_iterator &lhs, const c_list_iterator &rhs) noexcept {
    return !(lhs == rhs);
  }

  [[nodiscard]] constexpr T *node() const & noexcept { return current_; }

  [[nodiscard]] constexpr T *node() const && = delete;

private:
  T *current_ = nullptr;
};

/**
 * @brief Intrusive List. Layout-compatible with FreeBSD's `LIST_HEAD`.
 *
 * Supports O(1) removal of any node without traversing the list, making it
 * ideal for tracking resources that might be removed out-of-order.
 */
// Intrusive containers link caller-owned nodes. Like tokio's intrusive `LinkedList`, the list is Send exactly when its
// nodes are: moving it hands its links, and through them the nodes, to the other thread.
template <typename T, auto Hook>
class RELOCO_SEND RELOCO_UNSAFE("the list holds only links to its nodes, which go with it") c_list {
public:
  using value_type = T;
  using iterator = c_list_iterator<T, Hook, false>;
  using const_iterator = c_list_iterator<T, Hook, true>;

  constexpr c_list() noexcept = default;

  c_list(const c_list &) = delete;
  c_list &operator=(const c_list &) = delete;

  c_list(c_list &&other) noexcept : first_(std::exchange(other.first_, nullptr)) {
    if (first_ != nullptr) {
      RELOCO_UNSAFE("first_ is not null (checked above) and is the live head node taken from other; its back link must "
                    "follow the head slot to this object") {
        detail::c_list_hook_access<T, Hook>::prev(first_) = &first_;
      }
    }
  }

  c_list &operator=(c_list &&other) noexcept {
    if (this != &other) {
      first_ = std::exchange(other.first_, nullptr);
      if (first_ != nullptr) {
        RELOCO_UNSAFE("first_ is not null (checked above) and is the live head node taken from other; its back link "
                      "must follow the head slot to this object") {
          detail::c_list_hook_access<T, Hook>::prev(first_) = &first_;
        }
      }
    }
    return *this;
  }

  [[nodiscard]] bool empty() const & noexcept { return first_ == nullptr; }

  [[nodiscard]] iterator begin() & noexcept {
    RELOCO_UNSAFE(
        "first_ is null or the head of this list, whose nodes stay live while linked; the iterator borrows this list") {
      return iterator(first_);
    }
  }
  [[nodiscard]] iterator end() & noexcept {
    RELOCO_UNSAFE(
        "first_ is null or the head of this list, whose nodes stay live while linked; the iterator borrows this list") {
      return iterator(nullptr);
    }
  }
  [[nodiscard]] const_iterator begin() const & noexcept {
    RELOCO_UNSAFE(
        "first_ is null or the head of this list, whose nodes stay live while linked; the iterator borrows this list") {
      return const_iterator(first_);
    }
  }
  [[nodiscard]] const_iterator end() const & noexcept {
    RELOCO_UNSAFE("a null iterator is the end position, which is never dereferenced (its operators assert)") {
      return const_iterator(nullptr);
    }
  }
  [[nodiscard]] const_iterator cbegin() const & noexcept { return begin(); }
  [[nodiscard]] const_iterator cend() const & noexcept { return end(); }

  // Returns a caller-owned node, not storage of the list itself.
  [[nodiscard]] T *front() const & noexcept { return first_; }

  // Returns a caller-owned node, not storage of the list itself.
  [[nodiscard]] T *front() const && = delete;

  /** @brief LIST_INSERT_HEAD: O(1) insertion at the front. */
  RELOCO_UNSAFE("callers pass a node not linked into any list: the sys/queue.h hook has no unlinked state to check")
  void push_front(T &node RELOCO_LIFETIME_CAPTURE_BY_THIS) & noexcept { RELOCO_UNSAFE("callers pass a node not linked into any list: the sys/queue.h hook has no unlinked state to check") {
    T *n = first_;
    detail::c_list_hook_access<T, Hook>::next(&node) = n;
    if (n != nullptr) {
      detail::c_list_hook_access<T, Hook>::prev(n) = &detail::c_list_hook_access<T, Hook>::next(&node);
    }
    first_ = &node;
    detail::c_list_hook_access<T, Hook>::prev(&node) = &first_;
  }
}

  /** @brief O(1) removal from the front. Returns the removed node. */
  // Returns a caller-owned node, not storage of the list itself.
  T *pop_front() & noexcept {
    T *node = first_;
    if (node != nullptr) {
      RELOCO_UNSAFE(
          "node is the non-null head of this list (checked above), so it is linked into it, as remove requires") {
        remove(*node);
      }
    }
    return node;
  }

  /** @brief LIST_INSERT_AFTER: O(1) insertion after a known node. */
  RELOCO_UNSAFE("callers pass pos linked into this list and a node not linked into any list")
  void insert_after(T &pos, T &node RELOCO_LIFETIME_CAPTURE_BY_THIS) & noexcept {
    RELOCO_UNSAFE(
        "this function's contract: callers pass pos linked into this list and a node not linked into any list") {
      T *next_node = detail::c_list_hook_access<T, Hook>::next(&pos);
      detail::c_list_hook_access<T, Hook>::next(&node) = next_node;
      if (next_node != nullptr) {
        detail::c_list_hook_access<T, Hook>::prev(next_node) = &detail::c_list_hook_access<T, Hook>::next(&node);
      }
      detail::c_list_hook_access<T, Hook>::next(&pos) = &node;
      detail::c_list_hook_access<T, Hook>::prev(&node) = &detail::c_list_hook_access<T, Hook>::next(&pos);
    }
  }

  /** @brief LIST_INSERT_BEFORE: O(1) insertion before a known node. */
  RELOCO_UNSAFE("callers pass pos linked into this list and a node not linked into any list")
  void insert_before(T &pos, T &node RELOCO_LIFETIME_CAPTURE_BY_THIS) & noexcept {
    RELOCO_UNSAFE(
        "this function's contract: callers pass pos linked into this list and a node not linked into any list") {
      detail::c_list_hook_access<T, Hook>::prev(&node) = detail::c_list_hook_access<T, Hook>::prev(&pos);
      detail::c_list_hook_access<T, Hook>::next(&node) = &pos;
      *detail::c_list_hook_access<T, Hook>::prev(&pos) = &node;
      detail::c_list_hook_access<T, Hook>::prev(&pos) = &detail::c_list_hook_access<T, Hook>::next(&node);
    }
  }

  /** @brief LIST_REMOVE: O(1) removal of an arbitrary node. */
  RELOCO_UNSAFE("callers pass a node linked into this list") void remove(T &node) & noexcept { RELOCO_UNSAFE("callers pass a node linked into this list") {
    T *next_node = detail::c_list_hook_access<T, Hook>::next(&node);
    T **prev_ptr = detail::c_list_hook_access<T, Hook>::prev(&node);

    *prev_ptr = next_node;
    if (next_node != nullptr) {
      detail::c_list_hook_access<T, Hook>::prev(next_node) = prev_ptr;
    }

    detail::c_list_hook_access<T, Hook>::next(&node) = nullptr;
    detail::c_list_hook_access<T, Hook>::prev(&node) = nullptr;
  }
}

  /**
   * @brief O(1) move of the inclusive node range [@p first, @p last] to just after @p pos.
   *
   * @p first..@p last must be linked in @p other (walking `next` from @p first reaches @p last) and @p pos must be
   * linked in this list and outside the range. Because every node knows its predecessor slot, the source list is
   * never consulted; it is taken for symmetry with the other C containers.
   */
  // `other` is unnamed on purpose: every node stores its predecessor slot, so the source list is never consulted; it
  // may even be this list (moving a range within one list is valid as long as the target lies outside the range).
  RELOCO_UNSAFE("callers pass pos linked into this list and a chain of other's nodes ending at last")
  void splice_after(T &pos, c_list & /*other*/, T &first, T &last) & noexcept { RELOCO_UNSAFE("callers pass pos linked into this list and a chain of other's nodes ending at last") {
    detach_range(first, last);
    attach_after(pos, first, last);
  }
}

  /** @brief O(1) move of the inclusive node range [@p first, @p last] of @p other to just before @p pos. */
  // `other` is unnamed on purpose: every node stores its predecessor slot, so the source list is never consulted; it
  // may even be this list (moving a range within one list is valid as long as the target lies outside the range).
  RELOCO_UNSAFE("callers pass pos linked into this list and a chain of other's nodes ending at last")
  void splice_before(T &pos, c_list & /*other*/, T &first, T &last) & noexcept { RELOCO_UNSAFE("callers pass pos linked into this list and a chain of other's nodes ending at last") {
    detach_range(first, last);
    attach_before(pos, first, last);
  }
}

  /** @brief O(1) move of the inclusive node range [@p first, @p last] of @p other to the front of this list. */
  // `other` is unnamed on purpose: every node stores its predecessor slot, so the source list is never consulted; it
  // may even be this list (moving a range within one list is valid as long as the target lies outside the range).
  RELOCO_UNSAFE("callers pass a chain of other's nodes ending at last")
  void splice_front(c_list & /*other*/, T &first RELOCO_LIFETIME_CAPTURE_BY_THIS, T &last) & noexcept { RELOCO_UNSAFE("callers pass a chain of other's nodes ending at last") {
    detach_range(first, last);
    attach_front(first, last);
  }
}

  /** @brief O(n) move of all nodes of @p other to the front; `n` is the length of @p other (its tail is unknown). */
  void slow_splice_front(c_list &other) & noexcept {
    RELOCO_ASSERT(&other != this, "reloco::c_list: splicing a list into itself");
    if (other.first_ == nullptr) {
      return;
    }
    T *first = other.first_;
    T *last = other.slow_last();
    other.first_ = nullptr;
    RELOCO_UNSAFE("other was not empty (checked above): first..last is its whole chain, now detached from it") {
      attach_front(*first, *last);
    }
  }

  /** @brief O(n) move of all nodes of @p other to just after @p pos; `n` is the length of @p other. */
  RELOCO_UNSAFE("callers pass pos linked into this list") void slow_splice_after(T &pos, c_list &other) & noexcept { RELOCO_UNSAFE("callers pass pos linked into this list") {
    RELOCO_ASSERT(&other != this, "reloco::c_list: splicing a list into itself");
    if (other.first_ == nullptr) {
      return;
    }
    T *first = other.first_;
    T *last = other.slow_last();
    other.first_ = nullptr;
    attach_after(pos, *first, *last);
  }
}

  /** @brief O(n) move of all nodes of @p other to just before @p pos; `n` is the length of @p other. */
  RELOCO_UNSAFE("callers pass pos linked into this list") void slow_splice_before(T &pos, c_list &other) & noexcept { RELOCO_UNSAFE("callers pass pos linked into this list") {
    RELOCO_ASSERT(&other != this, "reloco::c_list: splicing a list into itself");
    if (other.first_ == nullptr) {
      return;
    }
    T *first = other.first_;
    T *last = other.slow_last();
    other.first_ = nullptr;
    attach_before(pos, *first, *last);
  }
}

  /** @brief O(n) move of all nodes of @p other to the back; `n` is the length of this list plus @p other. */
  void slow_splice_back(c_list &other) & noexcept {
    RELOCO_ASSERT(&other != this, "reloco::c_list: splicing a list into itself");
    if (first_ == nullptr) {
      slow_splice_front(other);
      return;
    }
    RELOCO_UNSAFE("this list is not empty (checked above), so slow_last() is its linked last node") {
      slow_splice_after(*slow_last(), other);
    }
  }

  /** @brief Unlinks all nodes. */
  void clear() & noexcept {
    T *cur = first_;
    while (cur != nullptr) {
      RELOCO_UNSAFE("every node linked into this list is live while linked (the insert functions' contract), and its "
                    "hooks chain the list; each node is unhooked once as the walk passes it") {
        T *next = detail::c_list_hook_access<T, Hook>::next(cur);
        detail::c_list_hook_access<T, Hook>::next(cur) = nullptr;
        detail::c_list_hook_access<T, Hook>::prev(cur) = nullptr;
        cur = next;
      }
    }
    first_ = nullptr;
  }

private:
  // Returns a caller-owned node, not storage of the list itself.
  [[nodiscard]] T *slow_last() const & noexcept {
    T *cur = first_;
    RELOCO_UNSAFE("every node linked into this list is live while linked (the insert functions' contract), and its "
                  "hooks chain the list; the walk stops at the last node") {
      while (cur != nullptr && detail::c_list_hook_access<T, Hook>::next(cur) != nullptr) {
        cur = detail::c_list_hook_access<T, Hook>::next(cur);
      }
    }
    return cur;
  }

  // Unlinks [first, last] from whichever list holds it and leaves the range's own hooks dangling.
  RELOCO_UNSAFE("callers pass a chain of this list's nodes ending at last")
  static void detach_range(T &first, T &last) noexcept { RELOCO_UNSAFE("callers pass a chain of this list's nodes ending at last") {
    T **prev_slot = detail::c_list_hook_access<T, Hook>::prev(&first);
    T *after = detail::c_list_hook_access<T, Hook>::next(&last);
    *prev_slot = after;
    if (after != nullptr) {
      detail::c_list_hook_access<T, Hook>::prev(after) = prev_slot;
    }
  }
}

  RELOCO_UNSAFE("callers pass a detached chain of nodes and, where given, a position in this list")
  void attach_after(T &pos, T &first, T &last) noexcept {
    RELOCO_UNSAFE(
        "this function's contract: callers pass a detached chain of nodes and, where given, a position in this list") {
      T *after = detail::c_list_hook_access<T, Hook>::next(&pos);
      detail::c_list_hook_access<T, Hook>::next(&last) = after;
      if (after != nullptr) {
        detail::c_list_hook_access<T, Hook>::prev(after) = &detail::c_list_hook_access<T, Hook>::next(&last);
      }
      detail::c_list_hook_access<T, Hook>::next(&pos) = &first;
      detail::c_list_hook_access<T, Hook>::prev(&first) = &detail::c_list_hook_access<T, Hook>::next(&pos);
    }
  }

  RELOCO_UNSAFE("callers pass a detached chain of nodes and, where given, a position in this list")
  void attach_front(T &first RELOCO_LIFETIME_CAPTURE_BY_THIS, T &last) noexcept {
    RELOCO_UNSAFE(
        "this function's contract: callers pass a detached chain of nodes and, where given, a position in this list") {
      T *after = first_;
      detail::c_list_hook_access<T, Hook>::next(&last) = after;
      if (after != nullptr) {
        detail::c_list_hook_access<T, Hook>::prev(after) = &detail::c_list_hook_access<T, Hook>::next(&last);
      }
      first_ = &first;
      detail::c_list_hook_access<T, Hook>::prev(&first) = &first_;
    }
  }

  RELOCO_UNSAFE("callers pass a detached chain of nodes and, where given, a position in this list")
  void attach_before(T &pos, T &first, T &last) noexcept { RELOCO_UNSAFE("callers pass a detached chain of nodes and, where given, a position in this list") {
    T **prev_slot = detail::c_list_hook_access<T, Hook>::prev(&pos);
    *prev_slot = &first;
    detail::c_list_hook_access<T, Hook>::prev(&first) = prev_slot;
    detail::c_list_hook_access<T, Hook>::next(&last) = &pos;
    detail::c_list_hook_access<T, Hook>::prev(&pos) = &detail::c_list_hook_access<T, Hook>::next(&last);
  }
}

  T *first_ = nullptr;
};

} // namespace reloco