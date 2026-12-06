# Integer bit operations

Header: `reloco/bit_ops.hpp`

## Why

Allocators, bitmaps, protocol parsers and hardware-register code constantly
need to count bits, find the highest set bit, swap bytes or round up to a
power of two. C++17 has none of these in the standard library (`<bit>` only
arrived in C++20), and the plain shift operator is undefined behaviour when
the shift count reaches the width of the type.

`bit_ops.hpp` provides Rust's versions. Everything is `noexcept`, and operations
that can fail return `result<T>` instead of invoking undefined behaviour.
Signed integers are treated by their two's-complement bit pattern. Counting
functions return `unsigned int`, like Rust's `u32`.

## Speed

On GCC and Clang, counting, byte swapping and bit reversal use the compiler's
builtins (such as `__builtin_popcount`), which compile to a single CPU
instruction on most targets and still work in constant expressions. On other
compilers, and for integers wider than `unsigned long long`, portable loops are
used; the results are identical.

## Always succeed (`constexpr`)

| Function | Meaning |
|---|---|
| `count_ones(x)`, `count_zeros(x)` | Number of 1 / 0 bits |
| `leading_zeros(x)`, `trailing_zeros(x)` | Zero bits above the top set bit / below the lowest set bit; full width for 0 |
| `leading_ones(x)`, `trailing_ones(x)` | Same for one bits |
| `swap_bytes(x)` | Reverse byte order (endianness conversion) |
| `reverse_bits(x)` | Reverse bit order |
| `rotate_left(x, n)`, `rotate_right(x, n)` | Rotate; `n` is taken modulo the width |
| `is_power_of_two(x)` | Unsigned only; false for 0 |

```cpp
reloco::trailing_zeros(std::uint32_t{8});          // 3
reloco::swap_bytes(std::uint32_t{0x11223344});     // 0x44332211
```

## Can fail (return `result`)

| Function | Fails with |
|---|---|
| `next_power_of_two(x)` | `integer_overflow` if the answer does not fit (0 gives 1) |
| `div_ceil(a, b)` | `division_by_zero`; rounds up without overflowing |
| `ilog2(x)`, `ilog10(x)` | `invalid_argument` for zero or negative input |
| `checked_pow(base, exp)` | `integer_overflow` |
| `checked_shl(x, n)`, `checked_shr(x, n)` | `integer_overflow` when `n >= width` |

```cpp
auto size = reloco::next_power_of_two(1000u);   // 1024
auto bad  = reloco::checked_shl(1u, 32);        // error::integer_overflow
```

`next_power_of_two`, `is_power_of_two` and `div_ceil` accept unsigned types
only. `ilog2`/`ilog10` and `checked_pow` are not `constexpr` (the result type
is not a literal type).
