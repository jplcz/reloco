// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// intrusive_rbtree, intrusive_splay_tree and intrusive_hash_table over a pool of nodes, against a std::map model,
// with the structure itself verified from the hooks after every operation.
//
// Input: [structure] then operations of three bytes: [opcode] [node or key] [key].
// - Trees: insert, try_remove, remove(node), try_find/contains/lower_bound/upper_bound/try_first/try_last,
//   try_pop_first/try_pop_last, erase(iterator), erase(first, last), try_remove_and_dispose, clear. Verified: in-order
//   keys equal the model's, parent links are consistent, and for the red-black tree the root is black, no red node
//   has a red child, and every path has the same number of black nodes; a node's is_linked() says whether the model
//   holds it.
// - Hash table: insert, try_remove, remove(node), try_find/contains, rehash into a bucket array of another size,
//   clear. Verified: every node sits in the bucket its hash selects, its pprev points at the slot or link that
//   points at it, and the table holds exactly the model's nodes.

#include "fuzz_common.hpp"

#include <reloco/intrusive_hash_table.hpp>
#include <reloco/intrusive_rbtree.hpp>
#include <reloco/intrusive_splay_tree.hpp>

#include <array>
#include <functional>
#include <iterator>
#include <map>
#include <vector>

namespace {

using reloco::error;
using reloco_fuzz::input;

struct node {
  std::uint8_t key = 0;
  reloco::intrusive_rbtree_hook<node> rb;
  reloco::intrusive_splay_tree_hook<node> sp;
  reloco::intrusive_hash_hook<node> hh;
};

struct key_of {
  const std::uint8_t &operator()(const node &n) const noexcept { return n.key; }
};

using rb_tree = reloco::intrusive_rbtree<node, &node::rb, key_of>;
using splay_tree = reloco::intrusive_splay_tree<node, &node::sp, key_of>;
using hash_table = reloco::intrusive_hash_table<node, &node::hh, key_of>;

constexpr std::size_t pool_size = 48;
using model = std::map<std::uint8_t, node *>;

// ---- tree verification ---------------------------------------------------------------------------------------------

template <auto Hook> auto &hook(node &n) { return n.*Hook; }

/** @brief Walks the subtree at @p n: parent links, key order, and (red-black) colours; returns the black height. */
template <auto Hook, bool RedBlack>
int verify_subtree(node *n, node *parent, const std::uint8_t *low, const std::uint8_t *high, std::size_t &count) {
  if (n == nullptr) {
    return 1;
  }
  auto &h = hook<Hook>(*n);
  RELOCO_FUZZ_CHECK(h.parent == parent);
  RELOCO_FUZZ_CHECK(h.is_linked());
  RELOCO_FUZZ_CHECK((low == nullptr || *low < n->key) && (high == nullptr || n->key < *high));
  ++count;
  if constexpr (RedBlack) {
    if (h.red) {
      RELOCO_FUZZ_CHECK(h.left == nullptr || !hook<Hook>(*h.left).red);
      RELOCO_FUZZ_CHECK(h.right == nullptr || !hook<Hook>(*h.right).red);
    }
  }
  const int lh = verify_subtree<Hook, RedBlack>(h.left, n, low, &n->key, count);
  const int rh = verify_subtree<Hook, RedBlack>(h.right, n, &n->key, high, count);
  if constexpr (RedBlack) {
    RELOCO_FUZZ_CHECK(lh == rh); // the same number of black nodes on every path
    return lh + (h.red ? 0 : 1);
  } else {
    return 0;
  }
}

template <auto Hook, bool RedBlack, typename Tree>
void verify_tree(const Tree &t, const model &ref, std::array<node, pool_size> &pool) {
  RELOCO_FUZZ_CHECK(t.size() == ref.size() && t.empty() == ref.empty());
  auto it = ref.begin();
  for (const node &n : t) {
    RELOCO_FUZZ_CHECK(it != ref.end() && &n == it->second && n.key == it->first);
    ++it;
  }
  RELOCO_FUZZ_CHECK(it == ref.end());
  for (node &n : pool) {
    const auto found = ref.find(n.key);
    RELOCO_FUZZ_CHECK(hook<Hook>(n).is_linked() == (found != ref.end() && found->second == &n));
  }
  if (ref.empty()) {
    return;
  }
  node *root = ref.begin()->second;
  while (hook<Hook>(*root).parent != nullptr) {
    root = hook<Hook>(*root).parent;
  }
  if constexpr (RedBlack) {
    RELOCO_FUZZ_CHECK(!hook<Hook>(*root).red);
  }
  std::size_t count = 0;
  static_cast<void>(verify_subtree<Hook, RedBlack>(root, nullptr, nullptr, nullptr, count));
  RELOCO_FUZZ_CHECK(count == ref.size());
}

template <typename Tree, auto Hook, bool RedBlack> void run_tree(input &in) {
  std::array<node, pool_size> pool{};
  Tree t;
  model ref;

  while (in.size() >= 3) {
    const std::uint8_t op = in.take_byte();
    node &n = pool[in.take_byte() % pool_size];
    const auto key = static_cast<std::uint8_t>(in.take_byte() % 64U);
    switch (op % 12U) {
    case 0:
    case 1:
    case 2: {
      if (hook<Hook>(n).is_linked()) {
        break; // inserting a linked node is a precondition violation (asserted)
      }
      n.key = key;
      auto r = t.try_insert(n);
      if (r) {
        RELOCO_FUZZ_CHECK(ref.emplace(key, &n).second);
      } else {
        RELOCO_FUZZ_CHECK(r.error() == error::already_exists && ref.count(key) == 1);
      }
      break;
    }
    case 3: {
      auto r = t.try_remove(key);
      RELOCO_FUZZ_CHECK(r.has_value() == (ref.erase(key) == 1));
      break;
    }
    case 4:
      if (hook<Hook>(n).is_linked()) {
        t.remove(n);
        ref.erase(n.key);
      }
      break;
    case 5: {
      auto f = t.try_find(key);
      const auto it = ref.find(key);
      RELOCO_FUZZ_CHECK(f.has_value() == (it != ref.end()) && (!f || &f->get() == it->second));
      RELOCO_FUZZ_CHECK(t.contains(key) == (it != ref.end()));
      auto lb = t.lower_bound(key);
      auto ub = t.upper_bound(key);
      auto rlb = ref.lower_bound(key);
      auto rub = ref.upper_bound(key);
      RELOCO_FUZZ_CHECK((lb == t.end()) == (rlb == ref.end()) && (rlb == ref.end() || &*lb == rlb->second));
      RELOCO_FUZZ_CHECK((ub == t.end()) == (rub == ref.end()) && (rub == ref.end() || &*ub == rub->second));
      break;
    }
    case 6: {
      auto first = t.try_first();
      auto last = t.try_last();
      RELOCO_FUZZ_CHECK(first.has_value() == !ref.empty() && last.has_value() == !ref.empty());
      if (first) {
        RELOCO_FUZZ_CHECK(&first->get() == ref.begin()->second && &last->get() == ref.rbegin()->second);
      }
      break;
    }
    case 7: {
      auto p = (key & 1U) != 0 ? t.try_pop_first() : t.try_pop_last();
      RELOCO_FUZZ_CHECK(p.has_value() == !ref.empty());
      if (p) {
        const auto it = (key & 1U) != 0 ? ref.begin() : std::prev(ref.end());
        RELOCO_FUZZ_CHECK(&p->get() == it->second && !hook<Hook>(p->get()).is_linked());
        ref.erase(it);
      } else {
        RELOCO_FUZZ_CHECK(p.error() == error::container_empty);
      }
      break;
    }
    case 8: {
      auto at = t.lower_bound(key);
      auto rat = ref.lower_bound(key);
      if (at != t.end()) {
        auto next = t.erase(at);
        rat = ref.erase(rat);
        RELOCO_FUZZ_CHECK((next == t.end()) == (rat == ref.end()) && (rat == ref.end() || &*next == rat->second));
      }
      break;
    }
    case 9: {
      const auto hi = static_cast<std::uint8_t>(key + n.key % 8U);
      auto next = t.erase(t.lower_bound(key), t.lower_bound(hi));
      auto rnext = ref.erase(ref.lower_bound(key), ref.lower_bound(hi));
      RELOCO_FUZZ_CHECK((next == t.end()) == (rnext == ref.end()) && (rnext == ref.end() || &*next == rnext->second));
      break;
    }
    case 10: {
      node *disposed = nullptr;
      int calls = 0;
      auto r = t.try_remove_and_dispose(key, [&](node &d) noexcept {
        disposed = &d;
        ++calls;
      });
      const auto it = ref.find(key);
      RELOCO_FUZZ_CHECK(r.has_value() == (it != ref.end()));
      if (r) {
        RELOCO_FUZZ_CHECK(calls == 1 && disposed == it->second && !hook<Hook>(*disposed).is_linked());
        ref.erase(it);
      } else {
        RELOCO_FUZZ_CHECK(calls == 0 && r.error() == error::not_found);
      }
      break;
    }
    default:
      if (key < 4) {
        t.clear();
        ref.clear();
      }
      break;
    }
    verify_tree<Hook, RedBlack>(t, ref, pool);
  }
  t.clear();
  for (const node &n : pool) {
    RELOCO_FUZZ_CHECK(!hook<Hook>(const_cast<node &>(n)).is_linked()); // NOLINT(*-const-cast): read-only check
  }
}

// ---- hash table ----------------------------------------------------------------------------------------------------

/** @brief @p buckets is the array the table was last given (it keeps its own view of it private). */
void verify_table(const hash_table &t, reloco::span<node *> buckets, const model &ref,
                  std::array<node, pool_size> &pool) {
  RELOCO_FUZZ_CHECK(t.size() == ref.size() && t.empty() == ref.empty());
  RELOCO_FUZZ_CHECK(t.bucket_count() == buckets.size());
  std::size_t count = 0;
  for (std::size_t b = 0; b < buckets.size(); ++b) {
    node *const *link = &buckets[b];
    for (node *cur = buckets[b]; cur != nullptr; cur = cur->hh.next) {
      RELOCO_FUZZ_CHECK(cur->hh.pprev == link); // pprev points at what points at this node
      RELOCO_FUZZ_CHECK(std::hash<std::uint8_t>{}(cur->key) % buckets.size() == b);
      const auto it = ref.find(cur->key);
      RELOCO_FUZZ_CHECK(it != ref.end() && it->second == cur);
      link = &cur->hh.next;
      ++count;
    }
  }
  RELOCO_FUZZ_CHECK(count == ref.size());
  for (node &n : pool) {
    const auto found = ref.find(n.key);
    RELOCO_FUZZ_CHECK(n.hh.is_linked() == (found != ref.end() && found->second == &n));
  }
}

void run_table(input &in) {
  std::array<node, pool_size> pool{};
  std::array<std::array<node *, 17>, 2> storage{};
  unsigned current = 0;
  reloco::span<node *> buckets(storage[0].data(), 1U + in.take_byte() % 17U);
  auto made = hash_table::try_create(buckets);
  RELOCO_FUZZ_CHECK_OK(made);
  hash_table &t = *made;
  model ref;

  while (in.size() >= 3) {
    const std::uint8_t op = in.take_byte();
    node &n = pool[in.take_byte() % pool_size];
    const auto key = static_cast<std::uint8_t>(in.take_byte() % 64U);
    switch (op % 8U) {
    case 0:
    case 1:
    case 2: {
      if (n.hh.is_linked()) {
        break;
      }
      n.key = key;
      auto r = t.try_insert(n);
      if (r) {
        RELOCO_FUZZ_CHECK(ref.emplace(key, &n).second);
      } else {
        RELOCO_FUZZ_CHECK(r.error() == error::already_exists && ref.count(key) == 1);
      }
      break;
    }
    case 3: {
      auto r = t.try_remove(key);
      RELOCO_FUZZ_CHECK(r.has_value() == (ref.erase(key) == 1));
      break;
    }
    case 4:
      if (n.hh.is_linked()) {
        t.remove(n);
        ref.erase(n.key);
      }
      break;
    case 5: {
      auto f = t.try_find(key);
      const auto it = ref.find(key);
      RELOCO_FUZZ_CHECK(f.has_value() == (it != ref.end()) && (!f || &f->get() == it->second));
      RELOCO_FUZZ_CHECK(t.contains(key) == (it != ref.end()));
      break;
    }
    case 6: {
      // Into the other array: rehash adopts new storage, which must not be the one in use.
      current ^= 1U;
      buckets = reloco::span<node *>(storage[current].data(), 1U + key % 17U);
      RELOCO_FUZZ_CHECK_OK(t.rehash(buckets));
      break;
    }
    default:
      if (key < 4) {
        t.clear();
        ref.clear();
      }
      break;
    }
    verify_table(t, buckets, ref, pool);
  }
  t.clear();
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  input in(data, size);
  switch (in.take_byte() % 3U) {
  case 0:
    run_tree<rb_tree, &node::rb, true>(in);
    break;
  case 1:
    run_tree<splay_tree, &node::sp, false>(in);
    break;
  default:
    run_table(in);
    break;
  }
  return 0;
}
