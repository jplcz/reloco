// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

#include "detail/assert.hpp"
#include "detail/compat.hpp"
#include "lifetime.hpp"
#include "owner_from_member.hpp"
#include <cstddef>
#include <iterator>
#include <type_traits>
#include <utility>

namespace reloco {

namespace detail {

// Extracts the `next` pointer via reinterpret_cast from ANY struct field.
// This allows binding directly to FreeBSD's anonymous `STAILQ_ENTRY` structs.
/** @brief Accesses an intrusive singly linked-tail-queue hook in an object. */
template <typename T, auto Hook> struct c_stailq_hook_access {
  RELOCO_UNSAFE("callers pass a live node") [[nodiscard]] static T *&next(T *node) noexcept {
    RELOCO_UNSAFE("callers pass a live node") {

      // C list/queue hook layout is ABI-compatible with the sys/queue.h macros by design.
      return *reinterpret_cast<T **>(&(node->*Hook));
    }
  }

  RELOCO_UNSAFE("callers pass a live node") [[nodiscard]] static T *const &next(const T *node) noexcept {
    RELOCO_UNSAFE("callers pass a live node") {

      // C list/queue hook layout is ABI-compatible with the sys/queue.h macros by design.
      return *reinterpret_cast<T *const *>(&(node->*Hook));
    }
  }
};

} // namespace detail

/** @brief Forward iterator over an intrusive singly-linked tail queue. */
template <typename T, auto Hook, bool IsConst> class RELOCO_POINTER c_stailq_iterator {
public:
  using iterator_category = std::forward_iterator_tag;
  using value_type = T;
  using difference_type = std::ptrdiff_t;
  using pointer = std::conditional_t<IsConst, const T *, T *>;
  using reference = std::conditional_t<IsConst, const T &, T &>;

  constexpr c_stailq_iterator() noexcept = default;
  RELOCO_UNSAFE("callers pass null or a node of a list that outlives the iterator")
  explicit constexpr c_stailq_iterator(T *node) noexcept : current_(node) {}

  template <bool WasConst, typename = std::enable_if_t<IsConst && !WasConst>>
  // iterator/handle constructed from its position by the owning container or macro.
  constexpr c_stailq_iterator(const c_stailq_iterator<T, Hook, WasConst> &other) noexcept : current_(other.node()) {}

  [[nodiscard]] reference operator*() const noexcept {
    RELOCO_ASSERT(current_ != nullptr, "reloco::c_stailq_iterator: Dereference on null element");
    RELOCO_UNSAFE("current_ is not null (asserted above, never disabled) and is a node of a list that outlives the "
                  "iterator (its constructor's contract)") {
      return *current_;
    }
  }

  [[nodiscard]] pointer operator->() const noexcept {
    RELOCO_ASSERT(current_ != nullptr, "reloco::c_stailq_iterator: Dereference on null element");
    return current_;
  }

  c_stailq_iterator &operator++() & noexcept {
    RELOCO_ASSERT(current_ != nullptr, "reloco::c_stailq_iterator: incrementing an end() iterator");
    RELOCO_UNSAFE("current_ is not null (asserted above, never disabled) and is a live node of the list, whose hook "
                  "links the next one") {
      current_ = detail::c_stailq_hook_access<T, Hook>::next(current_);
    }
    return *this;
  }

  c_stailq_iterator operator++(int) noexcept {
    auto tmp = *this;
    ++(*this);
    return tmp;
  }

  [[nodiscard]] friend bool operator==(const c_stailq_iterator &lhs, const c_stailq_iterator &rhs) noexcept {
    return lhs.current_ == rhs.current_;
  }

  [[nodiscard]] friend bool operator!=(const c_stailq_iterator &lhs, const c_stailq_iterator &rhs) noexcept {
    return !(lhs == rhs);
  }

  [[nodiscard]] constexpr T *node() const & noexcept { return current_; }

  [[nodiscard]] constexpr T *node() const && = delete;

private:
  T *current_ = nullptr;
};

/**
 * @brief Intrusive Singly-Linked Tail Queue. Layout-compatible with FreeBSD's `STAILQ_HEAD`.
 *
 * Provides O(1) push_front, pop_front, and push_back.
 * Ideal for FIFO queues.
 */
// Intrusive containers link caller-owned nodes.
template <typename T, auto Hook> class c_stailq {
public:
  using value_type = T;
  using iterator = c_stailq_iterator<T, Hook, false>;
  using const_iterator = c_stailq_iterator<T, Hook, true>;

  constexpr c_stailq() noexcept = default;

  c_stailq(const c_stailq &) = delete;
  c_stailq &operator=(const c_stailq &) = delete;

  c_stailq(c_stailq &&other) noexcept : first_(other.first_) {
    if (first_ == nullptr) {
      last_ptr_ = &first_;
    } else {
      last_ptr_ = other.last_ptr_;
    }
    other.first_ = nullptr;
    other.last_ptr_ = &other.first_;
  }

  c_stailq &operator=(c_stailq &&other) noexcept {
    if (this != &other) {
      first_ = other.first_;
      if (first_ == nullptr) {
        last_ptr_ = &first_;
      } else {
        last_ptr_ = other.last_ptr_;
      }
      other.first_ = nullptr;
      other.last_ptr_ = &other.first_;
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

  /** @brief O(1) access to the last node, or `nullptr` when empty. */
  // Returns a caller-owned node, not storage of the list itself.
  [[nodiscard]] T *back() const & noexcept {
    if (first_ == nullptr) {
      return nullptr;
    }
    using hook_type = member_type_t<Hook>;

    // `last_ptr_` addresses the last node's `next` slot, which is the first member of its hook.
    RELOCO_UNSAFE("the list is not empty (checked above), so last_ptr_ addresses the last node's next slot, the first "
                  "member of its hook") {
      return owner_from_member<Hook>(reinterpret_cast<hook_type *>(last_ptr_));
    }
  }

  // Returns a caller-owned node, not storage of the list itself.
  [[nodiscard]] T *back() const && = delete;

  /** @brief STAILQ_INSERT_HEAD: O(1) insertion at the front. */
  RELOCO_UNSAFE("callers pass a node not linked into any list: the sys/queue.h hook has no unlinked state to check")
  void push_front(T &node RELOCO_LIFETIME_CAPTURE_BY_THIS) & noexcept {
    RELOCO_UNSAFE("this function's contract: callers pass a node not linked into any list: the sys/queue.h hook has no "
                  "unlinked state to check") {
      T *&next = detail::c_stailq_hook_access<T, Hook>::next(&node);
      next = first_;
      if (first_ == nullptr) {
        last_ptr_ = &next;
      }
      first_ = &node;
    }
  }

  /** @brief STAILQ_INSERT_TAIL: O(1) insertion at the back. */
  RELOCO_UNSAFE("callers pass a node not linked into any list: the sys/queue.h hook has no unlinked state to check")
  void push_back(T &node RELOCO_LIFETIME_CAPTURE_BY_THIS) & noexcept {
    RELOCO_UNSAFE("callers pass a node not linked into any list: the sys/queue.h hook has no unlinked state to check") {
      detail::c_stailq_hook_access<T, Hook>::next(&node) = nullptr;
      *last_ptr_ = &node;
      last_ptr_ = &detail::c_stailq_hook_access<T, Hook>::next(&node);
    }
  }

  /** @brief STAILQ_REMOVE_HEAD: O(1) removal from the front. Returns the removed node. */
  // Returns a caller-owned node, not storage of the list itself.
  T *pop_front() & noexcept {
    T *node = first_;
    if (node != nullptr) {
      RELOCO_UNSAFE("node is the non-null head of this list (checked above); every node linked into this list is live "
                    "while linked (the insert functions' contract), and its hooks chain the list") {
        first_ = detail::c_stailq_hook_access<T, Hook>::next(node);
        detail::c_stailq_hook_access<T, Hook>::next(node) = nullptr;
      }
      if (first_ == nullptr) {
        last_ptr_ = &first_;
      }
    }
    return node;
  }

  /** @brief STAILQ_INSERT_AFTER: O(1) insertion after a known node. */
  RELOCO_UNSAFE("callers pass pos linked into this list and a node not linked into any list")
  void insert_after(T &pos, T &node RELOCO_LIFETIME_CAPTURE_BY_THIS) & noexcept {
    RELOCO_UNSAFE(
        "this function's contract: callers pass pos linked into this list and a node not linked into any list") {
      T *&node_next = detail::c_stailq_hook_access<T, Hook>::next(&node);
      T *&pos_next = detail::c_stailq_hook_access<T, Hook>::next(&pos);

      node_next = pos_next;
      pos_next = &node;

      if (node_next == nullptr) {
        // If we inserted after the last node, update last_ptr_
        last_ptr_ = &node_next;
      }
    }
  }

  /** @brief STAILQ_REMOVE_AFTER: O(1) removal of the node following @p pos. Returns it, or `nullptr` if none. */
  // Returns a caller-owned node, not storage of the list itself.
  RELOCO_UNSAFE("callers pass a node linked into this list") T *remove_after(T &pos) & noexcept {
    RELOCO_UNSAFE("this function's contract: callers pass a node linked into this list") {
      T *&pos_next = detail::c_stailq_hook_access<T, Hook>::next(&pos);
      T *node = pos_next;
      if (node != nullptr) {
        pos_next = detail::c_stailq_hook_access<T, Hook>::next(node);
        detail::c_stailq_hook_access<T, Hook>::next(node) = nullptr;
        if (pos_next == nullptr) {
          last_ptr_ = &pos_next;
        }
      }
      return node;
    }
  }

  /** @brief STAILQ_REMOVE: O(n) removal of an arbitrary node. */
  RELOCO_UNSAFE("callers pass a node linked into this list") void remove(T &node) & noexcept {
    RELOCO_UNSAFE("this function's contract: callers pass a node linked into this list") {
      if (first_ == &node) {
        pop_front();
        return;
      }

      T *cur = first_;
      while (cur != nullptr) {
        T *next = detail::c_stailq_hook_access<T, Hook>::next(cur);
        if (next == &node) {
          T *node_next = detail::c_stailq_hook_access<T, Hook>::next(&node);
          detail::c_stailq_hook_access<T, Hook>::next(cur) = node_next;
          detail::c_stailq_hook_access<T, Hook>::next(&node) = nullptr;

          if (node_next == nullptr) {
            // We removed the last element, update last_ptr_ to point to cur's next
            last_ptr_ = &detail::c_stailq_hook_access<T, Hook>::next(cur);
          }
          return;
        }
        cur = next;
      }
    }
  }

  /**
   * @brief O(1) move of the nodes following @p before_first up to and including @p last (all in @p other) to just
   * after @p pos.
   *
   * A singly linked node cannot find its predecessor, so the range is named by the node *before* its first element,
   * like `std::forward_list::splice_after`. @p last must be reachable from `next(before_first)`, and @p pos must be
   * linked in this list outside the range.
   */
  RELOCO_UNSAFE("callers pass pos linked into this list and a chain of other's nodes ending at last")
  void splice_after(T &pos, c_stailq &other, T &before_first, T &last) & noexcept {
    RELOCO_UNSAFE("callers pass pos linked into this list and a chain of other's nodes ending at last") {
      T *first = other.detach_range(&detail::c_stailq_hook_access<T, Hook>::next(&before_first), last);
      attach(&detail::c_stailq_hook_access<T, Hook>::next(&pos), *first, last);
    }
  }

  /** @brief O(1) move of the nodes from the head of @p other up to and including @p last to just after @p pos. */
  RELOCO_UNSAFE("callers pass pos linked into this list and a chain of other's nodes ending at last")
  void splice_after(T &pos, c_stailq &other, T &last) & noexcept {
    RELOCO_UNSAFE("callers pass pos linked into this list and a chain of other's nodes ending at last") {
      T *first = other.detach_front(last);
      attach(&detail::c_stailq_hook_access<T, Hook>::next(&pos), *first, last);
    }
  }

  /** @brief O(1) move of the nodes after @p before_first up to and including @p last (in @p other) to the front. */
  RELOCO_UNSAFE("callers pass a chain of other's nodes ending at last")
  void splice_front(c_stailq &other, T &before_first, T &last) & noexcept {
    RELOCO_UNSAFE("callers pass a chain of other's nodes ending at last") {
      T *first = other.detach_range(&detail::c_stailq_hook_access<T, Hook>::next(&before_first), last);
      attach(&first_, *first, last);
    }
  }

  /** @brief O(1) move of the nodes from the head of @p other up to and including @p last to the front. */
  RELOCO_UNSAFE("callers pass a chain of other's nodes ending at last")
  void splice_front(c_stailq &other, T &last) & noexcept {
    RELOCO_UNSAFE("callers pass a chain of other's nodes ending at last") {
      T *first = other.detach_front(last);
      attach(&first_, *first, last);
    }
  }

  /** @brief O(1) move of the nodes after @p before_first up to and including @p last (in @p other) to the back. */
  RELOCO_UNSAFE("callers pass a chain of other's nodes ending at last")
  void splice_back(c_stailq &other, T &before_first, T &last) & noexcept {
    RELOCO_UNSAFE("callers pass a chain of other's nodes ending at last") {
      T *first = other.detach_range(&detail::c_stailq_hook_access<T, Hook>::next(&before_first), last);
      attach(last_ptr_, *first, last);
    }
  }

  /** @brief O(1) move of the nodes from the head of @p other up to and including @p last to the back. */
  RELOCO_UNSAFE("callers pass a chain of other's nodes ending at last")
  void splice_back(c_stailq &other, T &last) & noexcept {
    RELOCO_UNSAFE("callers pass a chain of other's nodes ending at last") {
      T *first = other.detach_front(last);
      attach(last_ptr_, *first, last);
    }
  }

  /** @brief O(1) move of all nodes of @p other (which must be a different list) to just after @p pos. */
  RELOCO_UNSAFE("callers pass pos linked into this list") void splice_after(T &pos, c_stailq &other) & noexcept {
    RELOCO_ASSERT(&other != this, "reloco::c_stailq: splicing a list into itself");
    RELOCO_UNSAFE("this function's contract: callers pass pos linked into this list") {
      if (!other.empty()) {
        splice_after(pos, other, *other.back());
      }
    }
  }

  /** @brief O(1) move of all nodes of @p other (which must be a different list) to the front of this list. */
  void splice_front(c_stailq &other) & noexcept {
    RELOCO_ASSERT(&other != this, "reloco::c_stailq: splicing a list into itself");
    if (!other.empty()) {
      RELOCO_UNSAFE(
          "other is not empty (checked above) and is not this list (asserted), so its last node ends its whole chain") {
        splice_front(other, *other.back());
      }
    }
  }

  /** @brief O(1) move of all nodes of @p other (which must be a different list) to the back of this list. */
  void splice_back(c_stailq &other) & noexcept {
    RELOCO_ASSERT(&other != this, "reloco::c_stailq: splicing a list into itself");
    if (!other.empty()) {
      RELOCO_UNSAFE(
          "other is not empty (checked above) and is not this list (asserted), so its last node ends its whole chain") {
        splice_back(other, *other.back());
      }
    }
  }

  /** @brief Unlinks all nodes. */
  void clear() & noexcept {
    T *cur = first_;
    while (cur != nullptr) {
      RELOCO_UNSAFE("every node linked into this list is live while linked (the insert functions' contract), and its "
                    "hooks chain the list; each node is unhooked once as the walk passes it") {
        T *next = detail::c_stailq_hook_access<T, Hook>::next(cur);
        detail::c_stailq_hook_access<T, Hook>::next(cur) = nullptr;
        cur = next;
      }
    }
    first_ = nullptr;
    last_ptr_ = &first_;
  }

private:
  // detach_range from the head: first_ is this list's own field, so it is not passed in as a slot.
  // Returns a caller-owned node, not storage of the list itself.
  RELOCO_UNSAFE("callers pass a chain of this list's nodes ending at last") T *detach_front(T &last) & noexcept {
    RELOCO_UNSAFE("this function's contract: callers pass a chain of this list's nodes ending at last") {
      T *first = first_;
      first_ = detail::c_stailq_hook_access<T, Hook>::next(&last);
      if (first_ == nullptr) {
        last_ptr_ = &first_;
      }
      return first;
    }
  }

  // Unlinks the run starting at *slot and ending at @p last; returns its first node. Fixes the tail.
  // Returns a caller-owned node, not storage of the list itself.
  RELOCO_UNSAFE("callers pass a chain of this list's nodes ending at last")
  T *detach_range(T **slot, T &last) & noexcept {
    RELOCO_UNSAFE("callers pass a chain of this list's nodes ending at last") {
      T *first = *slot;
      *slot = detail::c_stailq_hook_access<T, Hook>::next(&last);
      if (*slot == nullptr) {
        last_ptr_ = slot;
      }
      return first;
    }
  }

  // Links [first, last] into *slot, in front of whatever *slot currently points to. Fixes the tail.
  RELOCO_UNSAFE("callers pass a detached chain of nodes and, where given, a position in this list")
  void attach(T **slot, T &first, T &last) noexcept {
    RELOCO_UNSAFE("callers pass a detached chain of nodes and, where given, a position in this list") {
      detail::c_stailq_hook_access<T, Hook>::next(&last) = *slot;
      if (detail::c_stailq_hook_access<T, Hook>::next(&last) == nullptr) {
        last_ptr_ = &detail::c_stailq_hook_access<T, Hook>::next(&last);
      }
      *slot = &first;
    }
  }

  T *first_ = nullptr;
  T **last_ptr_ = &first_;
};

} // namespace reloco