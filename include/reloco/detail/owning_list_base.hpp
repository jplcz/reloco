// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file detail/owning_list_base.hpp
 * @brief Shared engine of the owning linked containers `tailq`, `stailq`, `slist`, `list` and `circular_list`.
 *
 * Every owning container allocates one `list_node<T, Link>` per element through an `allocator_ref` and delegates
 * all linking to the matching intrusive `c_*` container. A *policy* class selects the intrusive container, its hook
 * layout and which operations are available in O(1); see `docs/linked-containers.md` for the full picture.
 */

#include "../allocator.hpp"
#include "../construction_helpers.hpp"
#include "../default_allocator.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../lifetime.hpp"
#include "../rvalue_safety.hpp"
#include "assert.hpp"
#include <cstddef>
#include <functional>
#include <iterator>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>

namespace reloco::detail {

/**
 * @brief One heap node: the intrusive hook plus uninitialized storage for the element.
 *
 * The element is constructed in `storage` by the owning container (fallibly, through `construction_helpers`), so a
 * failed construction never leaves a half-built `T` behind.
 */
template <typename T, template <typename> class Link> struct list_node {
  // Element first, so a node's address equals its element's address.
  // Raw storage on purpose: the element is constructed later through the fallible construction protocol.
  RELOCO_UNSAFE("raw storage for the node's element, alive while the node is linked")
  alignas(T) std::byte storage[sizeof(T)];
  Link<list_node> link;

  list_node() noexcept : link() {}

  [[nodiscard]] T *value_ptr() & noexcept RELOCO_LIFETIMEBOUND {
    // The storage is suitably aligned and sized for T by construction.
    RELOCO_UNSAFE("storage is aligned and sized for T; the pointer is used only while the element lives (between "
                  "make_node and destroy_node)") {
      return reinterpret_cast<T *>(storage);
    }
  }

  [[nodiscard]] T &value() & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("the node is linked, so make_node constructed its element in storage") {
      return *std::launder(value_ptr());
    }
  }

  [[nodiscard]] T &value() const && = delete;
  [[nodiscard]] T *value_ptr() const && = delete;

  [[nodiscard]] const T &value() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("the node is linked, so make_node constructed its element in storage") {
      return *std::launder(reinterpret_cast<const T *>(storage));
    }
  }
};

/** @brief Iterator over element values, wrapping an intrusive iterator that yields `list_node`s. */
template <typename T, typename Inner, bool IsConst> class RELOCO_POINTER list_iterator {
public:
  using iterator_category = typename Inner::iterator_category;
  using value_type = T;
  using difference_type = std::ptrdiff_t;
  using pointer = std::conditional_t<IsConst, const T *, T *>;
  using reference = std::conditional_t<IsConst, const T &, T &>;

  constexpr list_iterator() noexcept = default;
  explicit constexpr list_iterator(Inner inner) noexcept : inner_(inner) {}

  template <typename OtherInner, bool WasConst, typename = std::enable_if_t<IsConst && !WasConst>>
  // iterator -> const_iterator conversion, like every standard container.
  constexpr list_iterator(const list_iterator<T, OtherInner, WasConst> &other) noexcept : inner_(other.inner()) {}

  // Dereferencing `end()` is a precondition violation, exactly as for the standard containers.
  [[nodiscard]] reference operator*() const noexcept { return inner_->value(); }
  [[nodiscard]] pointer operator->() const noexcept { return std::addressof(inner_->value()); }

  list_iterator &operator++() & noexcept {
    ++inner_;
    return *this;
  }

  list_iterator operator++(int) noexcept {
    auto tmp = *this;
    ++inner_;
    return tmp;
  }

  list_iterator &operator--() & noexcept {
    --inner_;
    return *this;
  }

  list_iterator operator--(int) noexcept {
    auto tmp = *this;
    --inner_;
    return tmp;
  }

  [[nodiscard]] friend bool operator==(const list_iterator &lhs, const list_iterator &rhs) noexcept {
    return lhs.inner_ == rhs.inner_;
  }

  [[nodiscard]] friend bool operator!=(const list_iterator &lhs, const list_iterator &rhs) noexcept {
    return !(lhs == rhs);
  }

  [[nodiscard]] constexpr const Inner &inner() const noexcept RELOCO_LIFETIMEBOUND { return inner_; }

private:
  Inner inner_{};
};

/**
 * @brief Engine shared by all owning linked containers.
 *
 * @tparam Derived The concrete container (CRTP), used as the return type of the factories and of `try_clone`.
 * @tparam T Element type.
 * @tparam Policy Selects the intrusive container and capabilities:
 *   - `link<Node>`: the hook member type;
 *   - `queue<Node>`: the intrusive container over `Node` (hook member `link`);
 *   - `make_iterator(Node &)`: builds an intrusive iterator positioned at a node;
 *   - `has_back`, `has_push_back`: O(1) access/append at the tail;
 *   - `doubly_linked`: O(1) removal and insertion before an arbitrary position.
 */
template <typename Derived, typename T, typename Policy> class RELOCO_OWNER owning_list_base {
  using node_type = list_node<T, Policy::template link>;
  using queue_type = typename Policy::template queue<node_type>;

public:
  using value_type = T;
  using size_type = std::size_t;
  using difference_type = std::ptrdiff_t;
  using reference = T &;
  using const_reference = const T &;
  using pointer = T *;
  using const_pointer = const T *;
  using iterator = list_iterator<T, typename queue_type::iterator, false>;
  using const_iterator = list_iterator<T, typename queue_type::const_iterator, true>;

  RELOCO_BLOCK_RVALUE_ACCESS(T);

  /** @brief Creates an empty container whose nodes are allocated from @p alloc. Does not allocate. */
  explicit owning_list_base(allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept : alloc_(alloc) {}

  owning_list_base(const owning_list_base &) = delete;
  owning_list_base &operator=(const owning_list_base &) = delete;

  owning_list_base(owning_list_base &&other) noexcept
      : queue_(std::move(other.queue_)), alloc_(other.alloc_), size_(std::exchange(other.size_, 0)) {}

  /** @brief Destroys the current elements, then adopts @p other's nodes together with its allocator. */
  owning_list_base &operator=(owning_list_base &&other) noexcept {
    if (this != &other) {
      clear();
      queue_ = std::move(other.queue_);
      alloc_ = other.alloc_;
      size_ = std::exchange(other.size_, 0);
    }
    return *this;
  }

  ~owning_list_base() { clear(); }

  // ---- factories (fallible-construction protocol) ----

  [[nodiscard]] static result<Derived> try_allocate(allocator_ref alloc) noexcept { return Derived(alloc); }

  [[nodiscard]] static result<Derived> try_create() noexcept { return Derived(default_allocator()); }

  /** @brief Deep copy using @p alloc for the new nodes. Fails if allocating or cloning an element fails. */
  [[nodiscard]] result<Derived> try_clone(allocator_ref alloc) const noexcept {
    Derived out(alloc);
    node_type *last = nullptr;
    for (const T &value : *this) {
      auto node = out.alloc_node();
      if (!node) {
        return reloco::unexpected(node.error());
      }

      RELOCO_UNSAFE("node is a fresh node of the copy and value an element of this list; on failure the node is freed "
                    "before anything links it") {
        auto cloned = construction_helpers::try_clone_at(alloc, (*node)->value_ptr(), value);

        if (!cloned) {
          out.free_node(*node);
          return reloco::unexpected(cloned.error());
        }
        out.link_after(last, **node);
        last = *node;
      }
    }
    return out;
  }

  [[nodiscard]] result<Derived> try_clone() const noexcept { return try_clone(alloc_); }

  // ---- capacity ----

  [[nodiscard]] size_type size() const noexcept { return size_; }
  [[nodiscard]] bool empty() const noexcept { return size_ == 0; }
  [[nodiscard]] allocator_ref get_allocator() const & noexcept RELOCO_LIFETIMEBOUND { return alloc_; }
  [[nodiscard]] allocator_ref get_allocator() const && = delete;

  // ---- checked tier ----

  [[nodiscard]] reference front() & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(!empty(), "reloco list container is empty");
    RELOCO_UNSAFE("the list is not empty (asserted above), and queue_ links exactly the nodes this list made "
                  "(make_node), each holding a live element") {
      return queue_.front()->value();
    }
  }
  [[nodiscard]] const_reference front() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(!empty(), "reloco list container is empty");
    return queue_.front()->value();
  }

  template <typename P = Policy, std::enable_if_t<P::has_back, int> = 0>
  [[nodiscard]] reference back() & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(!empty(), "reloco list container is empty");
    RELOCO_UNSAFE("the list is not empty (asserted above), and queue_ links exactly the nodes this list made "
                  "(make_node), each holding a live element") {
      return queue_.back()->value();
    }
  }
  template <typename P = Policy, std::enable_if_t<P::has_back, int> = 0>
  [[nodiscard]] const_reference back() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(!empty(), "reloco list container is empty");
    return queue_.back()->value();
  }

  // ---- fallible tier ----

  [[nodiscard]] result<T &> try_front() & noexcept RELOCO_LIFETIMEBOUND {
    if (empty()) {
      return reloco::unexpected(error::container_empty);
    }
    RELOCO_UNSAFE("the list is not empty (checked above), and queue_ links exactly the nodes this list made "
                  "(make_node), each holding a live element") {
      return queue_.front()->value();
    }
  }
  [[nodiscard]] result<const T &> try_front() const & noexcept RELOCO_LIFETIMEBOUND {
    if (empty()) {
      return reloco::unexpected(error::container_empty);
    }
    return queue_.front()->value();
  }

  template <typename P = Policy, std::enable_if_t<P::has_back, int> = 0>
  [[nodiscard]] result<T &> try_back() & noexcept RELOCO_LIFETIMEBOUND {
    if (empty()) {
      return reloco::unexpected(error::container_empty);
    }
    RELOCO_UNSAFE("the list is not empty (checked above), and queue_ links exactly the nodes this list made "
                  "(make_node), each holding a live element") {
      return queue_.back()->value();
    }
  }
  template <typename P = Policy, std::enable_if_t<P::has_back, int> = 0>
  [[nodiscard]] result<const T &> try_back() const & noexcept RELOCO_LIFETIMEBOUND {
    if (empty()) {
      return reloco::unexpected(error::container_empty);
    }
    return queue_.back()->value();
  }

  // ---- explicitly-unsafe tier ----

  [[nodiscard]] RELOCO_UNSAFE("callers ensure it is not empty") reference
      unsafe_front() & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_DEBUG_ASSERT(!empty(), "reloco list container is empty");
    return queue_.front()->value();
  }
  [[nodiscard]] RELOCO_UNSAFE("callers ensure it is not empty") const_reference
      unsafe_front() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_DEBUG_ASSERT(!empty(), "reloco list container is empty");
    return queue_.front()->value();
  }
  auto unsafe_front() const && = delete;

  template <typename P = Policy, std::enable_if_t<P::has_back, int> = 0>
  [[nodiscard]] RELOCO_UNSAFE("callers ensure it is not empty") reference
      unsafe_back() & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_DEBUG_ASSERT(!empty(), "reloco list container is empty");
    return queue_.back()->value();
  }
  template <typename P = Policy, std::enable_if_t<P::has_back, int> = 0>
  [[nodiscard]] RELOCO_UNSAFE("callers ensure it is not empty") const_reference
      unsafe_back() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_DEBUG_ASSERT(!empty(), "reloco list container is empty");
    return queue_.back()->value();
  }
  auto unsafe_back() const && = delete;

  // ---- iteration ----

  [[nodiscard]] iterator begin() & noexcept RELOCO_LIFETIMEBOUND { return iterator(queue_.begin()); }
  [[nodiscard]] iterator end() & noexcept RELOCO_LIFETIMEBOUND { return iterator(queue_.end()); }
  [[nodiscard]] const_iterator begin() const & noexcept RELOCO_LIFETIMEBOUND { return const_iterator(queue_.begin()); }
  [[nodiscard]] const_iterator end() const & noexcept RELOCO_LIFETIMEBOUND { return const_iterator(queue_.end()); }
  [[nodiscard]] const_iterator cbegin() const & noexcept RELOCO_LIFETIMEBOUND { return begin(); }
  [[nodiscard]] const_iterator cend() const & noexcept RELOCO_LIFETIMEBOUND { return end(); }

  // ---- insertion ----

  template <typename... Args>
  [[nodiscard]] result<T &> try_emplace_front(Args &&...args) & noexcept RELOCO_LIFETIMEBOUND {
    auto node = make_node(std::forward<Args>(args)...);
    if (!node) {
      return reloco::unexpected(node.error());
    }
    RELOCO_UNSAFE("node was made by make_node just above: its element is constructed and it is linked nowhere") {
      queue_.push_front(**node);
    }
    ++size_;
    RELOCO_UNSAFE("node was made by make_node just above: its element is constructed and it is linked nowhere; it is "
                  "now linked into this list") {
      return (*node)->value();
    }
  }

  [[nodiscard]] result<T &> try_push_front(T value) & noexcept RELOCO_LIFETIMEBOUND {
    return try_emplace_front(std::move(value));
  }

  template <typename... Args, typename P = Policy, std::enable_if_t<P::has_push_back, int> = 0>
  [[nodiscard]] result<T &> try_emplace_back(Args &&...args) & noexcept RELOCO_LIFETIMEBOUND {
    auto node = make_node(std::forward<Args>(args)...);
    if (!node) {
      return reloco::unexpected(node.error());
    }
    RELOCO_UNSAFE("node was made by make_node just above: its element is constructed and it is linked nowhere") {
      queue_.push_back(**node);
    }
    ++size_;
    RELOCO_UNSAFE("node was made by make_node just above: its element is constructed and it is linked nowhere; it is "
                  "now linked into this list") {
      return (*node)->value();
    }
  }

  template <typename P = Policy, std::enable_if_t<P::has_push_back, int> = 0>
  [[nodiscard]] result<T &> try_push_back(T value) & noexcept RELOCO_LIFETIMEBOUND {
    return try_emplace_back(std::move(value));
  }

private:
  // ---- positional members: the cursor's plumbing ----
  //
  // Each takes a position that must name a node of this list, which nothing checks, and mutates the list while
  // that position borrows it. Rust's LinkedList has no such members either: edits at a position go through a
  // `cursor`, which holds the one mutable borrow of the list.

  // Inserts a new element right after pos. Fails with `invalid_argument` if pos is `end()`.
  template <typename... Args>
  [[nodiscard]] result<T &> try_emplace_after(const_iterator pos,
                                                                    Args &&...args) & noexcept RELOCO_LIFETIMEBOUND {
    if (pos == cend()) {
      return reloco::unexpected(error::invalid_argument);
    }
    auto node = make_node(std::forward<Args>(args)...);
    if (!node) {
      return reloco::unexpected(node.error());
    }
    RELOCO_UNSAFE("pos names a node of this list (the contract of every position-taking member; not checked, see the "
                  "findings), and not cend() (checked above); node was made by make_node just above: its element is "
                  "constructed and it is linked nowhere") {
      node_type *const at = mutable_node(pos); // taken before the call lends queue_
      queue_.insert_after(*at, **node);
    }
    ++size_;
    RELOCO_UNSAFE("node was made by make_node just above: its element is constructed and it is linked nowhere; it is "
                  "now linked into this list") {
      return (*node)->value();
    }
  }

  [[nodiscard]] result<T &> try_insert_after(const_iterator pos,
                                                                   T value) & noexcept RELOCO_LIFETIMEBOUND {
    return try_emplace_after(pos, std::move(value));
  }

  /**
   * @brief Inserts a new element right before @p pos (before `end()` means append, when the container has a tail;
   * otherwise `end()` is rejected with `invalid_argument`).
   */
  template <typename... Args, typename P = Policy, std::enable_if_t<P::doubly_linked, int> = 0>
  [[nodiscard]] result<T &> try_emplace(const_iterator pos,
                                                              Args &&...args) & noexcept RELOCO_LIFETIMEBOUND {
    if (pos == cend()) {
      if constexpr (Policy::has_push_back) {
        return try_emplace_back(std::forward<Args>(args)...);
      } else {
        return reloco::unexpected(error::invalid_argument);
      }
    } else {
      auto node = make_node(std::forward<Args>(args)...);
      if (!node) {
        return reloco::unexpected(node.error());
      }
      RELOCO_UNSAFE(
          "pos names a node of this list (the contract of every position-taking member; not checked, see the "
          "findings); node was made by make_node just above: its element is constructed and it is linked nowhere") {
        node_type *const at = mutable_node(pos); // taken before the call lends queue_
        queue_.insert_before(*at, **node);
      }
      ++size_;
      RELOCO_UNSAFE("node was made by make_node just above: its element is constructed and it is linked nowhere; it is "
                    "now linked into this list") {
        return (*node)->value();
      }
    }
  }

  template <typename P = Policy, std::enable_if_t<P::doubly_linked, int> = 0>
  [[nodiscard]] result<T &> try_insert(const_iterator pos,
                                                             T value) & noexcept RELOCO_LIFETIMEBOUND {
    return try_emplace(pos, std::move(value));
  }

public:
  // ---- removal ----

  /** @brief Removes and returns the first element. Asserts that the container is not empty. */
  [[nodiscard]] T pop_front() & noexcept {
    RELOCO_ASSERT(!empty(), "reloco list container is empty");
    node_type *node = queue_.pop_front();
    return take(node);
  }

  [[nodiscard]] result<T> try_pop_front() & noexcept {
    if (empty()) {
      return reloco::unexpected(error::container_empty);
    }
    node_type *node = queue_.pop_front();
    return take(node);
  }

  /** @brief O(1) removal of the last element; only on containers with both a tail and O(1) unlinking. */
  template <typename P = Policy, std::enable_if_t<P::has_back && P::doubly_linked, int> = 0>
  [[nodiscard]] T pop_back() & noexcept {
    RELOCO_ASSERT(!empty(), "reloco list container is empty");
    return take_back();
  }

  template <typename P = Policy, std::enable_if_t<P::has_back && P::doubly_linked, int> = 0>
  [[nodiscard]] result<T> try_pop_back() & noexcept {
    if (empty()) {
      return reloco::unexpected(error::container_empty);
    }
    return take_back();
  }

private:
  // ---- positional members: the cursor's plumbing ----
  //
  // Each takes a position that must name a node of this list, which nothing checks, and mutates the list while
  // that position borrows it. Rust's LinkedList has no such members either: edits at a position go through a
  // `cursor`, which holds the one mutable borrow of the list.

  // O(1) removal of the element at pos; returns the iterator following it.
  template <typename P = Policy, std::enable_if_t<P::doubly_linked, int> = 0>
  iterator erase(const_iterator pos RELOCO_LIFETIMEBOUND) & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(pos != cend(), "reloco list container: erase of end()");
    RELOCO_UNSAFE("pos names a node of this list (the contract of every position-taking member; not checked, see the "
                  "findings), and not cend() (asserted above)") {
      node_type &node = *mutable_node(pos);
      const_iterator next = pos;
      ++next;
      queue_.remove(node);
      destroy_node(&node);
      --size_;
      return make_mutable(next);
    }
  }

  /**
   * @brief O(1) removal of the element following @p pos (singly linked containers). Fails with `invalid_argument`
   * if @p pos is `end()` and `out_of_bounds` if nothing follows @p pos. Returns the iterator following the removed
   * element.
   */
  template <typename P = Policy, std::enable_if_t<!P::doubly_linked, int> = 0>
  [[nodiscard]] result<iterator>
  try_erase_after(const_iterator pos RELOCO_LIFETIMEBOUND) & noexcept RELOCO_LIFETIMEBOUND {
    if (pos == cend()) {
      return reloco::unexpected(error::invalid_argument);
    }
    RELOCO_UNSAFE("pos names a node of this list (the contract of every position-taking member; not checked, see the "
                  "findings); remove_after returns null when nothing follows it") {
      node_type *removed = queue_.remove_after(*mutable_node(pos));
      if (removed == nullptr) {
        return reloco::unexpected(error::out_of_bounds);
      }
      destroy_node(removed);
      --size_;
      const_iterator next = pos;
      ++next;
      return make_mutable(next);
    }
  }

  template <typename P = Policy, std::enable_if_t<!P::doubly_linked, int> = 0>
  iterator erase_after(const_iterator pos RELOCO_LIFETIMEBOUND) & noexcept {
    auto result = try_erase_after(pos);
    RELOCO_ASSERT(result.has_value(), "reloco list container: erase_after needs a valid position with a successor");
    return *result;
  }

public:
  /** @brief Destroys every element and releases all nodes. */
  void clear() & noexcept {
    while (node_type *node = queue_.pop_front()) {
      destroy_node(node);
    }
    size_ = 0;
  }

  // ---- cursor ----

  /**
   * @brief A position in the list that owns the mutable borrow of it (Rust: `LinkedList::CursorMut`).
   *
   * An iterator only names a position; passing one back to `erase`/`try_insert` mutates the list while it is
   * borrowed. A cursor instead holds the list itself, so every edit goes through the one borrow. Besides the
   * elements it can sit at the "ghost" position past the last element (where it starts on an empty list): moving
   * forward from the last element reaches the ghost, and from the ghost the front.
   */
  class RELOCO_POINTER cursor {
  public:
    cursor(const cursor &) = delete; // one mutable borrow of the list, as Rust's CursorMut is not Copy
    cursor &operator=(const cursor &) = delete;
    cursor(cursor &&) noexcept = default;
    cursor &operator=(cursor &&) = delete;
    ~cursor() = default;

    /** @brief The element at the cursor; `out_of_bounds` at the ghost position (Rust: `current() -> Option<&mut T>`).
     */
    [[nodiscard]] result<T &> current() & noexcept RELOCO_LIFETIMEBOUND {
      if (pos_ == list_.cend())
        return reloco::unexpected(error::out_of_bounds);
      RELOCO_UNSAFE("list_ is the list the cursor borrows mutably for its whole life, and pos_ is a node of that list "
                    "(not cend(), checked above)") {
        return list_.mutable_node(pos_)->value();
      }
    }

    /** @brief The element at the cursor, shared (Rust: `CursorMut::as_cursor().current()`). */
    [[nodiscard]] result<const T &> current() const & noexcept RELOCO_LIFETIMEBOUND {
      if (pos_ == list_.cend())
        return reloco::unexpected(error::out_of_bounds);
      return *pos_;
    }

    /** @brief Whether the cursor is at the ghost position past the last element. */
    [[nodiscard]] bool at_ghost() const noexcept {
      RELOCO_UNSAFE("list_ is the list the cursor borrows mutably for its whole life, and pos_ is cend() or a node of "
                    "that list") {
        return pos_ == list_.cend();
      }
    }

    /** @brief Steps to the next element; from the last element to the ghost, from the ghost to the front. */
    void move_next() noexcept {
      RELOCO_UNSAFE("list_ is the list the cursor borrows mutably for its whole life, and pos_ is cend() or a node of "
                    "that list; the list is doubly linked or circular where move_prev exists") {
        if (pos_ == list_.cend())
          pos_ = list_.cbegin();
        else
          ++pos_;
      }
    }

    /** @brief Steps to the previous element; from the front to the ghost, from the ghost to the back. */
    template <typename P = Policy, std::enable_if_t<P::doubly_linked && P::has_back, int> = 0>
    void move_prev() noexcept {
      RELOCO_UNSAFE("list_ is the list the cursor borrows mutably for its whole life, and pos_ is cend() or a node of "
                    "that list") {
        if (pos_ == list_.cbegin()) {
          pos_ = list_.cend();
        } else if constexpr (std::is_base_of_v<std::bidirectional_iterator_tag,
                                               typename std::iterator_traits<
                                                   typename queue_type::const_iterator>::iterator_category>) {
          --pos_;
        } else {
          // A tail queue's iterator only steps forward; its hook still finds the previous node (TAILQ_PREV).
          node_type *prev = nullptr;
          if (pos_ == list_.cend()) {
            prev = list_.queue_.back();
          } else {
            node_type *const at = list_.mutable_node(pos_); // taken before the call lends queue_
            prev = list_.queue_.prev(*at);
          }
          pos_ = const_iterator(Policy::make_iterator(*prev));
        }
      }
    }

    /** @brief Inserts after the cursor (at the front from the ghost); the cursor stays where it is. */
    template <typename... Args>
    [[nodiscard]] result<T &> try_emplace_after(Args &&...args) noexcept RELOCO_LIFETIMEBOUND {
      if (pos_ == list_.cend()) {
        auto placed = list_.try_emplace_front(std::forward<Args>(args)...);
        pos_ = list_.cend(); // an empty list's ghost is its begin(); keep naming the ghost
        return placed;
      }
      return list_.try_emplace_after(pos_, std::forward<Args>(args)...);
    }

    [[nodiscard]] result<T &> try_insert_after(T value) noexcept RELOCO_LIFETIMEBOUND {
      return try_emplace_after(std::move(value));
    }

    /**
     * @brief Inserts before the cursor (at the back from the ghost, when the list has a tail; otherwise the ghost
     * fails with `invalid_argument`); the cursor stays where it is.
     */
    template <typename... Args, typename P = Policy, std::enable_if_t<P::doubly_linked, int> = 0>
    [[nodiscard]] result<T &> try_emplace_before(Args &&...args) noexcept RELOCO_LIFETIMEBOUND {
      RELOCO_UNSAFE("list_ is the list the cursor borrows mutably for its whole life, and pos_ is cend() or a node of "
                    "that list") {
        const bool ghost = pos_ == list_.cend();
        auto placed = list_.try_emplace(pos_, std::forward<Args>(args)...);
        if (ghost)
          pos_ = list_.cend();
        return placed;
      }
    }

    template <typename P = Policy, std::enable_if_t<P::doubly_linked, int> = 0>
    [[nodiscard]] result<T &> try_insert_before(T value) noexcept RELOCO_LIFETIMEBOUND {
      return try_emplace_before(std::move(value));
    }

    /**
     * @brief Removes the element at the cursor and returns it; the cursor moves to the element that followed.
     * Fails with `out_of_bounds` at the ghost position.
     */
    template <typename P = Policy, std::enable_if_t<P::doubly_linked, int> = 0>
    [[nodiscard]] result<T> try_remove_current() noexcept {
      RELOCO_UNSAFE("list_ is the list the cursor borrows mutably for its whole life, and pos_ is cend() or a node of "
                    "that list") {
        if (pos_ == list_.cend())
          return reloco::unexpected(error::out_of_bounds);
        node_type &node = *list_.mutable_node(pos_);
        ++pos_;
        list_.queue_.remove(node);
        return list_.take(&node);
      }
    }

    /**
     * @brief Removes the element after the cursor (the front, from the ghost) and returns it; the cursor stays.
     * Fails with `out_of_bounds` when nothing follows.
     */
    template <typename P = Policy, std::enable_if_t<!P::doubly_linked, int> = 0>
    [[nodiscard]] result<T> try_remove_next() noexcept {
      RELOCO_UNSAFE("list_ is the list the cursor borrows mutably for its whole life, and pos_ is cend() or a node of "
                    "that list") {
        if (pos_ == list_.cend()) {
          if (list_.empty())
            return reloco::unexpected(error::out_of_bounds);
          auto front = list_.try_pop_front();
          pos_ = list_.cend();
          return front;
        }
        node_type *const at = list_.mutable_node(pos_); // taken before the call lends queue_
        node_type *removed = list_.queue_.remove_after(*at);
        if (removed == nullptr)
          return reloco::unexpected(error::out_of_bounds);
        return list_.take(removed);
      }
    }

    /**
     * @brief Removes the element at the cursor as a one-element list, keeping its node and address (Rust:
     * `CursorMut::remove_current_as_list`); the cursor moves to the element that followed. Fails with
     * `out_of_bounds` at the ghost position.
     */
    template <typename P = Policy, std::enable_if_t<P::doubly_linked, int> = 0>
    [[nodiscard]] result<Derived> try_remove_current_as_list() noexcept {
      RELOCO_UNSAFE("list_ is the list the cursor borrows mutably for its whole life, and pos_ is cend() or a node of "
                    "that list") {
        if (pos_ == list_.cend())
          return reloco::unexpected(error::out_of_bounds);
        node_type &node = *list_.mutable_node(pos_);
        ++pos_;
        list_.queue_.remove(node);
        --list_.size_;
        Derived one(list_.alloc_);
        one.link_after(nullptr, node);
        return one;
      }
    }

    /**
     * @brief Removes the element after the cursor (the front, from the ghost) as a one-element list, keeping its
     * node and address; the cursor stays. Fails with `out_of_bounds` when nothing follows.
     */
    template <typename P = Policy, std::enable_if_t<!P::doubly_linked, int> = 0>
    [[nodiscard]] result<Derived> try_remove_next_as_list() noexcept {
      RELOCO_UNSAFE("list_ is the list the cursor borrows mutably for its whole life, and pos_ is cend() or a node of "
                    "that list") {
        const bool ghost = pos_ == list_.cend();
        node_type *removed = nullptr;
        if (ghost) {
          removed = list_.queue_.pop_front();
        } else {
          node_type *const at = list_.mutable_node(pos_); // taken before the call lends queue_
          removed = list_.queue_.remove_after(*at);
        }
        if (ghost)
          pos_ = list_.cend();
        if (removed == nullptr)
          return reloco::unexpected(error::out_of_bounds);
        --list_.size_;
        Derived one(list_.alloc_);
        one.link_after(nullptr, *removed);
        return one;
      }
    }

    /**
     * @brief Moves every element of @p other right after the cursor (at the front, from the ghost), relinking its
     * nodes: no allocation, no element moves (Rust: `CursorMut::splice_after`). The cursor stays where it is.
     * Fails with `invalid_argument`, changing nothing, if @p other is this list or uses another allocator (an empty
     * list adopts the allocator of @p other).
     */
    [[nodiscard]] result<void> try_splice_after(Derived &&other) noexcept {
      if (auto ok = list_.check_splice(other); !ok)
        return ok;
      RELOCO_UNSAFE("list_ is the list the cursor borrows mutably for its whole life, and pos_ is cend() or a node of "
                    "that list") {
        const bool ghost = pos_ == list_.cend();
        list_.splice_nodes_after(ghost ? nullptr : list_.mutable_node(pos_), other);
        if (ghost)
          pos_ = list_.cend();
      }
      return {};
    }

    /**
     * @brief Moves every element of @p other right before the cursor (at the back, from the ghost), relinking its
     * nodes (Rust: `CursorMut::splice_before`). The cursor stays where it is. Fails as `try_splice_after` does, and
     * at the ghost of a list without a tail (no O(1) append), as `try_emplace_before` does.
     */
    template <typename P = Policy, std::enable_if_t<P::doubly_linked, int> = 0>
    [[nodiscard]] result<void> try_splice_before(Derived &&other) noexcept {
      if (auto ok = list_.check_splice(other); !ok)
        return ok;
      RELOCO_UNSAFE("list_ is the list the cursor borrows mutably for its whole life, and pos_ is cend() or a node of "
                    "that list") {
        if (pos_ == list_.cend()) {
          if constexpr (!Policy::has_push_back)
            return reloco::unexpected(error::invalid_argument);
          node_type *const last = list_.tail_node(); // taken before the call lends list_
          list_.splice_nodes_after(last, other);
          pos_ = list_.cend();
        } else {
          list_.adopt_allocator(other);
          while (node_type *node = other.queue_.pop_front()) {
            --other.size_;
            list_.place_before(pos_, *node);
          }
        }
      }
      return {};
    }

    /**
     * @brief Moves every element after the cursor (all of them, from the ghost) into a new list, relinking their
     * nodes (Rust: `CursorMut::split_after`). The cursor stays; it is then at the last element, or at the ghost.
     */
    [[nodiscard]] Derived split_after() noexcept {
      Derived rest(list_.alloc_);
      RELOCO_UNSAFE("list_ is the list the cursor borrows mutably for its whole life, and pos_ is cend() or a node of "
                    "that list") {
        const bool ghost = pos_ == list_.cend();
        node_type *last = nullptr;
        for (;;) {
          node_type *node = nullptr;
          if (ghost) {
            node = list_.queue_.pop_front();
          } else if constexpr (Policy::doubly_linked) {
            const_iterator next = pos_;
            ++next;
            if (next != list_.cend()) {
              node = list_.mutable_node(next);
              list_.queue_.remove(*node);
            }
          } else {
            node_type *const at = list_.mutable_node(pos_); // taken before the call lends queue_
            node = list_.queue_.remove_after(*at);
          }
          if (node == nullptr)
            break;
          --list_.size_;
          rest.link_after(last, *node);
          last = node;
        }
        if (ghost)
          pos_ = list_.cend();
      }
      return rest;
    }

    /**
     * @brief Moves every element before the cursor (all of them, from the ghost) into a new list, relinking their
     * nodes (Rust: `CursorMut::split_before`). The cursor stays; it is then at the front, or at the ghost.
     */
    template <typename P = Policy, std::enable_if_t<P::doubly_linked, int> = 0>
    [[nodiscard]] Derived split_before() noexcept {
      Derived front(list_.alloc_);
      RELOCO_UNSAFE("list_ is the list the cursor borrows mutably for its whole life, and pos_ is cend() or a node of "
                    "that list") {
        node_type *last = nullptr;
        while (list_.cbegin() != pos_) {
          node_type *node = list_.queue_.pop_front();
          --list_.size_;
          front.link_after(last, *node);
          last = node;
        }
      }
      return front;
    }

  private:
    friend class owning_list_base;
    // At the first element. The position is a link into the list the cursor holds mutably (Rust's CursorMut keeps
    // a raw node pointer): taken from list_ itself, it borrows nothing else.
    explicit cursor(owning_list_base &list RELOCO_LIFETIMEBOUND) noexcept : list_(list) {
      RELOCO_UNSAFE("pos_ is a position in list_, which this cursor holds mutably for its whole life") {
        pos_ = list_.cbegin();
      }
    }

    owning_list_base &list_;
    const_iterator pos_;
  };

  /** @brief A cursor at the first element (at the ghost position when the list is empty). */
  [[nodiscard]] cursor cursor_front() & noexcept RELOCO_LIFETIMEBOUND { return cursor(*this); }
  auto cursor_front() && = delete;

  // ---- relinking (no allocation, no element moves) ----

  /**
   * @brief Moves all nodes of @p other to the back of this container, leaving @p other empty. Both containers must
   * use the same allocator (`invalid_argument` otherwise), because the nodes are later freed by this container; an
   * empty destination is exempt and adopts the allocator of @p other.
   * O(size of @p other), plus O(size) on containers without a tail.
   */
  [[nodiscard]] result<void> try_append(Derived &&other) & noexcept {
    if (static_cast<const owning_list_base *>(&other) == this) {
      return reloco::unexpected(error::invalid_argument);
    }
    if (alloc_ != other.alloc_ && !empty()) {
      return reloco::unexpected(error::invalid_argument);
    }
    adopt_allocator(other);
    node_type *last = tail_node();
    while (node_type *node = other.queue_.pop_front()) {
      RELOCO_UNSAFE("node comes from other's queue, from which it was just popped, so it is linked nowhere; last is "
                    "null or this list's last node") {
        link_after(last, *node);
      }
      last = node;
    }
    other.size_ = 0; // link_after already counted every moved node in size_
    return {};
  }

  /** @brief Moves all nodes of @p other to the front of this container, leaving @p other empty. O(n). */
  [[nodiscard]] result<void> try_prepend(Derived &other) & noexcept {
    if (auto ok = check_splice(other); !ok) {
      return ok;
    }
    adopt_allocator(other);
    queue_type merged;
    node_type *last = nullptr;
    auto drain = [&merged, &last](queue_type &src) {
      while (node_type *node = src.pop_front()) {
        if (last == nullptr) {
          RELOCO_UNSAFE("node was just popped from src, so it is linked nowhere") { merged.push_front(*node); }
        } else {
          RELOCO_UNSAFE("node was just popped from src, so it is linked nowhere, and last is merged's last node") {
            merged.insert_after(*last, *node);
          }
        }
        last = node;
      }
    };
    drain(other.queue_);
    drain(queue_);
    queue_ = std::move(merged);
    size_ += std::exchange(other.size_, 0);
    return {};
  }

private:
  // ---- positional members: the cursor's plumbing ----
  //
  // Each takes a position that must name a node of this list, which nothing checks, and mutates the list while
  // that position borrows it. Rust's LinkedList has no such members either: edits at a position go through a
  // `cursor`, which holds the one mutable borrow of the list.

  // ---- splicing (doubly linked containers) ----
  //
  // All splice operations relink existing nodes: no allocation, no element moves, and moved elements keep their
  // addresses. Both containers must use the same allocator (unless this one is empty, then it adopts the source's) and
  // must be different objects, otherwise `invalid_argument` is returned and nothing is modified. Iterator arguments
  // must belong to @p other.

  /** @brief Moves every node of @p other before @p pos. `end()` is rejected on containers without a tail. */
  template <typename P = Policy, std::enable_if_t<P::doubly_linked, int> = 0>
  [[nodiscard]] result<void> try_splice(const_iterator pos, Derived &other) & noexcept {
    if (auto ok = check_splice_before(pos, other); !ok) {
      return ok;
    }
    adopt_allocator(other);
    while (node_type *node = other.queue_.pop_front()) {
      --other.size_;
      RELOCO_UNSAFE("pos names a node of this list (the contract of every position-taking member; not checked, see the "
                    "findings); node was just popped from other, so it is linked nowhere") {
        place_before(pos, *node);
      }
    }
    return {};
  }

  /** @brief Moves the single element at @p it (in @p other) before @p pos. */
  template <typename P = Policy, std::enable_if_t<P::doubly_linked, int> = 0>
  [[nodiscard]] result<void> try_splice(const_iterator pos, Derived &other, const_iterator it) & noexcept {
    if (auto ok = check_splice_before(pos, other); !ok) {
      return ok;
    }
    if (it == other.cend()) {
      return reloco::unexpected(error::invalid_argument);
    }
    adopt_allocator(other);
    RELOCO_UNSAFE("pos names a node of this list (the contract of every position-taking member; not checked, see the "
                  "findings); it names a node of other (same contract)") {
      move_before(pos, other, *other.mutable_node(it));
    }
    return {};
  }

  /** @brief Moves the elements of the range `[first, last)` of @p other before @p pos. */
  template <typename P = Policy, std::enable_if_t<P::doubly_linked, int> = 0>
  [[nodiscard]] result<void> try_splice(const_iterator pos, Derived &other, const_iterator first,
                                        const_iterator last) & noexcept {
    if (auto ok = check_splice_before(pos, other); !ok) {
      return ok;
    }
    adopt_allocator(other);
    while (first != last) {
      RELOCO_UNSAFE("first runs over the given range of other, which the contract says is of other; each node is "
                    "stepped past before it moves") {
        node_type &node = *other.mutable_node(first);
        ++first;
        move_before(pos, other, node);
      }
    }
    return {};
  }

  // ---- splicing (singly linked containers) ----

  /** @brief Moves every node of @p other right after @p pos (which must not be `end()`). */
  template <typename P = Policy, std::enable_if_t<!P::doubly_linked, int> = 0>
  [[nodiscard]] result<void> try_splice_after(const_iterator pos, Derived &other) & noexcept {
    if (auto ok = check_splice_after(pos, other); !ok) {
      return ok;
    }
    adopt_allocator(other);
    node_type *at = mutable_node(pos);
    while (node_type *node = other.queue_.pop_front()) {
      --other.size_;
      RELOCO_UNSAFE(
          "node was just popped from other, so it is linked nowhere, and at is this list's node at pos (contract)") {
        queue_.insert_after(*at, *node);
      }
      ++size_;
      at = node;
    }
    return {};
  }

  /** @brief Moves the element following @p prev (in @p other) right after @p pos. `out_of_bounds` if none. */
  template <typename P = Policy, std::enable_if_t<!P::doubly_linked, int> = 0>
  [[nodiscard]] result<void> try_splice_after(const_iterator pos, Derived &other, const_iterator prev) & noexcept {
    if (auto ok = check_splice_after(pos, other); !ok) {
      return ok;
    }
    if (prev == other.cend()) {
      return reloco::unexpected(error::invalid_argument);
    }
    RELOCO_UNSAFE("prev names a node of other and pos one of this list (the contract); remove_after returns null when "
                  "nothing follows prev") {
      node_type *node = other.queue_.remove_after(*other.mutable_node(prev));
      if (node == nullptr) {
        return reloco::unexpected(error::out_of_bounds);
      }
      adopt_allocator(other);
      --other.size_;
      queue_.insert_after(*mutable_node(pos), *node);
      ++size_;
      return {};
    }
  }

  /** @brief Moves the open range `(before_first, last)` of @p other right after @p pos. */
  template <typename P = Policy, std::enable_if_t<!P::doubly_linked, int> = 0>
  [[nodiscard]] result<void> try_splice_after(const_iterator pos, Derived &other, const_iterator before_first,
                                              const_iterator last) & noexcept {
    if (auto ok = check_splice_after(pos, other); !ok) {
      return ok;
    }
    if (before_first == other.cend()) {
      return reloco::unexpected(error::invalid_argument);
    }
    adopt_allocator(other);
    RELOCO_UNSAFE("before_first names a node of other and pos one of this list (the contract); the loop steps past "
                  "each node before unlinking it") {
      node_type &anchor = *other.mutable_node(before_first);
      node_type *at = mutable_node(pos);
      const_iterator it = before_first;
      ++it;
      while (it != last) {
        ++it; // step past the node before it is unlinked
        node_type *node = other.queue_.remove_after(anchor);
        --other.size_;
        queue_.insert_after(*at, *node);
        ++size_;
        at = node;
      }
      return {};
    }
  }

public:
  /** @brief Reverses the order of the elements by relinking nodes. O(n), no allocation. */
  void reverse() & noexcept {
    queue_type reversed;
    while (node_type *node = queue_.pop_front()) {
      RELOCO_UNSAFE("node was just popped from queue_, so it is linked nowhere") { reversed.push_front(*node); }
    }
    queue_ = std::move(reversed);
  }

  /** @brief Keeps only the elements for which `pred(const T &)` is true, preserving order. O(n). */
  template <typename Pred> void retain(Pred pred) & noexcept {
    queue_type kept;
    while (node_type *node = queue_.pop_front()) {
      RELOCO_UNSAFE("node was just popped from queue_: it is linked nowhere and its element is live") {
        if (pred(std::as_const(node->value()))) {
          kept.push_front(*node);
        } else {
          destroy_node(node);
          --size_;
        }
      }
    }
    while (node_type *node = kept.pop_front()) {
      RELOCO_UNSAFE("node was just popped from kept, so it is linked nowhere") { queue_.push_front(*node); }
    }
  }

private:
  [[nodiscard]] result<void> check_splice(const Derived &other) const noexcept {
    if (static_cast<const owning_list_base *>(&other) == this || (alloc_ != other.alloc_ && !empty())) {
      return reloco::unexpected(error::invalid_argument);
    }
    return {};
  }

  [[nodiscard]] result<void> check_splice_before(const_iterator pos, const Derived &other) const noexcept {
    if (!Policy::has_push_back && pos == cend()) {
      return reloco::unexpected(error::invalid_argument);
    }
    return check_splice(other);
  }

  [[nodiscard]] result<void> check_splice_after(const_iterator pos, const Derived &other) const noexcept {
    if (pos == cend()) {
      return reloco::unexpected(error::invalid_argument);
    }
    return check_splice(other);
  }

  // An empty container owns no nodes, so it may switch to the allocator that made the nodes it is about to receive.
  void adopt_allocator(const owning_list_base &other) noexcept {
    if (alloc_ != other.alloc_) {
      alloc_ = other.alloc_;
    }
  }

  // Moves every node of `other` after `at` (at the front when `at` is null), in order. The caller checked the splice.
  RELOCO_UNSAFE("callers pass null or a node of this list")
  void splice_nodes_after(node_type *at, owning_list_base &other) noexcept {
    adopt_allocator(other);
    while (node_type *node = other.queue_.pop_front()) {
      --other.size_;
      if (at == nullptr) {
        RELOCO_UNSAFE("node was just popped from other, so it is linked nowhere") { queue_.push_front(*node); }
      } else {
        RELOCO_UNSAFE("node was just popped from other, so it is linked nowhere; at is a node of this list") {
          queue_.insert_after(*at, *node);
        }
      }
      ++size_;
      at = node;
    }
  }

  // Links an already detached node before `pos` (append when `pos` is `end()`).
  void place_before(const_iterator pos, node_type &node) noexcept {
    if (pos == cend()) {
      if constexpr (Policy::has_push_back) {
        RELOCO_UNSAFE("node is linked nowhere (callers pass a popped or fresh node)") { queue_.push_back(node); }
      }
    } else {
      RELOCO_UNSAFE("pos names a node of this list (the contract of every position-taking member; not checked, see the "
                    "findings); node is linked nowhere (callers pass a popped or fresh node)") {
        node_type *const at = mutable_node(pos); // taken before the call lends queue_
        queue_.insert_before(*at, node);
      }
    }
    ++size_;
  }

  void move_before(const_iterator pos, owning_list_base &src, node_type &node) noexcept {
    RELOCO_UNSAFE("node is linked into src's queue (callers pass a node of src)") { src.queue_.remove(node); }
    --src.size_;
    place_before(pos, node);
  }

  [[nodiscard]] result<node_type *> alloc_node() noexcept {
    RELOCO_UNSAFE(
        "Allocates the block this owner will hold and constructs into it; a failure frees it before returning.") {

      auto block = alloc_.allocate(sizeof(node_type), alignof(node_type));

      if (!block) {
        return reloco::unexpected(block.error());
      }
      return ::new (block->ptr) node_type();
    }
  }

  void free_node(node_type *node) noexcept {
    RELOCO_UNSAFE("Ends what this owner holds, once: nothing refers to it afterwards.") {
      std::destroy_at(node);

      alloc_.deallocate(node, sizeof(node_type));
    }
  }

  void destroy_node(node_type *node) noexcept {
    RELOCO_UNSAFE("node was made by make_node, so its element is live, and it is destroyed once (the node is then "
                  "freed or reused)") {
      std::destroy_at(std::addressof(node->value()));
    }
    free_node(node);
  }

  template <typename... Args> [[nodiscard]] result<node_type *> make_node(Args &&...args) noexcept {
    auto node = alloc_node();
    if (!node) {
      return node;
    }

    RELOCO_UNSAFE("node was just allocated by allocate_node: its storage holds no element yet; on failure it is freed "
                  "before anything links it") {
      auto constructed =
          construction_helpers::try_construct<T>(alloc_, (*node)->value_ptr(), std::forward<Args>(args)...);

      if (!constructed) {
        free_node(*node);
        return reloco::unexpected(constructed.error());
      }
      return node;
    }
  }

  [[nodiscard]] T take(node_type *node) noexcept {
    static_assert(std::is_nothrow_move_constructible_v<T>, "reloco list containers require noexcept move-construction");
    RELOCO_UNSAFE("node was just unlinked from queue_, so its element is live and nothing else reaches it") {
      T value(std::move(node->value()));
      destroy_node(node);
      --size_;
      return value;
    }
  }

  [[nodiscard]] T take_back() noexcept {
    node_type *node = queue_.back();
    RELOCO_UNSAFE("the list is not empty (callers check), so node is its last node, linked into queue_") {
      queue_.remove(*node);
    }
    return take(node);
  }

  // Links `node` right after `last`, or at the front when `last` is null; used for in-order appends.
  RELOCO_UNSAFE("callers pass null or this list's last node, and a node of no list")
  void link_after(node_type *last, node_type &node RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    if (last == nullptr) {
      queue_.push_front(node);
    } else {
      queue_.insert_after(*last, node);
    }
    ++size_;
  }

  // Nodes live in the allocator's memory and are only linked from queue_: the result is a link, not a borrow of *this.
  // Returns a linked node, not storage of the list itself.
  [[nodiscard]] node_type *tail_node() & noexcept RELOCO_LIFETIMEBOUND {
    if constexpr (Policy::has_back) {
      return queue_.back();
    } else {
      node_type *last = nullptr;
      for (node_type &node : queue_) {
        last = &node;
      }
      return last;
    }
  }

  // The container is non-const here, so mutating its own nodes through a const_iterator position is sound. Like
  // tail_node(), the result is a link to a node the queue owns, not a borrow of *this.
  // Returns a linked node, not storage of the list itself.
  [[nodiscard]] node_type *mutable_node(const_iterator pos RELOCO_LIFETIMEBOUND) & noexcept {
    RELOCO_UNSAFE("every node of this list was allocated mutable, and this member runs on a non-const list, so writing "
                  "through it is sound; pos names a node of this list (the contract of every position-taking member; "
                  "not checked, see the findings)") {
      return &const_cast<node_type &>(*pos.inner());
    }
  }

  [[nodiscard]] iterator make_mutable(const_iterator pos RELOCO_LIFETIMEBOUND) noexcept RELOCO_LIFETIMEBOUND {
    if (pos == cend()) {
      return end();
    }
    RELOCO_UNSAFE("pos is not cend() (checked above); pos names a node of this list (the contract of every "
                  "position-taking member; not checked, see the findings)") {
      return iterator(Policy::make_iterator(*mutable_node(pos)));
    }
  }

  queue_type queue_;
  allocator_ref alloc_;
  size_type size_ = 0;
};

} // namespace reloco::detail
