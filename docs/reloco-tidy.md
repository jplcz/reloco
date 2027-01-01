# reloco-tidy

`reloco-tidy` is a clang-tidy plugin that checks C++ code by Rust's memory-safety rules: borrows,
moves, unsafe operations, initialization and thread safety. It works out what code borrows from the
code itself. The annotations it asks for are hints for clang and other tools; it checks them against
the code and never relies on them. The only thing it trusts without checking is the unsafe mark,
`RELOCO_UNSAFE("reason")`.

The rules, each with the bad and good cases that specify it, are in
[reloco-tidy-rules.md](reloco-tidy-rules.md). The mistakes they are made against, with public
vulnerabilities of each kind, are in [unsafe-patterns.md](unsafe-patterns.md).

## Checks

| Check | Reports |
|---|---|
| `reloco-borrow` | Borrows that are used after their owner is changed, moved or destroyed; use after move; aliased mutable arguments; members that borrow other members (declaration order, movable self-borrows); copies and moves that make two owners; `unique_ptr<Derived>` converted to `unique_ptr<Base>` when `Base` has no virtual destructor |
| `reloco-unsafe` | Unsafe operations outside unsafe code: raw pointer dereference and arithmetic, C arrays, aliasing casts, union reads, mutable globals, unchecked standard-library access, raw allocation, and calls to functions marked unsafe. Also reports unsafe marks that have no reason |
| `reloco-uninit` | Locals read before they are initialized on every path; a pure virtual reached from a constructor or destructor |
| `reloco-index` | In unsafe code, an index whose own check is wrong: signed and never compared with 0, or a limit past the end of the array. Anywhere, a 32-bit product or sum widened to 64 bits when it may have wrapped already (write `std::size_t{a} * b`), and a size that is added up, multiplied or rounded up without a proof that it fits, for an allocation, an offset or a comparison: use `checked_add`, `saturating_sum` or `wrapping_add` ([which one](unsafe-patterns.md#sizes-which-function-to-use)). `reloco-index.Strict: true` adds sums of the object's own members |
| `reloco-surprise` | Code that compiles and does something else than it says, with what to write instead: moves that copy, guards without a name, dropped results, slices (rule P1); numbers that are cut, wrap in a check, or are asked for being true, questions with one answer (`i >= 0` of an unsigned `i`), an index checked after its use, loops that a step over the end does not stop, a plain `char` that is negative (P2); locks without a guard, null checks that come too late, `<=` in a sort, the length from `snprintf` added up, the padding of a struct sent as bytes (P3); what C functions return for an error and how many bytes they count, such as -1 of `read` as a length, `!fd`, `malloc(strlen(s))` (P4); conditions with one answer, orders that are none, two owners of one pointer, atomics that are too weak, `memset` of a secret that is left out (P5); the default allocator in a function or object that was given another one (P7); `SIZE_MAX`, `npos` or -1 for "there is none" in a sum, as an index or as a length, and shifts, differences and divisors that are wrong by the conditions around them (P8); lengths and places that are wrong for the one input nobody asked about, such as a message shorter than its header (P9); what happens in the other case: memory nobody asked about, a size that is noted before there is room for it, a length from before the text grew, a loop whose step is 0 (P10). `reloco-surprise.Strict: true` adds what is more often right than wrong: a divisor that may be 0, every shift by `width - n`, every unsigned difference in a comparison that may wrap, every shift widened afterwards, `map[key]` that is only read, an optional ordered against a value, a hash table of names whose hash everyone can compute (use `reloco::keyed_hash` for names from outside) |
| `reloco-atomic-context` | Calls that may sleep in atomic context (spinlock held, interrupts or preemption off), and atomic-only calls (per-CPU data) outside it |
| `reloco-send-sync` | Values that cross threads but are not Send, and sharing of values that are not Sync |
| `reloco-static-string` | `RELOCO_STATIC_STR` parameters given storage that is not static |
| `reloco-annotation` | Lifetime hints that are missing, or that say something the code does not do |

## Building

The plugin is loaded into clang-tidy, so it must be built with Clang. Its LLVM major version must match
the `clang-tidy` that loads it.

```bash
cmake -S reloco-tidy -B build-reloco-tidy -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=clang++-24
ninja -C build-reloco-tidy
ctest --test-dir build-reloco-tidy          # the rule spec (reloco-tidy/spec)
```

The build uses the newest `/usr/lib/llvm-N` that has the clang-tidy development headers. Set
`RELOCO_TIDY_LLVM_VERSION` or `RELOCO_TIDY_LLVM_ROOT` to pick another.

## Running

```bash
clang-tidy-24 --load=build-reloco-tidy/libreloco-tidy.so --checks='-*,reloco-*' --header-filter='.*' \
    -p build src/foo.cpp
```

`tools/clang-tidy-reloco` is a wrapper that always loads the plugin, for IDEs and scripts. Set
`CLANG_TIDY` and `RELOCO_TIDY_PLUGIN` to override the defaults.

### From CMake

```cmake
add_subdirectory(<reloco>/reloco-tidy)          # or set RELOCO_TIDY_PLUGIN to a built libreloco-tidy.so
include(<reloco>/reloco-tidy/RelocoTidy.cmake)
reloco_tidy_attach(my_target)                   # checks my_target's sources on every build
reloco_tidy_add_target(my_lint TARGETS a b)     # a separate `ninja my_lint`
```

`RELOCO_TIDY_CHECKS` (default `-*,reloco-*`) and `RELOCO_TIDY_HEADER_FILTER` (default `.*`) set the
clang-tidy options. In reloco itself, `-DJPLCZ_RELOCO_BUILD_TIDY=ON` builds the plugin and adds
`jplcz_reloco_tidy`, which checks every public header.

## Unsafe code

`RELOCO_UNSAFE("reason")` marks a block, a single statement's declaration, or a function. It is Rust's
`unsafe`:

* **On a block:** the block may use unsafe operations. The reason states why they are sound here.
* **On a function:** callers must be in unsafe code. The reason states the contract callers must keep.
  As in Rust 2024, the mark does not make the function's body unsafe code: each unsafe operation in
  the body needs its own block, saying why the operation is sound given the contract. The report's
  fix-it wraps the whole body in one block with the function's reason, as `cargo fix` does. Narrow
  that block afterwards where you can.

```cpp
RELOCO_UNSAFE("callers pass a live block this context returned")
void release(void *p) noexcept;

RELOCO_UNSAFE("callers pass a pointer to n writable bytes")
void zero(char *p, std::size_t n) noexcept {
  RELOCO_UNSAFE("the caller passes n writable bytes at p") { std::memset(p, 0, n); }
}

void drop(handle &h) noexcept {
  RELOCO_UNSAFE("h.ptr is the block allocate() returned, released once here") { release(h.ptr); }
}
```

Unsafe code is still borrow-checked, and every other check still runs inside it. A function is unsafe
only because of its mark, never because of its name or namespace. Keep each unsafe block to the
statements that need it. Never mark a whole file.

Unsafe code may not make a reference to a mutable non-Sync global (Rust 2024's `static_mut_refs`):
no `T &` bound to it, no reference parameter, no member call on it, no range-for over it. Read or
write it as a place, or take its address and work through that raw pointer. Better still, make
it Sync (an atomic, a lock, a type built only of these).

A definition that makes its own symbol is unsafe too (Rust 2024's `#[unsafe(no_mangle)]` and
`#[unsafe(link_section)]`): an `extern "C"` function or variable with external linkage, an asm
label, an alias, a named section. Give the definition, or any declaration of it,
`RELOCO_UNSAFE_ATTR("why the symbol is sound")`.

## Hints

Each hint tells clang (and readers) something the code already does. `reloco-annotation` reports a hint
that is missing or wrong.

| Hint | Meaning |
|---|---|
| `RELOCO_LIFETIMEBOUND` | The result borrows this parameter, or the object when placed after the parameter list |
| `RELOCO_LIFETIME_CAPTURE_BY_THIS` / `RELOCO_LIFETIME_CAPTURE_BY(x)` | The parameter is stored in the object (or in `x`) |
| `RELOCO_OWNER` / `RELOCO_POINTER` | The class owns memory it hands out references to (`gsl::Owner`), or the class is a view (`gsl::Pointer`) |
| `RELOCO_SHARED_OWNER` | A reference-counted co-owner, like Rust's `Rc` |
| `RELOCO_PIN_LINK` | An immovable link that unlinks itself as it goes (`pin_list_hook`): its links keep no borrow, like Rust's `Pin` + `Drop` |
| `RELOCO_FREES(i)` | A function with no visible body frees its parameter `i` |
| `RELOCO_LT(a)`, `RELOCO_LT_RETURN(a)`, `RELOCO_LT_THIS(a)` | Named lifetimes, for a function with no visible body whose result borrows something other than what elision says |
| `RELOCO_STATIC_STR` | The parameter must be a string with static storage |
| `RELOCO_REQUIRE_SEND` / `RELOCO_REQUIRE_SYNC`, `RELOCO_SEND` / `RELOCO_NOT_SEND` | Thread-crossing parameters, and audited Send overrides |

## Suppressing one report

`// NOLINT(reloco-borrow): reason` (or `NOLINTNEXTLINE`) silences a single report. Give a reason every
time. A suppression is a claim the checker cannot verify, so prefer fixing the code, or an unsafe block
whose reason a reviewer can check.

## Locks

Following Rust (`lock_api::RawMutex`), locking is safe but a raw `unlock()` is unsafe: releasing a lock
the thread does not hold is undefined behaviour, or lets another thread into the data the lock guards.
Safe code releases through a guard (`unique_lock`, `shared_lock`, `guarded_mutex`), which knows it holds
the lock. A leaked lock only deadlocks, which is safe in Rust too.
