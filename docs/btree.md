# B-tree containers: `btree_map` / `btree_set`

`include/reloco/btree_map.hpp`, `include/reloco/btree_set.hpp`, engine in
`include/reloco/detail/btree_base.hpp`.

An ordered map and set that keep many elements per node. Compared with the
node-per-element containers (`tree_map`, `map`), they allocate far less,
touch fewer cache lines per lookup, and iterate ranges along contiguous runs
of elements. Every leaf is at the same depth, so lookups, insertions and
removals are O(log n) whatever the insertion order.

```cpp
auto regions = reloco::btree_map<std::uint64_t, region>::try_create();
if (!regions->try_insert(base, region{...}))
  return error;
for (const auto &[start, r] : regions->range(reloco::range<std::uint64_t>{lo, hi}))
  visit(start, r);
```

## API

The same as `tree_map` / `tree_set` (see the [reference](reference.md)):
`try_insert`, `try_at`, `try_entry_or_insert{,_with}`,
`try_entry_and_modify`, `contains`, `try_find`, `try_remove`,
`try_first`/`try_last` (`try_first_key_value`/`try_last_key_value` on the
map), `try_pop_first`/`try_pop_last`, `lower_bound`/`upper_bound`,
`range`/`range_mut`, `retain`, `into_keys`/`into_values`, `try_clone`,
`is_subset`/`is_superset`/`is_disjoint`, and iteration in key order. Keys
can be looked up heterogeneously with a transparent `Compare` such as
`std::less<>`.

Where they differ from `tree_map`/`tree_set`, because elements move between
nodes as the tree changes:

| | `tree_map` / `map` | `btree_map` |
|---|---|---|
| Element requirements | movable | `noexcept` move constructor |
| References after an insertion | stay valid | invalidated |
| References after a removal | only the removed element's die | all invalidated |
| Merging another tree | `append` (relinks nodes) | `try_append` (may allocate, can fail) |
| Allocations | one per element | one per node of up to `2B - 1` elements |

Use `tree_map`/`map` when you hold references into the container across
modifications. Use `btree_map` for large ordered collections, range scans,
and when allocation count matters.

## Node size

`btree_map<Key, Mapped, Compare, B>`: every node holds between `B - 1` and
`2B - 1` elements (the root may hold fewer), and internal nodes hold one
more child pointer than elements. By default `B` gives nodes with about 256
bytes of elements, clamped to `3 <= B <= 32`: 63 elements per node for
4-byte keys, 5 for large elements. A larger `B` means shallower trees and
fewer allocations, but more elements shifted on each insertion or removal.

## Failure and stack behaviour

- **Insertion** splits full nodes on the way down. Before changing
  anything, it counts the nodes that will split and allocates them all. A
  failed `try_insert` (`error::already_exists`, or the allocator's error)
  therefore leaves the tree exactly as it was.
- **Removal** first finds the element without changing anything. It then
  removes the element (an element in an internal node swaps with its
  predecessor from a leaf) and repairs underfull nodes on the way back up,
  by borrowing from a sibling or merging with one. It never allocates. A
  key that refers to an element inside the tree, such as
  `m.try_remove(m.try_first_key_value()->first)`, is only read during the
  lookup.
- **`try_clone`** copies the node structure as is, in O(n) without
  comparisons. On failure the partial copy is freed.
- **`try_append`** moves elements one at a time. If a node allocation
  fails, the elements moved so far stay moved and the rest stay in the
  other tree; both remain valid.
- **Nothing recurses.** Nodes link to their parent and record their index
  there, so iteration, `clear` and `try_clone` walk the tree without a
  stack. Nodes allocated ahead of an insertion are chained through their
  own parent field, not kept in a local array. The deepest operation uses
  about 120 bytes of stack (x86-64, `-O2`).
