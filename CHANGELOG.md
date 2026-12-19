# Changelog

## Unreleased

reloco now follows Rust's memory-safety model. reloco-tidy v2 replaces v1: it checks borrows, unsafe code, Send/Sync
and atomic context, and the library was brought in line with it. Every rule, with the Rust rule it follows and
examples, is in `docs/reloco-tidy-rules.md`.

### Added

- `RELOCO_UNSAFE("reason")`: unsafe blocks and functions (Rust's `unsafe { }` / `unsafe fn`); the reason is required.
- `unsafe_cell<T>` (Rust's `UnsafeCell`).
- `local_task<T>`: a task that never leaves the thread running it (a Rust future that is not Send, on a `LocalSet`);
  reloco-tidy checks each such coroutine stays, and trusts the type where the coroutine is not visible (T4).
- `reloco::io`: `reactor::poller` runs a callback every loop round for hardware without interrupts;
  `reactor::event` (manual reset) with `event_waiter` and `wait_event`; `spawn` takes a `local_task`;
  `RELOCO_IO_PLATFORM_HEADER` names the header of a `RELOCO_IO_PLATFORM`; `io::task_handle` joins or aborts a task.
- reloco-tidy: a static built only of atomics, locks and constants (an array of atomics) is safe to use, as a Rust
  `static` of a Sync type (C14).
- reloco-tidy: `lifetime_capture_by(param)` is derived and checked like `lifetime_capture_by(this)`, and the
  argument's holder borrows it at the call (A2).
- `is_from_bytes_v<T>` and `RELOCO_FROM_BYTES(T)` (zerocopy's `FromBytes`), with `from_ref`, `bytes_of_mut` and
  `read_from_prefix<T>`.
- `static_ref<T>` and `static_ptr<T>` (Rust's `&'static T` and `Option<&'static T>`); they carry no borrow.
- `optional<T &>`, also named `optional_ref<T>` (Rust's `Option<&T>`), and `expected<T &, E>` (Rust's
  `Result<&T, E>`): made only from a reference, safe to read, rebind on assignment; `optional::as_ref()`/`as_mut()`.
- `lifetime.hpp`: `RELOCO_SHARED_OWNER`, `RELOCO_FREES(i)`, `RELOCO_LT_INNER`, `RELOCO_REQUIRE_SEND_IF`,
  `RELOCO_MAY_MIGRATE`/`_IF` and `RELOCO_STAYS_ON_THREAD`.
- reloco-tidy rules B13 (nested lifetimes), T3 (sleeping in atomic context) and T4 (Send across coroutine
  suspensions).
- `sink::to<&T::write>(object)` (`fmt.hpp`).
- `c_file.hpp` (with `RELOCO_HAS_STDIO`): `c_file`, a borrowed C stdio stream (`out()`/`err()` safe, `from_raw`
  unsafe), and `owned_c_file`, which opens and closes one.
- `RELOCO_DISABLE_STDIO` turns off everything that uses C stdio (`RELOCO_HAS_STDIO`).
- `c_fd.hpp`: `basic_c_fd`/`basic_owned_c_fd` (Rust's `BorrowedFd`/`OwnedFd`) over system traits returning `result`,
  so kernels can plug in their own calls; `c_fd`/`owned_c_fd` use POSIX (`RELOCO_HAS_POSIX_FD`, off with
  `RELOCO_KERNEL` or `RELOCO_DISABLE_POSIX_FD`).
- `phantom_borrow<T>` and `RELOCO_PHANTOM_BORROW` (Rust's `PhantomData<&'a T>`); reloco-tidy rule D5.
- Owning lists: `cursor_front()`, a cursor that edits through one borrow (Rust's `CursorMut`).
- `flat_map`/`flat_set` and their inline and SSO forms: `lower_bound`, `upper_bound`, `try_pop_first`,
  `try_pop_last`, `retain`.
- `spsc_ring_buffer::split()`: Send producer and consumer handles.
- `io_completion::poster()` and `basic_reactor::stopper()`: Send + Sync handles that wake or stop a reactor.
- `allocator_ref::unsynchronized(tag, context)` (unsafe).
- Fault points in `mpmc_queue` and `spsc_ring_buffer` (`RELOCO_ENABLE_FAULT_INJECTION`).
- `fuzz/`: libFuzzer harnesses checked against models and reference implementations, with allocation-failure
  injection. See `docs/fuzzing.md`.

### Changed

Breaking, unsafe code:

- Unsafe operations need `RELOCO_UNSAFE`: raw pointer dereferences, C functions taking raw pointers, `mutable`
  fields (other than cells, atomics and locks), unchecked enum conversions, `std::bit_cast` to types with invalid bit
  patterns, optimizer promises, inline assembly, `setjmp`/`longjmp` and `va_arg`.
- Now unsafe functions: `value_ptr`/`value_ref` `*` and `->`; raw `unlock()`/`unlock_shared()`; the constructors
  adopting a raw pointer; `inplace_function::unsafe_invoke()`; the `*_for_overwrite` functions;
  `thread::try_spawn`/`try_spawn_named`; `ref()` of unsynchronized allocators.
- Unsafe traits: a true `is_trivially_relocatable`, `is_send` or `is_sync` specialization, or `RELOCO_SYNC`, needs
  `RELOCO_UNSAFE("why it holds")`.
- Promise-attribute macros take a reason (`RELOCO_ASSUME_ALIGNED(alignment, reason)`, ...).
- `RELOCO_ASSERT` always checks; `RELOCO_DEBUG_ASSERT` compiles to nothing in release builds.
- Arithmetic undefined behaviour traps (UBSan trap mode; `JPLCZ_RELOCO_TRAP_UB`, on by default).
- reloco-tidy's borrow checker follows Rust more closely: escaping borrows must outlive the call, destructors use
  what their type borrows (drop check), and constructors must initialize every member.
- reloco-tidy: a borrow written through is exclusive, as Rust's `&mut`, from its creation to its last use: reading or
  borrowing the object meanwhile is reported (B1). A closure borrows its captures from creation, mutably if it
  writes them (B7).
- `span::as_writable_bytes()`, a writable `cast_to<U>()` and `try_cast_to<U>()` require `is_from_bytes_v`.

Breaking, threads and sharing:

- `spawn` requires `Send + 'static`; borrowing threads run in a `scope`.
- Locks, condition variables, semaphores, latches, barriers, `mpmc_queue`, the TLSF and arena allocator contexts and
  the io objects work through `const` members (Rust's `&self`).
- `guarded_mutex`, `rw_lock`, `guarded_seqlock`, `allocator_ref` and the queues declare Send/Sync;
  `function`/`function_ref` are not Send; `allocator_ref` is built only from a Sync context; `cancellation_token` is
  Send/Sync when `cancellation_source` is Sync.
- io: callbacks receive their own handle; on a `multi_threaded` reactor callbacks and awaiting coroutines must be
  Send, and only there are the handles Send/Sync; `io::spawn`, `static_executor` and `poll_task` check where a task
  finishes; `work_guard` is `io_work_guard<Reactor>`.
- Coroutine tasks read their waker from their promise (`current_waker(handle)`); `sleep_until` takes no waker, and
  `timer_queue`'s operations are `const`.
- `manual_platform`'s idle hook is lent for one call: `manual_platform::with_idle(backend, hook, body)`.

Other breaking changes:

- Reference results are `result<T &>` / `optional<T &>` instead of `result<std::reference_wrapper<T>>` /
  `optional<std::reference_wrapper<T>>`, everywhere: `r->get()` becomes `*r`, `r->get().m` becomes `r->m`.
  `RELOCO_TRY` on one yields a `std::reference_wrapper<T>` (a statement expression cannot yield a reference).
- `once_cell`/`once_lock`: `try_get()`/`try_get_mut()` return reference results;
  `lazy_cell::try_get_if_initialized()`; `deferred_allocator_context::try_bound()`.
- `optional` and `expected` have a hidden trailing template parameter (so clang's lifetime analysis can tell the
  owning and reference forms apart); forward-declare them only through `optional.hpp`/`expected.hpp`.
- `mutable_container_ref::try_at(key)` borrows the key, as `at(key)` does.
- What `span` hands out (elements, `data()`, iterators, subviews) borrows the viewed data, not the span object, as
  with Rust's `&'a [T]`: reading through a temporary span is allowed, and a function returning into a by-value span
  parameter marks it `RELOCO_LIFETIMEBOUND`. Tree and ring-buffer iterators' `*` borrow the container, not the iterator.
- `flatten()`/`flat_map()` over ranges held by value yield elements by value (the references dangled).
- `arena_mark` is a plain value.
- `optional<T>` of a trivially copyable `T` is trivially copyable and `constexpr`, as Rust's `Option<T: Copy>`: a
  move copies and leaves the source as it was (other `T` still empty the source).
- `optional::as_deref()`/`as_deref_mut()` and `variant::as<T>()` return `optional<T &>`.

Also changed:

- Lifetime hints added or corrected across the containers, `json`, the readers, `lru_cache`, `any`, `function`,
  `bytes`, `spawn`, the allocators and the intrusive containers; `weak_rc`, `weak_ptr`, `outline_vector`, `outline_vec_deque`, `keyed_intrusive_registry`
  and the allocator contexts are owners.
- Internals restructured so borrows no longer overlap (`lru_cache`, `intrusive_hash_table`, `channel`, the
  intrusive lists, `fd_table`, `inflate`).
- `ref_cell::try_borrow_mut()`/`borrow_mut()` are `const`.
- reloco-tidy: a move of a Copy type (trivially copyable and destructible) is a copy, not a move (B5).
- reloco-tidy: a closure's result borrows only what its body returns from each capture (`[&ts] { return
  ts.error_here(); }` borrows the source, not `ts`), and a reference member handed out borrows what the object
  borrows, not the object (B7, B13).
- reloco-tidy: an argument holding a borrow (a closure, a view) keeps it for the whole call, so
  `grow(v, [&v] { ... })` with a callee that writes `v` is reported (B2); recursive member functions no longer
  make their results borrow the object itself (B13).
- reloco-tidy: a generic `is_from_bytes` impl (a partial specialization) counts for the fields it covers, also
  one that forwards to its element and takes any length, as `[T; N]` (C16).
- `string_view` is Send and Sync (`&str`), and so is a `span` of Sync elements (`&[T]`). reloco-tidy treats a
  `RELOCO_STATIC_STR` field as `&'static str`: Send, Sync and not an unsafe field type (D1).
- reloco-tidy: making a pointer from an address (`reinterpret_cast<T *>(addr)`) is safe, as Rust's
  `addr as *const T`; dereferencing it stays unsafe (C14).
- reloco-tidy: a const member function whose result borrows the object lends it shared, as Rust's `fn alloc(&self)
  -> &mut T`: writing through one result no longer conflicts with another, so bump allocations live together (B1).
- `lz4_decompress_block` rejects a block ending with fewer than five literals; `json_reader` reads `-0` as unsigned 0.

### Removed

- `RELOCO_BEGIN_/END_UNSAFE_CODE`, `RELOCO_BEGIN_/END_SAFE_CODE`, `RELOCO_BEGIN_/END_UNSAFE_BUFFER_USAGE`,
  `RELOCO_UNSAFE_BUFFER_USAGE`, `JPLCZ_RELOCO_ENABLE_UNSAFE_BUFFER_USAGE` and
  `scripts/check-unsafe-buffer-usage.sh`, replaced by `RELOCO_UNSAFE` and reloco-tidy. Names like `unsafe_*` no
  longer make a function unsafe.
- `RELOCO_CHECKED`.
- reloco-tidy v1 (`tools/tidy`, `docs/safety-checker.md`) and its annotations, which v2 derives from the code:
  `RELOCO_LOCK_IMPL`, `RELOCO_ACQUIRES`/`_SHARED`, `RELOCO_RELEASES`, `RELOCO_TRY_ACQUIRES`/`_SHARED`,
  `RELOCO_LEGACY_LOCK`, `RELOCO_ATOMIC_EXEMPT`, `RELOCO_COPYABLE`, `RELOCO_BORROW_EXEMPT`, `RELOCO_COPIES`,
  `RELOCO_CONSUMES`, `RELOCO_OUT`, `RELOCO_MUST_CONSUME`, `RELOCO_UNGUARDED`, `RELOCO_SAFE_MATH`.
- `static_executor::current_waker()` and `poll_task`'s `waker_slot`.

### Fixed

- Memory errors: `join_handle::detach()` freed the result slot early; a `thread_scope` closure outlived `scope()`;
  a moved-from `bytes` could read freed memory; a failed `malloc_allocator::expand_in_place` corrupted the heap;
  `sso_vector` destroyed relocated elements twice; `spsc_ring_buffer::try_peek_object` read out of bounds;
  `ring_buffer` without storage divided by zero; `optional::emplace`/`insert`/`replace` with an argument inside the
  old value (now a debug assert).
- `expected`'s converting constructor turned a `false` `result<bool>` into `true` on gcc 11 and 12.
- Containers grow on allocators without `reallocate`.
- `try_adopt_shared` no longer marks its pointer `RELOCO_LIFETIMEBOUND`: the result owns the object, it does not
  borrow it (clang's `-Wlifetime-safety` reported freeing it after a failed adopt).
- `vec_deque::clear()` with non-trivial destructors; `json_serialize` with empty byte sequences; `wrapping_mul` of
  narrow types; string padding, replacement, assignment and growth; `token_bucket` overflow;
  `ring_buffer::align_write_head`; `shuffle` self-swaps; `lru_cache::try_put` error handling.
- `io::basic_reactor::poll` runs each object at most once per pass.
- reloco-tidy: a member that stores an argument through a lock guard, a range-for element, a local reference or an
  `optional<T &>` assignment now needs (and justifies) `lifetime_capture_by(this)`; passing a `&` argument on to a
  member that stores it is no longer reported as a use while the object borrows it (A2).
- reloco-tidy, found by porting rustc's borrow-check tests (`reloco-tidy/spec/rustc`): writing through a reference
  uses it; assigning to a value with a destructor drops the old one; an argument's borrow starts where it is
  evaluated; a closure argument's writes are the call's, and so are a lambda's called where it is made (B1, B7,
  B8); moving a member out leaves the rest usable and the member moved (B5); two written arguments that reach one
  object conflict; sibling fields behind a reference are disjoint; writing an owner's element (`*box`, `v[i]`) or
  through `p->f()` writes the owner. `pmr` containers copy the text they are given.
- `json_reader` and `cbor_reader` errors are final.
- Builds: gcc 11 and 12; GCC warnings (`crc.hpp`, `expected<void, E>`, tests); macOS (`io/posix.ipp`); MSVC
  (`thread_scope::spawn`, io callbacks that take no handle). Clang builds add `-Wshadow-uncaptured-local`, so they
  catch the shadowing GCC's `-Wshadow` reports.
- reloco-tidy: derived facts no longer depend on query order; stores through references, views, element
  accessors and members of a returned local are tracked; a raw pointer handed back to its source's unsafe function no longer makes it borrow from
  itself; `std::copy`'s result; overstated `lifetimebound` is reported; borrows through `RELOCO_TRY` (statement
  expressions), `std::reference_wrapper` and `expected<T &, E>`'s constructor are tracked.

## v0.9.0

### Added

- `RELOCO_NO_SANITIZE_ADDRESS` (also HWASan and the kernel KASAN/KHWASAN), `RELOCO_NO_SANITIZE_THREAD`, `RELOCO_NO_SANITIZE_MEMORY` and `RELOCO_NO_SANITIZE_UNDEFINED` (`detail/compat.hpp`): turn off one sanitizer in one function, for code that must read memory a sanitizer flags (stack high-water marks, crash handlers). They expand to nothing where unsupported.
- `mpmc_queue.hpp`: `inline_mpmc_queue<T, Capacity>`, `outline_mpmc_queue<T>` and `heap_mpmc_queue<T>`, a bounded, lock-free, multi-producer/multi-consumer FIFO (Vyukov's design). Elements need only a `noexcept` move constructor and destructor. Neither `try_push` nor `try_pop` ever waits for another thread, so both are safe from interrupt handlers. An `inline_mpmc_queue` at namespace scope is constant-initialized.
- `btree_map.hpp`/`btree_set.hpp`: `btree_map<Key, Mapped, Compare, B>` and `btree_set<T, Compare, B>`, ordered containers backed by a B-tree (up to `2B - 1` elements per node, always balanced), with the same API as `tree_map`/`tree_set`. Elements need a `noexcept` move constructor, insertions and removals invalidate references, and `append` is the fallible `try_append`. A failed insertion changes nothing; nothing recurses.
- `inflate.hpp`: `inflate`, `zlib_decompress` and `gzip_decompress` (with checksum verification) and `gzip_uncompressed_size`, decoding into a caller buffer with a caller-provided `inflate_workspace`.
- `lz4.hpp`: LZ4 block compression and decompression, the LZ4 frame format (checksums, content size, linked or independent blocks) and decoding of the legacy format Linux uses, with a caller-provided `lz4_compress_state`.
- `adler32.hpp`: Adler-32 with the `crc` presets' interface.
- `xxhash.hpp`: `xxh32_hasher` and `xxh32`, XXH32 matching the reference.
- `cbor.hpp`, `json_stream.hpp` and `data_event.hpp`: streaming CBOR (RFC 8949) and strict JSON (RFC 8259) writers and pull readers sharing one event model, never allocating; CBOR uses preferred serialization.
- `json.hpp`: `json`, an nlohmann::json-style document value: parse JSON or CBOR, inspect with `get<T>()` and a missing-aware `operator[]`, change with `try_set`/`try_push_back`, write back as either. Fallible, allocator-aware, and iterative throughout, so nesting depth costs no stack.
- `json_serialize.hpp`: nlohmann-style class serialization. Describe types with `RELOCO_JSON_FIELDS` (plus `_WITH_DEFAULTS` and `_INTRUSIVE` variants) and `RELOCO_JSON_ENUM`, or write ADL `to_json`/`from_json` hooks or a `json_adapter<T>`. Convert through a `json` value (`json::try_from`, `get<T>`, `get_to`) or stream straight to and from JSON text and CBOR (`write_json`, `write_cbor`, `read_json`, `read_cbor`, `write_data`, `read_data`) without allocating. Built-in support for strings, `optional`, sequences, maps, byte containers and `fixed_point` (exact decimal conversions in integer arithmetic, so fractional values work without floating point), and `data_path` reports where a read failed as a JSON Pointer. Reads take an allocator (`default_allocator()` unless given) for everything they allocate in the caller's value, separate from the document's allocator. Without `RELOCO_ENABLE_FLOAT`, `json_writer::float_bits` (and dumping a `json` value holding a float) writes the shortest round-trip decimal in integer arithmetic for magnitudes from 2^-70 to 2^64, which covers every `fixed_point` value.
- `json`: null, booleans and numbers carry no allocator. Values stored in a document take its allocator, and are copied into it when they own memory from another. `dump(alloc)`, `to_cbor(alloc)`, `swap`, and `nullptr` overloads of `try_set`/`try_push_back` were added.
- `json::read_from` reads one value from a reader positioned inside a larger document; `json::try_append` adds an object entry without looking for an existing one.
- `RELOCO_ENABLE_FLOAT`: opt-in floating point for JSON text (`strtod`/`snprintf`). Without it CBOR floats still pass through as `double` bits.
- `base64.hpp` and `hex.hpp`: strict base64 (standard and URL alphabets, padded or not) and hex encoding and decoding into caller buffers.
- `io/reactor.hpp`: `reloco::io::basic_reactor<Platform>`, a single-threaded event loop over readiness watches (level, edge and oneshot), timers (red-black tree, drift-free periodic timers with overrun counts) and posted completions. Objects are intrusive and nothing allocates. `notify`, `post` and `stop` are lock-free and safe from other threads and interrupt handlers. Everything environment-specific sits behind a small platform contract, so the same loop runs in a kernel.
- `io::multi_threaded`: many threads run one reactor, objects are usable from any thread, one object's callbacks never overlap, `reactor::strand` serializes a group, and destroying an object waits for its callback running elsewhere. Locks come from the platform's `sync` (`posix_sync` for the user-space platforms), so kernels use their own.
- `io::basic_reactor::cancel_signal` and `cancel_slot`: a sticky stop request that `emit()` raises from any context (lock-free, interrupt-safe) and that runs every connected slot's callback on the reactor.
- `io/signals.hpp`: `io::signal_set` delivers POSIX signals on a reactor (`async_wait`, and `co_await io::wait_signal` in C++20), on every platform. reloco changes a signal's action only for signals added to a set, and restores it afterwards.
- `reactor::timeout_signal`: a cancel signal that emits itself when its timer expires, the C++17 way to put a timeout on any operation.
- `io/fd_ops.hpp` (C++17) and `io/async_fd.hpp` (C++20): non-blocking `async_read_some`, `async_read`, `async_write_some`, `async_write`, `async_accept` and `async_connect`. The C++17 forms run on caller-owned operation objects with completion handlers (exactly once, always from the reactor); the C++20 forms are awaitables. Both allocate nothing, take an optional `cancel_signal`, and never discard data a cancelled operation already moved.
- `io::with_timeout`/`with_deadline`, `io::when_all`/`when_any` and `io::schedule(r, strand)` for reactor coroutines.
- `io::io_events::without()`; `io_events::bits_type` is now `std::uint32_t`.
- `io/coroutine.hpp` (C++20): `wait_ready`, `sleep_until`/`sleep_for` and `schedule` awaitables for `reloco::task`, each taking an optional `cancel_signal`, and `io::spawn` to run a task detached on a reactor. Waiting allocates nothing beyond the task frame.
- `io/epoll_platform.hpp`, `io/kqueue_platform.hpp`, `io/poll_platform.hpp`, `io/select_platform.hpp`: user-space platforms. `io/platform.hpp` picks one as `reloco::io::reactor` (override with `RELOCO_IO_BACKEND_*` or `RELOCO_IO_PLATFORM`). `io/manual_platform.hpp` adds simulated time for tests. `docs/io-kernel-ports.md` sketches FreeBSD and Haiku kernel platforms.
- `cache_line.hpp`: `cache_line_size` (and the `RELOCO_CACHE_LINE_SIZE` override) moved out of `atomic_ring_buffer.hpp` so other lock-free types can use it; `atomic_ring_buffer.hpp` still provides it.

- reloco-tidy: `reloco-lifetime-annotations` also requires `RELOCO_LIFETIME_CAPTURE_BY_THIS` on parameters that a `RELOCO_POINTER` class's member functions store into the object, and `reloco-borrow-check` reports a local destroyed while another local that captured it through such a parameter still needs it (used later, or destroyed later with a non-trivial destructor).
- reloco-tidy: `reloco-narrowing-flow` bounds `|`, `^` and `<<`, and accepts a value proven to be a byte stored into `char`.

### Changed

- `utf8_encoded::view()` and `string_interner::resolve()` can no longer be called on a temporary (deleted `const &&` overloads): bind the result to a variable first.
- `sparse_set::erase`, `expected::unwrap_or_else` and `expected::unwrap_or_default` are `[[nodiscard]]`.
- `waker`'s `data` argument is `RELOCO_LIFETIMEBOUND`; `mem_block` and `slot_key` are `RELOCO_COPYABLE`.
- Every public header now passes the strict reloco-tidy profile in C++17, C++20 and C++23 modes.

### Fixed

- reloco-tidy: storing a pointer parameter's value (`p_(p)`, `p_ = p`) and storing the address of a reference to a handle (`other_ = &peer`) were not seen as borrows by `reloco-lifetime-annotations`.
- reloco-tidy: `reloco-borrow-check` and `reloco-aliased-arguments` treated `reloco::value_ptr` differently from a raw pointer, reporting `v.owner_->remove(v)` and use of a node after reading its stored `value_ptr` link.
- reloco-tidy: `reloco-borrow-check` took a `string_view` (any view templated on a non-const `char`) for a mutable borrow, so reading the object it views, as `const string_view shown = text(); ... selection_start()`, was reported. A view whose `data()` returns only pointers to const now borrows shared.
- `detail/sanitizer.hpp`: `RELOCO_USE_VALGRIND` never took effect. clang-format had turned `RELOCO_HAS_INCLUDE(<valgrind/memcheck.h>)` into `<valgrind / memcheck.h>`, a header that never exists.
- `utf.hpp`: `utf8_to_utf16_length` was a non-inline function defined in the header, so including `utf.hpp` from two translation units failed to link.

## v0.8.0

### Fixed

- `gdb_printers.hpp` failed to assemble with Clang on 32-bit ARM, where `@` starts a comment: the generator (`tools/gdb/generate_embedded_header.py`) now emits `%progbits` there.
- `RELOCO_TYPE_ID_BY_NAME` (always on for Windows): qualified and pointer forms of a registered type (`const T`, `T &`, `T &&`, `T *`, and chains of them) now derive their identity from the registration: the base name plus the exact qualifier chain. Before, they kept address identity, so a fault point taking a `T &` argument never matched across DLLs.
- clang-format clean-up of `include/`, `tests/` and `demos/`. The overlong `NOLINTNEXTLINE` justifications in `bytes.ipp` were shortened rather than wrapped, because a wrapped comment moves the suppression off the code line.
- `-Wnull-dereference` in the red-black tree's erase rebalancing (GCC `-O3`): it now asserts that a doubly-black node has a sibling, which the algorithm guarantees.
- Strings compare transparently. `string`, `sso_string` and `inline_string<N>` support `==`, `!=`, `<`, `<=`, `>` and `>=`, in either order, with each other (any capacity), `string_view`, `std::string_view`, `std::string`, `const char *` and literals. Before, the owning strings compared only with their own type and `string_view`, ordering against views was missing, and `string_view` itself had no `<=`, `>` or `>=`.
- The masking and tamper cookies (`masked_pointer`, `masked_byte_region`, `tamper`), the `tls_slot_vector` slot table and its hosted thread pointer now sit behind `RELOCO_API` accessors (new `.ipp` files, covered by `reloco_compile.hpp`), so under `RELOCO_SHARED` one module owns them on every platform. Their classes are also `RELOCO_EXPORT`, for header-only builds with `RELOCO_ENABLE_EXPORT`. Before, each shared object built with `-fvisibility=hidden` got its own copy, so a pointer masked in one module failed its integrity check in another.
- `RELOCO_API` and `RELOCO_TYPE_INSTANCE` use `__declspec(dllexport)`/`dllimport` on every Windows toolchain (`_WIN32`), not only MSVC. MinGW ignores the visibility attribute, and its linker stops exporting everything automatically once a DLL has a single explicit `dllexport`, which dropped all of reloco's exports.
- `heap_allocator` builds with MinGW: the Windows CRT's `_aligned_malloc`/`_aligned_free` path is now selected by `_WIN32` instead of `_MSC_VER`, as MinGW has no `std::aligned_alloc`.
- `span::as_bytes()` and `as_writable_bytes()` no longer claim the result borrows the span object itself; it borrows what the span views, so the result may outlive a temporary span.
- `duration::operator+` (and so `instant::operator+`) silently wrapped around on overflow, although `instant` documented it as saturating. It now saturates to `duration::max()`.
- `try_from`'s "implicitly convertible" rule no longer silently narrows an enum or class with `operator int` to a smaller integer, and no longer converts to a view (such as `string` to `string_view`), which could dangle.

### Added

- `semaphore.hpp`: `semaphore`, a counting semaphore on a futex word (the C++17 counterpart of `std::counting_semaphore`) with `acquire`, `try_acquire`, `try_acquire_for` and `release(n)`; no system call when uncontended.
- `latch.hpp`: `latch`, a single-use countdown (the C++17 counterpart of `std::latch`), without allocation.
- `sparse_set.hpp`: `sparse_set<Index>` and `inline_sparse_set<Universe, Index>`, sets of small integers with O(1) insert, erase and lookup and gap-free iteration.
- `arena_allocator.hpp`: `arena_allocator`, bump allocation across blocks drawn from an upstream allocator, with `reset`, `mark`/`rewind` and `release`. It supports `reallocate` and `expand_in_place`, so containers grow in place at the end of the arena.
- `crc.hpp`: a `constexpr` CRC engine for any catalogue CRC of 8 to 64 bits, bitwise or table-driven, with presets (`crc8`, `crc16_ccitt_false`, `crc16_xmodem`, `crc16_modbus`, `crc32`, `crc32c`, `crc32_mpeg2`, `crc64_xz`, `crc64_ecma182`) checked against the catalogue at compile time.
- `random.hpp`: `splitmix64`, `xoshiro256ss` (with `jump()`) and `pcg32`, plus `uniform_below`, `uniform_in`, `uniform_unit`, `bernoulli` and `shuffle`. Moved down from structo, whose `prng.hpp` now builds on them.
- `string_interner.hpp`: `string_interner`, which stores each distinct string once in an internal arena and hands out dense 32-bit symbols.
- `slot_map.hpp`: `slot_map<T>`, dense storage addressed by generational `slot_key`s; a removed value's keys never match again, even after its slot is reused.
- `bloom_filter.hpp`: `bloom_filter<T, H>`, a probabilistic membership filter sized in bits per value, with integer-only sizing.
- `event.hpp`: `event` (manual reset) and `auto_reset_event`, one-bit signals on a futex word.
- `cancellation.hpp`: `cancellation_source` and `cancellation_token`, cooperative cancellation with an interruptible `wait_for`.
- `backoff.hpp`: `backoff` for spin-wait loops (moved down from structo's `sync::backoff`, which now derives from it) and `retry_backoff` for capped, optionally jittered delays between retries.
- `token_bucket.hpp`: `token_bucket`, a rate limiter that allows bursts, with exact integer refill and a caller-supplied clock.
- `siphash.hpp`: keyed `siphash13_hasher` and `siphash24_hasher` for hash tables fed untrusted keys; `xxhash.hpp`: `xxh64_hasher`/`xxh64`, matching the reference XXH64; `hash.hpp`: `hash_with(hasher, value)` for hashers that carry a key or seed.
- `utf.hpp`: UTF-8/UTF-16 decoding, encoding, iteration and transcoding over plain views and spans, for `char16_t`, `uint16_t` and 16-bit `wchar_t`, strict or replacing malformed input with U+FFFD.
- `bit_stream.hpp`: `bit_reader` and `bit_writer`, bounds-checked bit fields of up to 64 bits, MSB-first or LSB-first. structo's debug symbol table decoder now uses it.
- `tlsf_allocator.hpp`: `tlsf_allocator`, Two-Level Segregated Fit allocation in bounded time over caller-given pools, optionally growing from an upstream allocator.
- `RELOCO_TYPE_ID_BY_NAME`: a type registered with `RELOCO_TYPE_ID_NAME` keeps one `type_id` across module boundaries that never merge `type_id_tag<T>::tag` (Windows DLLs, `-Bsymbolic`, `RTLD_LOCAL` plugins), so `any` and cross-module fault points work there. Always on for Windows; opt-in elsewhere through `reloco_user_config.hpp`. `type_id` then carries a 64-bit name key, and registered names must be unique per type. `RELOCO_SHARED` modules must agree (link-time check with `RELOCO_ENABLE_ABI_CHECK`).
- `RELOCO_ENABLE_ABI_CHECK` (off by default): under `RELOCO_SHARED`, a module built with a different `RELOCO_SSO_STRING_CAPACITY`, `RELOCO_TLS_MAX_SLOTS`, mutex or thread backend, `RELOCO_TYPE_ID_BY_NAME` or fault-injection setting than the reloco shared library fails to link (or a plugin fails to load), naming the setting (`detail/abi_check.hpp`). It is opt-in because its exported marker symbols become part of the library's interface, which breaks mixing separately built packages.
- Shared-object tests (`tests/shared_objects/`): a core library, two plugins and a test program, all built with hidden visibility, check that slots, singletons, the slot table, masking cookies, park and fault points are one per process. `scripts/check-windows-dlls.sh` runs them as MinGW-w64 DLLs under Wine.
- `RELOCO_TLS_DECLARE(T, Tag)`/`RELOCO_TLS_DEFINE(T, Tag)` and `RELOCO_PER_CPU_DECLARE(T, Tag)`/`RELOCO_PER_CPU_DEFINE(T, Tag)`: give a `tls_provider` or `per_cpu_provider` slot one owning module, so every shared object uses the same slot instead of its own copy. This works with or without `RELOCO_SHARED`. OS ports can replace the expansion through `RELOCO_TLS_MODEL_OS_DECLARE`/`_DEFINE` and `RELOCO_PER_CPU_MODEL_OS_DECLARE`/`_DEFINE`.
- The same pairs for `fallible_singleton<T>`/`atomic_fallible_singleton<T>` (`RELOCO_SINGLETON_DECLARE`/`_DEFINE`, `RELOCO_ATOMIC_SINGLETON_DECLARE`/`_DEFINE`) and `tls_slot_index<T, Tag>` (`RELOCO_TLS_SLOT_INDEX_DECLARE`/`_DEFINE`).
- `_API` forms of every pair (`RELOCO_TLS_DECLARE_API(api, T, Tag)`, ...) that take the owning library's `dllexport`/`dllimport` switch and work on Windows by exporting only each slot's accessor. The plain forms remain no-ops on Windows. See `docs/shared-library.md`, Part 3.
- Under `RELOCO_SHARED`, `park.hpp`'s per-thread parker is created by the `RELOCO_API` function `detail::current_thread_parker()` (new `park.ipp`), so the `RELOCO_SHARED_BUILD` translation unit owns it and `unpark()` from one module wakes `park()` in another. `reloco_compile.hpp` now also covers `thread.hpp`, whose `RELOCO_API` functions it previously left undefined.
- `fault_injection.hpp` works in `RELOCO_SHARED` builds: the shared-stack root-slot accessors moved out of line to `fault_injection.ipp` (`RELOCO_API`), so fault points in code compiled into a shared library can be armed from another module. `reloco_compile.hpp` emits them when `RELOCO_ENABLE_FAULT_INJECTION` is defined. Under `RELOCO_SHARED` the shared-stack design is forced; `RELOCO_FAULT_INJECTION_UNLIMITED_TLS=1` is a compile error there. Fault signatures are now compared one `type_id` per type (`Tag`, then each `Args`), so a fault point matches across shared objects once its `Tag` is registered with `RELOCO_TYPE_ID_NAME`. See `docs/fault-injection.md`.
- `RELOCO_TYPE_ID_NAME` marks its `type_id_tag<T>` specialization `RELOCO_EXPORT`, so registering a name also gives a hidden `T` one process-wide `type_id` across shared objects.
- `RELOCO_SHARED` now also turns on `RELOCO_EXPORT` (previously only `RELOCO_ENABLE_EXPORT` or `RELOCO_SHARED_BUILD` did), so consumer modules built with `-fvisibility=hidden` share address-identity symbols such as `type_id_tag<T>::tag` with the library.
- 44 `reloco::error` members for the classic POSIX `errno` values (`bad_file_descriptor`, `no_space`, `connection_refused`, `broken_pipe`, ...). They are appended, so existing numeric values are unchanged. `error_name`, `to_errno`/`from_errno` and the `std::error_category` bridge cover them; `from_errno` now maps `EBADF`, `ENOTDIR`, `EISDIR`, `ENAMETOOLONG`, `EMFILE` and `ENOSPC` to their own members instead of `invalid_argument`/`resource_exhausted`.
- `hash.hpp`: `Hash`/`Hasher` split (`hash_traits`, `hash_one`, `fnv1a_hasher`, `mix_hasher`, `reloco::hash<T>` functor for the hash containers).
- `optional::as_deref`, `as_deref_mut` and the same on `expected`: borrow the pointee of a pointer-like value (raw pointer, `unique_ptr`, ...) as a `reference_wrapper`.
- `error_name(error)` (out-of-line, `error.ipp`), `result::context()`, `RELOCO_TRY_CTX`/`RELOCO_RETURN_IF_ERROR_CTX`, depth-converting `error_chain`, and `vector::try_of(a, b, c)` (Rust `vec![..]`).
- `error_context.hpp`: `error_chain<Depth>`, `chained_result<T, D>` and `with_context` (Rust `anyhow::Context`): heap-free error notes. `expected<void, E>` also gained the converting `unexpected<G>` constructor that `expected<T, E>` already had.
- `span::chunk_by`, `vector::retain_mut`/`dedup_by_key`, and iterator `find_map`, `try_collect`, `into_extend` plus free `from_iter<C>(it)`: Rust `slice::chunk_by`, `Vec::retain_mut`/`dedup_by_key`, `Iterator::find_map`, `collect::<Result<..>>()`, `Extend` and `FromIterator`.
- `from_str.hpp`: `from_str<T>(text)` and `from_str_traits<T>` (Rust `FromStr`) for integers, `bool` and user types.
- `flag_set.hpp`: `flag_set<E>`, a type-safe set of enum flags with a declared valid-bit mask (Rust `bitflags`).
- `as_ref.hpp`: `as_span`, `as_mut_span`, `as_bytes`, `as_str` named borrows of lvalue containers (temporaries are rejected).
- `from.hpp`: `from<To>(x)`, `into<To>(x)` (compile-time-checked lossless conversions, never to a view), `from_traits`, and `default_value<T>()` / `default_traits<T>`.
- `span::binary_search_by_key`.
- Uninitialized vectors of trivial data: `try_resize_for_overwrite`, `try_append_for_overwrite` and `try_create_for_overwrite` on `vector`, `sso_vector` and `inline_vector`. Debug builds poison the new elements with 0xA5.
- `duration`: `max`, `checked_add`, `checked_mul`, `saturating_add/sub/mul` and `abs_diff`. `instant`: `saturating_add`, `saturating_sub` and `abs_diff`; `instant::checked_add` now reports overflow.
- `optional`: `is_none_or`, `inspect`, `take_if`, `and_`, `or_`, `ok_or_else`, and `transpose` in both directions. `expected`: `and_`, `or_` and `flatten`.
- `control_flow.hpp`: `control_flow<B, C>` (Rust `ControlFlow`) and `iterator::try_for_each`, which stops at the first break or `result` error.
- `ordering.hpp`: `min_by`, `max_by`, `min_by_key`, `max_by_key`, `clamp`, `compare_by`, `ordering_to_int` and `ordering_from_int`. See `docs/ordering-and-control-flow.md`.
- `conversions.hpp`: `try_from`/`try_into` for span/vector to `array`, array/span to vectors, `string_view` to owning strings, integers to and from `non_zero`, `wrapping`, `saturating` and `checked`, `optional<T>` to `T`, and `weak_ptr`/`weak_rc` upgrades. `is_borrowing` marks view types, and `try_from` refuses them as a target. See `docs/convert.md`.
- GDB and LLDB pretty printers for the `range.hpp` types, `once_cell`, `lazy_cell`, `poll` and `waker`. See `docs/gdb-pretty-printers.md`.
- `executor.hpp` and `timer_queue.hpp` (C++20): `static_executor<N>` (`try_spawn`, `run_until_idle`, `block_on`) and `timer_queue<N>` with `co_await sleep_until(...)`. See `docs/executor.md`.
- `task::resume()` now resumes the innermost suspended coroutine, so a task awaiting another task can be driven through the outer task when the inner one waits on an external event.
- `condvar` accepts a `guarded_mutex::mapped_guard` in `wait`, `wait_while`, `wait_timeout`, `wait_timeout_while`, `notify_one` and `notify_all`; the predicate sees the narrowed value.
- Range arguments in more APIs: vector `try_erase_range(range)`, new `try_drain<Container>(range)` and `try_splice(range, span)`, string `try_replace_range(range, sv)` and `try_drain(range)`, `span::try_copy_within(range, dest)`. See `docs/range.md`.
- `oneshot.hpp`: `oneshot_channel<T>()` with `oneshot_sender<T>::send` and `oneshot_receiver<T>::recv`/`try_recv`/`recv_timeout` (a one-value channel; dropping the sender unblocks the receiver with `error::container_empty`).
- `markers.hpp`: `manually_drop<T>` (Rust `ManuallyDrop`) and `phantom_data<T>` (Rust `PhantomData`). See `docs/markers.md`.
- `tree_set`/`tree_map`: `lower_bound`, `upper_bound`, `range(bounds)` (Rust `BTreeMap::range`, accepts every `range.hpp` type), `tree_map::range_mut`, `into_keys` and `into_values`. See `docs/tree-containers.md`.
- `iterator.hpp`: double-ended iteration (`next_back`, `rev`, `nth_back`, `rfold`, `rfind`, trait `is_double_ended_v`; supported by `iter()` over bidirectional ranges, `iota`, `map`, `filter`, `fuse`, `chain`), and new adapters `take_while`, `skip_while`, `map_while`, `filter_map`, `cycle`, plus error-aware `try_fold`, fallible `collect<Container>()` and `unzip`. See `docs/reference.md`.
- `bit_ops.hpp`: Rust integer bit operations (`count_ones`, `leading_zeros`, `trailing_zeros`, `swap_bytes`, `reverse_bits`, `rotate_left/right`, `next_power_of_two`, `div_ceil`, `ilog2`, `ilog10`, `checked_pow`, `checked_shl/shr`). See `docs/bit-ops.md`.
- `once_cell.hpp`/`lazy_cell.hpp`: single-threaded `OnceCell`/`LazyCell`. `poll.hpp`/`waker.hpp`/`poll_task.hpp`: `poll<T>`, `waker`, `context`, `is_future_v` and `poll_task` (drives a `task<T>` as a future). `guarded_mutex::into_inner()` and `guard::map()` (`mapped_guard`). `shared_ptr`/`weak_ptr` gain `strong_count`, `weak_count`, `is_unique`, `ptr_eq`, `downgrade`, `weak_ptr::upgrade`. See `docs/once-cell.md`, `docs/poll-waker.md`.
- `rc`/`weak_rc` Rust `Rc` extras: `strong_count`, `weak_count`, `is_unique`, `try_get_mut`, `try_make_mut` (clone-on-write), `try_unwrap`, `unwrap_or_clone`, `downgrade`, `ptr_eq`, `weak_rc::upgrade`, and `try_allocate_cyclic_rc`/`try_create_cyclic_rc` (Rust `Rc::new_cyclic`). `enable_rc_from_this` no longer counts as a weak reference.
- `range.hpp`: Rust range types (`range`, `range_inclusive`, `range_from`, `range_to`, `range_to_inclusive`, `range_full`) with `resolve_range`; `span::try_slice(range)` and `vector::try_extend_from_within(range)` (all vector flavours). See `docs/range.md`.
- `convert.hpp`: Rust `TryFrom`/`TryInto` as `try_from<To>(from)`/`try_into<To>(from)` returning `result<To>`, with a `try_from_traits` customization point; built in for checked integer conversion, infallible implicit conversion and vector to `boxed_slice`. See `docs/convert.md`.
- `span` sort extras: `sort_by_key`, `sort_by_cached_key` (fallible, uses a caller-selectable allocator), `sort_unstable_by` and `sort_unstable_by_key`. See `docs/span-slice-ops.md`.

### Changed

- `span::sort`/`sort_by` no longer use `std::stable_sort` (which allocates a hidden scratch buffer); they use an allocation-free stable insertion-sort + SymMerge.

## v0.7.0

### Added

- `condvar` (`condvar.hpp`): Rust's `Condvar` for `guarded_mutex<T>` -- `wait`/`wait_while`/`wait_timeout`/`wait_timeout_while` take the guard by value and return it with the lock re-held; plus `notify_one(guard)`/`notify_all(guard)` (a live guard is required: notifying must happen with the mutex held). `condition_variable` gains a predicate-less `wait_for(locker, timeout)`. See `docs/reference.md`.
- `guarded_mutex` in-place construction: `guarded_mutex(std::in_place, args...)` and `guarded_mutex(std::piecewise_construct, reloco::tuple<value args...>, reloco::tuple<mutex args...>)`. `guarded_mutex::guard` is now move-assignable (enables `g = cv.wait(std::move(g))`).

## v0.6.2

### Added

- `shared_ptr::unsafe_release()` / `shared_ptr::unsafe_adopt()` and the plain-C `shared_ref.h` (`struct reloco_shared_ref`): store an owning `shared_ptr` reference (object pointer plus control block) inside legacy C structures and take it back later without touching the refcount. Pair every release with exactly one adopt.

## v0.6.1

## v0.6.0

### Added

- `shared_ptr` custom deleters: `try_adopt_shared` (adopt an externally allocated object; failure leaves ownership with the caller) and `try_allocate_shared_with_deleter` (construct plus a finalizer that runs before destruction). Deleters must be `noexcept`. See `docs/reference.md`.
- `unique_polymorphic_ptr<Base>` (`unique_polymorphic_ptr.hpp`): owns a derived object through a base handle without needing a virtual destructor (type-erased destructor, complete-object address and allocator-returned block size are stored), supports virtual/multiple inheritance, `try_allocate<Derived>`, unsafe `adopt`, and a one-way conversion from `unique_ptr<Derived>`. `unique_ptr<T>` stays minimal (exact `T` only). See `docs/unique-ptr.md`.
- Shared mutable-string operations (`detail/string_ops_base.hpp`, inherited by `string`, `sso_string` and `inline_string`): every Rust-`str` view operation forwarded (rvalue-deleted), in-place `trim*_in_place`/`strip_*_in_place`/`truncate`/`retain`/`dedup_chars`/`make_ascii_*case` that reuse the `string_view` algorithms, `try_replace_range`/`try_replace_all`/`try_replacen`/`try_prepend`/`try_split_off`/`try_drain`, `try_assign_repeat`/`try_append_repeat`/`try_extend_from`/`try_pad_*`/`try_center`, and `try_append_int`/`hex`/`base64`/`url`/`escaped`/`char32`/`utf8`/`utf16` encoders, `try_append_display`/`try_append_debug` (via `fmt.hpp` sinks) and decoders. All mutators leave the string unchanged on failure. `inline_string` gains `try_reserve`; the duplicated `find`/`contains`/`starts_with` members moved into the base. See `docs/string-ops.md`.
- Rust-`str`-style `string_view` operations: lazy `split`/`rsplit`/`splitn`/`rsplitn`/`split_terminator`/`split_inclusive`/`split_whitespace`/`lines`, `split_once`/`split_at`, `contains`/`count`/`matches`/`match_indices`/`rfind*`/`find_*_of`, `trim_*_matches`, ASCII case-insensitive comparison, integer parsing (`try_parse`, `try_consume_int`, `try_parse_bool`), UTF-8 validation and iteration, and allocating `try_replace`/`try_to_ascii_*case`/`try_repeat`. Patterns are a character, a predicate or a string. See `docs/string-view-ops.md`.
- Rust-slice-style `span` operations: `split_first/last`, `split_off_*`, `chunks_exact`, `rchunks`, `split/splitn/rsplit`, `starts_with/ends_with`, `strip_prefix/suffix`, `partition_point`, binary search bounds, `try_find/try_max/try_min*`, `any/all/count`, `is_sorted*`, `select_nth_unstable`, `reverse`, `rotate_*`, `fill*`, `swap_*`, `copy_from/copy_within`, `partition`, `fold`, ASCII helpers. See `docs/span-slice-ops.md`.
- `reloco::tuple<Ts...>`: a `std::tuple` with Rust-like `map`/`zip`/`append`/`prepend`/`concat`/`for_each`/`first`/`last`, runtime `visit_at` returning `result<R>`, and hardened rvalue access. See `docs/tuple.md`.
- Owning linked containers `tailq`, `stailq`, `slist`, `list` and `circular_list` (one allocator-backed node per element,
  linking delegated to the `c_*` intrusive containers), plus `c_tailq::back()`, `c_stailq::back()`/`remove_after()`,
  `c_list_head::insert_after()`/`insert_before()` and `allocator_ref::operator==`. Includes `try_prepend`, `try_splice` and `try_splice_after` (same allocator required unless the
  destination is empty). See `docs/linked-containers.md`.
- `expected::unchecked_value()` / `unchecked_error()`: unasserted accessors for hot loops that test `has_value()` outside the loop (rvalues deleted).
- Kernel `block::for_each_sub<B2>`: split a proven block into narrower proven blocks. See `docs/kernel/index.md`.
- Kernel projections `permute`, `diagonal`, `try_reshape`, `try_broadcast` (`project/permute.hpp`, `project/reshape.hpp`). See `docs/kernel/projections.md`.
- Kernel `bound::try_blockwise<B>` and `block_span`: per-block tables (`n / B` entries) indexed by the blocks of a binding. See `docs/kernel/bind.md`.
- Kernel examples: `demos/kernel/example_kernels.hpp` (rescale, rotate_pairs, row_dots, moving_sum) with scalar twins and audit tests; guide `docs/kernel/examples.md`.
- `intrusive_ptr.hpp`: `intrusive_ptr<T>`, `intrusive_ref_counted<Derived, Counter>`, `atomic_refcount`,
  `local_refcount`, `intrusive_ptr_traits<T>`, `try_allocate_intrusive`/`try_create_intrusive`. See
  `docs/intrusive-ptr.md`.
- `byte_cursor.hpp`: `byte_reader` / `byte_writer`, bounds-checked sequential binary parser and serializer. See
  `docs/byte-cursor.md`.
- `endian.hpp`: `byte_order`, `byteswap`, `to_byte_order`/`from_byte_order`, `try_load`/`try_store`. See
  `docs/endian.md`.
- `kernel/` (C++20 and newer): bounds-proven loop domains (`proven_index`, `domain`, `blocks`/`tail`, `pairs`,
  `windows`, `strided`) and the opt-in `RELOCO_KERNEL_CHECKS` inner-loop verification levels, with per-level inline
  namespaces. See `docs/kernel/README.md`.
- `kernel/view/`: rank-N `tensor_view` with dynamic/static strides, `try_make_tensor` (overflow-checked, rejects
  aliasing mutable views), `try_make_contiguous_tensor`, `lane_traits`. See `docs/kernel/views.md`.
- `reloco::kernel` binding layer (C++20+): `try_bind`, `RELOCO_KERNEL_BIND`, `with_bound`, `bound`, `bound_span` and
  `allow_alias` prove once that several spans are long enough and do not alias, so hot loops index them without
  checks. Also `span::unchecked_subspan`. See `docs/kernel/bind.md`.
- `benchmarks/kernel/`, `scripts/check-kernel-codegen.sh` (ctest `KernelCodegen`) and the opt-in
  `JPLCZ_RELOCO_BUILD_BENCHMARKS`: assembly check and timings showing the bound loop matches the unchecked one. See
  `docs/kernel/benchmarks.md`.
- `kernel/algo/`: core algorithms with one-time length and aliasing checks: `fill`, `try_copy`, `try_transform`,
  `transform_in_place`, `try_zip_transform`, `reduce`, `try_sum`, `try_dot`, `try_min`/`try_max`,
  `try_argmin`/`try_argmax`, `try_inclusive_scan`/`try_exclusive_scan`. Each has a fully checked scalar twin in `kernel::reference` for audits. See
  `docs/kernel/algorithms.md`.
- `kernel/project/`: zero-allocation `try_slice`, `try_index`, `try_row`, `try_column`, `try_tile` and `transpose` of a
  `tensor_view`. See `docs/kernel/projections.md`.
- `span::unchecked_at` / `array::unchecked_at`: element access with no check in any build mode, for loops whose
  index range was proven once. See `docs/hardened-containers.md`.

### Fixed

- Clang 18 crash instantiating `string_ops_base`: `[[clang::lifetimebound]]` on its variadic member templates is now omitted on Clang older than 19.
- MSVC: `detail::visit_result` in `tuple.hpp` is SFINAE-friendly.
- `-Wattributes` when compiling `reloco_compile.hpp` with GCC: `basic_string_view<char>` is now explicitly instantiated before the headers that use it.

## v0.4.5

### Breaking

- The iterator source function `reloco::once(value)` is now `reloco::once_item(value)`. It clashed with the
  `reloco::once` class (`once.hpp`) whenever both headers were included in one translation unit.

### Added

- `byte_like.hpp`: `is_byte_like_v<T>`.
- `span`: `cast_to<U>()`, `unsafe_cast_to<U>()`, `try_cast_to<U>()`, `as_chars()`, `as_uint8()`,
  `as_writable_bytes()`, `position()`, `position_if()`, `try_map_to()`.
- `string_view`: implicit conversion from `span<CharT>`, `from_bytes()`, `as_span()`, `as_bytes()`, `as_uint8()`.
- `string` family: `try_append_all`, `try_concat`, `try_allocate_concat`, `try_join`, `try_convert_to`.
- Vectors: `try_insert_span`, `try_erase_range`, `try_swap_remove`, `truncate`, `try_convert_to`, `try_split_off`.
- Deques: `try_append(span)` / `try_assign(span)` (reject spans aliasing the ring storage), `try_create_from` /
  `try_allocate_from`.
- `boxed_slice::try_from_vector` accepts any vector flavour; `boxed_slice::try_convert_to`.
- Sized and span-based factories: `try_create_sized`, `try_create_from`, `try_to_vector`, `try_to_string`.

### Fixed

- `vector::retain` / `dedup_by` did not compile when instantiated.

See `docs/fallible-construction.md` for the new construction and conversion helpers.
