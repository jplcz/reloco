# Flag sets (`flag_set.hpp`)

## Why

Option words, permissions and hardware register fields are bit masks. With plain integers nothing stops
`READ | 0x80`, mixing flags of unrelated kinds, or `~mask` setting bits that mean nothing. `flag_set<E>` keeps the
one-integer representation but accepts only values of one scoped enum `E` and knows which bits are valid. It is
Rust's `bitflags`.

## How to use it

```cpp
#include <reloco/flag_set.hpp>

enum class perm : std::uint8_t { read = 1, write = 2, exec = 4 };

// 1. Declare which bits are valid.
template <> struct reloco::flag_set_traits<perm> {
  static constexpr std::uint8_t all = 7;
};
// 2. In the enum's own namespace, enable `perm::read | perm::write` (found through argument-dependent lookup).
RELOCO_FLAG_SET_OPERATORS(perm)

auto p = perm::read | perm::write;        // flag_set<perm>
p.insert(perm::exec);
if (p.contains(perm::write)) { /* ... */ }
auto rest = ~p;                           // complement inside the valid bits only
auto raw_ok = reloco::flag_set<perm>::from_bits(byte_from_wire);  // empty optional on unknown bits
```

| Operation | Meaning |
| --- | --- |
| `contains(s)` / `intersects(s)` | all of / at least one of the flags in `s` is present |
| `insert`, `remove`, `toggle`, `set(s, on)` | change the set in place |
| `\|`, `&`, `^`, `-`, `~` and compound forms | union, intersection, symmetric difference, difference, complement |
| `from_bits(raw)` | validated; empty `optional` when `raw` has unknown bits (use for untrusted input) |
| `from_bits_truncate(raw)` | drops unknown bits |
| `all()`, `none()`, `bits()` | full set, empty set, the raw integer |

Enumerators may be single bits or named combinations (`read_write = 3`) but must lie inside `all`; a flag outside
it fails `RELOCO_ASSERT`. A `flag_set` hashes through `hash.hpp` by its raw bits.
