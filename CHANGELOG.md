# Changelog

## Unreleased

### Added

- `static_ref<T>` and `static_ptr<T>` (`static_ref.hpp`), Rust's `&'static T` and `Option<&'static T>`: a reference to an object with static storage duration, made only from one (`static_ref<const vtable>::of<s_vtbl<Tag>>()`), so a type-erased handle can keep its table without a raw pointer. `static_ptr` checks that it is not empty when read.
- `reloco::from_ref(x)` (Rust's `slice::from_ref`/`from_mut`), `reloco::bytes_of_mut(x)` (zerocopy's `as_mut_bytes`) and `reloco::read_from_prefix<T>(bytes)` (zerocopy's `read_from_prefix`, any alignment): safe ways to fill or read a `T` from bytes, for `is_from_bytes_v<T>` types.
- reloco-tidy rule B13 (`reloco-borrow`), Rust's nested lifetimes (`fn f<'t, 's>(ops: &'t [Op<'s>]) -> Error<'s>`): the analyzer derives how deep below an argument (or a member function's object) a result's borrows sit. A value copied out of a table a view refers to carries only what the element borrows, so it may outlive the table; a reference into the table, or the view itself, borrows the table.
- `RELOCO_LT_INNER(a)` (`lifetime.hpp`): on a parameter, with `RELOCO_LT_RETURN(a)`, says the result carries what the argument's referents borrow, not the argument. reloco-tidy requires it where the definition is in another file and reports it where the body contradicts it.
- `sink::to<&T::write>(object)` and `sink::to<&write>(object)` (`fmt.hpp`): a sink writing to an object, built without the raw context pointer.
- `is_from_bytes<T>` / `is_from_bytes_v<T>` and `RELOCO_FROM_BYTES(T)` (`from_bytes.hpp`), zerocopy's `FromBytes`: types for which every bit pattern is a value. Arithmetic types other than `bool`, `std::byte`, scoped enums and `array`s of such types qualify; a class opts in with the macro, and reloco-tidy checks that its bases and fields qualify.
- `unsafe_cell<T>` (`unsafe_cell.hpp`), Rust's `UnsafeCell`: the primitive of interior mutability. Shared access (`get()`) is an unsafe function; exclusive access (`get_mut()`, `into_inner()`) is safe. It is never `Sync`. `guarded_mutex` and `rw_lock` keep their values in one.
- `spsc_ring_buffer::split()` hands out a producer and a consumer handle (`spsc_producer`, `spsc_consumer`), each Send when the elements are, so the two ends of a ring go to two threads (Rust's `split` on a channel).
- `io_completion::poster()` and `basic_reactor::stopper()`: handles that can only post a completion or stop a reactor. They are Send and Sync under either threading policy, so another thread can wake or stop a single-threaded reactor without sharing it.
- `allocator_ref::unsynchronized(tag, context)`, an unsafe function: a handle to an allocator context that is not Sync.
- `fuzz/`: libFuzzer harnesses, each checking its subject against a model or a reference implementation:
  - Compression and encodings: inflate (against zlib), LZ4 (against liblz4), base64, hex and UTF transcoding,
    `byte_reader`.
  - Data formats: the CBOR and JSON readers and writers, the `json` value (with and without `RELOCO_ENABLE_FLOAT`),
    `json_serialize` reads into described structs.
  - Containers: maps, sets, vectors and deques, inline and outline forms included (against `std::map`, `std::set`,
    `std::deque`); `secure_vector`, checking that vacated and freed memory is wiped; strings and string views; the
    owning linked lists; heap, LRU cache, slot map, sparse sets, Bloom filter, string interner; the intrusive
    red-black tree, splay tree and hash table, checking their structure from the hooks.
  - Ownership: `shared_ptr`/`weak_ptr` and `rc`/`weak_rc` against a reference-count model; `unique_ptr`,
    `unique_polymorphic_ptr`, `intrusive_ptr`, `boxed_slice`, `any`, `function`, `cow`, `inplace_function` and
    `optional`; `bytes`/`bytes_mut`.
  - Ring buffers: `ring_buffer` in all its storage forms, against `std::deque`.
  - Lock-free queues under simulated concurrency: `mpmc_queue` and `spsc_ring_buffer` run other threads' operations
    at fault points inside each operation, one interleaving per input.
  - The `sys/queue.h`-style intrusive lists `c_list`, `c_slist`, `c_stailq` and `c_tailq`.
  - Allocators: TLSF, pool, bucket, arena, stack, `malloc_allocator`, the process heap and `deferred_allocator`.
  - Numbers and hashes: parsing, checked and wrapping integer arithmetic, `wide_int` and `fixed_point` (against the
    compiler's overflow builtins and `__int128`); the checksums and hashes (against zlib, libxxhash and the SipHash
    reference).
  - Time and I/O: `token_bucket` and `timer_queue` on simulated time; the I/O reactor on `manual_platform`.

  Allocation failures are injected wherever an operation allocates. `JPLCZ_RELOCO_BUILD_FUZZERS` builds the
  harnesses; without libFuzzer (GCC) they only replay inputs. Each seed corpus runs as a CTest test.
  `scripts/run-fuzzers.sh` and the `Fuzz` workflow fuzz them; `scripts/fuzz-coverage.sh` reports corpus coverage.
  See `docs/fuzzing.md`.
- `flat_map`, `flat_set`, `inline_flat_map`/`_set` and `sso_flat_map`/`_set`: `lower_bound`, `upper_bound`, `try_pop_first`, `try_pop_last` and `retain` (for maps, `retain(pred(key, mapped&))`), as `tree_map`/`btree_map` have.
- `weak_rc` and `weak_ptr` are `RELOCO_OWNER` instead of `RELOCO_POINTER`: they hold their own weak count and do not dangle when the strong pointer goes away, so they no longer count as borrowing it.
- `inflate`'s decoder keeps its bit reader in a member of its own, apart from the workspace with the code tables, so reading bits while a table is borrowed is a disjoint borrow.
- Owning lists (`list`, `slist`, `stailq`, `tailq`, `circular_list`): `cursor_front()` returns a cursor that holds the list, like Rust's `LinkedList::CursorMut`. It moves over the elements (`move_next`, `move_prev`), inserts beside the current one (`try_insert_after`, `try_insert_before`) and removes elements (`try_remove_current`, or `try_remove_next` on the singly linked lists). Passing an iterator back to `erase` or `try_insert` mutates the list while the iterator still borrows it; a cursor makes every edit through the one borrow.
- `lifetime.hpp`: `RELOCO_SHARED_OWNER` marks a class whose copies share one owned object (`rc`, `shared_ptr`, `intrusive_ptr` and their weak forms). `RELOCO_FREES(i)` declares that a function frees what parameter `i` points to (`heap_allocator`, `allocator_ref::deallocate` and `reallocate`), for callers that see only the declaration.
- `ref_cell::try_borrow_mut()` and `borrow_mut()` are `const`, like Rust's `RefCell`: an overlapping borrow is refused at run time, so asking for one is not a change to the cell.
- **Breaking:** `flatten()`/`flat_map()` over ranges held by value (the containers a `flat_map` function returns) yield the elements by value, moved out, instead of `std::reference_wrapper`s into a range the adaptor destroys when it moves on. An item kept across a later `next()` used to dangle (a heap-use-after-free under ASan). Flattening ranges that live elsewhere (`iter(vv).flatten()`) or views held by value (`span<std::string>`) still yields references.
- Intrusive containers (`c_list`, `c_slist`, `c_stailq`, `c_tailq`, `c_list_head`, `intrusive_rbtree`, `intrusive_splay_tree`, `intrusive_hash_table`) mark the node they link `RELOCO_LIFETIME_CAPTURE_BY_THIS`.
- `json` (`try_at`, `try_set`, `try_push_back`), `lru_cache` (`try_get`, `try_peek`, `try_peek_mut`) and `tls_slot_vector` (`try_find`, `get_or_create`) mark their lookups `RELOCO_LIFETIMEBOUND`; `json_reader` and `cbor_reader` label their input `RELOCO_LT(input)` and their events `RELOCO_LT_RETURN(input)`, so an event borrows the input text rather than the reader.
- `lru_cache::try_put` takes the error out of a failed index insert before unwinding the node.
- Library fixes: `shuffle` no longer swaps an element with itself, which self-move-assigned it. `lru_cache`, `intrusive_hash_table`, `channel`, `c_slist`, `c_stailq` and the poll/select `fd_table` were restructured so their borrows no longer overlap. The owning lists' internal node lookups now return links (`node_type *`) rather than borrows of the list.
- `mpmc_queue` and `spsc_ring_buffer` have fault points (`reloco::fault::mpmc_*`, `reloco::fault::spsc_*`) where a thread could be preempted, so a single-threaded test can run other threads' operations there. Without `RELOCO_ENABLE_FAULT_INJECTION` they compile to nothing.
- `reloco-atomic-context` in reloco-tidy v2 (rule T3): a call that may sleep (`RELOCO_MIGHT_SLEEP`, or reaching one through visible bodies) while atomic context may be held, and a `RELOCO_ATOMIC_ONLY` call where it may not be, are reported, as Rust for Linux's klint does. It tracks the least and greatest atomic depth over every path, so a guard taken on one branch only, or a spinlock entered in one loop iteration and left in the next, is caught.
- `RELOCO_REQUIRE_SEND_IF(cond)` (`lifetime.hpp`): `RELOCO_REQUIRE_SEND` where a constant holds, for templates that cross threads only in some instantiations, as a Rust impl bounds `where F: Send`.
- **Breaking:** callbacks of a `multi_threaded` io reactor must be Send, as Rust's multi-threaded runtimes require: `on_ready`, `on_expiry`, `on_run`, `on_cancel`, the `async_*` functions and `signal_set::async_wait` state it (`io::handlers_cross_threads<Reactor>`), and `reloco-send-sync` reports a callback that captures a `cell`, an `rc` or a raw pointer. Single-threaded reactors are unchanged. `fd_operation`, `signal_set` and the coroutine awaiters of a multi-threaded reactor are declared Send and Sync, like its other objects.
- reloco-tidy rule T4 (`reloco-send-sync`): what a coroutine holds across a suspension that may resume it on another thread must be Send, as Rust requires of a future polled by a multi-threaded runtime. A suspension moves the coroutine when its awaiter's `await_suspend` takes the handle with `RELOCO_REQUIRE_SEND`/`_IF`, or when it awaits a task whose coroutine may finish on another thread (derived from that body). The check covers parameters, the object of a member or lambda coroutine, locals in scope and the statement's temporaries; a task given to a thread boundary is Send when its coroutine's parameters are.
- `RELOCO_MAY_MIGRATE`, `RELOCO_MAY_MIGRATE_IF(cond)` and `RELOCO_STAYS_ON_THREAD` (`lifetime.hpp`): where a coroutine finishes, declared for callers that cannot see its body, or required of a task parameter. reloco-tidy checks the definition and every caller against them.
- **Breaking:** the io reactor's coroutine awaiters (`wait_ready`, `sleep_for`/`sleep_until`, `schedule`, the timeouts and the `async_fd` operations) take their handle with `RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)`, so a coroutine that holds something not Send across them on a `multi_threaded` reactor is reported. `io::spawn` requires a Send task and `done` on a `multi_threaded` reactor, and a task that finishes on the reactor's thread on a `single_threaded` one; `static_executor::try_spawn`/`block_on` and `poll_task` require such a task too (`RELOCO_STAYS_ON_THREAD`).
- `basic_reactor::work_guard` is now an alias of `io::io_work_guard<Reactor>`, like the reactor's other objects, so a multi-threaded reactor's guard is declared Send and Sync.
- `docs/reloco-tidy-rules.md`: every reloco-tidy rule with the Rust rule it follows, what it prevents and a reported and an accepted example, generated from the rule spec by `reloco-tidy/spec/gen_rules.py`.

### Changed

- **Breaking:** `io::manual_platform`'s idle hook is lent for one call, `manual_platform::with_idle(backend, hook, body)`, instead of being stored in `backend_type::on_idle`. A hook kept in the reactor could not borrow what the test builds from that reactor (a completion, a work guard) without outliving it; lent for the call, as Rust lends a closure to `thread::scope`, it may.
- **Breaking:** `span::as_writable_bytes()` and a writable `span::cast_to<U>()` require `is_from_bytes_v<T>`: any bytes may be stored through such a view, so a `span<bool>` or a span of pointers could be given values they cannot hold (zerocopy's `as_mut_bytes` requires `FromBytes`).
- **Breaking:** `span::try_cast_to<U>` requires `is_from_bytes_v<U>` (it accepted any trivially copyable type, `bool` and pointers included).
- **Breaking:** unsafe code is marked one way, `RELOCO_UNSAFE("reason")`, on a block or on a function (Rust's `unsafe { }` and `unsafe fn`); the reason is required. Dereferencing a raw pointer (`*p`, `p->x`), and calling a C function that takes one, are unsafe operations, as in Rust: raw pointers belong behind owner and view types (`unique_ptr`, `rc`, `intrusive_ptr`, `span`). Unsafe code is borrow-checked like any other.
- **Breaking:** `value_ptr` and `value_ref` assert but cannot prove their target is alive, so their `operator*` and `operator->` are unsafe functions.
- **Breaking:** a raw `unlock()`/`unlock_shared()` on `mutex`, `recursive_mutex`, `shared_mutex`, `spin_lock`, `io::posix_sync::mutex` and the kernel porting locks is an unsafe function, as `RawMutex::unlock` is in Rust's `lock_api`: releasing a lock the thread does not hold is undefined behaviour. Locking stays safe; safe code releases through `unique_lock`/`shared_lock`/`guarded_mutex`. `error_checking_mutex::unlock()` checks the owner and stays safe.
- **Breaking:** a coroutine task gets its waker from its promise, as a Rust future gets its `Context`. `task::resume(const waker &)` passes it to the task and every task it awaits; awaitables read it with `reloco::current_waker(handle)` in `await_suspend`. `sleep_until(queue, deadline)` no longer takes a waker, and `timer_queue`'s operations are `const` (its state is in cells), so sleeping tasks and the code advancing the clock share it.
- **Breaking:** `once_cell`/`once_lock` `get()`/`get_mut()` are now `try_get()`/`try_get_mut()`, returning `result<std::reference_wrapper<...>>` (`error::not_initialized`); `get_or_try_init` returns the same. `lazy_cell`/`lazy_lock` `get()` returns a reference, `lazy_cell::get_if_initialized()` is `try_get_if_initialized()`, and `deferred_allocator_context::bound()` is `try_bound()`.
- **Breaking:** `RELOCO_ASSERT` always checks, as Rust's `assert!` does, because unsafe code cites it as the reason it is sound. `RELOCO_DISABLE_ASSERT` now drops only the message and the handler, and a failed check traps. With `RELOCO_DISABLE_ASSERT`, the asserts used to become `__builtin_unreachable()` promises, and so did `RELOCO_DEBUG_ASSERT` under `NDEBUG`. A false promise was undefined behaviour. `RELOCO_DEBUG_ASSERT` now compiles to nothing in release builds.
- **Breaking:** signed overflow, out-of-range shifts, division by zero and out-of-range float-to-int conversions trap, as Rust panics on them. `jplcz_reloco` passes UBSan in trap mode for these checks to every target linking it. This works on GCC and Clang and needs no runtime library. The new `JPLCZ_RELOCO_TRAP_UB` option, on by default, turns it off.
- **Breaking:** the constructors that adopt a raw pointer are unsafe functions, as Rust's `Box::from_raw` is: `unique_ptr(T *, allocator_ref)`, `shared_ptr(control block, T *)`, `rc(control block, T *)` and the separate `shared_ptr` control block. They are private, so this changes only code that befriends them. `inplace_function::unsafe_invoke()`, which skips the empty check, is now an unsafe function too.
- `outline_vector`, `outline_vec_deque` and `keyed_intrusive_registry` are `RELOCO_OWNER` instead of `RELOCO_POINTER`: they own their elements and destroy them, so a reference into one dies with the container. The storage they borrow is carried by their constructor's lifetime hint. `bytes` drops `RELOCO_POINTER` (it shares its buffer, as Rust's `Bytes` does, rather than borrowing it) and `join_handle<void>` drops `RELOCO_OWNER` (it owns no memory).
- Lifetime hints corrected where the code did not match them: `try_clone(alloc)` of `btree_set`, `flat_hash_set`, `flat_set`, `map`, `set` and `tree_set`, `cow`'s borrowing constructor and `external_vector`'s constructor now borrow what they keep; the allocators' `allocate`/`reallocate` context parameter, `tuple::get() &&` and the string search functions that return a position, count or `bool` (`find`, `contains`, `starts_with`, ...) no longer claim a borrow.
- **Breaking:** the promise-attribute macros take the reason the promise holds, as Rust 2024's unsafe attributes do: `RELOCO_ASSUME_ALIGNED(alignment, reason)`, `RELOCO_RETURNS_NONNULL(reason)`, `RELOCO_ATTR_ALLOC_SIZE(pos, reason)`, `RELOCO_ATTR_ALLOC_SIZE2(pos1, pos2, reason)` and `RELOCO_ATTR_ALLOC_ALIGN(pos, reason)`. `RELOCO_UNSAFE_ATTR(reason)` gives the reason for a promise attribute written directly.
- **Breaking:** `reloco::is_trivially_relocatable` is an unsafe trait: a specialization that can be true promises that copying the object's bytes moves it. Mark it `template <> struct RELOCO_UNSAFE("why it holds") reloco::is_trivially_relocatable<T> : std::true_type {};`. A class declared Sync (`RELOCO_SYNC`) needs `RELOCO_UNSAFE("why every change is synchronized")` the same way.
- **Breaking:** `try_resize_for_overwrite`, `try_append_for_overwrite` and the `try_allocate_for_overwrite`/`try_create_for_overwrite` factories are unsafe functions: their new elements are uninitialized until the caller writes them.
- **Breaking:** reloco-tidy reports more unsafe operations outside unsafe code, each following Rust:
  - converting a value to an enum without a fixed underlying type, unless it is a constant the enum holds;
  - `std::bit_cast` to a type some bit patterns of which are not values (`bool`, such an enum, a pointer, or a class holding one);
  - optimizer promises: `[[assume]]`, `__builtin_assume`, `__builtin_unreachable`, `std::unreachable`, `std::assume_aligned`, and promise attributes without a reason;
  - inline assembly, `setjmp`/`longjmp` and `va_arg`.

  Its borrow checker also follows Rust more closely:
  - a borrow that escapes the function (through the result, an out-parameter or a global) must outlive the call;
  - a destructor uses the borrows its type holds (the drop check);
  - a constructor must initialize every member and base that would otherwise be indeterminate.
- **Breaking:** a `mutable` field is unsafe code, as Rust's `UnsafeCell` is: mark it `RELOCO_UNSAFE("why changes through const are sound")`. A field of a std or C synchronization primitive (an atomic, a mutex, a condition variable, `pthread_mutex_t`) needs no mark. Other state changed through `const` lives in `cell`, `ref_cell`, a lock or an `unsafe_cell`.
- **Breaking:** reloco-tidy checks Send and Sync where values cross threads (`reloco-send-sync`), deriving both from the fields as Rust does. A specialization of `is_send` or `is_sync` that can be true is an unsafe impl and needs `RELOCO_UNSAFE("why it holds")`. `function` and `function_ref` are no longer `Send`: the callable they erase may hold anything, as `Box<dyn Fn()>` may.
- **Breaking:** `spawn` and `thread_builder::spawn` require `F: Send + 'static` (`RELOCO_REQUIRE_SEND`, `RELOCO_REQUIRE_STATIC`), which reloco-tidy checks: a thread that borrows from the caller runs in a `scope`. `thread::try_spawn` and `try_spawn_named` are unsafe functions. Rust dropped join-on-destruction for the same reason: a handle can be leaked.
- **Breaking:** `mutex`, `recursive_mutex`, `shared_mutex`, `error_checking_mutex`, `condition_variable`, `condvar`, `guarded_mutex`, `rw_lock`, `semaphore`, `latch` and `barrier` lock, wait and signal through `const` members, as Rust's `&self`. `guarded_mutex`, `rw_lock` and `guarded_seqlock` declare Send and Sync as Rust's `Mutex` and `RwLock` do.
- **Breaking:** `io` callbacks receive their own handle (`const io_watch &`, `const io_completion &`, `const io_timer &`, `const io_cancel_slot &`), so they need not borrow it. Callbacks that take no handle still work.
- **Breaking:** `allocator_ref` is Send and Sync, so a container is Send when its elements are, and it is built only from a Sync allocator context (reloco-tidy checks the constructor's argument). The `ref()` of an unsynchronized allocator (`arena_allocator`, `tlsf_allocator`, `stack_allocator`, and `malloc_allocator`, `pool_allocator` and `bucket_allocator` with `null_mutex`) is an unsafe function: callers keep the handle and what they build from it on the allocator's thread. A locked allocator's context is Sync when its `Lock` is, and `null_mutex` is not Sync.
- **Breaking:** `mpmc_queue` pushes and pops through `const` members, as Rust's `ArrayQueue` does (`&self`). The queues are Send and Sync when their elements are Send.
- **Breaking:** the `io` handles (watches, timers, completions, strands, cancel and timeout signals) are Send and Sync only on a `multi_threaded` reactor.
- **Breaking:** `cancellation_token` is Send and Sync exactly when `cancellation_source` is Sync.
- reloco-tidy treats `emplace` on a container of `std::thread` or `std::jthread` as a thread boundary, as it treats `std::thread`'s constructor: the callable must be Send and `'static`.
- reloco-tidy matches a declared `is_send`/`is_sync` partial specialization against nested template arguments as the compiler deduces them, and evaluates helper traits in its condition once the file instantiates them.
- `lz4_decompress_block` (and frames and legacy streams) reject a block whose last match is followed by fewer than five literals, as the block format requires and liblz4 does.
- `json_reader` reads `-0` as `unsigned_integer` 0: `integer` events are negative.
- **Breaking:** `io` objects share their reactor as Rust's `&self` does. Watches, timers, completions, signals and cancel signals take a `const` reactor (and strand, and cancel signal), and their operations are `const`. So are the reactor's own operations, except `open`, `close` and assignment.
- **Breaking:** `tlsf_allocator_context` and `arena_allocator_context` allocate, free and resize through `const` members, like Rust's `Allocator` trait. Blocks share the context, and only `release`, `reset`, `rewind`, a move or destruction conflicts with them. `arena_mark` is a plain value (a block count and an offset) instead of pointers into the arena. Both contexts are `RELOCO_OWNER`.

### Removed

- **Breaking:** `RELOCO_BEGIN_UNSAFE_CODE`/`RELOCO_END_UNSAFE_CODE`, `RELOCO_BEGIN_SAFE_CODE`/`RELOCO_END_SAFE_CODE`, `RELOCO_BEGIN_UNSAFE_BUFFER_USAGE`/`RELOCO_END_UNSAFE_BUFFER_USAGE` and `RELOCO_UNSAFE_BUFFER_USAGE` (`lifetime.hpp`), replaced by `RELOCO_UNSAFE("reason")`; the `JPLCZ_RELOCO_ENABLE_UNSAFE_BUFFER_USAGE` option. A function is no longer unsafe by being named `unsafe_*` or living in a namespace `unsafe`.
- **Breaking:** `RELOCO_CHECKED` (`lifetime.hpp`). It claimed that an operator checks its bounds or null state, a claim reloco-tidy would have had to trust. Now the code shows the check: an operator that reads through a pointer does so in a `RELOCO_UNSAFE` block whose reason cites the `RELOCO_ASSERT` or the branch before it.
- **Breaking:** reloco-tidy v1 (`tools/tidy`, its `strict`/`library` profiles and `docs/safety-checker.md`). reloco-tidy v2 (`reloco-tidy/`, guide in `docs/reloco-tidy.md`) replaces it, and `JPLCZ_RELOCO_BUILD_TIDY`, `RelocoTidy.cmake` and `tools/clang-tidy-reloco` now use it. v1's style checks (`noexcept`, `explicit-conversion`, `enum-switch`, `const-local`, `no-shadow`, `must-use-result` and the like) are gone; lock balance gives way to the unsafe raw `unlock()`. The lock-balance annotations went with it (see below).
- **Breaking:** the lock-balance and lock-alias annotations of reloco-tidy v1 (`atomic_context.hpp`): `RELOCO_LOCK_IMPL`, `RELOCO_ACQUIRES`, `RELOCO_ACQUIRES_SHARED`, `RELOCO_RELEASES`, `RELOCO_TRY_ACQUIRES`, `RELOCO_TRY_ACQUIRES_SHARED` and `RELOCO_LEGACY_LOCK`. No check reads them: as in Rust's `lock_api`, a raw release is an unsafe function and guards release on every path, so nothing pairs acquires with releases. Code that still uses them must drop them.
- **Breaking:** `RELOCO_ATOMIC_EXEMPT` (`atomic_context.hpp`). No marker exempts code from reloco-tidy v2 but unsafe code, and unsafe code is checked for sleeping too; a call that does not block in some configuration is silenced at the call with `NOLINT(reloco-atomic-context)` and the reason.
- `scripts/check-unsafe-buffer-usage.sh`: reloco-tidy's `reloco-unsafe` rule replaces Clang's `-Wunsafe-buffer-usage` as the check on unsafe code.
- **Breaking:** `static_executor::current_waker()` and `poll_task`'s `waker_slot`: the waker comes from the task's promise (`reloco::current_waker(handle)`).
- The reloco-tidy v1 tags `RELOCO_COPYABLE`, `RELOCO_BORROW_EXEMPT`, `RELOCO_COPIES`, `RELOCO_CONSUMES`, `RELOCO_OUT`, `RELOCO_MUST_CONSUME`, `RELOCO_UNGUARDED` and `RELOCO_SAFE_MATH` (`lifetime.hpp`). reloco-tidy derives what they stated from the code, so code that still uses them must drop them. Named lifetimes (`RELOCO_LT`, `RELOCO_LT_RETURN`, `RELOCO_LT_THIS`) remain, for a function whose result borrows what the object borrows, which clang's hints cannot express.

### Fixed

- reloco-tidy: what the analyzer derives about a function no longer depends on which caller asked first. An answer computed deep inside another function's analysis, where the depth cutoff or a recursion in progress made it conservative, was remembered as that function's fact, and its definition was then judged by it ("mark it lifetimebound" on a function whose result borrows nothing).
- reloco-tidy: a value written through a reference, a pointer or a view (`*r = s`, `view[i] = s` on a span) is recorded as stored in what they refer to, as Rust's `*r = s` requires `s` to outlive the referent; before, a table written through a span could outlive the string put in it unreported. A member function writing an element of a member view (`storage_[i] = s`) stores into the object, and asks for `RELOCO_LIFETIME_CAPTURE_BY_THIS`.
- reloco-tidy: a raw pointer passed to an unsafe function carries no lifetime into the object, as `*mut T` in Rust: an allocator's `deallocate(ptr)` no longer makes the allocator borrow from itself.
- `tlsf_allocator_context`'s private `split_tail` is an unsafe function, as its callers must pass a used block of the context; `keyed_intrusive_registry::get_or_create`/`set` mark the allocator `RELOCO_LIFETIME_CAPTURE_BY_THIS` (the nodes they link keep it).
- Builds: `crc.hpp` no longer warns about a sign conversion on GCC (`-Wsign-conversion`); the io reactor's POSIX condition variable compiles on macOS again (an unbalanced unsafe block around its constructor); `thread_scope::spawn` compiles on MSVC, which gave `decltype` of a by-reference capture the reference type.
- reloco-tidy: a write to an element of a local array (`ops[0] = op{s}`) or through an owner's element accessor (`v[i] = ...`, `a.at(i) = ...`) now records what the value borrows in the array or container, as Rust's `IndexMut` does; before, the borrow was lost and a container outliving it went unreported.
- reloco-tidy: `std::copy` and the other algorithms writing to an output iterator return that iterator; the analyzer no longer takes the result to borrow the input range.
- reloco-tidy: a `lifetimebound` written where the result carries only what the argument's elements borrow is reported as overstating the borrow (clang would reject callers whose table dies first).
- `join_handle::detach()` no longer frees the result slot while the thread still writes to it: the thread and the handle share it.
- A `thread_scope` thread destroys its closure before the scope learns that the thread is done, so nothing the closure owns outlives `scope()`.
- `json_reader` and `cbor_reader`: an error is final, as documented. A failure after the reader had moved on (a key read, its colon missing) let the next `next()` resume mid-document.
- Containers no longer require the allocator's optional `reallocate`: `vector` and `vec_deque` of trivially relocatable elements, `string`, `sso_string` and `ring_buffer` could not grow (or shrink) past their first capacity on an allocator without it (`error::unsupported_operation`), and neither could `json::to_cbor`/`dump` with such an allocator. `bucket_allocator` likewise copies a large block when its upstream cannot reallocate it.
- `sso_vector` (and `sso_flat_map`, `sso_flat_set`, built on it): moving elements from the inline buffer to the heap, or back in `shrink_to_fit`, destroyed them a second time when they were not trivially relocatable.
- `vec_deque::clear()` (and its inline and SSO forms) did not compile for elements with a non-trivial destructor.
- `json_serialize`: writing a struct whose byte-sequence member (`vector<std::byte>`, `inline_vector<std::byte, N>`) is empty, with `write_json`, `write_cbor` or `json::try_from`, and reading an empty byte string (`""`, CBOR `0x40`) into one, asserted in `data()` of the empty container.
- `wrapping_mul` of `std::int16_t`/`std::uint16_t` (and other types narrower than `int`) no longer overflows `int` after promotion (undefined behaviour for `0xFFFF * 0xFFFF`).
- `string`, `sso_string`, `inline_string`: `try_center` leaves the string unchanged when it fails, as the other padding functions do; `try_replace_range` with a longer replacement no longer needs room for the old and new text at once (except when the replacement points into the string itself); `string::try_assign` of an empty view keeps the buffer terminated; `try_insert` grows only when the string is full, instead of doubling the capacity on every call.
- `io::basic_reactor::poll` runs each object at most once per pass, as documented: cancelling or destroying an object from a callback no longer moves readiness noticed during the pass (a level-triggered watch reported again, a completion posted again) into the pass still running.
- `token_bucket::time_until` is exact for waits longer than 2^64 nanoseconds (it wrapped around to a short wait), returns `duration::max()` for a wait longer than a `duration` holds, and no longer rounds the periods needed down to zero when the refill per period is near 2^64. `refill` no longer fills the bucket early when the room and the refill per period add up to more than 2^64.
- `malloc_allocator`: a failed `expand_in_place` (also `realloc`'s in-place attempt) no longer corrupts the heap. It left the block grown over a free neighbor, so a later allocation could overlap the live block. A failed expand now changes nothing.
- `bytes`: a moved-from `bytes` is empty. It kept its pointer and length while giving up the buffer, so reading it after the new owner let go was a use after free.
- `ring_buffer` and `sso_ring_buffer` with no storage yet: `consume`, `align_write_head` and the back-inserter `push_back` no longer divide by the zero capacity (`push_back` then wrote through a null pointer).
- `ring_buffer::align_write_head` pads through the end of the storage to an aligned index at its start; padding that ran past the end used to leave the write position unaligned.
- `spsc_ring_buffer::try_peek_object` rejects an offset that wraps `offset + size` around; it read far outside the ring. `try_write` of nothing and `read` into an empty span no longer pass null pointers to `memcpy`.

- `expected`'s converting constructor no longer takes the `expected` itself, nor, for an `expected<bool, E>`, any `expected`, as `std::expected` rules out. gcc 11 and 12 picked it to copy a `const result<bool>` returned from a loop or an `if` initializer, building the bool from `explicit operator bool`: false came back true, and an error false. `task<bool>` likewise no longer takes a `result` in `co_return`.
- gcc 11 and 12 build again: `type_id`'s `==` on two named types compares the names first, so it stays a constant expression for their qualified forms (gcc 11 would not compare two tags' addresses there); no redundant `std::move` in `btree` and `owning_list` `try_clone`; no sign conversion in `try_utf16_length`; tests no longer shadow their fixture's members.
- `optional::emplace`, `insert` and `replace` assert, in debug builds, when an argument lies inside the value they replace (`o.emplace(*o)`, `o.insert(o->name)`): the old value was destroyed, or moved out, before the argument was read.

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
