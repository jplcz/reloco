# Single-threaded `once_cell` and `lazy_cell`

Headers: `reloco/once_cell.hpp`, `reloco/lazy_cell.hpp`

## Why

Many values are expensive or impossible to build at program start: a parsed
configuration, a lookup table that needs the allocator, a driver handle.
You want to build them *the first time they are needed* and then reuse them.

`once_lock<T>` and `lazy_lock<T, F>` already do this safely across threads,
but they use atomic operations and a futex (a kernel wait/wake primitive).
When the value is only ever touched by one thread, or by one interrupt
context, that cost is wasted. `once_cell<T>` and `lazy_cell<T, F>` are the
single-threaded versions, matching Rust's `std::cell::OnceCell` and
`std::cell::LazyCell`. They cost one byte of state and never call the kernel.

They are never `Sync` (`is_sync_v` is false), so reloco's thread-safety
checks reject sharing them between threads. Use `once_lock` for that.

## `once_cell<T>`: a write-once box

```cpp
reloco::once_cell<reloco::string> name;

auto& s = name.get_or_init([] { return make_default_name(); });  // runs once
auto again = name.try_get();                                     // already set: again.value().get()
```

| Function | Meaning |
|---|---|
| `try_get()` | The value (`result<std::reference_wrapper<const T>>`), or `error::not_initialized` if empty |
| `try_get_mut()` | The value, mutable, or `error::not_initialized`; takes the cell exclusively |
| `try_set(v)` | Store `v`; `error::already_exists` if already set |
| `get_or_init(f)` | Return the value, calling `f()` (returns `T`) if empty |
| `get_or_try_init(f)` | Same, but `f()` returns `result<T>` and the value comes back as `result<std::reference_wrapper<const T>>`; a failure leaves the cell empty so you can retry |
| `take()` | Move the value out and empty the cell; `error::not_initialized` if empty |

### Re-entrancy

If the initializer function touches the *same* cell (for example by calling
`get_or_init` on it), there is no value to return yet. reloco treats that as
a bug and stops with a checked assertion rather than running the
initializer twice.

## `lazy_cell<T, F>`: initialize on first use

The closure is given once, at construction, and runs on first dereference:

```cpp
reloco::lazy_cell table([] { return build_lookup_table(); });
use(*table);        // builds on first use
use(table->size()); // reuses the same value
```

The type of `T` is deduced from the closure's return type.
