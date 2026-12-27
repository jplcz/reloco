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

// Defines the exact memory layout of FreeBSD's TAILQ_ENTRY(type).
/** @brief Describes the link layout used by a BSD-style tail queue. */
// Intrusive containers link caller-owned nodes.
template <typename T> struct c_tailq_hook_layout {
  T *next;
  T **prev; // address of previous next element
};

// Extracts the `next` and `prev` pointers via reinterpret_cast from ANY struct field.
/** @brief Accesses an intrusive BSD-style tail-queue hook in an object. */
template <typename T, auto Hook> struct c_tailq_hook_access {
  RELOCO_UNSAFE("callers pass a live node") [[nodiscard]] static T *&next(T *node) noexcept { RELOCO_UNSAFE("callers pass a live node") {

    // C list/queue hook layout is ABI-compatible with the sys/queue.h macros by design.
    return reinterpret_cast<c_tailq_hook_layout<T> *>(&(node->*Hook))->next;
  }
}

  RELOCO_UNSAFE("callers pass a live node") [[nodiscard]] static T *const &next(const T *node) noexcept {

    // C list/queue hook layout is ABI-compatible with the sys/queue.h macros by design.
    return reinterpret_cast<const c_tailq_hook_layout<T> *>(&(node->*Hook))->next;
  }

  RELOCO_UNSAFE("callers pass a live node") [[nodiscard]] static T **&prev(T *node) noexcept { RELOCO_UNSAFE("callers pass a live node") {

    // C list/queue hook layout is ABI-compatible with the sys/queue.h macros by design.
    return reinterpret_cast<c_tailq_hook_layout<T> *>(&(node->*Hook))->prev;
  }
}

  RELOCO_UNSAFE("callers pass a live node") [[nodiscard]] static T **const &prev(const T *node) noexcept {
    RELOCO_UNSAFE("this function's contract: callers pass a live node") {

      // C list/queue hook layout is ABI-compatible with the sys/queue.h macros by design.
      return reinterpret_cast<const c_tailq_hook_layout<T> *>(&(node->*Hook))->prev;
    }
  }
};

} // namespace detail

/** @brief Forward iterator over an intrusive doubly-linked tail queue. */
template <typename T, auto Hook, bool IsConst> class RELOCO_POINTER c_tailq_iterator {
public:
  using iterator_category = std::forward_iterator_tag;
  using value_type = T;
  using difference_type = std::ptrdiff_t;
  using pointer = std::conditional_t<IsConst, const T *, T *>;
  using reference = std::conditional_t<IsConst, const T &, T &>;

  constexpr c_tailq_iterator() noexcept = default;
  RELOCO_UNSAFE("callers pass null or a node of a list that outlives the iterator")
  explicit constexpr c_tailq_iterator(T *node) noexcept : current_(node) {}

  template <bool WasConst, typename = std::enable_if_t<IsConst && !WasConst>>
  // iterator/handle constructed from its position by the owning container or macro.
  constexpr c_tailq_iterator(const c_tailq_iterator<T, Hook, WasConst> &other) noexcept : current_(other.node()) {}

  [[nodiscard]] reference operator*() const noexcept {
    RELOCO_ASSERT(current_ != nullptr, "reloco::c_tailq_iterator: Dereference on null element");
    RELOCO_UNSAFE("current_ is not null (asserted above, never disabled) and is a node of a list that outlives the "
                  "iterator (its constructor's contract)") {
      return *current_;
    }
  }

  [[nodiscard]] pointer operator->() const noexcept {
    RELOCO_ASSERT(current_ != nullptr, "reloco::c_tailq_iterator: Dereference on null element");
    return current_;
  }

  c_tailq_iterator &operator++() & noexcept {
    RELOCO_ASSERT(current_ != nullptr, "reloco::c_tailq_iterator: incrementing an end() iterator");
    RELOCO_UNSAFE("current_ is not null (asserted above, never disabled) and is a live node of the list, whose hook "
                  "links the next one") {
      current_ = detail::c_tailq_hook_access<T, Hook>::next(current_);
    }
    return *this;
  }

  c_tailq_iterator operator++(int) noexcept {
    auto tmp = *this;
    ++(*this);
    return tmp;
  }

  [[nodiscard]] friend bool operator==(const c_tailq_iterator &lhs, const c_tailq_iterator &rhs) noexcept {
    return lhs.current_ == rhs.current_;
  }

  [[nodiscard]] friend bool operator!=(const c_tailq_iterator &lhs, const c_tailq_iterator &rhs) noexcept {
    return !(lhs == rhs);
  }

  [[nodiscard]] constexpr T *node() const & noexcept { return current_; }

  [[nodiscard]] constexpr T *node() const && = delete;

private:
  T *current_ = nullptr;
};

/**
 * @brief Intrusive Doubly-Linked Tail Queue. Layout-compatible with FreeBSD's `TAILQ_HEAD`.
 *
 * Provides O(1) push_front, push_back, and O(1) arbitrary removal.
 */
// Intrusive containers link caller-owned nodes.
template <typename T, auto Hook> class c_tailq {
public:
  using value_type = T;
  using iterator = c_tailq_iterator<T, Hook, false>;
  using const_iterator = c_tailq_iterator<T, Hook, true>;

  constexpr c_tailq() noexcept = default;

  c_tailq(const c_tailq &) = delete;
  c_tailq &operator=(const c_tailq &) = delete;

  c_tailq(c_tailq &&other) noexcept : first_(other.first_) {
    if (first_ != nullptr) {
      RELOCO_UNSAFE("first_ is not null (checked above) and is the live head node taken from other; its back link must "
                    "follow the head slot to this object") {
        detail::c_tailq_hook_access<T, Hook>::prev(first_) = &first_;
      }
      last_ptr_ = other.last_ptr_;
    } else {
      last_ptr_ = &first_;
    }
    other.first_ = nullptr;
    other.last_ptr_ = &other.first_;
  }

  c_tailq &operator=(c_tailq &&other) noexcept {
    if (this != &other) {
      first_ = other.first_;
      if (first_ != nullptr) {
        RELOCO_UNSAFE("first_ is not null (checked above) and is the live head node taken from other; its back link "
                      "must follow the head slot to this object") {
          detail::c_tailq_hook_access<T, Hook>::prev(first_) = &first_;
        }
        last_ptr_ = other.last_ptr_;
      } else {
        last_ptr_ = &first_;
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

  /** @brief TAILQ_PREV: O(1) access to the node before @p node, or `nullptr` when @p node is the first. */
  RELOCO_UNSAFE("callers pass a node linked into this list")
  // Returns a caller-owned node, not storage of the list itself.
  [[nodiscard]] T *prev(const T &node) const & noexcept {
    RELOCO_UNSAFE("this function's contract: callers pass a node linked into this list") {
      T **slot = detail::c_tailq_hook_access<T, Hook>::prev(&node);
      if (slot == &first_) {
        return nullptr;
      }
      using hook_type = member_type_t<Hook>;
      // `slot` addresses the previous node's `next` slot, which is the first member of its hook.
      return owner_from_member<Hook>(reinterpret_cast<hook_type *>(slot));
    }
  }

  /** @brief TAILQ_INSERT_HEAD: O(1) insertion at the front. */
  RELOCO_UNSAFE("callers pass a node not linked into any list: the sys/queue.h hook has no unlinked state to check")
  void push_front(T &node RELOCO_LIFETIME_CAPTURE_BY_THIS) & noexcept {
    RELOCO_UNSAFE("this function's contract: callers pass a node not linked into any list: the sys/queue.h hook has no "
                  "unlinked state to check") {
      T *n = first_;
      detail::c_tailq_hook_access<T, Hook>::next(&node) = n;
      if (n != nullptr) {
        detail::c_tailq_hook_access<T, Hook>::prev(n) = &detail::c_tailq_hook_access<T, Hook>::next(&node);
      } else {
        last_ptr_ = &detail::c_tailq_hook_access<T, Hook>::next(&node);
      }
      first_ = &node;
      detail::c_tailq_hook_access<T, Hook>::prev(&node) = &first_;
    }
  }

  /** @brief TAILQ_INSERT_TAIL: O(1) insertion at the back. */
  RELOCO_UNSAFE("callers pass a node not linked into any list: the sys/queue.h hook has no unlinked state to check")
  void push_back(T &node RELOCO_LIFETIME_CAPTURE_BY_THIS) & noexcept {
    RELOCO_UNSAFE("callers pass a node not linked into any list: the sys/queue.h hook has no unlinked state to check") {
      detail::c_tailq_hook_access<T, Hook>::next(&node) = nullptr;
      detail::c_tailq_hook_access<T, Hook>::prev(&node) = last_ptr_;
      *last_ptr_ = &node;
      last_ptr_ = &detail::c_tailq_hook_access<T, Hook>::next(&node);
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

  /** @brief TAILQ_INSERT_AFTER: O(1) insertion after a known node. */
  RELOCO_UNSAFE("callers pass pos linked into this list and a node not linked into any list")
  void insert_after(T &pos, T &node RELOCO_LIFETIME_CAPTURE_BY_THIS) & noexcept {
    RELOCO_UNSAFE(
        "this function's contract: callers pass pos linked into this list and a node not linked into any list") {
      T *next_node = detail::c_tailq_hook_access<T, Hook>::next(&pos);
      detail::c_tailq_hook_access<T, Hook>::next(&node) = next_node;
      if (next_node != nullptr) {
        detail::c_tailq_hook_access<T, Hook>::prev(next_node) = &detail::c_tailq_hook_access<T, Hook>::next(&node);
      } else {
        last_ptr_ = &detail::c_tailq_hook_access<T, Hook>::next(&node);
      }
      detail::c_tailq_hook_access<T, Hook>::next(&pos) = &node;
      detail::c_tailq_hook_access<T, Hook>::prev(&node) = &detail::c_tailq_hook_access<T, Hook>::next(&pos);
    }
  }

  /** @brief TAILQ_INSERT_BEFORE: O(1) insertion before a known node. */
  RELOCO_UNSAFE("callers pass pos linked into this list and a node not linked into any list")
  void insert_before(T &pos, T &node RELOCO_LIFETIME_CAPTURE_BY_THIS) & noexcept { RELOCO_UNSAFE("callers pass pos linked into this list and a node not linked into any list") {
    detail::c_tailq_hook_access<T, Hook>::prev(&node) = detail::c_tailq_hook_access<T, Hook>::prev(&pos);
    detail::c_tailq_hook_access<T, Hook>::next(&node) = &pos;
    *detail::c_tailq_hook_access<T, Hook>::prev(&pos) = &node;
    detail::c_tailq_hook_access<T, Hook>::prev(&pos) = &detail::c_tailq_hook_access<T, Hook>::next(&node);
  }
}

  /** @brief TAILQ_REMOVE: O(1) removal of an arbitrary node. */
  RELOCO_UNSAFE("callers pass a node linked into this list") void remove(T &node) & noexcept {
    RELOCO_UNSAFE("callers pass a node linked into this list") {
      T *next_node = detail::c_tailq_hook_access<T, Hook>::next(&node);
      T **prev_ptr = detail::c_tailq_hook_access<T, Hook>::prev(&node);

      *prev_ptr = next_node;
      if (next_node != nullptr) {
        detail::c_tailq_hook_access<T, Hook>::prev(next_node) = prev_ptr;
      } else {
        last_ptr_ = prev_ptr;
      }

      detail::c_tailq_hook_access<T, Hook>::next(&node) = nullptr;
      detail::c_tailq_hook_access<T, Hook>::prev(&node) = nullptr;
    }
  }

  /**
   * @brief O(1) move of the inclusive node range [@p first, @p last] of @p other to just after @p pos.
   *
   * Walking `next` from @p first must reach @p last inside @p other, and @p pos must be linked in this list outside
   * the range. Tail pointers of both lists are fixed up.
   */
  RELOCO_UNSAFE("callers pass pos linked into this list and a chain of other's nodes ending at last")
  void splice_after(T &pos, c_tailq &other, T &first, T &last) & noexcept {
    RELOCO_UNSAFE("callers pass pos linked into this list and a chain of other's nodes ending at last") {
      other.detach_range(first, last);
      attach_after(pos, first, last);
    }
  }

  /** @brief O(1) move of the inclusive node range [@p first, @p last] of @p other to just before @p pos. */
  RELOCO_UNSAFE("callers pass pos linked into this list and a chain of other's nodes ending at last")
  void splice_before(T &pos, c_tailq &other, T &first, T &last) & noexcept {
    RELOCO_UNSAFE("callers pass pos linked into this list and a chain of other's nodes ending at last") {
      other.detach_range(first, last);
      attach_before(pos, first, last);
    }
  }

  /** @brief O(1) move of the inclusive node range [@p first, @p last] of @p other to the front of this list. */
  RELOCO_UNSAFE("callers pass a chain of other's nodes ending at last")
  void splice_front(c_tailq &other, T &first RELOCO_LIFETIME_CAPTURE_BY_THIS, T &last) & noexcept {
    RELOCO_UNSAFE("callers pass a chain of other's nodes ending at last") {
      other.detach_range(first, last);
      attach_front(first, last);
    }
  }

  /** @brief O(1) move of the inclusive node range [@p first, @p last] of @p other to the back of this list. */
  RELOCO_UNSAFE("callers pass a chain of other's nodes ending at last")
  void splice_back(c_tailq &other, T &first, T &last) & noexcept {
    RELOCO_UNSAFE("callers pass a chain of other's nodes ending at last") {
      other.detach_range(first, last);
      attach_back(first, last);
    }
  }

  /** @brief O(1) move of all nodes of @p other (which must be a different list) to just after @p pos. */
  RELOCO_UNSAFE("callers pass pos linked into this list") void splice_after(T &pos, c_tailq &other) & noexcept {
    RELOCO_UNSAFE("callers pass pos linked into this list") {
      RELOCO_ASSERT(&other != this, "reloco::c_tailq: splicing a list into itself");
      if (!other.empty()) {
        splice_after(pos, other, *other.first_, *other.back());
      }
    }
  }

  /** @brief O(1) move of all nodes of @p other (which must be a different list) to just before @p pos. */
  RELOCO_UNSAFE("callers pass pos linked into this list") void splice_before(T &pos, c_tailq &other) & noexcept {
    RELOCO_UNSAFE("callers pass pos linked into this list") {
      RELOCO_ASSERT(&other != this, "reloco::c_tailq: splicing a list into itself");
      if (!other.empty()) {
        splice_before(pos, other, *other.first_, *other.back());
      }
    }
  }

  /** @brief O(1) move of all nodes of @p other (which must be a different list) to the front of this list. */
  void splice_front(c_tailq &other) & noexcept {
    RELOCO_ASSERT(&other != this, "reloco::c_tailq: splicing a list into itself");
    if (!other.empty()) {
      RELOCO_UNSAFE(
          "other is not empty (checked above) and is not this list (asserted), so first_..back() is its whole chain") {
        splice_front(other, *other.first_, *other.back());
      }
    }
  }

  /** @brief O(1) move of all nodes of @p other (which must be a different list) to the back of this list. */
  void splice_back(c_tailq &other) & noexcept {
    RELOCO_ASSERT(&other != this, "reloco::c_tailq: splicing a list into itself");
    if (!other.empty()) {
      RELOCO_UNSAFE(
          "other is not empty (checked above) and is not this list (asserted), so first_..back() is its whole chain") {
        splice_back(other, *other.first_, *other.back());
      }
    }
  }

  /** @brief Unlinks all nodes. */
  void clear() & noexcept {
    T *cur = first_;
    while (cur != nullptr) {
      RELOCO_UNSAFE("every node linked into this list is live while linked (the insert functions' contract), and its "
                    "hooks chain the list; each node is unhooked once as the walk passes it") {
        T *next = detail::c_tailq_hook_access<T, Hook>::next(cur);
        detail::c_tailq_hook_access<T, Hook>::next(cur) = nullptr;
        detail::c_tailq_hook_access<T, Hook>::prev(cur) = nullptr;
        cur = next;
      }
    }
    first_ = nullptr;
    last_ptr_ = &first_;
  }

private:
  // Unlinks [first, last] from this list, fixing the tail, and leaves the range's own hooks dangling.
  RELOCO_UNSAFE("callers pass a chain of this list's nodes ending at last")
  void detach_range(T &first, T &last) noexcept {
    RELOCO_UNSAFE("callers pass a chain of this list's nodes ending at last") {
      T **prev_slot = detail::c_tailq_hook_access<T, Hook>::prev(&first);
      T *after = detail::c_tailq_hook_access<T, Hook>::next(&last);
      *prev_slot = after;
      if (after != nullptr) {
        detail::c_tailq_hook_access<T, Hook>::prev(after) = prev_slot;
      } else {
        last_ptr_ = prev_slot;
      }
    }
  }

  RELOCO_UNSAFE("callers pass a detached chain of nodes and, where given, a position in this list")
  void attach_after(T &pos, T &first, T &last) noexcept {
    RELOCO_UNSAFE(
        "this function's contract: callers pass a detached chain of nodes and, where given, a position in this list") {
      T *after = detail::c_tailq_hook_access<T, Hook>::next(&pos);
      detail::c_tailq_hook_access<T, Hook>::next(&last) = after;
      if (after != nullptr) {
        detail::c_tailq_hook_access<T, Hook>::prev(after) = &detail::c_tailq_hook_access<T, Hook>::next(&last);
      } else {
        last_ptr_ = &detail::c_tailq_hook_access<T, Hook>::next(&last);
      }
      detail::c_tailq_hook_access<T, Hook>::next(&pos) = &first;
      detail::c_tailq_hook_access<T, Hook>::prev(&first) = &detail::c_tailq_hook_access<T, Hook>::next(&pos);
    }
  }

  RELOCO_UNSAFE("callers pass a detached chain of nodes and, where given, a position in this list")
  void attach_before(T &pos, T &first, T &last) noexcept {
    RELOCO_UNSAFE("callers pass a detached chain of nodes and, where given, a position in this list") {
      T **prev_slot = detail::c_tailq_hook_access<T, Hook>::prev(&pos);
      *prev_slot = &first;
      detail::c_tailq_hook_access<T, Hook>::prev(&first) = prev_slot;
      detail::c_tailq_hook_access<T, Hook>::next(&last) = &pos;
      detail::c_tailq_hook_access<T, Hook>::prev(&pos) = &detail::c_tailq_hook_access<T, Hook>::next(&last);
    }
  }

  RELOCO_UNSAFE("callers pass a detached chain of nodes and, where given, a position in this list")
  void attach_front(T &first RELOCO_LIFETIME_CAPTURE_BY_THIS, T &last) noexcept {
    RELOCO_UNSAFE(
        "this function's contract: callers pass a detached chain of nodes and, where given, a position in this list") {
      T *after = first_;
      detail::c_tailq_hook_access<T, Hook>::next(&last) = after;
      if (after != nullptr) {
        detail::c_tailq_hook_access<T, Hook>::prev(after) = &detail::c_tailq_hook_access<T, Hook>::next(&last);
      } else {
        last_ptr_ = &detail::c_tailq_hook_access<T, Hook>::next(&last);
      }
      first_ = &first;
      detail::c_tailq_hook_access<T, Hook>::prev(&first) = &first_;
    }
  }

  RELOCO_UNSAFE("callers pass a detached chain of nodes and, where given, a position in this list")
  void attach_back(T &first, T &last) noexcept {
    RELOCO_UNSAFE("callers pass a detached chain of nodes and, where given, a position in this list") {
      detail::c_tailq_hook_access<T, Hook>::next(&last) = nullptr;
      detail::c_tailq_hook_access<T, Hook>::prev(&first) = last_ptr_;
      *last_ptr_ = &first;
      last_ptr_ = &detail::c_tailq_hook_access<T, Hook>::next(&last);
    }
  }

  T *first_ = nullptr;
  T **last_ptr_ = &first_;
};

} // namespace reloco