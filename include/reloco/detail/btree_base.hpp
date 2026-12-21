// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file btree_base.hpp
 * @brief `btree_base<T, Compare, KeyOf, B>`: the B-tree engine behind `btree_map` and `btree_set`, with the same
 * interface as `tree_base` (see `tree_base.hpp`) so the two facades mirror `tree_map`/`tree_set`.
 *
 * Every node holds up to `2B - 1` elements in sorted order (at least `B - 1` except the root); internal nodes also
 * hold `2B` child pointers. Each node knows its parent and its index there, so iteration needs no stack.
 *
 * - Insertion splits full nodes on the way down (CLRS). Before changing anything it counts the nodes that will be
 *   split and allocates them all, so an allocation failure leaves the tree untouched.
 * - Removal finds the element first, then removes it and repairs underfull nodes on the way back up, by borrowing
 *   from a sibling or merging with it. A key that refers to an element inside the tree is therefore only read
 *   during the lookup, before anything moves. Removal never allocates.
 * - Nothing recurses and nothing keeps a per-level array: the stack use is a few locals and one `T` in flight.
 *
 * Elements move between nodes as the tree changes, so `T` needs a `noexcept` move constructor, and any insertion or
 * removal invalidates iterators and references.
 */

#include "../construction_helpers.hpp"
#include "../default_allocator.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../lifetime.hpp"
#include "../range.hpp"
#include "flat_container_base.hpp"
#include "tree_base.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <new>
#include <type_traits>
#include <utility>

namespace reloco::detail {

/** @brief Default minimum degree: nodes of about 256 bytes of elements, between 3 and 32 (capacity 5 to 63). */
template <typename T> constexpr std::size_t btree_default_degree() noexcept {
  constexpr std::size_t per_node = 256 / sizeof(T);
  constexpr std::size_t b = (per_node + 1) / 2;
  return b < 3 ? 3 : b > 32 ? 32 : b;
}

template <typename T, std::size_t B> struct btree_node {
  static constexpr std::size_t capacity = 2 * B - 1;
  /** @brief Parent node; for a spare node awaiting use, the next spare. */
  btree_node *parent{nullptr};
  std::uint16_t parent_index{0};
  std::uint16_t count{0};
  bool leaf{true};
  RELOCO_UNSAFE("raw storage: the first count slots hold live elements")
  alignas(T) std::byte storage[capacity * sizeof(T)];
};

template <typename T, std::size_t B> struct btree_internal_node : btree_node<T, B> {
  RELOCO_UNSAFE("indexed only below count + 1, which never exceeds 2 * B") btree_node<T, B> *children[2 * B] {};
};

/** @brief Bidirectional iterator over a B-tree in key order. */
template <typename T, std::size_t B> class btree_const_iterator {
  using node = btree_node<T, B>;
  using internal = btree_internal_node<T, B>;

public:
  using iterator_category = std::bidirectional_iterator_tag;
  using value_type = T;
  using difference_type = std::ptrdiff_t;
  using pointer = const T *;
  using reference = const T &;

  constexpr btree_const_iterator() noexcept = default;
  /** @brief At element @p index of @p n (`nullptr` for `end()`); @p root lets `--end()` find the last element. */
  constexpr btree_const_iterator(const node *n RELOCO_LIFETIMEBOUND, std::size_t index,
                                 const node *root RELOCO_LIFETIMEBOUND) noexcept
      : node_(n), index_(index), root_(root) {}

  [[nodiscard]] reference operator*() const noexcept {
    RELOCO_ASSERT(node_ != nullptr, "dereferencing a B-tree end() iterator");
    RELOCO_UNSAFE(
        "node_ is a live node of the tree this iterator borrows (begin() and find() are RELOCO_LIFETIMEBOUND), and the "
        "tree cannot change while the borrow lives; index_ is below node_->count, so the slot holds a live T") {
      return *std::launder(reinterpret_cast<const T *>(node_->storage) + index_);
    }
  }
  [[nodiscard]] pointer operator->() const noexcept { return &**this; }

  btree_const_iterator &operator++() noexcept {
    RELOCO_ASSERT(node_ != nullptr, "incrementing a B-tree end() iterator");
    RELOCO_UNSAFE("node_ is a live node of the tree this iterator borrows (begin() and find() are "
                  "RELOCO_LIFETIMEBOUND), and the tree cannot change while the borrow lives; a non-leaf node is an "
                  "internal node, and child index_ + 1 is at most count, so it is live") {
      if (!node_->leaf) {

        const node *n = static_cast<const internal *>(node_)->children[index_ + 1];
        while (!n->leaf) {

          n = static_cast<const internal *>(n)->children[0];
        }
        node_ = n;
        index_ = 0;
        return *this;
      }
    }
    ++index_;
    RELOCO_UNSAFE("node_ is a live node of the tree this iterator borrows (begin() and find() are "
                  "RELOCO_LIFETIMEBOUND), and the tree cannot change while the borrow lives; parent links of live "
                  "nodes point at live nodes or are null at the root") {
      while (node_ != nullptr && index_ == node_->count) {

        index_ = node_->parent_index;
        node_ = node_->parent;
      }
    }
    if (node_ == nullptr) {
      index_ = 0;
    }
    return *this;
  }
  btree_const_iterator operator++(int) noexcept {
    btree_const_iterator old = *this;
    ++*this;
    return old;
  }

  btree_const_iterator &operator--() noexcept {
    if (node_ == nullptr) {
      RELOCO_ASSERT(root_ != nullptr, "decrementing end() of an empty B-tree");
      const node *n = root_;
      RELOCO_UNSAFE("n is a live node of the borrowed tree (root_ or a child of one); non-leaf nodes are internal with "
                    "count + 1 live children") {
        while (!n->leaf) {

          n = static_cast<const internal *>(n)->children[n->count];
        }
      }
      node_ = n;
      RELOCO_UNSAFE(
          "n is the rightmost leaf of the borrowed tree, which holds at least one element when the tree is not empty") {
        index_ = n->count - 1U;
      }
      return *this;
    }
    RELOCO_UNSAFE("node_ is a live node of the tree this iterator borrows (begin() and find() are "
                  "RELOCO_LIFETIMEBOUND), and the tree cannot change while the borrow lives; child index_ of an "
                  "internal node is live, and every leaf of a non-empty tree holds an element") {
      if (!node_->leaf) {

        const node *n = static_cast<const internal *>(node_)->children[index_];
        while (!n->leaf) {

          n = static_cast<const internal *>(n)->children[n->count];
        }
        node_ = n;
        index_ = n->count - 1U;
        return *this;
      }
    }
    while (index_ == 0) {
      RELOCO_UNSAFE(
          "node_ is a live node of the tree this iterator borrows (begin() and find() are RELOCO_LIFETIMEBOUND), and "
          "the tree cannot change while the borrow lives; reading its parent link is a read of a live node") {
        RELOCO_ASSERT(node_->parent != nullptr, "decrementing begin() of a B-tree");
      }
      RELOCO_UNSAFE(
          "node_ is a live node of the tree this iterator borrows (begin() and find() are RELOCO_LIFETIMEBOUND), and "
          "the tree cannot change while the borrow lives; the parent of a live non-root node is live") {
        index_ = node_->parent_index;
        node_ = node_->parent;
      }
    }
    --index_;
    return *this;
  }
  btree_const_iterator operator--(int) noexcept {
    btree_const_iterator old = *this;
    --*this;
    return old;
  }

  [[nodiscard]] friend bool operator==(const btree_const_iterator &a, const btree_const_iterator &b) noexcept {
    return a.node_ == b.node_ && a.index_ == b.index_;
  }
  [[nodiscard]] friend bool operator!=(const btree_const_iterator &a, const btree_const_iterator &b) noexcept {
    return !(a == b);
  }

private:
  template <typename, typename, typename, std::size_t> friend class btree_base;
  const node *node_{nullptr};
  std::size_t index_{0};
  const node *root_{nullptr};
};

template <typename T, typename Compare, typename KeyOf, std::size_t B = btree_default_degree<T>()>
class RELOCO_OWNER RELOCO_EXPORT btree_base {
  static_assert(B >= 2 && 2 * B <= 0xFFFF, "B-tree minimum degree out of range");
  static_assert(std::is_nothrow_move_constructible_v<T>,
                "B-tree elements move between nodes: they need a noexcept move constructor");

  using node = btree_node<T, B>;
  using internal = btree_internal_node<T, B>;
  static constexpr std::size_t capacity = node::capacity;

public:
  using value_type = T;
  using key_type = std::decay_t<decltype(KeyOf{}(std::declval<const value_type &>()))>;
  using size_type = std::size_t;
  using difference_type = std::ptrdiff_t;
  using const_reference = const value_type &;
  using const_pointer = const value_type *;
  using const_iterator = btree_const_iterator<T, B>;

  /** @brief Elements per node at most (`2B - 1`). */
  static constexpr std::size_t node_capacity = capacity;

  constexpr btree_base() noexcept = default;
  constexpr explicit btree_base(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept : alloc_(alloc) {}
  ~btree_base() { clear(); }

  btree_base(const btree_base &) = delete;
  btree_base &operator=(const btree_base &) = delete;

  btree_base(btree_base &&other) noexcept
      : root_(std::exchange(other.root_, nullptr)), size_(std::exchange(other.size_, 0)), alloc_(other.alloc_),
        comp_(std::move(other.comp_)) {}

  btree_base &operator=(btree_base &&other) noexcept {
    if (this != &other) {
      clear();
      root_ = std::exchange(other.root_, nullptr);
      size_ = std::exchange(other.size_, 0);
      alloc_ = other.alloc_;
      comp_ = std::move(other.comp_);
    }
    return *this;
  }

  [[nodiscard]] static result<btree_base> try_allocate(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept {
    return btree_base(alloc);
  }
  [[nodiscard]] static result<btree_base> try_create() noexcept { return try_allocate(default_allocator()); }

  /**
   * @brief Deep copy with @p alloc: copies the node structure as is, in O(n), with no comparisons. On failure the
   * partial copy is destroyed and the error returned.
   */
  [[nodiscard]] result<btree_base> try_clone(allocator_ref alloc RELOCO_LIFETIMEBOUND) const noexcept {
    btree_base copy(alloc);
    copy.comp_ = comp_;
    if (root_ == nullptr) {
      return copy;
    }
    auto root_copy = copy.try_copy_node(root_, nullptr, 0);
    if (!root_copy) {
      return reloco::unexpected(root_copy.error());
    }
    copy.root_ = *root_copy;
    // Depth first, with parent links: after child i of a node comes child i + 1, then the parent's next child.
    const node *src = root_;
    node *dst = copy.root_;
    std::size_t next_child = 0;
    while (src != nullptr) {
      RELOCO_UNSAFE(
          "src walks the source tree, which this const member borrows (every node reachable from root_ is live and "
          "owned by this tree, a non-leaf node is an internal node whose first count + 1 children are live, and a "
          "node's first count slots hold live elements); dst is the copy's matching node, built just before") {
        if (!src->leaf && next_child <= src->count) {
          const node *src_child = child_of(src, next_child);
          auto child_copy = copy.try_copy_node(src_child, dst, next_child);
          if (!child_copy) {
            return reloco::unexpected(child_copy.error()); // `copy` tears down what was built
          }
          src = src_child;
          dst = *child_copy;
          next_child = 0;
          continue;
        }
        next_child = src->parent_index + 1U;
        src = src->parent;
        dst = dst->parent;
      }
    }
    copy.size_ = size_;
    return copy;
  }

  [[nodiscard]] result<btree_base> try_clone() const noexcept { return try_clone(alloc_); }

  [[nodiscard]] allocator_ref get_allocator() const noexcept { return alloc_; }
  [[nodiscard]] size_type size() const noexcept { return size_; }
  [[nodiscard]] bool empty() const noexcept { return size_ == 0; }

  /// @brief Levels of nodes (0 when empty). Every leaf is at the same depth.
  [[nodiscard]] size_type height() const noexcept {
    size_type h = 0;
    RELOCO_UNSAFE("every node reachable from root_ is live and owned by this tree, a non-leaf node is an internal node "
                  "whose first count + 1 children are live, and a node's first count slots hold live elements") {
      for (const node *n = root_; n != nullptr; n = n->leaf ? nullptr : child_of(n, 0)) {
        ++h;
      }
    }
    return h;
  }

  /** @brief Destroys every element and frees every node, without recursion. */
  void clear() noexcept {
    node *n = root_;
    bool descend = true;
    while (n != nullptr) {
      if (descend) {
        RELOCO_UNSAFE(
            "every node reachable from root_ is live and owned by this tree, a non-leaf node is an internal node whose "
            "first count + 1 children are live, and a node's first count slots hold live elements; clear builds no new "
            "links, so the first missing child ends a partly built tree (see try_clone)") {
          while (!n->leaf && child_of(n, 0) != nullptr) {
            n = child_of(n, 0);
          }
        }
      }
      RELOCO_UNSAFE("every node reachable from root_ is live and owned by this tree, a non-leaf node is an internal "
                    "node whose first count + 1 children are live, and a node's first count slots hold live elements; "
                    "n is destroyed only after its children, and its parent link is read before") {
        node *parent = n->parent;
        const std::size_t index = n->parent_index;
        destroy_node(n);
        if (parent == nullptr) {
          break;
        }
        // Children are built in order (see try_clone), so the first missing one ends the list.
        if (index + 1U <= parent->count && child_of(parent, index + 1U) != nullptr) {
          n = child_of(parent, index + 1U);
          descend = true;
        } else {
          n = parent;
          descend = false;
        }
      }
    }
    root_ = nullptr;
    size_ = 0;
  }

  /**
   * @brief Inserts @p value in key order. `error::already_exists` if an element with an equivalent key is present,
   * or the allocator's error; on failure the tree is unchanged. The reference stays valid until the next insertion
   * or removal.
   */
  [[nodiscard]] result<value_type &>
  try_insert(value_type value) & noexcept RELOCO_LIFETIMEBOUND {
    auto plan = prepare_insert(KeyOf{}(value));
    if (!plan) {
      return reloco::unexpected(plan.error());
    }
    return commit_insert(*plan, std::move(value));
  }

  template <typename Key> [[nodiscard]] bool contains(const Key &key) const noexcept {
    return find(key).node_ != nullptr;
  }

  template <typename Key>
  [[nodiscard]] result<const value_type &>
  try_find(const Key &key) const & noexcept RELOCO_LIFETIMEBOUND {
    const const_iterator it = find(key);
    if (it.node_ == nullptr) {
      return reloco::unexpected(error::not_found);
    }
    return *it;
  }

  /** @brief Removes the element with @p key; `error::not_found` if there is none. Never allocates. */
  template <typename Key> [[nodiscard]] result<void> try_remove(const Key &key) & noexcept {
    const const_iterator it = find(key);
    if (it.node_ == nullptr) {
      return reloco::unexpected(error::not_found);
    }
    const auto index = it.index_;
    node *n = nullptr;
    RELOCO_UNSAFE("the found node as a raw pointer of this tree (Rust's NonNull): the tree is held exclusively, and "
                  "remove_at is the only use") {
      n = mutable_node(it.node_);
    }
    static_cast<void>(remove_at(n, index));
    return {};
  }

  [[nodiscard]] result<const value_type &> try_first() const & noexcept RELOCO_LIFETIMEBOUND {
    if (root_ == nullptr) {
      return reloco::unexpected(error::container_empty);
    }
    return *begin();
  }

  [[nodiscard]] result<const value_type &> try_last() const & noexcept RELOCO_LIFETIMEBOUND {
    if (root_ == nullptr) {
      return reloco::unexpected(error::container_empty);
    }
    return *std::prev(end());
  }

  auto try_first() const && = delete;
  auto try_last() const && = delete;

  [[nodiscard]] result<value_type> try_pop_first() & noexcept {
    if (root_ == nullptr) {
      return reloco::unexpected(error::container_empty);
    }
    node *n = root_;
    RELOCO_UNSAFE("the tree is not empty (checked above), and every node reachable from root_ is live and owned by "
                  "this tree, a non-leaf node is an internal node whose first count + 1 children are live, and a "
                  "node's first count slots hold live elements") {
      while (!n->leaf) {
        n = child_of(n, 0);
      }
    }
    return remove_at(n, 0);
  }

  [[nodiscard]] result<value_type> try_pop_last() & noexcept {
    if (root_ == nullptr) {
      return reloco::unexpected(error::container_empty);
    }
    node *n = root_;
    RELOCO_UNSAFE("the tree is not empty (checked above), and every node reachable from root_ is live and owned by "
                  "this tree, a non-leaf node is an internal node whose first count + 1 children are live, and a "
                  "node's first count slots hold live elements; the rightmost leaf holds at least one element") {
      while (!n->leaf) {
        n = child_of(n, n->count);
      }
      return remove_at(n, n->count - 1U);
    }
  }

  /** @brief First element whose key is not less than @p key, or `end()`. */
  template <typename Key>
  [[nodiscard]] const_iterator lower_bound(const Key &key) const & noexcept RELOCO_LIFETIMEBOUND {
    const_iterator best = end();
    for (const node *n = root_; n != nullptr;) {
      const std::size_t i = lower_index(n, key);
      RELOCO_UNSAFE("every node reachable from root_ is live and owned by this tree, a non-leaf node is an internal "
                    "node whose first count + 1 children are live, and a node's first count slots hold live elements") {
        if (i < n->count) {
          best = const_iterator(n, i, root_);
          if (!comp_(key, key_at(n, i))) {
            break; // equal: nothing smaller can follow
          }
        }
        n = n->leaf ? nullptr : child_of(n, i);
      }
    }
    return best;
  }

  /** @brief First element whose key is greater than @p key, or `end()`. */
  template <typename Key>
  [[nodiscard]] const_iterator upper_bound(const Key &key) const & noexcept RELOCO_LIFETIMEBOUND {
    const_iterator best = end();
    for (const node *n = root_; n != nullptr;) {
      const std::size_t i = upper_index(n, key);
      RELOCO_UNSAFE("every node reachable from root_ is live and owned by this tree, a non-leaf node is an internal "
                    "node whose first count + 1 children are live, and a node's first count slots hold live elements") {
        if (i < n->count) {
          best = const_iterator(n, i, root_);
        }
        n = n->leaf ? nullptr : child_of(n, i);
      }
    }
    return best;
  }

  template <typename Key> auto lower_bound(const Key &) const && = delete;
  template <typename Key> auto upper_bound(const Key &) const && = delete;

  /** @brief A `[begin(), end())` pair of iterators; what `range()` returns. */
  class RELOCO_POINTER const_range {
  public:
    const_range(const_iterator first, const_iterator last) noexcept : first_(first), last_(last) {}
    [[nodiscard]] const_iterator begin() const noexcept { return first_; }
    [[nodiscard]] const_iterator end() const noexcept { return last_; }
    [[nodiscard]] bool empty() const noexcept { return first_ == last_; }

  private:
    const_iterator first_;
    const_iterator last_;
  };

  /**
   * @brief The elements whose keys lie inside @p bounds (any `reloco::range`-family type), in key order, found in
   * O(log n) plus the length of the range. A backwards range is empty.
   */
  template <typename R> [[nodiscard]] const_range range(const R &bounds) const & noexcept RELOCO_LIFETIMEBOUND {
    static_assert(is_range_bounds_v<R>, "B-tree range() requires a reloco::range-family bound");
    const_iterator first = begin();
    if constexpr (range_has_start<R>::value) {
      first = lower_bound(bounds.start);
    }
    const_iterator last = end();
    if constexpr (range_has_end<R>::value) {
      last = range_end_inclusive<R>::value ? upper_bound(bounds.end) : lower_bound(bounds.end);
    }
    const KeyOf key_of{};
    if (first == end()) {
      last = end();
    } else if (last != end() && comp_(key_of(*last), key_of(*first))) {
      first = last;
    }
    return const_range(first, last);
  }

  template <typename R> auto range(const R &) const && = delete;

  [[nodiscard]] const_iterator begin() const & noexcept RELOCO_LIFETIMEBOUND {
    if (root_ == nullptr) {
      return end();
    }
    const node *n = root_;
    RELOCO_UNSAFE("root_ is not null here, and every node reachable from root_ is live and owned by this tree, a "
                  "non-leaf node is an internal node whose first count + 1 children are live, and a node's first count "
                  "slots hold live elements") {
      while (!n->leaf) {
        n = child_of(n, 0);
      }
    }
    return const_iterator(n, 0, root_);
  }
  [[nodiscard]] const_iterator end() const & noexcept RELOCO_LIFETIMEBOUND { return const_iterator(nullptr, 0, root_); }
  [[nodiscard]] const_iterator cbegin() const & noexcept RELOCO_LIFETIMEBOUND { return begin(); }
  [[nodiscard]] const_iterator cend() const & noexcept RELOCO_LIFETIMEBOUND { return end(); }

  auto begin() const && = delete;
  auto end() const && = delete;
  auto cbegin() const && = delete;
  auto cend() const && = delete;

  template <typename Fn> void for_each(Fn &&fn) const {
    for (const auto &value : *this) {
      fn(value);
    }
  }

  /** @brief Keeps only the elements for which @p pred(const value_type &) is true. O(log n) per removal. */
  template <typename Pred> void retain(Pred &&pred) & noexcept {
    const KeyOf key_of{};
    const_iterator it = begin();
    while (it != end()) {
      if (pred(*it)) {
        ++it;
        continue;
      }
      // Removal moves elements around; find the successor again by the removed element's key.
      const auto index = it.index_;
      node *n = nullptr;
      RELOCO_UNSAFE("the current node as a raw pointer of this tree (Rust's NonNull): the tree is held exclusively, "
                    "and it is found again by key after the removal") {
        n = mutable_node(it.node_);
      }
      const value_type removed = remove_at(n, index);
      it = upper_bound(key_of(removed));
    }
  }

  /**
   * @brief Moves every element of @p other into `*this`, smallest first; on equal keys @p other's element replaces
   * this one's (Rust `BTreeMap::append`). Fails only if a node cannot be allocated: elements moved so far stay
   * moved, the rest stay in @p other, both trees valid.
   */
  [[nodiscard]] result<void> try_append(btree_base &other) & noexcept {
    const KeyOf key_of{};
    while (other.root_ != nullptr) {
      node *first = other.root_;
      RELOCO_UNSAFE(
          "first is a live node of other (every node reachable from root_ is live and owned by this tree, a non-leaf "
          "node is an internal node whose first count + 1 children are live, and a node's first count slots hold live "
          "elements); existing is a live position in this tree, found just above, whose slot holds a live T") {
        while (!first->leaf) {
          first = child_of(first, 0);
        }
        const const_iterator existing = find(key_of(*slot(first, 0)));
        if (existing.node_ != nullptr) {
          value_type moved = other.remove_at(first, 0);
          node *n = mutable_node(existing.node_);
          slot(n, existing.index_)->~T();
          ::new (static_cast<void *>(slot(n, existing.index_))) T(std::move(moved));
          continue;
        }
        auto plan = prepare_insert(key_of(*slot(first, 0)));
        if (!plan) {
          return reloco::unexpected(plan.error());
        }
        static_cast<void>(commit_insert(*plan, other.remove_at(first, 0)));
      }
    }
    return {};
  }

  [[nodiscard]] bool is_subset(const btree_base &other) const noexcept {
    const KeyOf key_of{};
    auto it = begin();
    auto other_it = other.begin();
    while (it != end()) {
      while (other_it != other.end() && comp_(key_of(*other_it), key_of(*it))) {
        ++other_it;
      }
      if (other_it == other.end() || comp_(key_of(*it), key_of(*other_it))) {
        return false;
      }
      ++it;
      ++other_it;
    }
    return true;
  }

  [[nodiscard]] bool is_superset(const btree_base &other) const noexcept { return other.is_subset(*this); }

  [[nodiscard]] bool is_disjoint(const btree_base &other) const noexcept {
    const KeyOf key_of{};
    auto it = begin();
    auto other_it = other.begin();
    while (it != end() && other_it != other.end()) {
      if (comp_(key_of(*it), key_of(*other_it))) {
        ++it;
      } else if (comp_(key_of(*other_it), key_of(*it))) {
        ++other_it;
      } else {
        return false;
      }
    }
    return true;
  }

private:
  /** @brief Nodes allocated ahead of an insertion, chained through `parent`. */
  struct insert_plan {
    node *spare_leaves{nullptr};
    node *spare_internals{nullptr};
  };

  node *root_{nullptr};
  size_type size_{0};
  allocator_ref alloc_{default_allocator()};
  Compare comp_{};

  // ---- node access ----

  static T *slot(node *n RELOCO_LIFETIMEBOUND, std::size_t i) noexcept {
    RELOCO_UNSAFE("private: every caller passes a live node of this tree and i below capacity; the slot holds a T "
                  "exactly when i < count") {
      return std::launder(reinterpret_cast<T *>(n->storage) + i);
    }
  }
  static const T *slot(const node *n RELOCO_LIFETIMEBOUND, std::size_t i) noexcept {
    RELOCO_UNSAFE("private: every caller passes a live node of this tree and i below capacity; the slot holds a T "
                  "exactly when i < count") {
      return std::launder(reinterpret_cast<const T *>(n->storage) + i);
    }
  }
  static node *child_of(node *n RELOCO_LIFETIMEBOUND, std::size_t i) noexcept {
    RELOCO_UNSAFE("private: every caller passes a live internal node (its leaf flag is false) and i at most count") {
      return static_cast<internal *>(n)->children[i];
    }
  }
  static const node *child_of(const node *n RELOCO_LIFETIMEBOUND, std::size_t i) noexcept {

    RELOCO_UNSAFE("private: every caller passes a live internal node (its leaf flag is false) and i at most count") {
      return static_cast<const internal *>(n)->children[i];
    }
  }
  static void set_child(node *n RELOCO_LIFETIME_CAPTURE_BY(c), std::size_t i, node *c) noexcept {

    RELOCO_UNSAFE(
        "private: every caller passes a live internal node, i at most count + 1 (below 2 * B), and a live child c") {
      static_cast<internal *>(n)->children[i] = c;

      c->parent = n;
      c->parent_index = static_cast<std::uint16_t>(i);
    }
  }
  /** @brief The tree owns its nodes; iterators only carry const pointers to them. */
  static node *mutable_node(const node *n RELOCO_LIFETIMEBOUND) noexcept {
    // The node belongs to this (non-const) tree
    RELOCO_UNSAFE("private: every node reached through a const iterator of this tree was allocated mutable by "
                  "allocate_node, and the caller holds the tree exclusively") {
      return const_cast<node *>(n);
    }
  }
  static decltype(auto) key_at(const node *n RELOCO_LIFETIMEBOUND, std::size_t i) noexcept {
    RELOCO_UNSAFE("private: every caller passes a live node and i < count, so the slot holds a live T") {
      return KeyOf{}(*slot(n, i));
    }
  }

  /** @brief Moves element @p sj of @p src into empty slot @p dj of @p dst. */
  static void move_element(node *dst, std::size_t dj, node *src, std::size_t sj) noexcept {
    RELOCO_UNSAFE("private: callers pass a live source slot (sj < its count) and a destination slot holding no T (dj "
                  "below capacity)") {
      ::new (static_cast<void *>(slot(dst, dj))) T(std::move(*slot(src, sj)));
    }
    RELOCO_UNSAFE("private: the slot was live and its value has just been moved out") { slot(src, sj)->~T(); }
  }

  template <typename Key> std::size_t lower_index(const node *n, const Key &key) const noexcept {
    std::size_t lo = 0;
    RELOCO_UNSAFE("n is a live node of this tree, and every index below count holds a live T") {
      std::size_t hi = n->count;
      while (lo < hi) {
        const std::size_t mid = lo + (hi - lo) / 2;
        if (comp_(key_at(n, mid), key)) {
          lo = mid + 1;
        } else {
          hi = mid;
        }
      }
      return lo;
    }
  }

  template <typename Key> std::size_t upper_index(const node *n, const Key &key) const noexcept {
    std::size_t lo = 0;
    RELOCO_UNSAFE("n is a live node of this tree, and every index below count holds a live T") {
      std::size_t hi = n->count;
      while (lo < hi) {
        const std::size_t mid = lo + (hi - lo) / 2;
        if (comp_(key, key_at(n, mid))) {
          hi = mid;
        } else {
          lo = mid + 1;
        }
      }
      return lo;
    }
  }

  template <typename Key> const_iterator find(const Key &key) const noexcept RELOCO_LIFETIMEBOUND {
    for (const node *n = root_; n != nullptr;) {
      const std::size_t i = lower_index(n, key);
      RELOCO_UNSAFE("every node reachable from root_ is live and owned by this tree, a non-leaf node is an internal "
                    "node whose first count + 1 children are live, and a node's first count slots hold live elements") {
        if (i < n->count && !comp_(key, key_at(n, i))) {
          return const_iterator(n, i, root_);
        }
        n = n->leaf ? nullptr : child_of(n, i);
      }
    }
    return end();
  }

  // ---- allocation ----

  result<node *> allocate_node(bool leaf) noexcept {
    const std::size_t bytes = leaf ? sizeof(node) : sizeof(internal);
    RELOCO_UNSAFE("the block has room and alignment for the node type it is built as, and the node is freed by "
                  "free_node with the same size") {
      auto block = alloc_.allocate(bytes, leaf ? alignof(node) : alignof(internal));
      if (!block) {
        return reloco::unexpected(block.error());
      }
      node *n = leaf ? ::new (block->ptr) node : static_cast<node *>(::new (block->ptr) internal);
      n->leaf = leaf;
      return n;
    }
  }

  void free_node(node *n) noexcept {
    RELOCO_UNSAFE("n was allocated by allocate_node as the type its leaf flag names, through the same allocator, with "
                  "the size freed here") {
      if (n->leaf) {
        n->~node();
        alloc_.deallocate(n, sizeof(node));
      } else {
        static_cast<internal *>(n)->~internal();
        alloc_.deallocate(n, sizeof(internal));
      }
    }
  }

  void destroy_node(node *n) noexcept {
    RELOCO_UNSAFE("n is a live node, and its first count slots hold live elements") {
      for (std::size_t i = 0; i < n->count; ++i) {
        slot(n, i)->~T();
      }
    }
    free_node(n);
  }

  void free_list(node *&list) noexcept {
    while (list != nullptr) {
      RELOCO_UNSAFE("list is a chain of spare nodes, linked through parent, each allocated by allocate_node and not in "
                    "the tree") {
        node *next = list->parent;
        free_node(list);
        list = next;
      }
    }
  }

  void free_spares(insert_plan &plan) noexcept {
    free_list(plan.spare_leaves);
    free_list(plan.spare_internals);
  }

  static node *take_spare(node *&list) noexcept {
    RELOCO_ASSERT(list != nullptr, "B-tree insertion used more nodes than it allocated");
    node *n = list;
    RELOCO_UNSAFE("list is not null (asserted above) and points at a spare node allocated by allocate_node") {
      list = n->parent;
      n->parent = nullptr;
      n->parent_index = 0;
      n->count = 0;
    }
    return n;
  }

  /** @brief A copy of @p src's elements, attached as child @p index of @p parent (or as a root). */
  result<node *> try_copy_node(const node *src, node *parent, std::size_t index) noexcept {
    RELOCO_UNSAFE("src is a live node of the source tree; n is the node just allocated, whose slots are filled in "
                  "order up to src->count") {
      auto made = allocate_node(src->leaf);
      if (!made) {
        return reloco::unexpected(made.error());
      }
      node *n = *made;
      if (parent != nullptr) {
        set_child(parent, index, n);
      }
      for (std::size_t i = 0; i < src->count; ++i) {

        auto copied = construction_helpers::try_clone_at(alloc_, slot(n, i), *slot(src, i));
        if (!copied) {
          if (parent == nullptr) {
            destroy_node(n); // not linked anywhere yet
          }
          return reloco::unexpected(copied.error());
        }
        ++n->count;
      }
      return n;
    }
  }

  // ---- insertion ----

  /** @brief Checks @p key is absent and allocates every node the insertion will need. Changes nothing else. */
  template <typename Key> result<insert_plan> prepare_insert(const Key &key) noexcept {
    std::size_t leaves = 0;
    std::size_t internals = 0;
    if (root_ == nullptr) {
      leaves = 1;
    } else {
      RELOCO_UNSAFE("root_ is not null here, and every node reachable from root_ is live and owned by this tree, a "
                    "non-leaf node is an internal node whose first count + 1 children are live, and a node's first "
                    "count slots hold live elements") {
        if (root_->count == capacity) {
          ++internals; // a new root
        }
      }
      for (const node *n = root_; n != nullptr;) {
        const std::size_t i = lower_index(n, key);
        RELOCO_UNSAFE(
            "every node reachable from root_ is live and owned by this tree, a non-leaf node is an internal node whose "
            "first count + 1 children are live, and a node's first count slots hold live elements") {
          if (i < n->count && !comp_(key, key_at(n, i))) {
            return reloco::unexpected(error::already_exists);
          }
          if (n->count == capacity) {
            ++(n->leaf ? leaves : internals);
          }
          n = n->leaf ? nullptr : child_of(n, i);
        }
      }
    }
    insert_plan plan;
    for (std::size_t i = 0; i < leaves + internals; ++i) {
      const bool leaf = i < leaves;
      auto made = allocate_node(leaf);
      if (!made) {
        free_spares(plan);
        return reloco::unexpected(made.error());
      }
      node *&list = leaf ? plan.spare_leaves : plan.spare_internals;
      RELOCO_UNSAFE("made holds a node just allocated, not yet in any list") { (*made)->parent = list; }
      list = *made;
    }
    return plan;
  }

  /** @brief Inserts @p value using the nodes in @p plan; cannot fail. */
  value_type &commit_insert(insert_plan &plan, value_type &&value) noexcept RELOCO_LIFETIMEBOUND {
    const KeyOf key_of{};
    RELOCO_UNSAFE("the plan reserved a spare node for each split it counted, and every node reachable from root_ is "
                  "live and owned by this tree, a non-leaf node is an internal node whose first count + 1 children are "
                  "live, and a node's first count slots hold live elements") {
      if (root_ == nullptr) {
        root_ = take_spare(plan.spare_leaves);
        root_->leaf = true;
      } else if (root_->count == capacity) {
        node *new_root = take_spare(plan.spare_internals);
        new_root->leaf = false;
        set_child(new_root, 0, root_);
        root_ = new_root;
        split_child(plan, new_root, 0);
      }
    }
    node *n = root_;
    for (;;) {
      std::size_t i = lower_index(n, key_of(value));
      RELOCO_UNSAFE(
          "the plan reserved a spare node for each split it counted, and every node reachable from root_ is live and "
          "owned by this tree, a non-leaf node is an internal node whose first count + 1 children are live, and a "
          "node's first count slots hold live elements; the leaf has room, as every full node on the path was split") {
        if (n->leaf) {

          for (std::size_t j = n->count; j > i; --j) {
            move_element(n, j, n, j - 1U);
          }

          ::new (static_cast<void *>(slot(n, i))) T(std::move(value));
          ++n->count;
          ++size_;
          RELOCO_ASSERT(plan.spare_leaves == nullptr && plan.spare_internals == nullptr,
                        "B-tree insertion allocated more nodes than it used");
          return *slot(n, i);
        }
        if (child_of(n, i)->count == capacity) {
          split_child(plan, n, i);
          if (comp_(key_at(n, i), key_of(value))) {
            ++i;
          }
        }
      }
      n = child_of(n, i);
    }
  }

  /** @brief Splits full child @p i of @p parent around its median, which moves up into @p parent. */
  void split_child(insert_plan &plan, node *parent, std::size_t i) noexcept {
    node *full = child_of(parent, i);
    RELOCO_UNSAFE("full is a live full child of parent, and the plan reserved a spare node of its kind; every node "
                  "reachable from root_ is live and owned by this tree, a non-leaf node is an internal node whose "
                  "first count + 1 children are live, and a node's first count slots hold live elements") {
      node *right = take_spare(full->leaf ? plan.spare_leaves : plan.spare_internals);
      right->leaf = full->leaf;
      for (std::size_t j = 0; j < B - 1; ++j) {
        move_element(right, j, full, j + B);
      }
      if (!full->leaf) {
        for (std::size_t j = 0; j < B; ++j) {
          set_child(right, j, child_of(full, j + B));
        }
      }
      right->count = static_cast<std::uint16_t>(B - 1);
      for (std::size_t j = parent->count; j > i; --j) {
        move_element(parent, j, parent, j - 1U);
      }
      for (std::size_t j = parent->count + 1U; j > i + 1U; --j) {
        set_child(parent, j, child_of(parent, j - 1U));
      }
      move_element(parent, i, full, B - 1);
      set_child(parent, i + 1U, right);
      full->count = static_cast<std::uint16_t>(B - 1);
      ++parent->count;
    }
  }

  // ---- removal ----

  /** @brief Removes element @p i of @p n and returns it, rebalancing upwards. */
  value_type remove_at(node *n, std::size_t i) noexcept {
    RELOCO_UNSAFE("n is a live node of this tree and i < n->count; every node reachable from root_ is live and owned "
                  "by this tree, a non-leaf node is an internal node whose first count + 1 children are live, and a "
                  "node's first count slots hold live elements") {
      value_type out(std::move(*slot(n, i)));
      slot(n, i)->~T();
      if (!n->leaf) {
        // Replace it with its predecessor, the last element of the rightmost leaf on its left.
        node *leaf = child_of(n, i);

        while (!leaf->leaf) {
          leaf = child_of(leaf, leaf->count);
        }
        move_element(n, i, leaf, leaf->count - 1U);
        --leaf->count;

        n = leaf;
      } else {

        for (std::size_t j = i + 1U; j < n->count; ++j) {
          move_element(n, j - 1U, n, j);
        }
        --n->count;
      }
      --size_;
      rebalance(n);
      return out;
    }
  }

  void rebalance(node *n) noexcept {
    RELOCO_UNSAFE("every node reachable from root_ is live and owned by this tree, a non-leaf node is an internal node "
                  "whose first count + 1 children are live, and a node's first count slots hold live elements; a "
                  "non-root node has a live parent, and its siblings at k - 1 and k + 1 exist when k is in range") {
      while (n != root_ && n->count < B - 1) {

        node *parent = n->parent;
        const std::size_t k = n->parent_index;
        if (k > 0 && child_of(parent, k - 1U)->count >= B) {
          rotate_right(parent, k - 1U);
          return;
        }
        if (k < parent->count && child_of(parent, k + 1U)->count >= B) {
          rotate_left(parent, k);
          return;
        }
        merge(parent, k < parent->count ? k : k - 1U);
        n = parent;
      }
      if (root_->count == 0) {
        node *old = root_;
        root_ = old->leaf ? nullptr : child_of(old, 0);
        if (root_ != nullptr) {

          root_->parent = nullptr;
          root_->parent_index = 0;
        }
        free_node(old);
      }
    }
  }

  /** @brief Moves one element from child @p k of @p parent, through the parent, into child `k + 1`. */
  void rotate_right(node *parent, std::size_t k) noexcept {
    node *left = child_of(parent, k);
    node *right = child_of(parent, k + 1U);
    RELOCO_UNSAFE("left and right are live adjacent children of parent, and right has room for one more element (it is "
                  "below B - 1)") {
      for (std::size_t j = right->count; j > 0; --j) {
        move_element(right, j, right, j - 1U);
      }
      if (!right->leaf) {

        for (std::size_t j = right->count + 1U; j > 0; --j) {
          set_child(right, j, child_of(right, j - 1U));
        }
        set_child(right, 0, child_of(left, left->count));
      }
    }
    move_element(right, 0, parent, k);
    RELOCO_UNSAFE("left holds at least B elements (checked by the caller), so it can give one, and parent slot k is "
                  "free after the move above") {
      move_element(parent, k, left, left->count - 1U);
      --left->count;
      ++right->count;
    }
  }

  /** @brief Moves one element from child `k + 1` of @p parent, through the parent, into child @p k. */
  void rotate_left(node *parent, std::size_t k) noexcept {
    node *left = child_of(parent, k);
    node *right = child_of(parent, k + 1U);
    RELOCO_UNSAFE("left is below B - 1 elements, so it has room, and parent slot k holds a live T") {
      move_element(left, left->count, parent, k);
    }
    move_element(parent, k, right, 0);
    RELOCO_UNSAFE(
        "right holds at least B elements (checked by the caller), and its first slot was moved out just above") {
      if (!left->leaf) {

        set_child(left, left->count + 1U, child_of(right, 0));
        for (std::size_t j = 0; j < right->count; ++j) {
          set_child(right, j, child_of(right, j + 1U));
        }
      }
      for (std::size_t j = 1; j < right->count; ++j) {
        move_element(right, j - 1U, right, j);
      }
      ++left->count;
      --right->count;
    }
  }

  /** @brief Merges child `k + 1` of @p parent and the element between them into child @p k. */
  void merge(node *parent, std::size_t k) noexcept {
    node *left = child_of(parent, k);
    node *right = child_of(parent, k + 1U);
    RELOCO_UNSAFE("left and right are adjacent live children with at most 2 * B - 2 elements together, so the merge "
                  "fits in left") {
      const std::size_t base = left->count;
      move_element(left, base, parent, k);
      for (std::size_t j = 0; j < right->count; ++j) {
        move_element(left, base + 1U + j, right, j);
      }
      if (!left->leaf) {

        for (std::size_t j = 0; j <= right->count; ++j) {
          set_child(left, base + 1U + j, child_of(right, j));
        }
      }
      left->count = static_cast<std::uint16_t>(base + 1U + right->count);
      for (std::size_t j = k + 1U; j < parent->count; ++j) {
        move_element(parent, j - 1U, parent, j);
      }
      for (std::size_t j = k + 2U; j <= parent->count; ++j) {
        set_child(parent, j - 1U, child_of(parent, j));
      }
      --parent->count;
      right->count = 0;
      free_node(right);
    }
  }
};

} // namespace reloco::detail
