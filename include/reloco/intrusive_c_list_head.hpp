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

// Defines the exact memory layout of Linux's `struct list_head`.
/** @brief Linux-style doubly linked list-head node. */
struct c_list_head_node {
  c_list_head_node *next;
  c_list_head_node *prev;
};

// Extracts the node and computes the owner-from-member offset.
/** @brief Accesses a Linux-style list-head hook in an object. */
template <typename T, auto Hook> struct c_linux_hook_access {
  RELOCO_UNSAFE("callers pass a live node") [[nodiscard]] static c_list_head_node *get(T *node) noexcept {
    RELOCO_UNSAFE("this function's contract: callers pass a live node") {

      return reinterpret_cast<c_list_head_node *>(&(node->*Hook));
    }
  }

  RELOCO_UNSAFE("callers pass a live node") [[nodiscard]] static const c_list_head_node *get(const T *node) noexcept {

    return reinterpret_cast<const c_list_head_node *>(&(node->*Hook));
  }

  // C++ equivalent of recovering the owner from a member pointer
  RELOCO_UNSAFE("callers pass the hook of a live T")
  [[nodiscard]] static T *container(c_list_head_node *node) noexcept {
    RELOCO_UNSAFE("callers pass the hook of a live T") {

      std::byte *addr = reinterpret_cast<std::byte *>(node);

      return reinterpret_cast<T *>(addr - offset());
    }
  }

  RELOCO_UNSAFE("callers pass the hook of a live T")
  [[nodiscard]] static const T *container(const c_list_head_node *node) noexcept {
    RELOCO_UNSAFE("callers pass the hook of a live T") {

      const std::byte *addr = reinterpret_cast<const std::byte *>(node);

      return reinterpret_cast<const T *>(addr - offset());
    }
  }

private:
  [[nodiscard]] static constexpr std::ptrdiff_t offset() noexcept {
    // Standard offset calculation without UB from null-pointer dereferences.
    // 8192 (0x2000) is used to avoid aggressive sanitizer null-checks.
    RELOCO_UNSAFE("only the address is computed: no object at 8192 is read or written, and Hook is a data member of T "
                  "(formally UB, see the findings)") {
      return reinterpret_cast<std::ptrdiff_t>(&(reinterpret_cast<T *>(8192)->*Hook)) - 8192;
    }
  }
};

} // namespace detail

/** @brief Forward iterator over an intrusive circular Linux list. */
template <typename T, auto Hook, bool IsConst> class c_list_head_iterator {
public:
  using iterator_category = std::bidirectional_iterator_tag; // Circular lists can be iterated backwards!
  using value_type = T;
  using difference_type = std::ptrdiff_t;
  using pointer = std::conditional_t<IsConst, const T *, T *>;
  using reference = std::conditional_t<IsConst, const T &, T &>;
  using node_ptr = std::conditional_t<IsConst, const detail::c_list_head_node *, detail::c_list_head_node *>;

  constexpr c_list_head_iterator() noexcept = default;
  RELOCO_UNSAFE("callers pass null or a node of a list that outlives the iterator")
  explicit constexpr c_list_head_iterator(node_ptr node) noexcept : current_(node) {}

  template <bool WasConst, typename = std::enable_if_t<IsConst && !WasConst>>
  constexpr c_list_head_iterator(const c_list_head_iterator<T, Hook, WasConst> &other) noexcept
      : current_(other.node()) {}

  [[nodiscard]] reference operator*() const noexcept {
    RELOCO_ASSERT(current_ != nullptr, "reloco::c_list_head_iterator: dereference of null node");
    RELOCO_UNSAFE("current_ is the hook of a node of the list this iterator borrows (the analyzer derives the borrow "
                  "from begin()), which cannot change while it lives; callers do not dereference end(), the list head "
                  "(not checked, see the findings)") {
      return *detail::c_linux_hook_access<T, Hook>::container(current_);
    }
  }

  [[nodiscard]] pointer operator->() const noexcept {
    RELOCO_ASSERT(current_ != nullptr, "reloco::c_list_head_iterator: dereference of null node");
    RELOCO_UNSAFE("current_ is the hook of a node of the list this iterator borrows (the analyzer derives the borrow "
                  "from begin()), which cannot change while it lives; callers do not dereference end(), the list head "
                  "(not checked, see the findings)") {
      return detail::c_linux_hook_access<T, Hook>::container(current_);
    }
  }

  c_list_head_iterator &operator++() & noexcept {
    RELOCO_UNSAFE("current_ is root_ or the hook of a node of the list this iterator borrows, which cannot change "
                  "while it lives; every link of the cycle is live") {
      current_ = current_->next;
    }
    return *this;
  }

  c_list_head_iterator operator++(int) noexcept {
    auto tmp = *this;
    ++(*this);
    return tmp;
  }

  c_list_head_iterator &operator--() & noexcept {
    RELOCO_UNSAFE("current_ is root_ or the hook of a node of the list this iterator borrows, which cannot change "
                  "while it lives; every link of the cycle is live") {
      current_ = current_->prev;
    }
    return *this;
  }

  c_list_head_iterator operator--(int) noexcept {
    auto tmp = *this;
    --(*this);
    return tmp;
  }

  [[nodiscard]] friend bool operator==(const c_list_head_iterator &lhs, const c_list_head_iterator &rhs) noexcept {
    return lhs.current_ == rhs.current_;
  }

  [[nodiscard]] friend bool operator!=(const c_list_head_iterator &lhs, const c_list_head_iterator &rhs) noexcept {
    return !(lhs == rhs);
  }

  [[nodiscard]] constexpr node_ptr node() const noexcept { return current_; }

private:
  node_ptr current_ = nullptr;
};

/**
 * @brief Intrusive Circular Doubly-Linked List. Layout-compatible with Linux's `list_head`.
 *
 * This implements the classic Linux circular list pattern, meaning the list head
 * is a node itself, and the list is never "null-terminated".
 */
template <typename T, auto Hook> class c_list_head {
public:
  using value_type = T;
  using iterator = c_list_head_iterator<T, Hook, false>;
  using const_iterator = c_list_head_iterator<T, Hook, true>;

  c_list_head() noexcept {
    RELOCO_UNSAFE("the sentinel links to itself: an empty list") {
      root_.next = &root_;
      root_.prev = &root_;
    }
  }

  c_list_head(const c_list_head &) = delete;
  c_list_head &operator=(const c_list_head &) = delete;

  c_list_head(c_list_head &&other) noexcept {
    if (other.empty()) {
      RELOCO_UNSAFE("the sentinel links to itself: an empty list (other is empty)") {
        root_.next = &root_;
        root_.prev = &root_;
      }
    } else {
      RELOCO_UNSAFE(
          "other is not empty: its root links point at its first and last nodes, which this list takes over") {
        root_.next = other.root_.next;
        root_.prev = other.root_.prev;
      }
      RELOCO_UNSAFE("the taken first and last nodes are live (borrowed by other, whose borrows this list takes on); "
                    "they now point back at this root") {
        root_.next->prev = &root_;
        root_.prev->next = &root_;
      }

      // Reset other
      RELOCO_UNSAFE("the sentinel links to itself: an empty list: other gave its nodes away") {
        other.root_.next = &other.root_;
        other.root_.prev = &other.root_;
      }
    }
  }

  c_list_head &operator=(c_list_head &&other) noexcept {
    if (this != &other) {
      if (other.empty()) {
        RELOCO_UNSAFE("the sentinel links to itself: an empty list (other is empty)") {
          root_.next = &root_;
          root_.prev = &root_;
        }
      } else {
        RELOCO_UNSAFE("other is not empty: its root links point at its first and last nodes, which this list takes "
                      "over (this list was emptied first)") {
          root_.next = other.root_.next;
          root_.prev = other.root_.prev;
        }
        RELOCO_UNSAFE("the taken first and last nodes are live (borrowed by other, whose borrows this list takes on); "
                      "they now point back at this root") {
          root_.next->prev = &root_;
          root_.prev->next = &root_;
        }

        RELOCO_UNSAFE("the sentinel links to itself: an empty list: other gave its nodes away") {
          other.root_.next = &other.root_;
          other.root_.prev = &other.root_;
        }
      }
    }
    return *this;
  }

  [[nodiscard]] bool empty() const & noexcept { return root_.next == &root_; }

  [[nodiscard]] iterator begin() & noexcept {
    RELOCO_UNSAFE(
        "every node linked into this list is an element push/insert borrowed (RELOCO_LIFETIME_CAPTURE_BY_THIS), so it "
        "outlives the list, and the links form a cycle through root_; the iterator borrows this list (derived from "
        "this body)") {
      return iterator(root_.next);
    }
  }
  [[nodiscard]] iterator end() & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE(
        "every node linked into this list is an element push/insert borrowed (RELOCO_LIFETIME_CAPTURE_BY_THIS), so it "
        "outlives the list, and the links form a cycle through root_; the iterator borrows this list (derived from "
        "this body)") {
      return iterator(&root_);
    }
  }
  [[nodiscard]] const_iterator begin() const & noexcept {
    RELOCO_UNSAFE(
        "every node linked into this list is an element push/insert borrowed (RELOCO_LIFETIME_CAPTURE_BY_THIS), so it "
        "outlives the list, and the links form a cycle through root_; the iterator borrows this list (derived from "
        "this body)") {
      return const_iterator(root_.next);
    }
  }
  [[nodiscard]] const_iterator end() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE(
        "every node linked into this list is an element push/insert borrowed (RELOCO_LIFETIME_CAPTURE_BY_THIS), so it "
        "outlives the list, and the links form a cycle through root_; the iterator borrows this list (derived from "
        "this body)") {
      return const_iterator(&root_);
    }
  }
  [[nodiscard]] const_iterator cbegin() const & noexcept { return begin(); }
  [[nodiscard]] const_iterator cend() const & noexcept { return end(); }

  [[nodiscard]] T *front() const & noexcept {
    RELOCO_UNSAFE("every node linked into this list is an element push/insert borrowed "
                  "(RELOCO_LIFETIME_CAPTURE_BY_THIS), so it outlives the list, and the links form a cycle through "
                  "root_; root_.next is the first element's hook when the list is not empty") {
      return empty() ? nullptr : detail::c_linux_hook_access<T, Hook>::container(root_.next);
    }
  }

  [[nodiscard]] T *front() const && = delete;

  [[nodiscard]] T *back() const & noexcept {
    RELOCO_UNSAFE("every node linked into this list is an element push/insert borrowed "
                  "(RELOCO_LIFETIME_CAPTURE_BY_THIS), so it outlives the list, and the links form a cycle through "
                  "root_; root_.prev is the last element's hook when the list is not empty") {
      return empty() ? nullptr : detail::c_linux_hook_access<T, Hook>::container(root_.prev);
    }
  }

  [[nodiscard]] T *back() const && = delete;

  /** @brief list_add: O(1) insertion at the front. */
  RELOCO_UNSAFE("callers pass a node not linked into any list: the sys/queue.h hook has no unlinked state to check")
  void push_front(T &node RELOCO_LIFETIME_CAPTURE_BY_THIS) & noexcept {
    RELOCO_UNSAFE("callers pass a node not linked into any list: the sys/queue.h hook has no unlinked state to check") {
      insert_between(detail::c_linux_hook_access<T, Hook>::get(&node), &root_, root_.next);
    }
  }

  /** @brief list_add_tail: O(1) insertion at the back. */
  RELOCO_UNSAFE("callers pass a node not linked into any list: the sys/queue.h hook has no unlinked state to check")
  void push_back(T &node RELOCO_LIFETIME_CAPTURE_BY_THIS) & noexcept {
    RELOCO_UNSAFE("callers pass a node not linked into any list: the sys/queue.h hook has no unlinked state to check") {
      insert_between(detail::c_linux_hook_access<T, Hook>::get(&node), root_.prev, &root_);
    }
  }

  /** @brief list_add (after a known node): O(1) insertion after @p pos. */
  RELOCO_UNSAFE("callers pass pos linked into this list and a node not linked into any list")
  void insert_after(T &pos, T &node RELOCO_LIFETIME_CAPTURE_BY_THIS) & noexcept {
    RELOCO_UNSAFE("callers pass pos linked into this list and a node not linked into any list") {
      detail::c_list_head_node *p = detail::c_linux_hook_access<T, Hook>::get(&pos);
      insert_between(detail::c_linux_hook_access<T, Hook>::get(&node), p, p->next);
    }
  }

  /** @brief list_add_tail (before a known node): O(1) insertion before @p pos. */
  RELOCO_UNSAFE("callers pass pos linked into this list and a node not linked into any list")
  void insert_before(T &pos, T &node RELOCO_LIFETIME_CAPTURE_BY_THIS) & noexcept {
    RELOCO_UNSAFE("callers pass pos linked into this list and a node not linked into any list") {
      detail::c_list_head_node *p = detail::c_linux_hook_access<T, Hook>::get(&pos);
      insert_between(detail::c_linux_hook_access<T, Hook>::get(&node), p->prev, p);
    }
  }

  /** @brief O(1) removal from the front. Returns the removed node. */
  T *pop_front() & noexcept {
    if (empty())
      return nullptr;
    T *node = front();
    RELOCO_UNSAFE("the list is not empty (checked above), so node is its first element, linked into this list") {
      remove(*node);
    }
    return node;
  }

  /** @brief O(1) removal from the back. Returns the removed node. */
  T *pop_back() & noexcept {
    if (empty())
      return nullptr;
    T *node = back();
    RELOCO_UNSAFE("the list is not empty (checked above), so node is its last element, linked into this list") {
      remove(*node);
    }
    return node;
  }

  /** @brief list_del: O(1) arbitrary removal. */
  RELOCO_UNSAFE("callers pass a node linked into this list") void remove(T &node) & noexcept {
    RELOCO_UNSAFE("callers pass a node linked into this list") {
      detail::c_list_head_node *n = detail::c_linux_hook_access<T, Hook>::get(&node);
      n->prev->next = n->next;
      n->next->prev = n->prev;

      // Poison the pointers (similar to LIST_POISON1/2 in Linux) to catch use-after-free
      n->next = nullptr;
      n->prev = nullptr;
    }
  }

  /**
   * @brief O(1) move of the inclusive node range [@p first, @p last] of @p other to just after @p pos.
   *
   * Walking `next` from @p first must reach @p last inside @p other, and @p pos must be linked in this list outside
   * the range. The circular layout means neither list needs any end fix-up.
   */
  // `other` is unnamed on purpose: the circular layout lets every node reach its neighbours, so the source list is
  // never consulted; it may even be this list (moving a range within one list is valid as long as the target lies
  // outside the range).
  RELOCO_UNSAFE("callers pass pos linked into this list and a chain of other's nodes ending at last")
  void splice_after(T &pos, c_list_head & /*other*/, T &first, T &last) & noexcept {
    RELOCO_UNSAFE("callers pass pos linked into this list and a chain of other's nodes ending at last") {
      detail::c_list_head_node *p = detail::c_linux_hook_access<T, Hook>::get(&pos);
      cut_range(detail::c_linux_hook_access<T, Hook>::get(&first), detail::c_linux_hook_access<T, Hook>::get(&last));
      link_range(detail::c_linux_hook_access<T, Hook>::get(&first), detail::c_linux_hook_access<T, Hook>::get(&last), p,
                 p->next);
    }
  }

  /** @brief O(1) move of the inclusive node range [@p first, @p last] of @p other to just before @p pos. */
  // `other` is unnamed on purpose: the circular layout lets every node reach its neighbours, so the source list is
  // never consulted; it may even be this list (moving a range within one list is valid as long as the target lies
  // outside the range).
  RELOCO_UNSAFE("callers pass pos linked into this list and a chain of other's nodes ending at last")
  void splice_before(T &pos, c_list_head & /*other*/, T &first, T &last) & noexcept {
    RELOCO_UNSAFE("callers pass pos linked into this list and a chain of other's nodes ending at last") {
      detail::c_list_head_node *p = detail::c_linux_hook_access<T, Hook>::get(&pos);
      cut_range(detail::c_linux_hook_access<T, Hook>::get(&first), detail::c_linux_hook_access<T, Hook>::get(&last));
      link_range(detail::c_linux_hook_access<T, Hook>::get(&first), detail::c_linux_hook_access<T, Hook>::get(&last),
                 p->prev, p);
    }
  }

  /** @brief O(1) move of the inclusive node range [@p first, @p last] of @p other to the front of this list. */
  // `other` is unnamed on purpose: the circular layout lets every node reach its neighbours, so the source list is
  // never consulted; it may even be this list (moving a range within one list is valid as long as the target lies
  // outside the range).
  RELOCO_UNSAFE("callers pass a chain of other's nodes ending at last")
  void splice_front(c_list_head & /*other*/, T &first, T &last) & noexcept {
    RELOCO_UNSAFE("callers pass a chain of other's nodes ending at last") {
      cut_range(detail::c_linux_hook_access<T, Hook>::get(&first), detail::c_linux_hook_access<T, Hook>::get(&last));
      link_range(detail::c_linux_hook_access<T, Hook>::get(&first), detail::c_linux_hook_access<T, Hook>::get(&last),
                 &root_, root_.next);
    }
  }

  /** @brief O(1) move of the inclusive node range [@p first, @p last] of @p other to the back of this list. */
  // `other` is unnamed on purpose: the circular layout lets every node reach its neighbours, so the source list is
  // never consulted; it may even be this list (moving a range within one list is valid as long as the target lies
  // outside the range).
  RELOCO_UNSAFE("callers pass a chain of other's nodes ending at last")
  void splice_back(c_list_head & /*other*/, T &first, T &last) & noexcept {
    RELOCO_UNSAFE("callers pass a chain of other's nodes ending at last") {
      cut_range(detail::c_linux_hook_access<T, Hook>::get(&first), detail::c_linux_hook_access<T, Hook>::get(&last));
      link_range(detail::c_linux_hook_access<T, Hook>::get(&first), detail::c_linux_hook_access<T, Hook>::get(&last),
                 root_.prev, &root_);
    }
  }

  /** @brief O(1) move of all nodes of @p other (which must be a different list) to just after @p pos. */
  RELOCO_UNSAFE("callers pass pos linked into this list") void splice_after(T &pos, c_list_head &other) & noexcept {
    RELOCO_ASSERT(&other != this, "reloco::c_list_head: splicing a list into itself");
    RELOCO_UNSAFE("this function's contract: callers pass pos linked into this list") {
      if (!other.empty()) {
        splice_after(pos, other, *other.front(), *other.back());
      }
    }
  }

  /** @brief O(1) move of all nodes of @p other (which must be a different list) to just before @p pos. */
  RELOCO_UNSAFE("callers pass pos linked into this list") void splice_before(T &pos, c_list_head &other) & noexcept {
    RELOCO_ASSERT(&other != this, "reloco::c_list_head: splicing a list into itself");
    RELOCO_UNSAFE("this function's contract: callers pass pos linked into this list") {
      if (!other.empty()) {
        splice_before(pos, other, *other.front(), *other.back());
      }
    }
  }

  /** @brief O(1) move of all nodes of @p other (which must be a different list) to the front of this list. */
  void splice_front(c_list_head &other) & noexcept {
    RELOCO_ASSERT(&other != this, "reloco::c_list_head: splicing a list into itself");
    if (!other.empty()) {
      RELOCO_UNSAFE(
          "other is a different list (asserted above) and not empty, so its front and back are its nodes, in order") {
        splice_front(other, *other.front(), *other.back());
      }
    }
  }

  /** @brief O(1) move of all nodes of @p other (which must be a different list) to the back of this list. */
  void splice_back(c_list_head &other) & noexcept {
    RELOCO_ASSERT(&other != this, "reloco::c_list_head: splicing a list into itself");
    if (!other.empty()) {
      RELOCO_UNSAFE(
          "other is a different list (asserted above) and not empty, so its front and back are its nodes, in order") {
        splice_back(other, *other.front(), *other.back());
      }
    }
  }

  /** @brief Unlinks all nodes. */
  void clear() & noexcept {
    detail::c_list_head_node *cur = root_.next;
    while (cur != &root_) {
      RELOCO_UNSAFE("every node linked into this list is an element push/insert borrowed "
                    "(RELOCO_LIFETIME_CAPTURE_BY_THIS), so it outlives the list, and the links form a cycle through "
                    "root_; cur walks the cycle up to root_, reading each next link before clearing the node") {
        detail::c_list_head_node *next = cur->next;
        cur->next = nullptr;
        cur->prev = nullptr;
        cur = next;
      }
    }
    RELOCO_UNSAFE("the sentinel links to itself: an empty list: every node was unlinked above") {
      root_.next = &root_;
      root_.prev = &root_;
    }
  }

private:
  // Cuts [first, last] out of its list; the range keeps its internal links.
  RELOCO_UNSAFE("callers pass a chain of this list's nodes ending at last")
  static void cut_range(detail::c_list_head_node *first, detail::c_list_head_node *last) noexcept {
    RELOCO_UNSAFE("callers pass a chain of this list's nodes ending at last") {
      first->prev->next = last->next;
      last->next->prev = first->prev;
    }
  }

  // Links the cut range between the adjacent nodes @p prev and @p next (read after cutting).
  RELOCO_UNSAFE("callers pass a detached chain of nodes and, where given, a position in this list")
  static void link_range(detail::c_list_head_node *first, detail::c_list_head_node *last,
                         detail::c_list_head_node *prev, detail::c_list_head_node *next) noexcept {
    RELOCO_UNSAFE("callers pass a detached chain of nodes and, where given, a position in this list") {
      first->prev = prev;
      prev->next = first;
      last->next = next;
      next->prev = last;
    }
  }

  RELOCO_UNSAFE("callers pass a detached chain of nodes and, where given, a position in this list")
  void insert_between(detail::c_list_head_node *new_node, detail::c_list_head_node *prev,
                      detail::c_list_head_node *next) & noexcept {
    RELOCO_UNSAFE("callers pass a detached chain of nodes and, where given, a position in this list") {
      next->prev = new_node;
      new_node->next = next;
      new_node->prev = prev;
      prev->next = new_node;
    }
  }

  // In Linux, the list head is just a raw node.
  detail::c_list_head_node root_{}; // linked to itself by every constructor
};

} // namespace reloco
