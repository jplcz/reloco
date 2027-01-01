// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file tree_base.hpp
 * @brief `tree_base<T, Compare, KeyOf>`: a basic, unbalanced, node-based
 * binary search tree engine, allocator-managed only (no inline/embedded
 * storage variant -- every node is one `allocator_ref`-owned allocation via
 * `node_base`, unlike `vector_base.hpp`'s `unowned`/`inline`/`sso`/`outline`
 * storage policies).
 *
 * Node memory layout and allocation are fully type-erased, reused as-is
 * from `node_base.hpp` (single `[header][payload]` allocation per node) and
 * `type_metadata.hpp` (`metadata_for<T>`, for the payload's runtime size/
 * alignment). The tree *algorithm* itself -- comparison-driven insert/find/
 * erase, in-order traversal -- is **not** further type-erased: like
 * `flat_container_base.hpp` (see that file's doc comment and the "is it
 * worth writing a type erased flat container base?" analysis it resulted
 * from), `Compare`/`KeyOf` are ordinary template parameters here, not
 * function pointers behind a `void*` boundary, so every comparison on the
 * `O(log n)` insert/find/erase hot path can still be inlined by the
 * compiler. `tree_base<T, Compare, KeyOf>` is therefore a template
 * instantiated per `(T, Compare, KeyOf)`, exactly like
 * `flat_container_base<Storage, Compare, KeyOf>`.
 *
 * Deletion uses the classic CLRS "transplant" technique: a node being
 * erased with two children is not "replaced" by copying its in-order
 * successor's *value* into it (which would require `T` to be move- or
 * copy-assignable, a requirement reloco's other containers don't otherwise
 * impose) -- instead the successor node itself is relinked into the erased
 * node's position, and only the erased node's payload is destroyed. No `T`
 * value ever moves once constructed; only `node_header` pointers do.
 *
 * This is deliberately a *plain, unbalanced* BST: worst case (e.g.
 * inserting already-sorted input) degenerates to a linked list with
 * O(n) find/insert/erase. `node_header::aux` (see `node_base.hpp`) is
 * reserved precisely so a balancing policy (red-black colour, AVL balance
 * factor, ...) can be layered on top of this same node layout later
 * without changing it again; this file does not implement one yet.
 */

#include "../construction_helpers.hpp"
#include "../default_allocator.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../lifetime.hpp"
#include "../range.hpp"
#include "flat_container_base.hpp"
#include "node_base.hpp"
#include "type_operations.hpp"

#include <functional>
#include <iterator>
#include <new>
#include <type_traits>
#include <utility>

namespace reloco::detail {

// ---------------------------------------------------------------------------
// Structural BST navigation/relinking, shared by any future balancing
// policy: these only ever follow `parent`/`left`/`right` links, never touch
// a payload. Small enough (a handful of lines each) that out-of-lining them
// into a `.ipp` -- like the larger, allocator/`type_operations`-aware
// `bst_unlink`/`bst_clear` below -- would only add an extra call/return
// across translation units for no real code-size benefit.
// ---------------------------------------------------------------------------

RELOCO_UNSAFE("callers pass null or a node of a well-formed tree")
[[nodiscard]] inline const node_header *bst_leftmost(const node_header *node) noexcept {
  RELOCO_UNSAFE("callers pass null or a node of a well-formed tree") {
    if (!node)
      return nullptr;
    while (node->left)
      node = node->left;
    return node;
  }
}

RELOCO_UNSAFE("callers pass null or a node of a well-formed tree")
[[nodiscard]] inline node_header *bst_leftmost(node_header *node) noexcept {
  RELOCO_UNSAFE("callers pass null or a node of a well-formed tree") {
    return const_cast<node_header *>(bst_leftmost(static_cast<const node_header *>(node)));
  }
}

RELOCO_UNSAFE("callers pass null or a node of a well-formed tree")
[[nodiscard]] inline const node_header *bst_rightmost(const node_header *node) noexcept {
  RELOCO_UNSAFE("callers pass null or a node of a well-formed tree") {
    if (!node)
      return nullptr;
    while (node->right)
      node = node->right;
    return node;
  }
}

RELOCO_UNSAFE("callers pass null or a node of a well-formed tree")
[[nodiscard]] inline node_header *bst_rightmost(node_header *node) noexcept {
  RELOCO_UNSAFE("callers pass null or a node of a well-formed tree") {
    return const_cast<node_header *>(bst_rightmost(static_cast<const node_header *>(node)));
  }
}

RELOCO_UNSAFE("callers pass null or a node of a well-formed tree")
[[nodiscard]] inline const node_header *bst_successor(const node_header *node) noexcept {
  RELOCO_UNSAFE("callers pass null or a node of a well-formed tree") {
    if (!node)
      return nullptr;
    if (node->right)
      return bst_leftmost(node->right);
    const node_header *parent = node->parent();
    while (parent && node == parent->right) {
      node = parent;
      parent = parent->parent();
    }
    return parent;
  }
}

RELOCO_UNSAFE("callers pass null or a node of a well-formed tree")
[[nodiscard]] inline node_header *bst_successor(node_header *node) noexcept {
  RELOCO_UNSAFE("callers pass null or a node of a well-formed tree") {
    return const_cast<node_header *>(bst_successor(static_cast<const node_header *>(node)));
  }
}

RELOCO_UNSAFE("callers pass null or a node of a well-formed tree")
[[nodiscard]] inline const node_header *bst_predecessor(const node_header *node) noexcept {
  RELOCO_UNSAFE("callers pass null or a node of a well-formed tree") {
    if (!node)
      return nullptr;
    if (node->left)
      return bst_rightmost(node->left);
    const node_header *parent = node->parent();
    while (parent && node == parent->left) {
      node = parent;
      parent = parent->parent();
    }
    return parent;
  }
}

RELOCO_UNSAFE("callers pass null or a node of a well-formed tree")
[[nodiscard]] inline node_header *bst_predecessor(node_header *node) noexcept {
  RELOCO_UNSAFE("callers pass null or a node of a well-formed tree") {
    return const_cast<node_header *>(bst_predecessor(static_cast<const node_header *>(node)));
  }
}

/// @brief Replaces the subtree rooted at @p target (a child of @p root, or
/// @p root itself) with the subtree rooted at @p replacement (which may be
/// `nullptr`) -- CLRS's "transplant". Updates @p root itself when @p target
/// had no parent. Only relinks `parent`/`left`/`right`; never touches a
/// payload, so it is entirely `T`-independent.
RELOCO_UNSAFE("callers pass a node of the tree rooted at root, and null or a subtree to put in its place")
inline void bst_transplant(node_header *&root, node_header *target, node_header *replacement) noexcept {
  RELOCO_UNSAFE("callers pass a node of the tree rooted at root, and null or a subtree to put in its place") {
    if (!target->parent())
      root = replacement;
    else if (target == target->parent()->left)
      target->parent()->left = replacement;
    else
      target->parent()->right = replacement;
    if (replacement)
      replacement->set_parent(target->parent());
  }
}

/**
 * @brief Removes @p node from the tree rooted at @p root (CLRS deletion),
 * updating @p root if @p node was it. @p node is left fully unlinked but
 * otherwise untouched -- the caller still owns destroying its payload and
 * freeing it (see `bst_destroy_node`). Declared here, defined in
 * `tree_base.ipp`: this is genuine branchy logic (three deletion cases),
 * unlike the handful of one-line navigation helpers above.
 */
RELOCO_UNSAFE("callers pass a node linked in the tree rooted at root")
RELOCO_API void bst_unlink(node_header *&root, node_header *node) noexcept;

/**
 * @brief Destroys the payload at @p node (via @p ops's `destroy_one`, a
 * no-op when `nullptr`) and frees @p node's storage via `node_base`.
 * Declared here, defined in `tree_base.ipp`, since it is the one place
 * `tree_base<T, Compare, KeyOf>` needs `type_operations` at all -- routed
 * through the erased `destroy_one` rather than a compile-time `if
 * constexpr` specifically so this function itself stays non-template,
 * compiled once for the whole program instead of once per `(T, Compare,
 * KeyOf)`.
 */
RELOCO_FREES(3)
RELOCO_UNSAFE("callers pass an unlinked node that alloc allocated for type, holding a live payload; it is freed once")
RELOCO_API void bst_destroy_node(allocator_ref alloc, const type_metadata &type, const type_operations &ops,
                                 node_header *node) noexcept;

/**
 * @brief Destroys every node reachable from @p root and sets @p root to
 * `nullptr`, via the same allocation-free "rotate the left child up, then
 * delete the now-left-child-free root" iterative teardown used by
 * `bst_unlink`'s callers to avoid unbounded recursion depth on a
 * degenerate (linked-list-shaped) tree. Declared here, defined in
 * `tree_base.ipp`.
 */
RELOCO_FREES(0)
RELOCO_UNSAFE("callers pass the root of a well-formed tree whose nodes alloc allocated for type")
RELOCO_API void bst_clear(node_header *&root, allocator_ref alloc, const type_metadata &type,
                          const type_operations &ops) noexcept;

/**
 * @brief Bidirectional, read-only in-order iterator over a `tree_base<T,
 * Compare, KeyOf>`. Wraps a single `const node_header *`; incrementing/
 * decrementing walks to the in-order successor/predecessor via the
 * structural helpers above.
 */
template <typename T> class tree_const_iterator {
public:
  using iterator_category = std::bidirectional_iterator_tag;
  using value_type = T;
  using difference_type = std::ptrdiff_t;
  using pointer = const T *;
  using reference = const T &;

  constexpr tree_const_iterator() noexcept = default;

  /**
   * @brief Constructs an iterator positioned at @p node (`nullptr` for
   * `end()`). @p root is the tree's root, carried along purely so
   * `operator--` on an `end()` iterator can find the rightmost node
   * without a predecessor to walk up from -- `node_header` itself has no
   * way back to the tree once you have walked off its far edge.
   */
  RELOCO_UNSAFE("callers pass null or a node of the tree rooted at root, which outlives the iterator")
  constexpr tree_const_iterator(const node_header *node, const node_header *root) noexcept : node_(node), root_(root) {}

  [[nodiscard]] reference operator*() const noexcept {
    RELOCO_ASSERT(node_ != nullptr, "dereferencing a tree end() iterator");
    RELOCO_UNSAFE("node_ is null or a live node of the tree this iterator borrows (begin() and find() are "
                  "RELOCO_LIFETIMEBOUND); the tree cannot change while it lives; operator* asserts node_ is not null, "
                  "and a node's payload holds a live T") {
      return *std::launder(static_cast<const T *>(node_base::payload_of(node_, metadata_for<T>)));
    }
  }
  [[nodiscard]] pointer operator->() const noexcept { return &**this; }

  tree_const_iterator &operator++() noexcept {
    RELOCO_ASSERT(node_ != nullptr, "incrementing a tree end() iterator");
    RELOCO_UNSAFE(
        "node_ is null or a live node of the tree this iterator borrows (begin() and find() are RELOCO_LIFETIMEBOUND); "
        "the tree cannot change while it lives; operator++ asserts node_ is not null") {
      node_ = bst_successor(node_);
    }
    return *this;
  }
  tree_const_iterator operator++(int) noexcept {
    auto tmp = *this;
    ++*this;
    return tmp;
  }
  tree_const_iterator &operator--() noexcept {
    RELOCO_UNSAFE("node_ is null or a live node of the tree this iterator borrows (begin() and find() are "
                  "RELOCO_LIFETIMEBOUND); the tree cannot change while it lives; root_ is that tree's root") {
      node_ = node_ ? bst_predecessor(node_) : bst_rightmost(root_);
    }
    return *this;
  }
  tree_const_iterator operator--(int) noexcept {
    auto tmp = *this;
    --*this;
    return tmp;
  }

  [[nodiscard]] friend bool operator==(const tree_const_iterator &lhs, const tree_const_iterator &rhs) noexcept {
    return lhs.node_ == rhs.node_;
  }
  [[nodiscard]] friend bool operator!=(const tree_const_iterator &lhs, const tree_const_iterator &rhs) noexcept {
    return !(lhs == rhs);
  }

private:
  const node_header *node_ = nullptr;
  const node_header *root_ = nullptr;
};

/**
 * @brief Balancing policy of the plain, unbalanced BST: linking a node needs
 * no rebalancing and unlinking is the bare CLRS deletion (`bst_unlink`).
 * Other policies (see `rbtree_base.hpp`'s `rb_policy`) provide the same two
 * static hooks and may use `node_header::aux` for their own bookkeeping.
 */
struct unbalanced_policy {
  /// @brief Called after @p node was linked as a leaf under its parent.
  static void after_insert(node_header *&, node_header *) noexcept {}

  /// @brief Unlinks @p node from the tree rooted at @p root.
  RELOCO_UNSAFE("callers pass a node linked in the tree rooted at root")
  static void unlink(node_header *&root, node_header *node) noexcept {
    RELOCO_UNSAFE("callers pass a node linked in the tree rooted at root") { bst_unlink(root, node); }
  }
};

/**
 * @brief Height (node count of the longest root-to-leaf path) of the tree
 * rooted at @p root, or 0 when empty. Iterative (parent-link walk), so it is
 * safe on degenerate trees. Diagnostic/testing aid; `O(n)`.
 */
RELOCO_UNSAFE("callers pass null or the root of a well-formed tree")
[[nodiscard]] inline std::size_t bst_height(const node_header *root) noexcept {
  RELOCO_UNSAFE("callers pass null or the root of a well-formed tree") {
    std::size_t best = 0;
    std::size_t depth = 1;
    const node_header *prev = nullptr;
    const node_header *cur = root;
    while (cur) {
      if (depth > best)
        best = depth;
      if (prev == cur->parent()) {
        if (cur->left) {
          prev = cur;
          cur = cur->left;
          ++depth;
        } else if (cur->right) {
          prev = cur;
          cur = cur->right;
          ++depth;
        } else {
          prev = cur;
          cur = cur->parent();
          --depth;
        }
      } else if (prev == cur->left && cur->right) {
        prev = cur;
        cur = cur->right;
        ++depth;
      } else {
        prev = cur;
        cur = cur->parent();
        --depth;
      }
    }
    return best;
  }
}

/**
 * @brief A basic, unbalanced, allocator-managed binary search tree over
 * `T`, keyed by `KeyOf{}(value)` and ordered by `Compare`. See the
 * file-level comment for the layout/erasure/deletion design.
 */
// Which end(s) a Rust-style range type has, and whether its end is inclusive. Used by `tree_base::range`.
template <typename R, typename = void> struct range_has_start : std::false_type {};
template <typename R>
struct range_has_start<R, std::void_t<decltype(std::declval<const R &>().start)>> : std::true_type {};
template <typename R, typename = void> struct range_has_end : std::false_type {};
template <typename R> struct range_has_end<R, std::void_t<decltype(std::declval<const R &>().end)>> : std::true_type {};
template <typename R> struct range_end_inclusive : std::false_type {};
template <typename T> struct range_end_inclusive<range_inclusive<T>> : std::true_type {};
template <typename T> struct range_end_inclusive<range_to_inclusive<T>> : std::true_type {};

template <typename T, typename Compare, typename KeyOf, typename Balance = unbalanced_policy>
class RELOCO_OWNER RELOCO_EXPORT tree_base {
  using header = node_header;

public:
  using value_type = T;
  using key_type = std::decay_t<decltype(KeyOf{}(std::declval<const value_type &>()))>;
  using size_type = std::size_t;
  using difference_type = std::ptrdiff_t;
  using const_reference = const value_type &;
  using const_pointer = const value_type *;
  using const_iterator = tree_const_iterator<value_type>;

  constexpr tree_base() noexcept = default;
  constexpr explicit tree_base(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept : alloc_(alloc) {}

  ~tree_base() { clear(); }

  tree_base(const tree_base &) = delete;
  tree_base &operator=(const tree_base &) = delete;

  tree_base(tree_base &&other) noexcept
      : root_(std::exchange(other.root_, nullptr)), first_(std::exchange(other.first_, nullptr)),
        last_(std::exchange(other.last_, nullptr)), size_(std::exchange(other.size_, 0)), alloc_(other.alloc_) {}

  tree_base &operator=(tree_base &&other) noexcept {
    if (this != &other) {
      clear();
      root_ = std::exchange(other.root_, nullptr);
      first_ = std::exchange(other.first_, nullptr);
      last_ = std::exchange(other.last_, nullptr);
      size_ = std::exchange(other.size_, 0);
      alloc_ = other.alloc_;
    }
    return *this;
  }

  [[nodiscard]] static result<tree_base> try_allocate(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept {
    return tree_base(alloc);
  }
  [[nodiscard]] static result<tree_base> try_create() noexcept { return try_allocate(default_allocator()); }

  /**
   * @brief Performs a deep copy using a specific allocator. Replicates the
   * source's exact node layout (shape and `node_header::aux` bits) in `O(n)`
   * with no comparisons, instead of reinserting every element: a copy of a
   * valid tree under a given balancing policy is itself valid under that
   * policy. On any failure the partially built clone is destroyed and the
   * error returned.
   */
  [[nodiscard]] result<tree_base> try_clone(allocator_ref alloc RELOCO_LIFETIMEBOUND) const noexcept {
    auto cloned = try_allocate(alloc);
    if (!cloned)
      return reloco::unexpected(cloned.error());
    if (!root_)
      return std::move(*cloned);

    auto root_copy = try_clone_node(alloc, root_);
    if (!root_copy)
      return reloco::unexpected(root_copy.error());
    cloned->root_ = *root_copy;

    // Walk the source and the copy in lockstep (parent links, no recursion), copying each missing child in turn.
    const header *src = root_;
    header *dst = cloned->root_;
    while (src) {
      const header *src_child = nullptr;
      header **dst_slot = nullptr;
      RELOCO_UNSAFE("src walks the source tree, which this const member borrows (every node reachable from root_ is a "
                    "live node of this tree, allocated through alloc_ for T, with a live payload); dst is the copy's "
                    "matching node, built just before") {
        if (src->left && !dst->left) {

          src_child = src->left;
          dst_slot = &dst->left;

        } else if (src->right && !dst->right) {

          src_child = src->right;
          dst_slot = &dst->right;
        }
      }
      if (!src_child) {
        RELOCO_UNSAFE("src and dst are matching live nodes; neither is a root here (the walk stops at the root), so "
                      "both parents are live") {
          src = src->parent();
          dst = dst->parent();
        }
        continue;
      }
      auto child_copy = try_clone_node(alloc, src_child);
      if (!child_copy)
        return reloco::unexpected(
            child_copy.error()); // `cloned` (partial, left/right-consistent) is torn down by its dtor
      RELOCO_UNSAFE("dst_slot points at a null child link of dst, a live node of the copy, and child_copy is a node "
                    "just cloned and linked nowhere") {
        *dst_slot = *child_copy;
        (*child_copy)->set_parent(dst);
      }
      src = src_child;
      dst = *child_copy;
    }
    RELOCO_UNSAFE("the copy is complete: its nodes form a well-formed tree rooted at root_") {
      cloned->first_ = bst_leftmost(cloned->root_);
      cloned->last_ = bst_rightmost(cloned->root_);
    }
    cloned->size_ = size_;
    return std::move(*cloned);
  }

  [[nodiscard]] result<tree_base> try_clone() const noexcept { return try_clone(alloc_); }

  [[nodiscard]] allocator_ref get_allocator() const noexcept { return alloc_; }

  [[nodiscard]] size_type size() const noexcept { return size_; }
  [[nodiscard]] bool empty() const noexcept { return size_ == 0; }

  /// @brief Height of the tree (longest root-to-leaf node count, 0 when empty); `O(n)` diagnostic.
  [[nodiscard]] size_type height() const noexcept {
    RELOCO_UNSAFE("every node reachable from root_ is a live node of this tree, allocated through alloc_ for T, with a "
                  "live payload") {
      return bst_height(root_);
    }
  }

  void clear() noexcept {
    RELOCO_UNSAFE("every node reachable from root_ is a live node of this tree, allocated through alloc_ for T, with a "
                  "live payload; clear destroys each once and then forgets them") {
      bst_clear(root_, alloc_, metadata_for<T>, *get_type_operations_for<T>());
    }
    first_ = last_ = nullptr;
    size_ = 0;
  }

  /**
   * @brief Inserts @p value in its sorted position, keyed by
   * `KeyOf{}(value)`. Fails with `error::already_exists` if an element with
   * an equivalent key is already present, or with whatever fallible
   * construction of `T` itself can fail with (allocation failure, a
   * `try_construct` tier reporting its own error, ...).
   *
   * Takes @p value by value for the same reason as
   * `flat_container_base::try_insert` (see that file): a by-value sink
   * parameter accepts both lvalues (one copy) and rvalues (moved in with
   * no extra copy) uniformly.
   */
  [[nodiscard]] result<value_type &> try_insert(value_type value) & noexcept RELOCO_LIFETIMEBOUND {
    const KeyOf key_of{};
    const key_type &key = key_of(value);

    header *parent = nullptr;
    header *current = root_;
    bool insert_left = false;
    while (current) {
      prefetch_children(current);
      const key_type &current_key = key_of(value_of(current));
      if (comp_(key, current_key)) {
        parent = current;
        RELOCO_UNSAFE("current is not null (the loop condition) and is a live node of this tree") {
          current = current->left;
        }
        insert_left = true;
      } else if (comp_(current_key, key)) {
        parent = current;
        RELOCO_UNSAFE("current is not null (the loop condition) and is a live node of this tree") {
          current = current->right;
        }
        insert_left = false;
      } else {
        return reloco::unexpected(error::already_exists);
      }
    }

    auto node_res = node_base::try_allocate_node(alloc_, metadata_for<T>);
    if (!node_res)
      return reloco::unexpected(node_res.error());
    header *node = *node_res;

    RELOCO_UNSAFE("node was just allocated for T through alloc_: its payload holds nothing yet; on failure it is freed "
                  "before anything links it") {
      auto ctor_res = construction_helpers::try_construct<T>(
          alloc_, static_cast<T *>(node_base::payload_of(node, metadata_for<T>)), std::move(value));

      if (!ctor_res) {
        node_base::deallocate_node(alloc_, node, metadata_for<T>);
        return reloco::unexpected(ctor_res.error());
      }

      node->set_parent(parent);
      if (!parent)
        root_ = node;
      else if (insert_left)
        parent->left = node;
      else
        parent->right = node;

      note_inserted(node, parent, insert_left);
      Balance::after_insert(root_, node);
      ++size_;

      return value_of(node);
    }
  }

  template <typename Key> [[nodiscard]] bool contains(const Key &key) const noexcept {
    return find_node(key) != nullptr;
  }

  template <typename Key>
  [[nodiscard]] result<const value_type &> try_find(const Key &key) const & noexcept RELOCO_LIFETIMEBOUND {
    header *node = find_node(key);
    if (!node)
      return reloco::unexpected(error::not_found);
    return value_of(node);
  }

  template <typename Key> [[nodiscard]] result<void> try_remove(const Key &key) & noexcept {
    header *node = nullptr;
    RELOCO_UNSAFE("the found node as a raw pointer of this tree (Rust's NonNull): the tree is held exclusively while "
                  "it is unlinked and destroyed below") {
      node = find_node(key);
    }
    if (!node)
      return reloco::unexpected(error::not_found);
    unlink_node(node);
    RELOCO_UNSAFE("node was found in this tree and just unlinked: its payload is live and nothing else reaches it") {
      bst_destroy_node(alloc_, metadata_for<T>, *get_type_operations_for<T>(), node);
    }
    --size_;
    return {};
  }

  /**
   * @brief Rust `BTreeSet::first`/`BTreeMap::first_key_value` equivalent:
   * a reference to the smallest element by `Compare`, without removing it.
   * Fails with `error::container_empty` if the tree is empty.
   */
  [[nodiscard]] result<const value_type &> try_first() const & noexcept RELOCO_LIFETIMEBOUND {
    header *node = first_;
    if (!node)
      return reloco::unexpected(error::container_empty);
    return value_of(node);
  }

  /**
   * @brief Rust `BTreeSet::last`/`BTreeMap::last_key_value` equivalent: a
   * reference to the greatest element by `Compare`, without removing it.
   * Fails with `error::container_empty` if the tree is empty.
   */
  [[nodiscard]] result<const value_type &> try_last() const & noexcept RELOCO_LIFETIMEBOUND {
    header *node = last_;
    if (!node)
      return reloco::unexpected(error::container_empty);
    return value_of(node);
  }

  auto try_first() const && = delete;
  auto try_last() const && = delete;

  /**
   * @brief Rust `BTreeSet::pop_first`/`BTreeMap::pop_first` equivalent:
   * removes and returns the smallest element by `Compare`. Fails with
   * `error::container_empty` if the tree is empty. Moves the value out
   * before the node is unlinked/destroyed, so only `T`'s move constructor
   * (never move- or copy-assignment) is required, consistent with
   * `try_remove`'s CLRS "transplant" deletion never reassigning `T`.
   */
  [[nodiscard]] result<value_type> try_pop_first() & noexcept {
    header *node = first_;
    if (!node)
      return reloco::unexpected(error::container_empty);
    return pop_node(node);
  }

  /**
   * @brief Rust `BTreeSet::pop_last`/`BTreeMap::pop_last` equivalent:
   * removes and returns the greatest element by `Compare`. Fails with
   * `error::container_empty` if the tree is empty.
   */
  [[nodiscard]] result<value_type> try_pop_last() & noexcept {
    header *node = last_;
    if (!node)
      return reloco::unexpected(error::container_empty);
    return pop_node(node);
  }

  /**
   * @brief First element whose key is not less than @p key (C++ `lower_bound`),
   * or `end()` if every key is smaller. O(height) tree walk.
   */
  template <typename Key>
  [[nodiscard]] const_iterator lower_bound(const Key &key) const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("every node reachable from root_ is a live node of this tree, allocated through alloc_ for T, with a "
                  "live payload; the iterator borrows this tree (RELOCO_LIFETIMEBOUND)") {
      return const_iterator(lower_bound_node(key), root_);
    }
  }

  /** @brief First element whose key is greater than @p key (C++ `upper_bound`), or `end()`. */
  template <typename Key>
  [[nodiscard]] const_iterator upper_bound(const Key &key) const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("every node reachable from root_ is a live node of this tree, allocated through alloc_ for T, with a "
                  "live payload; the iterator borrows this tree (RELOCO_LIFETIMEBOUND)") {
      return const_iterator(upper_bound_node(key), root_);
    }
  }

  template <typename Key> auto lower_bound(const Key &) const && = delete;
  template <typename Key> auto upper_bound(const Key &) const && = delete;

  /** @brief A `[begin(), end())` pair of tree iterators; what `range()` returns. */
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
   * @brief Rust `BTreeMap::range` / `BTreeSet::range`: the elements whose keys lie inside @p bounds, in key order,
   * found in O(height) plus the length of the range. @p bounds is any `reloco::range`-family type
   * (`range`, `range_inclusive`, `range_from`, `range_to`, `range_to_inclusive`, `range_full`); the keys are
   * compared with the tree's `Compare`. Unlike Rust this never panics: a backwards range (start after end)
   * is simply empty.
   */
  template <typename R> [[nodiscard]] const_range range(const R &bounds) const & noexcept RELOCO_LIFETIMEBOUND {
    static_assert(is_range_bounds_v<R>, "tree range() requires a reloco::range-family bound");
    header *first = nullptr;
    if constexpr (range_has_start<R>::value) {
      first = lower_bound_node(bounds.start);
    } else {
      first = first_;
    }
    header *last = nullptr;
    if constexpr (range_has_end<R>::value) {
      last = range_end_inclusive<R>::value ? upper_bound_node(bounds.end) : lower_bound_node(bounds.end);
    }
    const KeyOf key_of{};
    if (!first) {
      last = nullptr;
    } else if (last && comp_(key_of(value_of(last)), key_of(value_of(first)))) {
      first = last;
    }
    RELOCO_UNSAFE("every node reachable from root_ is a live node of this tree, allocated through alloc_ for T, with a "
                  "live payload; first and last are null or nodes of this tree; the range borrows it") {
      return const_range(const_iterator(first, root_), const_iterator(last, root_));
    }
  }

  template <typename R> auto range(const R &) const && = delete;

  [[nodiscard]] const_iterator begin() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("first_ is null or this tree's leftmost node; the iterator borrows this tree") {
      return const_iterator(first_, root_);
    }
  }
  [[nodiscard]] const_iterator end() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("end() is null, with root_ for operator--; the iterator borrows this tree") {
      return const_iterator(nullptr, root_);
    }
  }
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

  /**
   * @brief Rust `BTreeSet::retain`/`BTreeMap::retain` equivalent: keeps
   * only the elements for which @p pred(value) returns `true`, destroying
   * and unlinking every other node in a single in-order walk. @p pred is
   * invoked with `const value_type &`; capture the next in-order node
   * before a possible removal, since removing a node invalidates its own
   * `parent`/`left`/`right` links but never those of nodes visited later.
   */
  template <typename Pred> void retain(Pred &&pred) & noexcept {
    header *node = first_;
    while (node) {
      RELOCO_UNSAFE("node is a live node of this tree; its successor is taken before it may be removed, and removing a "
                    "node leaves the others' links valid") {
        header *next = bst_successor(node);
        if (!pred(std::as_const(value_of(node)))) {
          unlink_node(node);

          bst_destroy_node(alloc_, metadata_for<T>, *get_type_operations_for<T>(), node);

          --size_;
        }
        node = next;
      }
    }
  }

  /**
   * @brief Rust `BTreeSet::append`/`BTreeMap::append` equivalent: moves
   * every element out of @p other into `*this`, leaving @p other empty.
   * On a key collision, the element already in `*this` is replaced by
   * @p other's (matching Rust's "self's value is overwritten by other's"
   * semantics). Never allocates or constructs a new `T`: each moved
   * element's existing node allocation is reused as-is, relinked directly
   * into `*this`'s tree, so this only touches `node_header` pointers (and,
   * on a collision, destroys/deallocates the one node being replaced).
   */
  void append(tree_base &other RELOCO_LIFETIME_CAPTURE_BY_THIS) & noexcept {
    header *node = other.first_;
    while (node) {
      RELOCO_UNSAFE("node is a live node of other; its successor is taken before it moves; its payload stays where it "
                    "was allocated (same-allocator precondition not checked, see the findings)") {
        header *next = bst_successor(node);
        other.unlink_node(node);
        --other.size_;
        insert_node(node);
        node = next;
      }
    }
  }

  /**
   * @brief Rust `BTreeSet::is_subset` equivalent: `true` if every element
   * of `*this` (compared by key, via `Compare`) is also present in
   * @p other. `O(size() + other.size())` via an in-order merge walk of
   * both trees.
   */
  [[nodiscard]] bool is_subset(const tree_base &other) const noexcept {
    const KeyOf key_of{};
    auto it = begin();
    auto other_it = other.begin();
    while (it != end()) {
      while (other_it != other.end() && comp_(key_of(*other_it), key_of(*it)))
        ++other_it;
      if (other_it == other.end() || comp_(key_of(*it), key_of(*other_it)))
        return false;
      ++it;
      ++other_it;
    }
    return true;
  }

  /**
   * @brief Rust `BTreeSet::is_superset` equivalent: `true` if every
   * element of @p other is also present in `*this` (i.e. `other.is_subset(
   * *this)`).
   */
  [[nodiscard]] bool is_superset(const tree_base &other) const noexcept { return other.is_subset(*this); }

  /**
   * @brief Rust `BTreeSet::is_disjoint` equivalent: `true` if `*this` and
   * @p other share no keys. `O(size() + other.size())` via an in-order
   * merge walk of both trees.
   */
  [[nodiscard]] bool is_disjoint(const tree_base &other) const noexcept {
    const KeyOf key_of{};
    auto it = begin();
    auto other_it = other.begin();
    while (it != end() && other_it != other.end()) {
      if (comp_(key_of(*it), key_of(*other_it)))
        ++it;
      else if (comp_(key_of(*other_it), key_of(*it)))
        ++other_it;
      else
        return false;
    }
    return true;
  }

private:
  /// Starts loading both children of @p node while its own key is being compared: a descent is a chain of
  /// dependent cache misses, and the next node is known before the comparison finishes.
  static void prefetch_children(const header *node) noexcept {
#if defined(__GNUC__) || defined(__clang__)
    RELOCO_UNSAFE(
        "node is a live node of this tree, so its child links can be read; prefetching a null link is harmless") {
      __builtin_prefetch(node->left);
      __builtin_prefetch(node->right);
    }
#else
    (void)node;
#endif
  }

  /// Links the freshly inserted @p node's position into the cached `first_`/`last_` ends.
  void note_inserted(header *node RELOCO_LIFETIME_CAPTURE_BY_THIS, const header *parent, bool inserted_left) noexcept {
    if (!parent) {
      first_ = last_ = node;
    } else if (inserted_left && parent == first_) {
      first_ = node;
    } else if (!inserted_left && parent == last_) {
      last_ = node;
    }
  }

  /// Unlinks @p node from this tree, keeping the cached `first_`/`last_` ends valid.
  void unlink_node(header *node RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    RELOCO_UNSAFE("node is a live node of this tree, about to be unlinked; first_ and last_ are its leftmost and "
                  "rightmost nodes") {
      if (node == first_)
        first_ = bst_successor(node);
      if (node == last_)
        last_ = bst_predecessor(node);
    }
    RELOCO_UNSAFE("node is a live node linked in the tree rooted at root_") { Balance::unlink(root_, node); }
  }

  /// @brief Allocates one unlinked node holding a clone of @p src's payload, with @p src's `aux` bit.
  [[nodiscard]] static result<header *> try_clone_node(allocator_ref alloc, const header *src) noexcept {
    auto value_copy = construction_helpers::try_clone(alloc, value_of(src));
    if (!value_copy)
      return reloco::unexpected(value_copy.error());
    auto node_res = node_base::try_allocate_node(alloc, metadata_for<T>);
    if (!node_res)
      return reloco::unexpected(node_res.error());
    header *node = *node_res;

    RELOCO_UNSAFE("node was just allocated for T through alloc: its payload holds nothing yet; on failure it is freed "
                  "before anything links it") {
      auto ctor_res = construction_helpers::try_construct<T>(
          alloc, static_cast<T *>(node_base::payload_of(node, metadata_for<T>)), std::move(*value_copy));

      if (!ctor_res) {
        node_base::deallocate_node(alloc, node, metadata_for<T>);
        return reloco::unexpected(ctor_res.error());
      }
      node->set_aux(src->aux());
      return node;
    }
  }

  [[nodiscard]] static T &value_of(header *node RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("private: callers pass a live node of this tree, whose payload holds a live T") {
      return *std::launder(static_cast<T *>(node_base::payload_of(node, metadata_for<T>)));
    }
  }
  [[nodiscard]] static const T &value_of(const header *node RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("private: callers pass a live node of this tree, whose payload holds a live T") {
      return *std::launder(static_cast<const T *>(node_base::payload_of(node, metadata_for<T>)));
    }
  }

  [[nodiscard]] value_type pop_node(header *node RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    RELOCO_UNSAFE("takes the value out of node, a live node of this tree (Rust's ptr::read), then unlinks node: "
                  "nothing else reaches it, so destroying the moved-from value and freeing it through alloc_ is "
                  "the only use left") {
      value_type value(std::move(value_of(node)));
      unlink_node(node);
      bst_destroy_node(alloc_, metadata_for<T>, *get_type_operations_for<T>(), node);
      --size_;
      return value;
    }
  }

  /**
   * @brief Structurally inserts an already-constructed, currently
   * unlinked @p node (its payload already holds a valid `T`, taken from
   * some other tree) into `*this` at its sorted position. On a key
   * collision, the existing node is unlinked/destroyed first and the
   * walk restarts from the root -- since the colliding key is gone, that
   * retry is guaranteed to find no further collision. Used by `append`
   * to move nodes between trees without reallocating or reconstructing
   * `T`.
   */
  void insert_node(header *node RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    const KeyOf key_of{};
    const key_type &key = key_of(value_of(node));
    header *parent = nullptr;
    header *current = root_;
    bool insert_left = false;
    while (current) {
      const key_type &current_key = key_of(value_of(current));
      if (comp_(key, current_key)) {
        parent = current;
        RELOCO_UNSAFE("current is not null (the loop condition) and is a live node of this tree") {
          current = current->left;
        }
        insert_left = true;
      } else if (comp_(current_key, key)) {
        parent = current;
        RELOCO_UNSAFE("current is not null (the loop condition) and is a live node of this tree") {
          current = current->right;
        }
        insert_left = false;
      } else {
        unlink_node(current);
        RELOCO_UNSAFE(
            "current was just unlinked from this tree: nothing else reaches it, and it was allocated through alloc_") {
          bst_destroy_node(alloc_, metadata_for<T>, *get_type_operations_for<T>(), current);
        }
        --size_;
        parent = nullptr;
        insert_left = false;
        current = root_;
      }
    }

    RELOCO_UNSAFE("node is unlinked, and parent is null or the live leaf position the descent found") {
      node->set_parent(parent);
      node->left = nullptr;
      node->right = nullptr;
      if (!parent)
        root_ = node;
      else if (insert_left)
        parent->left = node;
      else
        parent->right = node;
    }
    note_inserted(node, parent, insert_left);
    RELOCO_UNSAFE("node was just linked under parent, in the tree rooted at root_") {
      Balance::after_insert(root_, node);
    }
    ++size_;
  }

  template <typename Key> [[nodiscard]] header *lower_bound_node(const Key &key) const noexcept RELOCO_LIFETIMEBOUND {
    const KeyOf key_of{};
    header *result = nullptr;
    header *current = root_;
    while (current) {
      if (comp_(key_of(value_of(current)), key)) {
        RELOCO_UNSAFE("current is not null (the loop condition) and is a live node of this tree") {
          current = current->right;
        }
      } else {
        result = current;
        RELOCO_UNSAFE("current is not null (the loop condition) and is a live node of this tree") {
          current = current->left;
        }
      }
    }
    return result;
  }

  template <typename Key> [[nodiscard]] header *upper_bound_node(const Key &key) const noexcept RELOCO_LIFETIMEBOUND {
    const KeyOf key_of{};
    header *result = nullptr;
    header *current = root_;
    while (current) {
      if (comp_(key, key_of(value_of(current)))) {
        result = current;
        RELOCO_UNSAFE("current is not null (the loop condition) and is a live node of this tree") {
          current = current->left;
        }
      } else {
        RELOCO_UNSAFE("current is not null (the loop condition) and is a live node of this tree") {
          current = current->right;
        }
      }
    }
    return result;
  }

  template <typename Key> [[nodiscard]] header *find_node(const Key &key) const noexcept RELOCO_LIFETIMEBOUND {
    const KeyOf key_of{};
    header *current = root_;
    while (current) {
      prefetch_children(current);
      const key_type &current_key = key_of(value_of(current));
      RELOCO_UNSAFE("current is not null (the loop condition) and is a live node of this tree") {
        if (comp_(key, current_key))
          current = current->left;
        else if (comp_(current_key, key))
          current = current->right;
        else
          return current;
      }
    }
    return nullptr;
  }

  header *root_ = nullptr;
  header *first_ = nullptr; // cached in-order minimum (`nullptr` when empty)
  header *last_ = nullptr;  // cached in-order maximum
  size_type size_ = 0;
  allocator_ref alloc_ = default_allocator();
  Compare comp_{};
};

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "tree_base.ipp"
#endif

} // namespace reloco::detail
