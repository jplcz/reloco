# Marker types: `manually_drop` and `phantom_data`

`include/reloco/markers.hpp`

## `manually_drop<T>` (Rust `ManuallyDrop`)

### Why

Normally a `T` is destroyed when its owner goes out of scope. In kernel and
embedded code that is sometimes wrong: you may hand a buffer to a DMA
(direct memory access) engine, pass an object to another core, or give it to
a C API that will free it later. If the C++ owner still destroys it at scope
exit, the other side is left with a dangling object.

`manually_drop<T>` holds a live `T` and simply never destroys it by itself.
You decide when (or whether) destruction happens.

### How

```cpp
reloco::manually_drop<reloco::vector<int>> v;   // constructed, never auto-destroyed
(*v).try_push_back(1);
hand_to_hardware(v->data());

v.drop();                                        // run the destructor now, exactly once
// or: auto owned = std::move(v).into_inner();   // back to a normal owned value
```

- `get()`, `*` and `->` access the value; they are lifetime-bound to the
  wrapper and deleted on temporaries.
- `drop()` runs the destructor. Call it at most once and never touch the value
  afterwards.
- `into_inner() &&` moves the value out; the returned object is destroyed
  normally.
- Doing neither leaks the value on purpose (Rust's `mem::forget`).

## `phantom_data<T>` (Rust `PhantomData`)

### Why

Sometimes a type should depend on another type without holding one, so that
different uses cannot be mixed up: `handle<Uart>` must not be accepted where
`handle<Spi>` is expected, yet both are just an integer.

### How

```cpp
template <typename Tag> struct handle {
  int id;
  reloco::phantom_data<Tag> tag;   // zero size, carries Tag in the type
};
```

All `phantom_data` values compare equal and are copyable.

## Why there is no `pin`

Rust's `Pin` guards against moving a value by bitwise copy. C++ never moves
objects behind your back; a type that must not move declares its move
constructor `= delete`, and the compiler enforces it. So no wrapper is needed.
