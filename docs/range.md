# Range types (`range.hpp`)

## Why

Sub-range APIs used to take `(begin, end)` or `(offset, count)` pairs with no
agreement on whether the end is included. A range object says what you mean
(`range{2, 5}` is "from 2 up to, but not including, 5"), and one function,
`resolve_range`, validates *every* flavour the same way, so a bad range is an
error value instead of an out-of-bounds access.

## The types

| Type | Meaning | Rust spelling |
|---|---|---|
| `range(a, b)` | `[a, b)` | `a..b` |
| `range_inclusive(a, b)` | `[a, b]` | `a..=b` |
| `range_from(a)` | `[a, end of sequence)` | `a..` |
| `range_to(b)` | `[start of sequence, b)` | `..b` |
| `range_to_inclusive(b)` | `[start of sequence, b]` | `..=b` |
| `range_full{}` | the whole sequence | `..` |

All have `contains(value)` and `is_empty()`; `range<T>` over integers also has
`len()` and `iter()` (`for (int i : range(0, 4).iter())` visits 0, 1, 2, 3; an
inverted range visits nothing). `is_range_bounds_v<R>` tells whether a type is
one of these; `start_bound(r)`/`end_bound(r)` return a `bound<T>` whose `kind` is
`included`, `excluded` or `unbounded`.

## Using them with containers

```cpp
int data[] = {10, 11, 12, 13, 14};
reloco::span<int> s(data);

auto mid = s.try_slice(reloco::range(1, 4));      // {11, 12, 13}
auto tail = s.try_slice(reloco::range_from(3));   // {13, 14}
auto bad = s.try_slice(reloco::range(2, 9));      // error::out_of_bounds

reloco::vector<int> v = /* 1, 2, 3 */;
// Appends copies of elements [1, end) to the same vector: 1, 2, 3, 2, 3.
// Safe even though growing the vector moves the elements being copied.
auto r = v.try_extend_from_within(reloco::range_from(1));

// Remove, drain (move out) or replace a sub-range of a vector.
(void)v.try_erase_range(reloco::range(0, 2));
auto removed = v.try_drain<reloco::vector<int>>(reloco::range_inclusive(0, 1));
(void)v.try_splice(reloco::range(1, 2), reloco::span<const int>(replacement, 3));

// Strings and spans take the same ranges.
(void)str.try_replace_range(reloco::range(6, 11), "there");
auto word = str.try_drain(reloco::range(0, 5));        // removed text, as a new string
(void)s.try_copy_within(reloco::range(0, 3), 2);       // memmove-like, overlap is fine
```

`try_drain` and `try_splice` are eager: the removal happens before they
return, so there is never a half-drained vector to worry about. `try_drain`
moves the removed elements into a container you name (`try_drain<Container>`),
reserving room first so a failed allocation leaves the vector untouched.

Errors: `error::out_of_bounds` when the range reaches past the length,
`error::invalid_argument` when it is inverted (`start > end`) or has a negative
bound. The container is unchanged on error. Nothing is ever clamped silently.

To support ranges in your own function, call
`reloco::resolve_range(r, len)`: it returns a half-open `range<std::size_t>`
already validated against `len`.

Two ranges of one type are equal (`==`) if their ends are, as in Rust: `range(3, 3)` and `range(4, 4)` are both empty,
but not equal.

## Comparing containers (`range_compare.hpp`)

Containers have no `==` or `<`. Functions say which comparison is meant, and take any two containers, spans or arrays:

```cpp
reloco::range_equal(received, expected);            // the same elements in the same order
reloco::range_equal_unordered(found, wanted);       // in any order, as for hash maps and sets
reloco::range_starts_with(message, prefix);
reloco::range_mismatch(a, b);                       // optional: where they differ first
is_lt(reloco::range_compare(a, b));                 // as words in a dictionary
reloco::range_compare_by_size(a, b);                // an `ordering`: the shorter one first
```

The last argument may be a comparison of elements: one that returns `bool`, or an `ordering` for the last two. They stop
at the first difference, so they are not for secrets: use `constant_time.hpp`.
