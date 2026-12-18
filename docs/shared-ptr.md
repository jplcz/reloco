# `shared_ptr`: reference-counted ownership, including inside legacy C structures

Headers: `reloco/shared_ptr.hpp`, `reloco/shared_ref.h`

## Why

`shared_ptr<T>` lets several owners keep one object alive; the object is
destroyed when the last owner lets go. Allocation goes through an
`allocator_ref` and every constructor-like entry point returns `result<...>`,
so out-of-memory is a value, not an exception.

## Counting owners and observers

Why: it is often useful to ask "am I the only owner?" before mutating
shared state, or to hand out a non-owning observer. These helpers mirror
Rust's `Rc`/`Arc` methods.

```cpp
auto a = reloco::try_create_shared<config>(...).value();
auto watcher = reloco::downgrade(a);   // weak_ptr: observes, does not own
auto b = a;

a.strong_count();   // 2 owners (same as use_count())
a.weak_count();     // 1 observer
a.is_unique();      // false: one owner AND no observers is required
reloco::ptr_eq(a, b);   // true: both share one allocation

auto again = watcher.upgrade();   // result<shared_ptr>; error::pointer_expired once all owners are gone
```

`enable_shared_from_this` keeps a hidden `weak_ptr` inside the object so it can
hand out `shared_from_this()`. That hidden observer is not counted by
`weak_count()`, so `is_unique()` still reports true for a sole owner. Counts
are a snapshot: with several threads they can change right after you read them.

## Storing a reference in a legacy C structure

A C structure (a kernel object, a `void *user_data` callback slot) cannot hold
a C++ `shared_ptr`, yet it sometimes must keep an object alive until some later
event. `unsafe_release` / `unsafe_adopt` move one owning reference into plain C
storage and back, without touching the reference count.

A `shared_ptr` is two pointers: the object it points at and its control block
(the hidden refcount record). `struct reloco_shared_ref` in `shared_ref.h`
stores both, so even aliasing pointers (`static_pointer_cast`, the aliasing
constructor) round-trip exactly.

```c
#include <reloco/shared_ref.h>

struct legacy_request {
  int id;
  struct reloco_shared_ref payload; /* owns one reference while block != NULL */
};
```

```cpp
#include <reloco/shared_ptr.hpp>

void submit(legacy_request &req, reloco::shared_ptr<job> job) {
  RELOCO_UNSAFE("the slot is empty: it takes the one reference job gives up") {
    req.payload = job.unsafe_release(); // job is now empty; count unchanged
  }
}

void complete(legacy_request &req) {
  RELOCO_UNSAFE("the slot holds the one reference submit() released, adopted exactly once") {
    auto job = reloco::shared_ptr<job>::unsafe_adopt(req.payload); // count unchanged
    req.payload = RELOCO_SHARED_REF_INIT;                          // slot no longer owns anything
  }                                                                // job released here
}
```

### Rules

- A slot filled by `unsafe_release` owns **exactly one** reference. Adopt it
  exactly once: a missed adopt leaks the object, a double adopt releases one
  reference too many and can free the object while others still use it.
- Copying the struct does **not** add a reference. Clear the slot after
  adopting so it cannot be adopted twice.
- C code may read `ptr` while the slot owns a reference, but must never touch
  `block`.
- `unsafe_adopt` must be given the same `T` the slot was released from.
- Both functions are marked `RELOCO_UNSAFE`, so call them inside a
  `RELOCO_UNSAFE("reason")` block like the ones above. An empty `shared_ptr` releases to
  `{NULL, NULL}`, and adopting that yields an empty `shared_ptr`.
