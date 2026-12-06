# Ordering helpers and `control_flow`

Two small building blocks borrowed from Rust: `ordering` (the result of comparing two values) and
`control_flow` (a loop callback saying "stop, here is the answer" or "keep going").

## Ordering (`ordering.hpp`)

### Why

C++17 has no `<=>`. A comparison that needs "less, equal or greater" would otherwise be written as two `<`
tests. `reloco::ordering` is that answer as one value, and it chains: compare by age, and only if the ages tie,
compare by id.

### How

```cpp
#include <reloco/ordering.hpp>

auto by_age = reloco::compare_by([](const person &p) noexcept { return p.age; });
auto by_id  = reloco::compare_by([](const person &p) noexcept { return p.id; });

reloco::ordering o = reloco::then_with(by_age(a, b), [&]() noexcept { return by_id(a, b); });
```

| Function | Meaning (Rust name) |
| --- | --- |
| `compare(a, b)` | `Ord::cmp`, using `operator<` |
| `then(o1, o2)`, `then_with(o1, f)` | `Ordering::then`, `then_with` (the second is lazy) |
| `reverse(o)`, `is_lt` .. `is_ge` | `Ordering::reverse`, `is_lt` .. `is_ge` |
| `min_by(a, b, cmp)`, `max_by(a, b, cmp)` | `cmp::min_by`, `max_by`; `cmp` returns an `ordering` |
| `min_by_key(a, b, key)`, `max_by_key(a, b, key)` | `cmp::min_by_key`, `max_by_key` |
| `clamp(value, lo, hi)` | `Ord::clamp`; asserts `lo <= hi` |
| `compare_by(key)` | builds a comparator that orders by `key(x)` |
| `ordering_to_int`, `ordering_from_int` | -1/0/1 for C APIs such as `memcmp` |

Ties follow Rust: `min_by` returns the first argument, `max_by` the second. These functions take and return
values (not references), so the result can never dangle; pass a pointer or a small handle type if copying is
costly.

`span::sort_by` wants a `bool` predicate, so adapt a comparator with `is_lt(by_key(a, b))`.

## `control_flow` (`control_flow.hpp`)

### Why

A loop callback sometimes has to end the loop early without it being an error, and while carrying a value (for
example "found it, at this index"). A `bool` cannot carry the value and `result` would call the early stop an
error. `control_flow<B, C>` holds a *break* value `B` or a *continue* value `C` (`C` defaults to an empty
`control_flow_none`).

### How

```cpp
#include <reloco/control_flow.hpp>
#include <reloco/iterator.hpp>

auto r = reloco::iter(values).try_for_each([](int x) noexcept {
  return x > 100 ? reloco::control_flow<int>::break_with(x) : reloco::control_flow<int>::continue_with();
});
if (r.is_break()) {
  use(*r.break_value()); // the first value over 100
}
```

- `break_with(b)` / `continue_with(c)` create a value; `is_break()` / `is_continue()` ask which one it is.
- `break_value()` / `continue_value()` return an `optional` (the rvalue overloads move, for move-only types).
- `map_break(f)` / `map_continue(f)` transform one side.
- `iterator::try_for_each(f)` stops at the first break. If `f` returns `result<void>` instead, it stops at the
  first error and returns it, like `try_fold`.
