<!--
SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>

SPDX-License-Identifier: BSD-2-Clause
-->

# Lifetime safety, `value_ref`, and `value_ptr`

reloco combines type-level borrowing rules with optional compiler
annotations. The type system provides portable enforcement, while annotations
give supporting compilers additional information for diagnostics and static
analysis.

## Borrow persistent values with `value_ref`

`reloco::value_ref<T>` is a small, non-null reference wrapper for values
stored in type-erased metadata, registries, tasks, and other non-owning
structures. It accepts compatible lvalues and rejects rvalues:

```cpp
#include <reloco/value_ref.hpp>

task_metadata metadata{42};
reloco::value_ref ref(metadata);

consume(*ref);
consume(ref->id);

// Rejected: the temporary would be destroyed at the semicolon.
// reloco::value_ref dangling(task_metadata{42});
```

The wrapper stores only a pointer and does not extend the referenced object's
lifetime. The owner must outlive the `value_ref` and every copy of it.
`value_ref<T>` preserves mutable access to a mutable lvalue;
`value_ref<const T>` provides an explicitly read-only borrow:

```cpp
device state{};
reloco::value_ref<device> mutable_state(state);
mutable_state->reset();

reloco::value_ref<const device> observed_state(state);
inspect(*observed_state);
```

Class-template argument deduction preserves the lvalue's type, including
`const`. Explicit `value_ref<Base>` construction also accepts an lvalue of a
publicly derived type. Unrelated types and temporary values are rejected at
compile time.

The inspector's `concrete_metadata_map` uses `value_ref` to store
heterogeneous borrowed properties. See
[Inspector: metadata maps](inspector/metadata.md) for storage, iteration, and
formatting lifetime requirements.

`value_ref` is part of the main library interface rather than the inspector
subdirectory. Read-only adapters such as `hash_view`, `variant_view`, and the
`{fmt}` compatibility output iterator store `value_ref<const T>` explicitly.

`value_ref` never needs its own "unsafe" tier: its invariant (constructed only
from a valid lvalue, with no way to become null or dangle afterward) makes a
null check provably redundant, so `operator*` dereferences through
`value_ptr::unsafe_deref()` internally, inside a `RELOCO_UNSAFE("...")` block,
rather than paying for `value_ptr`'s checked-tier null guard on every access.
This is the same trade-off a hot-path caller makes explicitly with
`unsafe_deref()`, just applied once, centrally, by a wrapper whose own type
already proves the precondition.

## Store nullable borrows with `value_ptr`

`reloco::value_ptr<T>` is a nullable, non-owning pointer wrapper. It retains
ordinary pointer size and trivial-copy behavior while marking the type as
`RELOCO_POINTER` and marking raw-pointer construction and borrowed accessors
with `RELOCO_LIFETIMEBOUND`.

```cpp
device state{};
reloco::value_ptr<device> ptr(&state);

if (ptr) {
  ptr->reset();
}
```

`operator*` and `operator->` assert that the pointer is non-null before
dereferencing (`RELOCO_ASSERT`, the same "Checked" tier every other hardened
container in this library defaults to), so passing a null `value_ptr` into
them traps instead of silently invoking undefined behavior. Use `get()` or
`operator bool()` first when the pointer may be null and you want to avoid
even the trap:

```cpp
reloco::value_ptr<device> maybe(nullptr);
if (device *raw = maybe.get()) {
  raw->reset();
}
```

`unsafe_deref()` is the explicitly-unsafe tier: it only pays for a
`RELOCO_DEBUG_ASSERT`, which compiles out entirely under `NDEBUG` (unless
`RELOCO_DEBUG` is also defined), so it still catches bugs in debug and test
builds but has zero overhead once the null check has already been proven
elsewhere. It is also marked `RELOCO_UNSAFE`, so reloco-tidy requires every
call site to be inside a `RELOCO_UNSAFE("why it is sound")` block — making each
opt-out explicit, greppable and justified, not just documented in a comment:

```cpp
reloco::value_ptr<device> ptr(&state);
if (ptr) {
  RELOCO_UNSAFE("ptr is not null, checked just above") { ptr.unsafe_deref().reset(); }
}
```

Use `value_ref` when null is not a valid state and read-only access is enough.
Use `value_ptr` for optional references, mutable pointees, type-erased context
storage, and objects that must be rebound or default-constructed before a
context is available. Neither wrapper owns or extends the lifetime of the
pointed object.

The library uses `value_ptr` for retained type-erased inspector contexts,
symbol-resolution contexts, callback and container targets, metadata value
pointers, and PMR resources. Owning allocation links, static virtual tables,
and public C-style callback ABI fields remain raw pointers.

## Lifetime annotations

`reloco/lifetime.hpp` defines portable annotation macros:

| Macro | Meaning |
|---|---|
| `RELOCO_LIFETIMEBOUND` | A returned or stored borrow cannot outlive the annotated source |
| `RELOCO_OWNER` | The annotated type owns the storage reached through it |
| `RELOCO_POINTER` | The annotated type is a non-owning pointer-like wrapper |
| `RELOCO_UNSAFE("reason")` | Marks unsafe code, as Rust's `unsafe`: on a block, why it is sound; on a function, what its callers must ensure (see [reloco-tidy](reloco-tidy.md)) |
| `RELOCO_LIFETIME_CAPTURE_BY(...)` | Declares that one or more named parameters retain a borrow |
| `RELOCO_LIFETIME_CAPTURE_BY_THIS` | Declares that an object retains a constructor or member-function argument |
| `RELOCO_NONNULL(...)` | Declares pointer parameters that must not be null |
| `RELOCO_ATTR_ACCESS(...)` | Describes pointer access direction to GCC and Clang |
| `RELOCO_ATTR_ACCESS_SIZE(...)` | Associates pointer access with a size parameter |
| `RELOCO_NONSTRING` | Marks a character array as raw storage rather than a NUL-terminated string |
| `RELOCO_MALLOC_PAIR(...)` | Associates a GCC allocator with its matching deallocator |
| `RELOCO_ASSUME_ALIGNED(...)` | States the minimum alignment of a returned pointer |
| `RELOCO_DIAGNOSE_IF(...)` | Adds a Clang call-site diagnostic for an invalid argument condition |
| `RELOCO_MUSTTAIL` | Requires a Clang tail call when placed on a return statement |
| `RELOCO_COLD`, `RELOCO_HOT` | Marks whole functions as unlikely or likely execution paths |

The macros expand to compiler attributes when supported and otherwise expand
to nothing. They must therefore improve diagnostics without changing program
semantics or becoming the only enforcement of a lifetime rule.

Use the stronger contract macros only when their requirements hold on every
path. `RELOCO_ASSUME_ALIGNED` makes misaligned returns undefined behavior
(see [Over-alignment](alignment.md) for how `vector<T>`/`array<T, N>`/
`inline_vector<T, Capacity>` use it together with `alignment_of<T>`),
`RELOCO_MUSTTAIL` requires ABI-compatible caller and callee signatures, and
the consumable-state macros suit one-way state transitions rather than
resettable or idempotent objects. `RELOCO_MALLOC_PAIR` is for heap-like GCC
allocators that pair an allocation function with its matching deallocator; it
does not apply to non-owning views such as `span` or `string_view`.

### Consuming methods

A method that ends an object's useful life (a transaction's `commit`, a
writer's `end` or `finish`, handing a node to another container) takes the
object by value in Rust (`fn commit(self)`). In reloco it is `&&`-qualified,
and the caller hands the object over with `std::move`:

```cpp
class transaction {
public:
  transaction(const transaction &) = delete;
  transaction(transaction &&) noexcept = default;
  void write(reloco::string_view row) & noexcept;
  void commit() && noexcept; // consumes the transaction
};

transaction tx = conn.begin();
tx.write("row");
std::move(tx).commit();
tx.write("late"); // reloco-tidy: 'tx' is used after it was moved from
```

The compiler already rejects `tx.commit()` on an lvalue. reloco-tidy treats
`std::move(tx).commit()` as a move of `tx` (Rust: E0382), so any later use
is reported, on every compiler, including uses on one branch only or on a
later loop iteration. A member cannot be consumed through `*this` (Rust:
E0507). When the destructor does the same work as the consuming method (a
writer that closes itself if `end()` was never called), give both a private
`&`-qualified helper rather than consuming `*this` from the destructor (Rust:
`Drop::drop` takes `&mut self`).

A type whose copy is deleted is never Copy, even when C++ calls it trivially
copyable, so a move-only handle with no destructor is tracked like any other
owned value.

Make a method consuming only when the object has nothing left to do after
it. Methods that reset an object to an empty but usable state (an
`inplace_function`'s `reset()`, refilling an `uninit` slot) stay
`&`-qualified, as Rust's `&mut self` methods do.

### `checked_value<T>`: a runtime-checked move-only value

`<reloco/checked_value.hpp>` is a concrete, ready-to-use implementation of
a move-only wrapper that gives a value of type `T` Rust-like use-after-move
checking at runtime, on every compiler, on top of reloco-tidy's static check. Reach
for it instead of hand-rolling the pattern from scratch whenever "moved-from
values must not be used again" is the invariant you need.

Every instance is in one of two states:

- **`unconsumed`** — the value is present and every accessor is callable.
- **`consumed`** — the value has been moved out (via the move
  constructor/assignment or `take()`); further access traps at runtime via
  `RELOCO_ASSERT`, and reloco-tidy reports it statically.

```mermaid
stateDiagram-v2
    [*] --> unconsumed: construct
    unconsumed --> unconsumed: get, deref, clone
    unconsumed --> consumed: move construct or assign
    unconsumed --> consumed: take
    consumed --> unconsumed: assign a fresh value
    consumed --> [*]: destroy
    unconsumed --> [*]: destroy

    note right of consumed
        get, deref, take, and clone
        trap on this state via
        RELOCO_ASSERT, and reloco-tidy
        reports the use
    end note
```

The only way back from `consumed` to `unconsumed` is assigning a fresh
`checked_value` into the moved-from slot — exactly like reassigning a moved-
from Rust binding revives it as a new owned value:

```cpp
reloco::checked_value<int> a(1);
reloco::checked_value<int> b(std::move(a)); // a: unconsumed -> consumed
a.get();                                      // traps; reloco-tidy reports it

a = reloco::checked_value<int>(99);         // a: consumed -> unconsumed
a.get();                                      // fine again: 99
```

`checked_value<T *>` (the partial specialization for raw pointers) adds a
second, orthogonal axis: nullability. It keeps the same two-state
`unconsumed`/`consumed` states as the primary template, but its
dereferencing operators (`operator*`, `operator->`) additionally check the
pointer value itself, independent of that state:

```mermaid
stateDiagram-v2
    state consumed_check <<choice>>
    state null_check <<choice>>

    [*] --> unconsumed: construct

    unconsumed --> consumed_check: deref
    consumed_check --> TRAP_moved: moved from
    consumed_check --> null_check: not moved from
    null_check --> TRAP_null: null pointer
    null_check --> Dereferenced: non-null pointer

    unconsumed --> consumed: move or take
    consumed --> unconsumed: assign a fresh value

    note right of TRAP_moved
        RELOCO_ASSERT access after move
    end note
    note right of TRAP_null
        RELOCO_ASSERT dereferencing a null pointer
    end note
```

Because `get()`, `is_null()`, and `operator bool()` never dereference the
pointer, they only need the first check (`moved_from_`) and are safe to call
on a null pointer to test it before reaching for `operator*`/`operator->`:

```cpp
reloco::checked_value<widget *> p(maybe_null_widget());
if (p) {                 // operator bool(): moved_from_ check only
  p->render();            // operator->(): moved_from_ check + null check
}
```

`take()` on the pointer specialization additionally nulls the source's
pointer slot (on top of setting `moved_from_`), so a stale copy of the
pointer is never left behind to read — the same defense-in-depth `std::unique_ptr` gives its
moved-from state.

CTAD cannot select the pointer specialization from a bare `nullptr` literal:
`checked_value b(nullptr);` would deduce the unhelpful
`checked_value<std::nullptr_t>` (no null-checking at all), so that
instantiation is rejected with a `static_assert` pointing at the fix. Name
the pointee type explicitly instead:

```cpp
reloco::checked_value<widget *> p(nullptr); // OK: picks the T* specialization
```

Both the primary template and the pointer specialization also offer an
explicitly-unsafe tier: `unsafe_get()` (both templates) and `unsafe_deref()`
(pointer specialization only) skip `get()`/`operator*`/`operator->`'s
`RELOCO_ASSERT` in favor of `RELOCO_DEBUG_ASSERT`, which compiles out
under `NDEBUG` (unless `RELOCO_DEBUG` is also defined). Use them only once
`unconsumed` state (and, for pointers, non-null) is already established —
for example, right after construction — and the checked accessor's overhead is unacceptable on a hot
path. Like `value_ptr::unsafe_deref`, both are marked `RELOCO_UNSAFE`, so
every call site must be inside a `RELOCO_UNSAFE("why it is sound")` block:

```cpp
reloco::checked_value<widget *> p(&some_widget);

RELOCO_UNSAFE("p was just built from a live widget: unconsumed and not null") {
  p.unsafe_deref().render();
}
```

See `include/reloco/checked_value.hpp` and `tests/test_checked_value.cpp`
for the full API (`take()`, `clone()`) and worked examples.

### `RELOCO_UNSAFE` covers the whole library, not just these types

The explicitly-unsafe tier described above is not unique to `value_ptr`,
`value_ref`, and `checked_value`. Every pre-existing `unsafe_*` accessor in
the hardened containers — `array::unsafe_at`/`unsafe_front`/`unsafe_back`,
`span::unsafe_subspan`/`unsafe_data`/`unsafe_at`/`unsafe_front`/
`unsafe_back`/`unsafe_first`/`unsafe_last`, and
`string_view::unsafe_front`/`unsafe_back`/`unsafe_substr`/`unsafe_data`/
`unsafe_remove_prefix`/`unsafe_remove_suffix` — is also marked
`RELOCO_UNSAFE`. This makes the whole library's explicitly-unsafe tier
uniformly enforced: a call to *any* `unsafe_*` method outside a
`RELOCO_UNSAFE` block, anywhere, is a reloco-tidy `reloco-unsafe` diagnostic,
not just a documented convention. Running reloco-tidy over the library and
tests with zero diagnostics is the acceptance gate.

Strict Clang builds explicitly enable the supported `-Wdangling`,
`-Wdangling-gsl`, `-Wdangling-assignment-gsl`, `-Wdangling-field`,
and `-Wreturn-stack-address` diagnostics. CMake probes each flag
before adding it, so older Clang and AppleClang releases remain supported.
These diagnostics are treated as errors when
`JPLCZ_RELOCO_ENABLE_STRICT_WARNINGS` is enabled.

Unsafe code is checked by reloco-tidy, not by Clang's `-Wunsafe-buffer-usage`:
its `reloco-unsafe` rule reports raw pointer dereference and arithmetic, C
arrays, aliasing casts, union reads and calls to unsafe functions outside a
`RELOCO_UNSAFE("reason")` block, and an empty reason. See
[reloco-tidy](reloco-tidy.md) for how to run it.

Use `RELOCO_LIFETIMEBOUND` on parameters or accessors whose result borrows
from an input or from `*this`. Mark owning containers with `RELOCO_OWNER`
and non-owning views or reference wrappers with `RELOCO_POINTER`. Add
`RELOCO_LIFETIME_CAPTURE_BY_THIS` to constructors or member functions that
retain an input borrow in the object. Use `RELOCO_LIFETIME_CAPTURE_BY(...)`
when another named parameter is the capturer instead. On constructors,
`RELOCO_LIFETIMEBOUND` and capture-by-`this` have equivalent Clang lifetime
semantics; capture-by-`this` is additionally useful for void-returning setters:

```cpp
class RELOCO_POINTER packet_view {
public:
  explicit packet_view(
      reloco::span<const std::byte> source RELOCO_LIFETIMEBOUND
          RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept;

  void rebind(
      reloco::span<const std::byte> source
          RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept;

  reloco::value_ptr<const std::byte>
  data() const noexcept RELOCO_LIFETIMEBOUND;
};
```

The public API applies these contracts to the main borrowing boundaries:

- `value_ref<T>`/`value_ptr<T>` are pointer-like and never extend the
  lifetime of what they borrow.
- `span<T>`/`string_view` bind their `data()`, `begin()`/`end()`, and
  subview-returning operations to the underlying storage, not to the view
  object itself.
- Any wrapper that stores a `span`/`string_view`/`value_ptr`/`value_ref`
  member should propagate `RELOCO_LIFETIMEBOUND` on constructors and
  accessors that expose or capture that borrow, following the pattern above.

Prefer deleted rvalue overloads, reference-qualified accessors, and constrained
constructors for portable enforcement. An annotation alone cannot prevent a
dangling reference on compilers that ignore it.

See [Container contract](container-contract.md) for a copy-paste template
applying these annotations, `RELOCO_BLOCK_RVALUE_ACCESS`, and the tri-tier
accessor convention together to a new container.

## Unsafe buffer boundaries

`RELOCO_UNSAFE("why it is sound") { ... }` blocks delimit the implementation
statements that intentionally perform raw buffer operations. Keep each block
as small as the operation it vouches for (never a whole file or class), and
place checked public APIs around them.

The implementations of `span` and `array` form the first such audited
boundaries. Their public operations perform bounds and capacity checks, while
their implementations necessarily use built-in arrays and pointer arithmetic
to provide C++17-compatible storage primitives.

`reloco::unsafe::ptr_cast` and `reloco::unsafe::unchecked_address` make
explicit the points where code leaves ordinary type and lifetime guarantees.
Use them only after validating alignment, bounds, mutability, and owner
lifetime.
