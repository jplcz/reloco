# Hashing (`hash.hpp`)

## Why

`std::hash<T>` mixes two jobs: deciding *which fields* of a type matter, and deciding *how* to scramble them into a
number. Swapping the scrambling algorithm then means rewriting every specialization. Rust splits them: a type
feeds its fields to a *hasher*, and the hasher does the mixing. `hash.hpp` brings that split to reloco, with no
dependency on `std::hash`.

## How to use it

```cpp
#include <reloco/hash.hpp>

std::uint64_t a = reloco::hash_one(std::uint32_t{42});                 // default hasher (mix_hasher)
std::uint64_t b = reloco::hash_one<reloco::fnv1a_hasher>(name);        // choose the algorithm

// Opt a hash container in explicitly (its default is still std::hash):
reloco::flat_hash_map<std::uint32_t, int, reloco::hash<std::uint32_t>> map;
```

Built-in support: integers, `bool`, enums (so `ordering`), `string_view`, `span`, `array` and `optional` of
hashable things. Sequences and text hash their length first, so `("ab", "c")` and `("a", "bc")` differ.

### Your own types

Feed the fields that take part in equality, in a fixed order:

```cpp
template <> struct reloco::hash_traits<point> {
  template <typename H> static constexpr void hash(H &h, const point &p) noexcept {
    reloco::hash_value(h, p.x);
    reloco::hash_value(h, p.y);
  }
};
```

### Hashers

| Hasher | Use |
| --- | --- |
| `fnv1a_hasher` | FNV-1a (Fowler-Noll-Vo): tiny, constexpr, good for short keys |
| `mix_hasher` | Fast 64-bit multiply and xor-shift mixer; the default |
| `xxh64_hasher` (`xxhash.hpp`) | XXH64, bit-identical to the reference xxHash; fast on long inputs |
| `xxh32_hasher` (`xxhash.hpp`) | XXH32, bit-identical to the reference; the LZ4 frame checksum, faster on 32-bit CPUs |
| `siphash13_hasher`, `siphash24_hasher` (`siphash.hpp`) | Keyed SipHash: resists crafted collisions when the key is secret |

The first three give the same result on every run and machine, which makes tests simple. The flip side: they do
**not** defend against an attacker choosing keys that all collide (HashDoS, "hash denial of service"). For untrusted
keys, give the table `keyed_hash<T>` (`keyed_hash.hpp`): SipHash with the program's key, random where the system has
random numbers. Kernels, bare metal and Windows call `set_table_hash_key` once at startup. Any class with
`write(span<const std::byte>)`, `write_u8/16/32/64` and `std::uint64_t finish() const` works as a hasher.
