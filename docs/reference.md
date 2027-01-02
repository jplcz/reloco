<!--
SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>

SPDX-License-Identifier: BSD-2-Clause
-->

# API reference

Quick, per-type reference for every public reloco header. Start with a
[guide](../README.md#guides) for the concepts behind these types (fallible
construction, the checked/`try_*`/`unsafe_*` tri-tier convention, lifetime
annotations, trivial relocation); this page is a map of what exists and
where, not a tutorial.

| Header | Type(s) | One-line summary |
|---|---|---|
| `expected.hpp` | `expected<T, E>`, `expected<T &, E>`, `unexpected<E>` | Allocation-free value-or-error result; `expected<T &, E>` holds a reference (Rust's `Result<&T, E>`) |
| `error.hpp` | `error`, `result<T>` | The one error enum every fallible reloco operation returns, and its `expected<T, error>` alias |
| `error_std.hpp` | `error_category()`, `make_error_code(error)`, `make_error_condition(error)` | Opt-in `<system_error>` binding: makes `reloco::error` convert to `std::error_code`/`std::error_condition` |
| `error_errno.hpp` | `to_errno(error)`, `from_errno(int)` | Opt-in, allocation-free `reloco::error` -> POSIX `errno` mapping (no `<system_error>`) |
| `mem.hpp` | `replace`, `take` | Move a value out of a live object and leave another, or an empty one, in its place (Rust's `std::mem`) |
| `span.hpp` | `span<T>` | Non-owning, checked view over a contiguous range (Rust-style slice ops: `docs/span-slice-ops.md`) |
| `array.hpp` | `array<T, N>` | Fixed-size owning array with hardened element access |
| `string_view.hpp` | `basic_string_view<CharT, TraitsT>` (`string_view`, `wstring_view`) | Non-owning, checked view over character data (Rust-style text ops: `docs/string-view-ops.md`) |
| `string.hpp` | `basic_string<CharT, TraitsT>` (`string`, `wstring`) | Move-only, allocator-backed, growable character buffer (shared editing/encoding ops for all mutable strings: `docs/string-ops.md`) |
| `inline_string.hpp` | `basic_inline_string<Capacity, CharT, TraitsT>` | Fixed-capacity, trivially-copyable, allocation-free character buffer (same shared ops, see `docs/string-ops.md`) |
| `vector.hpp` | `vector<T>` | Move-only, allocator-backed, growable dynamic array |
| `external_vector.hpp` | `external_vector<T>` | A bounded, fallible vector in memory of the caller, who also ends the lifetimes of its elements |
| `typed_arena.hpp` | `typed_arena<T>` | Hands out objects through shared access; they stay where they are until the arena goes (Rust's `typed_arena`) |
| `byte_like.hpp` | `is_byte_like_v<T>` | Whether a type is one of the byte types used for raw memory: `char`, `unsigned char`, `char8_t`, `std::byte` ... |
| `from_bytes.hpp` | `is_from_bytes<T>`, `RELOCO_FROM_BYTES` | Whether each bit pattern is a value of a type, so that it can be made from any bytes (Rust's zerocopy `FromBytes`) |
| `soa_vector.hpp` | `soa_vector<Ts...>` | Records whose fields are apart, each in a column of its own |
| `secure_wipe.hpp` | `secure_wipe(void*, size_t)`, `secure_wipe(T&)` | Non-elidable erase of live storage; `RELOCO_SECURE_WIPE_IMPL` port hook (see [secure-wipe.md](secure-wipe.md)) |
| `secure_vector.hpp` | `secure_vector<T>` | Move-only growable buffer of trivial `T` that wipes every block it releases (see [secure-wipe.md](secure-wipe.md)) |
| `secret.hpp` | `secret<T>` | A key or password: wiped when it dies or is moved from, never copied, printed or compared with `==`; read only through `expose()` (Rust's `secrecy`) |
| `constant_time.hpp` | `ct_bool`, `ct_eq`, `ct_less`, `ct_select`, `ct_assign`, `ct_lookup` | Comparing and selecting without branches or addresses that depend on the values (Rust's `subtle`) |
| `untrusted.hpp` | `untrusted<T>`, `untrusted_bytes`, `untrusted_bytes_mut`, `fetch<T>` | Values and memory from across a trust boundary: each read copies once, and the copy is usable only after a check, so there is no double fetch |
| `masked_pointer.hpp` | `masked_pointer<T, AuthPolicy>` | A pointer that is never stored as it is, and with some policies tells when it was changed in memory |
| `speculation_defense.hpp` | `nospec::barrier`, `nospec::sanitize` | Against Spectre: waits until earlier branches are decided, or gives a harmless value if a check failed |
| `set.hpp` | `set<T, Compare>` | Balanced (red-black) ordered set, `O(log n)` worst case; see [Balanced containers](balanced-containers.md) |
| `map.hpp` | `map<Key, Mapped, Compare>` | Balanced (red-black) ordered map, `O(log n)` worst case; see [Balanced containers](balanced-containers.md) |
| `flat_set.hpp` | `flat_set<T, Compare>` | Sorted, unique-element set backed by `vector<T>`, with fallible insertion |
| `flat_map.hpp` | `flat_map<Key, Mapped, Compare>` | Sorted, unique-key map backed by `vector<std::pair<Key, Mapped>>`, with fallible insertion |
| `inline_flat_set.hpp` | `inline_flat_set<T, Capacity, Compare>` | Allocation-free counterpart of `flat_set<T, Compare>`, backed by `inline_vector<T, Capacity>` |
| `inline_flat_map.hpp` | `inline_flat_map<Key, Mapped, Capacity, Compare>` | Allocation-free counterpart of `flat_map<Key, Mapped, Compare>`, backed by `inline_vector<std::pair<Key, Mapped>, Capacity>` |
| `tree_set.hpp` | `tree_set<T, Compare>` | Sorted, unique-element set backed by an allocator-managed, unbalanced binary search tree, with stable references and fallible insertion |
| `tree_map.hpp` | `tree_map<Key, Mapped, Compare>` | Sorted, unique-key map backed by an allocator-managed, unbalanced binary search tree over `(Key, Mapped)` pairs, with stable references and fallible insertion |
| `flat_hash_set.hpp` | `flat_hash_set<T, Hash, KeyEqual>` | Unordered, unique-element set backed by an open-addressing `vector<optional<T>>` hash table, with fallible insertion |
| `flat_hash_map.hpp` | `flat_hash_map<Key, Mapped, Hash, KeyEqual>` | Unordered, unique-key map backed by an open-addressing `vector<optional<std::pair<Key, Mapped>>>` hash table, with fallible insertion |
| `sparse_set.hpp` | `sparse_set<Index>`, `inline_sparse_set<Universe, Index>`, `sparse_set_erase_result` | Set of small unsigned integers with O(1) insert, erase and lookup, iterable as one gap-free array (heap-grown or fixed inline universe) |
| `bit_set.hpp` | `bit_set`, `inline_bit_set<Bits>` | One bit for each number: ranges, searching, joining |
| `compressed_set.hpp` | `compressed_set` | A set of 32-bit numbers, small whether they are few, many or in long rows (Roaring bitmap) |
| `bit_matrix.hpp` | `bit_matrix` | One bit for each pair of numbers, with the transitive closure |
| `string_interner.hpp` | `string_interner`, `string_interner::symbol` | Stores each distinct string once in an internal arena and hands out dense 32-bit symbols; views stay valid until `clear()` |
| `interner.hpp` | `interner<T, Id>` | Stores each distinct value once and numbers them; equal values have the same number |
| `slot_map.hpp` | `slot_map<T>`, `slot_key` | Dense value storage addressed by generational keys: a removed value's keys go stale and never match again, even after its slot is reused |
| `scoped_map.hpp` | `scoped_map<Key, T>` | A map whose newer entries hide older ones until their scope ends |
| `undo_log.hpp` | `undo_log<Change>`, `undo_vector<T>` | Trying something and going back: snapshots of any structure, and a vector that has them |
| `worklist.hpp` | `worklist`, `ordered_worklist` | What is still to be done, nothing twice: the oldest or the lowest number first |
| `typed_index.hpp` | `typed_index<Tag>`, `index_vector<Id, T>`, `index_map<Id, T>` | Numbers of things that cannot be mixed up, the vector they index, and further tables about the same things |
| `list_pool.hpp` | `list_pool<T>`, `pooled_list<T>` | Very many short lists of numbers in one piece of memory; a list is 32 bits |
| `flash_store.hpp` | `flash_store<Flash>`, `flash_geometry` | Named settings in flash memory that survive a loss of power at any moment, with wear levelling |
| `id_allocator.hpp` | `inline_id_allocator<Count>`, `id_allocator`, `id_lease` | Small unique integers from a bitmap, lowest first or in turn, lock-free and without allocation (Linux's IDA) |
| `bloom_filter.hpp` | `bloom_filter<T, H>` | Probabilistic set: exact "not present", ~1% false positives at 10 bits per value; integer-only sizing |
| `cuckoo_filter.hpp` | `cuckoo_filter` | As a Bloom filter, but values can be removed |
| `fuse_filter.hpp` | `fuse_filter`, `fuse_filter_view` | A filter for a set that does not change, in 9 bits for each value, also in flash memory |
| `s3_fifo_cache.hpp` | `s3_fifo_cache` | A cache that keeps what is used often, even while a lot is used only once |
| `optional.hpp` | `optional<T>`, `nullopt_t`, `nullopt` | Zero-allocation, conditionally-present value wrapper with tri-tier access |
| `optional_ref.hpp` | `optional<T &>`, `optional_ref<T>` | A reference or nothing (Rust's `Option<&T>`): made only from a reference, safe to read, trivially copyable; `optional_ref<T>` is another name for `optional<T &>` |
| `tuple.hpp` | `tuple<Ts...>`, `make_tuple`, `tie`, `forward_as_tuple` | `std::tuple` with Rust-style `map`/`zip`/`append`/`concat`, runtime `visit_at` and hardened rvalue access (see [tuple.md](tuple.md)) |
| `variant.hpp` | `variant<Ts...>`, `overloaded<Fs...>` | `std::variant<Ts...>` with Rust-style `match()` and tri-tier access on top |
| `function_ref.hpp` | `function_ref<R(Args...)>` | Non-owning, zero-allocation borrow of any callable |
| `inplace_function.hpp` | `inplace_function<Signature, Capacity>` | Zero-allocation, fixed-capacity callable wrapper |
| `def_function_ref.hpp` | `def_function_ref<R(Arg0, Args...), GeneratorCapacity>` | Owns and substitutes a `function_ref`'s first argument |
| `function_ptr_adapter.hpp` | `function_ptr_adapter<Fn>`, `as_function_ptr<Fn>` | Compile-time proxy producing a plain function pointer that strips trailing arguments before forwarding to a bound plain function |
| `stack_allocator.hpp` | `stack_allocator`, `stack_allocator_tag`, `stack_allocator_context` | Bump-pointer `allocator_traits` backend over a caller-owned buffer |
| `arena_allocator.hpp` | `arena_allocator`, `arena_allocator_tag`, `arena_allocator_context`, `arena_mark` | Bump allocation across blocks drawn from an upstream allocator; `reset`, `mark`/`rewind`, `release` |
| `tlsf_allocator.hpp` | `tlsf_allocator`, `tlsf_allocator_tag`, `tlsf_allocator_context` | Two-Level Segregated Fit: general-purpose allocate/free in bounded time over caller-given pools, optionally growing from an upstream allocator |
| `measured_allocator.hpp` | `measured_allocator`, `memory_stats` | Counts what one part of a program takes from the allocator below it (in use, at most, blocks, failures), and can limit it |
| `pool_allocator.hpp` | `pool_allocator<Lock>`, `pool_allocator_tag<Lock>`, `pool_allocator_context<Lock>`, `null_mutex` | Fixed-block-size `allocator_traits` backend carving blocks out of slabs obtained from an upstream allocator, with kernel-style "unlock, allocate, relock" refill |
| `bucket_allocator.hpp` | `bucket_allocator<Lock, BucketSizes...>`, `bucket_allocator_tag<Lock, BucketSizes...>`, `bucket_allocator_context<Lock, BucketSizes...>` | General-purpose `allocator_traits` backend combining a compile-time list of `pool_allocator`s, one per size bucket, routing each request to the smallest bucket that fits |
| `malloc_allocator.hpp` | `malloc_allocator<Lock>`, `malloc_allocator_tag<Lock>`, `malloc_allocator_context<Lock>` | Variable-size, boundary-tag `malloc`/`free`/`memalign`/`realloc`-style `allocator_traits` backend carving blocks out of arenas obtained on demand from an upstream allocator, releasing a whole arena back to upstream as soon as it's fully idle again |
| `deferred_allocator.hpp` | `deferred_allocator`, `deferred_allocator_tag`, `deferred_allocator_context` | Bind-once `allocator_traits` placeholder backend (built on `once_lock<allocator_ref>`) for early (e.g. static-init-time) `allocator_ref`s in embedded/RTOS code, before the real allocator exists; every operation fails explicitly until a single `try_bind()` call switches it over to forwarding to the real backend |
| `bucket_growth.hpp` | `bucket_growth::linear`, `bucket_growth::doubling_then_ratio`, `bucket_growth::fixed_ratio`, `bucket_growth::power_of_two`, `bucket_growth::prime_growth`, `bucket_growth::chunked`, `bucket_growth::sqrt_curve` | Optional, integer-only bucket-count growth curves for hash containers whose bucket array is caller-sized (e.g. `intrusive_hash_table`); each exposes the same `next_bucket_count(current_buckets, projected_elements, elements_per_bucket, min_buckets, max_buckets)` interface |
| `keyed_intrusive_registry.hpp` | `keyed_intrusive_registry<T, OwnerKey, Tag, Lock, Hash, KeyEqual>` | Locked, self-allocating "one `T` per `OwnerKey`" registry built on `intrusive_hash_table`; the hash-table-per-owner-key building block for a `RELOCO_TLS_MODEL_OS` kernel/RTOS port (see `tls_provider.hpp`) |
| `pin_list.hpp` | `pin_list<T, &T::hook>`, `pin_list_hook` | A list of pinned nodes that are part of your objects, and leave it by themselves when they go |
| `tls_slot_vector.hpp` | `tls_slot_vector<Lock, Growth>`, `tls_slot_index<T, Tag>`, `tls_local_slots<Lock, Growth, Tag>`, `tls_local_state_traits<Tag>` | The classic pthread-key design (global slot table + atomic generation counter, per-context growable pointer vector) as an alternative to `keyed_intrusive_registry.hpp` for the same `RELOCO_TLS_MODEL_OS` use case; `O(1)` slot indexing instead of a hash lookup per `get()`/`set()` |
| `unique_ptr.hpp` | `unique_ptr<T>` | Move-only, allocator-backed smart pointer with fallible construction |
| `unique_polymorphic_ptr.hpp` | `unique_polymorphic_ptr<Base>` | Owns an object of a derived class by its base; see [unique_ptr](unique-ptr.md) |
| `static_ref.hpp` | `static_ref<T>`, `static_ptr<T>` | A reference to an object with static storage duration, or nothing (Rust's `&'static T`) |
| `owner_from_member.hpp` | `owner_from_member<Member>` | From a pointer to a member to the object that has it (Linux's `container_of`) |
| `shared_ptr.hpp` | `shared_ptr<T>`, `weak_ptr<T>`, `enable_shared_from_this<T>` | Reference-counted, allocator-backed smart pointer with fallible construction; `unsafe_release`/`unsafe_adopt` store a reference in C structs via `shared_ref.h` (see `docs/shared-ptr.md`) |
| `rc.hpp` | `rc<T>`, `weak_rc<T>`, `enable_rc_from_this<T>` | Single-threaded (non-atomic) reference-counted smart pointer, matching Rust's `Rc<T>`/`Weak<T>` |
| `endian.hpp` | `byte_order`, `native_byte_order`, `byteswap`, `to_byte_order`/`from_byte_order`, `try_load`/`try_store` | Byte order tags and shift-based integer <-> byte conversions (no `memcpy`, no float); see [Endian](endian.md) |
| `byte_cursor.hpp` | `byte_reader`, `byte_writer` | Bounds-checked, all-or-nothing sequential binary parser/serializer over a caller-owned buffer, with explicit byte order, `try_split` for length-prefixed records, reserve/patch, C strings and LEB128; see [Byte cursors](byte-cursor.md) |
| `packed_header.hpp` | `packed_writer`, `packed_reader` | Small headers of frames with numbers of variable length (LEB128); see [Byte cursors](byte-cursor.md) |
| `packed_bits.hpp` | `packed_bits<T>`, `bitfield<Offset, Bits, IsSigned>` | Named bit fields in an integer, without those of the language |
| `kernel/kernel.hpp` | `proven_index`, `domain`, `blocks`, `tail`, `pairs`, `windows`, `strided`, `shape`, `strides`, `tensor_view`, `try_make_tensor`, `lane_traits`, `fill`, `try_copy`, `try_transform`, `try_sum`, `try_dot`, `try_inclusive_scan`, `try_slice`, `try_row`, `try_column`, `try_tile`, `transpose`, `permute`, `diagonal`, `try_reshape`, `try_broadcast`, `try_bind`, `with_bound`, `bound_span`, `block_span`, `try_blockwise`, `RELOCO_KERNEL_BIND`, `RELOCO_KERNEL_CHECKS` | C++20+. Loop domains that only produce in-range indexes, and validated rank-N tensor views, for bounds-proven compute kernels; see [Kernel framework](kernel/README.md) |
| `intrusive_ptr.hpp` | `intrusive_ptr<T>`, `intrusive_ref_counted<Derived, Counter>`, `atomic_refcount`, `local_refcount`, `intrusive_ptr_traits<T>` | Reference-counted smart pointer whose count lives inside the pointee (one word, no control block, no weak pointers), with a customizable retain/release protocol; see [Intrusive pointers](intrusive-ptr.md) |
| `bytes.hpp` | `bytes`, `bytes_mut` | Immutable, reference-counted, cheaply-cloneable byte buffer and its growable, exclusively-owned mutable counterpart, matching Rust's `bytes::Bytes`/`bytes::BytesMut` |
| `masked_byte_region.hpp` | `masked_byte_region<Size, NoncePolicy>`, `security::inline_nonce_storage` | Fixed-size byte region stored behind a nonce-based masking policy |
| `tamper.hpp` | `masked_integral<T>`, `tamper_proof_state<EnumT>`, `tamper_bool_impl` | Tamper-detecting integral, enum-state, and boolean storage wrappers |
| `obfuscated_string.hpp` | `obfuscated_string<N>`, `obfuscated_string_ref`, `RELOCO_OBFUSCATED_STR(str)`, `RELOCO_DECLARE_OBFUSCATED_STR`/`RELOCO_DEFINE_OBFUSCATED_STR` | Compile-time XOR-masked string literals; a type-erased, forward-declarable handle; and a byte-at-a-time, no-storage decode path |
| `binary_heap.hpp` | `binary_heap<T, Compare>` | Allocator-backed priority queue matching Rust's `BinaryHeap<T>`, built on `vector<T>` |
| `digraph.hpp` | `digraph` | Allocator-backed directed graph over dense node indices, rejecting any edge that would close a cycle -- for lock-order/witness-style (`witness(4)`/lockdep) dependency tracking |
| `intrusive_hash_table.hpp` | `intrusive_hash_hook<T>`, `intrusive_hash_table<T, Hook, KeyOf, Hash, KeyEqual>` | Non-owning, unique-key hash table over caller-owned intrusive nodes |
| `intrusive_rbtree.hpp` | `intrusive_rbtree_hook<T>`, `intrusive_rbtree<T, Hook, KeyOf, Compare>` | Non-owning, unique-key, worst-case `O(log n)` red-black tree over caller-owned intrusive nodes |
| `intrusive_splay_tree.hpp` | `intrusive_splay_tree_hook<T>`, `intrusive_splay_tree<T, Hook, KeyOf, Compare>` | Non-owning, unique-key, self-adjusting (amortized `O(log n)`) splay tree over caller-owned intrusive nodes |
| `intrusive_c_list.hpp` | `c_list_hook_layout<T>`, `c_list_hook_access<T, Hook>`, `c_list_iterator<T, Hook, IsConst>`, `c_list<T, Hook>` | Intrusive adapter for a BSD-style doubly linked C list |
| `intrusive_c_list_head.hpp` | `c_list_head_node`, `c_linux_hook_access<T, Hook>`, `c_list_head_iterator<T, Hook, IsConst>`, `c_list_head<T, Hook>` | Intrusive adapter for a Linux-style list-head doubly linked list |
| `intrusive_c_slist.hpp` | `c_slist_hook_access<T, Hook>`, `c_slist_iterator<T, Hook, IsConst>`, `c_slist<T, Hook>` | Intrusive adapter for a singly linked C list |
| `intrusive_c_stailq.hpp` | `c_stailq_hook_access<T, Hook>`, `c_stailq_iterator<T, Hook, IsConst>`, `c_stailq<T, Hook>` | Intrusive adapter for a singly linked tail queue |
| `intrusive_c_tailq.hpp` | `c_tailq_hook_layout<T>`, `c_tailq_hook_access<T, Hook>`, `c_tailq_iterator<T, Hook, IsConst>`, `c_tailq<T, Hook>` | Intrusive adapter for a doubly linked tail queue |
| `tailq.hpp` | `tailq<T>` | Owning doubly linked list with tail operations, built on `c_tailq` (see `linked-containers.md`) |
| `stailq.hpp` | `stailq<T>` | Owning singly linked FIFO queue, built on `c_stailq` |
| `slist.hpp` | `slist<T>` | Owning singly linked list, built on `c_slist` |
| `list.hpp` | `list<T>` | Owning head-only doubly linked list, built on `c_list` |
| `circular_list.hpp` | `circular_list<T>` | Owning circular doubly linked list with bidirectional iterators, built on `c_list_head` |
| `contiguous_iterator.hpp` | `static_bounds_policy<T>`, `dynamic_bounds_policy<Container, T>`, `contiguous_iterator<T, BoundsPolicy>` | Bounds-aware random-access iterator over contiguous storage |
| `boxed_slice.hpp` | `boxed_slice<T>` | Fixed-size, allocator-backed owned array with no spare capacity, matching Rust's `Box<[T]>` |
| `cow.hpp` | `cow<T>`, `cow_traits<T>` | Clone-on-write wrapper matching Rust's `Cow<'a, T>`, with a user-specializable clone customization point |
| `function.hpp` | `function<R(Args...)>` | Type-erased, allocator-backed callable wrapper with fallible construction |
| `type_id.hpp` | `type_id`, `type_id_of<T>()`, `RELOCO_TYPE_ID_NAME` | Process-wide type identity established without RTTI, matching Rust's `std::any::TypeId`, with optional debug names |
| `any.hpp` | `any` | Type-erased, allocator-backed single-value container with fallible construction and no RTTI dependency |
| `collection_view.hpp` | `collection_view<T>`, `mutable_collection_view<T>`, `collection_view_traits<Container>` | Type-erased, non-owning views over an adapted sequence container |
| `container_ref.hpp` | `mutable_container_ref<T, Key = void>`, `container_ref_traits<Container>` | Type-erased handle for structurally mutating (growing/inserting/erasing) an adapted sequence or associative container |
| `container_ref_std.hpp` | `container_ref_traits<std::vector<T>>`, `container_ref_traits<std::map<Key, Value>>` | Opt-in `container_ref_traits` adapters for `std::vector`/`std::map` |
| `fmt.hpp` | `sink`, `Display<T>`, `Debug<T>`, `has_display_v<T>`, `has_debug_v<T>` | Type-erased output sink plus opt-in `Display`/`Debug` customization points, matching Rust's `std::fmt::Display`/`std::fmt::Debug`; reloco never specializes either for its own types |
| `c_fd.hpp` | `basic_c_fd<System>`, `basic_owned_c_fd<System>`, `fd_open_options`, `seek_from`, `file_metadata`, `file_kind`, `posix_fd_system`, `c_fd`, `owned_c_fd` | File descriptors over a system traits struct whose calls return `result` (no `errno`, so a kernel can supply its own): `basic_c_fd` borrows one (Rust's `BorrowedFd`; `from_raw` unsafe), `basic_owned_c_fd` opens and closes one (Rust's `OwnedFd`/`File`). The borrowed handle also reads and writes at offsets, seeks, resizes, syncs, clones and reports metadata. The POSIX traits and aliases need `RELOCO_HAS_POSIX_FD` |
| `memory_map.hpp` | `memory_map`, `memory_map_mut`, `shared_memory_map`, `shared_memory_map_mut`, `basic_*<System>`, `posix_map_system` | Memory mappings over a system traits struct, after Rust's `memmap2`. The first two lend spans, so mapping a file with them is unsafe (another process may write to it); the shared ones copy bytes in and out atomically and are safe. The POSIX aliases need `RELOCO_HAS_POSIX_MMAP` |
| `buf_io.hpp` | `buf_reader<Source>`, `buf_writer<Sink>` | Buffered reads (lines, up to a delimiter, exact sizes) and writes over `c_fd`, streams or anything alike, after Rust's `BufReader`/`BufWriter` |
| `posix/entropy.hpp` | `posix::fill_random`, `random_value<T>` | Random bytes from the system, fit for keys. This and the other `posix/` headers need `RELOCO_HAS_POSIX_OS` |
| `posix/syscall.hpp` | | What the other headers of `posix/` share |
| `posix/atomic_file.hpp` | `posix::atomic_file`, `temporary_file`, `replace_file` | Replaces a file whole: readers see the old contents or the new, also after a crash. `temporary_file` is removed at the end unless it is kept (Rust's `tempfile`) |
| `posix/confined_directory.hpp` | `posix::confined_directory` | Opens, lists, creates, renames and removes files below one directory only: a path or symbolic link that leads out is `error::security_violation` (Rust's `cap_std::fs::Dir`) |
| `posix/dynamic_library.hpp` | `posix::dynamic_library`, `library_symbol<R(Args...)>` | A library opened at run time, whose symbols borrow it (Rust's `libloading`). Needs `RELOCO_HAS_DYNAMIC_LIBRARY` |
| `dynamic_library.hpp`, `windows/dynamic_library.hpp` | `dynamic_library`, `library_symbol<R(Args...)>` | The one of the system being built for, or that of Windows |
| `plugin.hpp`, `plugin_abi.h` | `plugin_manager<Tag>`, `plugin_loader_traits<Tag>`, `static_plugins`, `RELOCO_PLUGIN`, `RELOCO_PLUGIN_INTERFACE` | Plugins with dependencies, versions and services, in C or C++; the system defines how modules are loaded. See [Plugins](plugins.md) |
| `plugin_directory.hpp` | `plugin_directories` | Plugins from files in a set of directories |
| `posix/file_lock.hpp` | `posix::file_lock` | Advisory whole-file lock (`flock`) held while the object lives |
| `posix/filesystem.hpp` | `posix::directory`, `open_at`, `open_directory`, `metadata`, `symlink_metadata`, `create_directory`, `remove_directory`, `remove_file`, `rename` | Directories and paths, each with an `_at` form relative to an open directory |
| `posix/locked_memory.hpp` | `posix::locked_memory` | Memory for secrets: kept out of swap, wiped at the end |
| `posix/pipe.hpp` | `posix::make_pipe`, `pipe_ends` | A pipe as two owned descriptors |
| `posix/process.hpp` | `posix::command`, `child`, `child_stdio`, `exit_status`, `child_output` | Child processes, after Rust's `std::process` |
| `posix/shared_memory.hpp` | `posix::create_shared_memory`, `open_shared_memory`, `unlink_shared_memory`, `create_memory_file`, `sealed_memory` | Memory shared by name or descriptor. `sealed_memory` (Linux, FreeBSD) cannot change any more, so it maps as spans in safe code |
| `posix/socket.hpp` | `posix::tcp_listener`, `tcp_stream`, `udp_socket`, `unix_listener`, `unix_stream`, `unix_datagram`, `unix_address`, `socket_address`, `ipv4_address`, `ipv6_address`, `resolve` | Blocking sockets, typed addresses and host name lookup, after Rust's `std::net`. `unix_stream` also passes descriptors between processes; on Linux, a path `@name` is an abstract name |
| `net/address.hpp` | `net::socket_address`, `ipv4_address`, `ipv6_address` | Addresses, parsed and written without the system |
| `net/socket.hpp` | `net::tcp_listener`, `tcp_stream`, `udp_socket`, `resolve` | The sockets of the system being built for: `posix/socket.hpp` or `windows/socket.hpp` |
| `http.hpp` | `http::parse_request`, `parse_response`, `find_head`, `framing_of`, `body_decoder`, `head_writer`, `chunk_header` | HTTP/1.1 messages, parsed and written in the caller's memory |
| `websocket.hpp` | `websocket::message_reader`, `check_request`, `write_response`, `write_request`, `check_response`, `frame_prefix`, `close_data` | WebSocket handshake, frames, messages and compression in the caller's memory |
| `sse.hpp` | `sse_parser`, `sse_event`, `write_sse_event`, `sse_comment` | Server-sent events (`text/event-stream`), without I/O |
| `mqtt.hpp` | `mqtt::session<InFlight, Incoming>`, `mqtt::event`, `topic_matches`, `for_each_user_property` | The client's side of MQTT 3.1.1 and 5, without I/O |
| `coap.hpp` | `coap::message`, `message_writer`, `token`, `block_option` | CoAP messages (RFC 7252), without I/O |
| `lwm2m.hpp`, `lwm2m_content.hpp` | `lwm2m::client`, `lwm2m::path`, `lwm2m::value`, `content_writer`, `read_content` | An LwM2M 1.1 device: registration, reads, writes, observation, firmware, bootstrap; without I/O or allocation |
| `modbus.hpp` | `modbus::rtu`, `modbus::tcp`, `read_holding_registers`…, `serve`, `registers_in`, `bits_in` | Modbus requests, answers and frames, for both sides, without I/O |
| `isotp.hpp` | `isotp_link<MaxMessage>`, `can_frame` | Messages of up to 4095 bytes over CAN (ISO 15765-2) |
| `uds.hpp` | `uds::read_data`…, `check_answer`, `refusal_in`, `answer_writer`, `trouble_codes` | Vehicle diagnostics (ISO 14229), for the tester and the device, without I/O |
| `j1939.hpp` | `j1939::node<MaxMessage>`, `make_id`, `read_id`, `name` | SAE J1939 on CAN, for trucks, tractors and ships: addresses, parameter groups and messages of up to 1785 bytes |
| `canopen.hpp` | `canopen::node<Objects, MaxObject>`, `object_table`, `value<T>`, `sdo_client` | CANopen: a device with its objects, PDOs and heartbeat, and a client that reads and writes those of others |
| `posix/can_socket.hpp` | `posix::can_socket`, `can_filter` | A CAN bus on Linux (SocketCAN) |
| `sntp.hpp` | `sntp::request`, `read_answer`, `clock` | The time from a server (SNTP), without I/O |
| `snmp.hpp` | `snmp::agent`, `snmp::oid`, `snmp::value`, `key_from_password` | An SNMP agent (versions 1, 2c and 3) with notifications, without I/O or allocation, by your crypto library (reloco's own code is not for security) |
| `ptp.hpp` | `ptp::port`, `ptp::servo`, `read_message`, `write_message` | Keeps the clocks of a network together, to below a microsecond with stamps from the hardware (PTP, IEEE 1588), without I/O and in integers |
| `ble_host.hpp` | `ble::host`, `ble::options`, `ble::connection_parameters` | A Bluetooth Low Energy host for a controller that speaks HCI: advertises, scans, connects, and talks about values; without I/O or allocation |
| `ble_gatt.hpp` | `ble::service`, `ble::characteristic`, `ble::application`, `ble::gatt_server`, `ble::gatt_client` | The values of a Bluetooth device, and reading, writing and watching them (GATT) |
| `lorawan.hpp` | `lorawan::device`, `lorawan::settings`, `lorawan::state`, `lorawan::action`, `lorawan::event` | A device in a LoRaWAN 1.0.4 network, class A or C: a few bytes over kilometers from a battery; your program only works the radio |
| `lorawan_region.hpp` | `lorawan::eu868`, `us915`, `au915`, `as923_1` to `as923_4`, `in865`, `kr920`, `lorawan::region` | What LoRaWAN may do where: frequencies, rates, power, time |
| `lorawan_frame.hpp` | `lorawan::frame`, `lorawan::encrypt`, `lorawan::is_authentic`, `lorawan::read_join_accept` | The messages of LoRaWAN and their cryptography, also for what listens to devices |
| `ble_security.hpp` | `ble::security`, `ble::secure_application`, `ble::security_options`, `ble::bond`, `ble::is_from` | Pairing, encrypted connections and remembered devices for `ble::host` (LE Secure Connections) |
| `ble_crypto.hpp` | `ble::library_crypto` | The AES and P-256 for that, by the crypto library that you choose |
| `ble.hpp` | `ble::uuid`, `ble::address`, `ble::advertisement`, `ble::ad_parts`, `ble::h4_reader` | What Bluetooth devices say when they advertise, and packets on a serial line |
| `network_sim.hpp` | `network_sim`, `network_conditions` | A network for tests: datagrams between nodes are delayed, lost, doubled, damaged and overtake each other; links are cut and healed |
| `raft.hpp` | `raft::node`, `raft::members`, `raft::snapshot`, `raft::settings` | Several machines agree on one sequence of commands, as long as more than half of them run (Raft), without I/O or allocation |
| `flatbuffers.hpp` | `flatbuffer_table`, `flatbuffer_writer` | FlatBuffers: reads messages where they are, without unpacking them, and writes them, without a compiler for schemas |
| `protobuf.hpp` | `RELOCO_PROTO_FIELDS`, `read_proto`, `write_proto`, `proto_size`, `proto_reader`, `proto_writer` | Protocol Buffers by a list of fields, without a `.proto` compiler |
| `zstd.hpp` | `zstd_decoder`, `zstd_read_header`, `zstd_window_size`, `zstd_dictionary_id` | Zstandard decompression, at once or in steps with a window of the caller |
| `zstd_compress.hpp` | `zstd_compress`, `basic_zstd_workspace<WindowBits>`, `basic_zstd_dictionary<ContentBits>`, `zstd_options`, `zstd_bound`, `zstd_level` | Zstandard compression, in memory of the caller: from 19 KiB on |
| `heatshrink.hpp` | `heatshrink_decoder`, `heatshrink_compress`, `heatshrink_format` | Compression for the smallest devices: unpacking needs a window from 16 bytes on, in the format of the heatshrink library |
| `signature.hpp` | `ed25519_signer`, `ed25519_verifier`, `ecdsa_p256_signer`, `ecdsa_p256_verifier`, `ecdsa_p384_signer`, `ecdsa_p384_verifier` | Signatures, by the crypto library of `digest.hpp`; the built-in Ed25519 is not meant for security |
| `quic_packet.hpp` | `quic::packet_head`, `quic::packet_keys`, `quic::initial_secrets`, `quic::connection_id` | The packets of QUIC version 1 and their protection, by your crypto library |
| `http3.hpp`, `qpack.hpp`, `io/http3.hpp` | `http3::session`, `http3::storage`, `io::http3_connection`, `io::http3_client`, `qpack::encoder`, `qpack::decoder` | HTTP/3 for servers and clients on a QUIC connection |
| `http_priority.hpp` | `http::priority`, `http::read_priority`, `http::priority_text` | How urgent a request is, as the header `priority` says it |
| `quic.hpp`, `io/quic.hpp`, `io/quic_openssl.hpp` | `quic::connection`, `quic::storage`, `quic::handshake_link`, `io::quic_endpoint`, `io::quic_peer`, `io::openssl_quic` | Connections of QUIC version 1 with streams, for clients and servers |
| `tpm2.hpp` | `tpm2::client`, `tpm2::policy`, `tpm2::session`, `tpm2::key_template` | A TPM 2.0: sealed secrets, keys, quotes, measurements, non-volatile memory; without I/O or allocation |
| `rsa.hpp`, `rsa_key.hpp` | `rsa_verifier`, `rsa_public_key`, `rsa_padding` | Checks RSA signatures of others, such as those of certificates, by the crypto library of `digest.hpp`; the built-in code is **not meant for security** |
| `der.hpp` | `der::reader`, `read_ecdsa_p256`, `write_ecdsa_p256`, and the same for P-384 | ASN.1 DER, read value by value |
| `x509.hpp`, `x509_verify.hpp` | `x509_certificate`, `x509_public_key`, `x509_check_issued` | Certificates: what they say, whom they are for, and who issued them |
| `pem.hpp` | `pem_reader`, `pem_block`, `pem_write`, `pem_size` | Certificates, requests and keys as PEM text |
| `x509_request.hpp` | `x509_make_request`, `x509_request`, `x509_check_request` | Requests for certificates (PKCS #10): makes, reads and checks them |
| `x509_revocation.hpp`, `ocsp.hpp` | `x509_revocation_list`, `x509_check_revoked`, `ocsp_make_request`, `ocsp_response`, `ocsp_check` | Whether a certificate was revoked, by a list (CRL) or by asking (OCSP) |
| `key_exchange.hpp` | `x25519`, `ecdh_p256`, `ecdh_p384` | Two sides get the same secret from each other's public keys, by your crypto library (reloco's own code has X25519 only, and is not for security) |
| `spake2plus.hpp` | `spake2plus_key`, `spake2plus_prover`, `spake2plus_verifier` | Two devices that know the same short code get a strong common key (SPAKE2+, also as Matter has it); by your crypto library only |
| `cmac.hpp` | `aes_128_cmac`, `aes_128_cmac_hasher` | AES-CMAC (RFC 4493), for protocols made of AES alone; by your crypto library only |
| `lms.hpp` | `lms_verifier`, `lms_verify` | Checks LMS and HSS signatures, by hashes only: for secure boot |
| `ml_dsa.hpp` | `ml_dsa_65_signer`, `ml_dsa_65_verifier` | Signatures that quantum computers do not forge, by a crypto library |
| `ml_kem.hpp` | `ml_kem_768_key`, `ml_kem_768_sender` | A shared secret that quantum computers do not break, by a crypto library |
| `hpke.hpp` | `hpke_sender<Aead>`, `hpke_receiver<Aead>` | Encryption for whoever has a secret key (RFC 9180); without a crypto library it is not meant for security |
| `firmware_update.hpp` | `firmware_slots<Flash, Verifier>`, `make_firmware_header`, `read_firmware_header` | Two signed images in flash, resumed downloads, and a way back if the new one does not work |
| `delta.hpp` | `make_delta`, `delta_patcher`, `delta_memory` | Sends only what changed between two versions of an image, and applies it in a fixed amount of memory, also after an interruption |
| `merkle_tree.hpp` | `merkle_shape`, `merkle_writer`, `merkle_reader` | A tree of hashes over a large image, so that each block is checked when it is read; the format is that of Linux dm-verity |
| `ihex.hpp`, `srecord.hpp` | `ihex_reader`, `ihex_writer`, `srecord_reader`, `srecord_writer` | Firmware images as text: Intel HEX and Motorola S-records, read and written piece by piece |
| `uf2.hpp` | `uf2_receiver`, `read_uf2`, `write_uf2` | UF2, the files for a bootloader that looks like a USB drive |
| `dfu.hpp` | `dfu_device<Target>`, `dfu_runtime`, `read_dfu_file`, `make_dfu_suffix` | New firmware over USB (DFU 1.1), without a USB stack, and DFU files |
| `flash_settings.hpp` | `save_setting`, `load_setting`, `for_each_setting` | Typed settings in a `flash_store` |
| `flash_log.hpp` | `flash_log<Flash>`, `flash_log_position` | A log in flash memory: numbered records that survive a loss of power, the newest in place of the oldest when it is full |
| `flash_files.hpp` | `flash_files<Flash>`, `flash_file` | A small file system in flash memory that survives a loss of power and wears all sectors alike |
| `lsm_store.hpp` / `lsm_file.hpp` | `lsm_store<Flash>`, `lsm_settings`, `lsm_batch`, `lsm_scan`, `lsm_file` | Keys and values in flash memory or a file, made for many writes: a log-structured merge tree that survives a loss of power |
| `database.hpp` / `database_file.hpp` | `database<Device>`, `database_shape`, `database_cursor`, `database_commit`, `database_file` | Keys and values in order, with transactions that survive a loss of power: a B-tree with a write-ahead log, on a file or a block device, in memory of a fixed size |
| `bpf.hpp` | `bpf_verifier<Most>`, `bpf_machine<Depth>`, `bpf_region`, `bpf_calls` | Checks and runs BPF programs that nobody has to trust |
| `wasm_wasi.hpp` | `wasm::wasi::process`, `wasm::wasi::functions`, `wasm::wasi::file` | Ordinary programs in C, C++ or Rust compiled for WASI, with only the output, input, files and time that you give them |
| `wasm.hpp` | `wasm::program`, `wasm::instance`, `wasm::host_function`, `wasm::value` | Plugins in WebAssembly that nobody has to trust: an interpreter with fixed memory and a number of steps |
| `state_machine.hpp` | `state_chart`, `state_machine` | Hierarchical state machines from a table that the compiler checks |
| `filter.hpp` | `biquad`, `fir`, `moving_average`, `exponential_average`, `pid` | Digital filters and a PID controller, for fixed point, and floating point with `RELOCO_ENABLE_FLOAT` |
| `fft.hpp` | `fft<T, N>`, `real_fft<T, N>`, `hann_window`, `power` | The frequencies in a signal, for fixed point, and floating point with `RELOCO_ENABLE_FLOAT`, with tables made by the compiler |
| `matrix.hpp` | `matrix<T, R, C>`, `column<T, N>`, `solve`, `inverse` | Small matrices of a fixed size, for fixed point, and floating point with `RELOCO_ENABLE_FLOAT` |
| `kalman.hpp` | `kalman<T, N>` | A Kalman filter, also for a movement or a sensor that is not linear |
| `metrics.hpp` | `counter`, `gauge`, `prometheus_writer` | Metrics, and the text that Prometheus collects |
| `retry.hpp` | `retry_policy`, `circuit_breaker`, `is_transient` | Whether to try again, and when |
| `net/dns.hpp` | `net::dns::write_query`, `pad_query`, `read_response`, `resolver_config` | The messages of DNS that find addresses, and `resolv.conf` |
| `uuid.hpp` | `uuid`, `uuid_namespace` | UUIDs (RFC 9562): text, versions 4, 5 and 7, and the byte order of GUIDs |
| `windows/socket.hpp` | `windows::tcp_listener`, `tcp_stream`, `udp_socket`, `resolve` | The same sockets on Winsock, which starts by itself |
| `windows/error.hpp` | `windows::from_code` | The `error` for a Windows or Winsock error code |
| `posix/terminal.hpp` | `posix::terminal_mode`, `is_terminal`, `get_terminal_size` | Raw or no-echo mode, undone by the destructor |
| `path.hpp` | `path_view`, `path_buf`, `path_components` | Paths as text, after Rust's `Path` and `PathBuf`: parent, file name, extension, joining, components. Never touches the disk |
| `glob.hpp` | `glob_match`, `glob_match_path` | Patterns for names and paths, as in a shell |
| `regex.hpp` | `regex<States, Sets>`, `regex_of` | Small regular expressions of a fixed size, also compiled by the compiler, in a time proportional to the text |
| `semver.hpp` | `semantic_version`, `version_requirement` | Semantic versions: which one is newer, and requirements such as `^1.4` or `>=1.2, <2`, as in Cargo |
| `csv.hpp` | `csv_reader`, `csv_row`, `csv_field` | Tables as text (RFC 4180), read in place |
| `ini.hpp` | `ini_reader`, `ini_find` | Settings as `key = value` in `[sections]`, read in place |
| `net/ip_network.hpp` | `net::ipv4_network`, `net::ipv6_network`, `is_private`, `is_link_local`, `is_loopback`, `is_multicast` | Networks such as `10.1.0.0/16`: what is in them, masks, splitting; for many at once, `prefix_table.hpp` |
| `net/stun.hpp` | `net::stun::write_request`, `read_response`, `message`, `writer` | By which address others see a socket (STUN), without I/O |
| `graph.hpp` | `topological_sort`, `shortest_paths`, `shortest_path_to`, `spanning_forest`, `color_graph`, `union_find` | An order in which everything comes after what it needs, the shortest ways (also A*), the cheapest way to connect all, colours for neighbours, and what is connected; in memory of the caller |
| `max_flow.hpp` | `max_flow`, `flow_edge`, `flow_result` | How much gets through a network, and where it is narrowest |
| `assignment.hpp` | `assign`, `assignment_node` | Who does what for the lowest total cost |
| `compact_graph.hpp` | `compact_graph`, `post_order`, `reverse_post_order` | A graph in two arrays, the same the other way round, and the order of a search in depth |
| `grouped_list.hpp` | `grouped_list<T>` | Many short lists by a number, in one array |
| `sketch.hpp` | `hyperloglog`, `count_min_sketch`, `min_hash` | About how many different values went by, and how often each, in little fixed memory |
| `sat_solver.hpp` | `sat_solver` | Yes or no for many variables so that many conditions hold, or that there is no way |
| `exact_cover.hpp` | `exact_cover` | Picks choices so that everything is covered exactly once |
| `simplex.hpp` | `simplex` | The best amounts under limits (linear programming), exactly, with integers |
| `number_theory.hpp` | `mul_div`, `gcd`, `lcm`, `mod_mul`, `mod_pow`, `mod_inverse`, `is_prime`, `nearest_fraction`, `solve_congruences` | Calculations with 64 bits that never overflow on the way |
| `line_fit.hpp` | `line_fit` | The straight line nearest to many points, exactly, with integers |
| `curve.hpp` | `curve` | A function from some points: straight or smooth between them |
| `geometry.hpp` | `side_of`, `do_cross`, `is_inside`, `convex_hull`, `point2i`, `box2i` | Points, lines and polygons in the plane, exactly, with integers |
| `box_index.hpp` | `box_index`, `box_node`, `near_item` | Which of many rectangles overlap one, or are nearest to a point |
| `nearest.hpp` | `nearest_index`, `nearest_view`, `nearest_scan` | Which of many long vectors are most like one, as a model for faces, sounds or words gives them; nearly exact, with integers, also from flash |
| `kd_tree.hpp` | `kd_tree`, `kd_point` | Which of many points are nearest to one |
| `consistent_hash.hpp` | `pick_node`, `pick_nodes`, `jump_hash`, `hash_node` | Which server a key belongs to, so that few keys move when one is added or goes |
| `sorting.hpp` | `radix_sort`, `radix_sort_by_key`, `run_merger`, `top_n` | Sorting without comparisons, merging of sorted runs, and the best few of many |
| `range_query.hpp` | `fenwick_tree`, `segment_tree`, `range_table`, `range_sum`, `range_min`, `range_max` | The sum, the least or anything else of a part of a sequence, in a few steps |
| `text_search.hpp`, `suffix_array.hpp` | `substring_finder`, `pattern_set`, `pattern_scanner`, `suffix_array` | Search for one text, many texts at once, or often in one text |
| `text_diff.hpp` | `diff`, `write_unified`, `apply_unified`, `edit_distance`, `closest` | What is different between two texts, as a list or a patch |
| `crdt.hpp` | `crdt_map`, `crdt_counter`, `crdt_version` | Data that several devices change, also offline, and that is the same on all once they have heard from each other |
| `crdt_text.hpp` | `crdt_text`, `crdt_text_change`, `crdt_text_anchor` | The same for a text that several people edit at once |
| `text_buffer.hpp` | `text_buffer`, `text_range` | A long text that is edited anywhere in a few steps, with its lines |
| `trace_context.hpp` | `trace_context`, `find_trace_state`, `set_trace_state` | Which request a piece of work belongs to, across services: the `traceparent` and `tracestate` headers |
| `nmea.hpp` | `nmea::receiver`, `nmea::sentence`, `nmea::fix`, `nmea::motion`, `nmea::writer` | The sentences of GPS receivers and ship instruments (NMEA 0183), without floating point |
| `cordic.hpp` | `angle32`, `sin_cos`, `to_polar` | Sine, cosine, angle and length of a vector, without floating point |
| `quaternion.hpp` | `quaternion` | Rotations in space, from gyroscopes or angles, for `fixed_point`, and `float` and `double` with `RELOCO_ENABLE_FLOAT` |
| `lin.hpp` | `lin::node`, `lin::schedule`, `lin::header_of`, `lin::checksum` | The LIN bus of vehicles, for the commander and the responders; no I/O |
| `doip.hpp` | `doip::tester`, `doip::entity`, `doip::vehicle`, `doip::read` | Vehicle diagnostics over Ethernet (ISO 13400-2), which carries `uds.hpp`; no I/O |
| `base32.hpp` | `base32_encode`, `base32_decode` | Base32 (RFC 4648), also as people type it |
| `cms.hpp`, `cms_verify.hpp`, `cms_sign.hpp` | `cms_signed_data`, `cms_check_signature`, `cms_sign` | Signed messages (CMS, PKCS #7): `.p7s` files, S/MIME, signed firmware |
| `json_pointer.hpp` | `json_at`, `json_patch`, `json_merge_patch`, `json_equivalent` | Places in a `json` by text, and patches |
| `json_schema.hpp` | `json_schema`, `json_schema_verdict`, `json_schema_document` | Whether a JSON or CBOR document is as a JSON Schema has it (draft 2020-12), and what is wrong where |
| `cddl.hpp` | `cddl`, `cddl_verdict`, `cddl_limits` | Whether CBOR is as a CDDL specification has it (RFC 8610), and what is wrong where |
| `xml.hpp` | `xml_reader`, `xml_writer`, `xml_text`, `xml_limits` | XML 1.0 with namespaces, read piece by piece and written; entities are never expanded |
| `xml_document.hpp` | `xml_document`, `xml_element` | An XML document in memory |
| `xz.hpp` | `xz_decompress`, `lzma_decompress`, `xz_uncompressed_size` | Decompresses .xz and .lzma |
| `brotli.hpp` | `brotli_decompress` | Decompresses Brotli |
| `tar.hpp` | `tar_reader`, `tar_writer`, `read_tar_header` | Tar archives, without allocating |
| `cpio.hpp` | `cpio_reader`, `cpio_writer` | Cpio archives, as of Linux's initramfs, without allocating |
| `zip.hpp` | `zip_reader`, `zip_writer` | ZIP archives, without allocating |
| `archive_name.hpp` | `is_safe_archive_name` | Whether a name out of an archive stays in its directory |
| `shamir.hpp` | `shamir_share`, `shamir_combine` | A secret in parts, of which any few give it back |
| `one_time_password.hpp` | `totp`, `hotp`, `check_totp`, `check_hotp`, `write_otp_uri` | The codes that an app shows to log in with (RFC 6238 and 4226); needs a crypto library to be secure |
| `jwt.hpp` | `jwt`, `jwt_claims`, `jwt_sign`, `jwt_verify` | JSON Web Tokens: who somebody is and until when, signed; by a crypto library of your choice, without allocating |
| `jwk.hpp` | `find_jwk`, `jwk` | The public keys that identity providers publish for their tokens |
| `webauthn.hpp` | `webauthn_register`, `webauthn_check`, `webauthn_is_copy` | Logins with passkeys and security keys (WebAuthn, FIDO2), the server's side |
| `http_multipart.hpp` | `http::multipart_reader`, `http::multipart_writer` | Forms with files (`multipart/form-data`), piece by piece, in little memory |
| `http_cookies.hpp` | `http::find_cookie`, `http::set_cookie`, `http::cookie_jar` | Cookies, for servers and clients |
| `http_auth.hpp` | `http::write_basic`, `http::parse_basic`, `http::digest_challenge`, `http::digest_answer`, `http::digest_nonce` | Logging in with a name and password: Basic and Digest, for servers and clients |
| `net/proxy.hpp` | `net::socks5_handshake`, `net::http_tunnel_handshake` | Asks a proxy for a connection, on any connection |
| `io/proxy.hpp` | `io::proxy_dialer` | `http_client` through a SOCKS5 or HTTP proxy |
| `noise.hpp` | `noise_handshake`, `noise_session`, `noise_options` | Encrypted connections between two that know each other's keys (Noise: `XX`, `IK`, `NK`, …), by a crypto library of your choice |
| `mail.hpp` | `mail::writer`, `mail::mailbox`, `mail::is_address` | Writes mail messages with attached files, piece by piece |
| `smtp.hpp`, `io/smtp.hpp` | `smtp::client`, `smtp::envelope`, `smtp::credentials`, `io::smtp_connection` | Sends mail through a mail server |
| `ssh.hpp`, `io/ssh.hpp` | `ssh_server`, `ssh_event`, `ssh_settings`, `io::ssh_connection` | An SSH server for a remote shell or commands on a device, by a crypto library of your choice |
| `ssh_client.hpp` | `ssh_client`, `ssh_client_settings` | An SSH client: runs a command or a subsystem on another machine, by a crypto library of your choice |
| `sftp.hpp`, `io/sftp.hpp` | `sftp::client`, `sftp::open`, `sftp::read`, `sftp::write`, `sftp::stat`, `io::sftp_connection` | The files of another machine over SSH: an SFTP client |
| `http2.hpp`, `hpack.hpp`, `io/http2.hpp` | `http2::session`, `http2::storage`, `io::http2_connection`, `io::http2_client` | HTTP/2 for servers and clients: many requests at once on one connection |
| `io/http_client.hpp` | `io::http_client`, `io::http_client_connection`, `io::tcp_dialer` | An HTTP/1.1 client with connections that are kept, redirects and time limits; see [I/O reactor](io-reactor.md) |
| `io/http_server.hpp` | `io::http_server_connection`, `io::serve_http`, `io::http_router` | An HTTP/1.1 server; see [I/O reactor](io-reactor.md) |
| `io/dtls.hpp`, `io/dtls_openssl.hpp`, `io/dtls_mbedtls.hpp` | `io::dtls_socket`, `io::openssl_dtls`, `io::mbedtls_dtls`, `io::dtls_options` | Encrypted datagrams with one or many others (DTLS 1.2), by certificates or shared keys; also for CoAP |
| `phantom_borrow.hpp` | `phantom_borrow<T>` | Zero-size borrow of a `T` (Rust's `PhantomData<&'a T>`), for handles to resources that are not memory |
| `c_file.hpp` | `c_file`, `owned_c_file`, `c_file_mode` | C stdio streams with checked reads and writes, only with `RELOCO_HAS_STDIO`: `c_file` borrows one (`out()`/`err()` safe, `from_raw(FILE *)` unsafe, as Rust's `stdout()` and `FromRawFd`), `owned_c_file` opens and closes one (Rust's `File`) |
| `value_ptr.hpp` | `value_ptr<T>` | Nullable, non-owning pointer that rejects binding to prvalue temporaries |
| `value_ref.hpp` | `value_ref<T>` | Non-null, non-owning reference wrapper that rejects binding to prvalue temporaries |
| `checked_value.hpp` | `checked_value<T>` | Move-only wrapper with Rust-like use-after-move checks |
| `coroutine.hpp` | `task<T>` | C++20 lazy coroutine returning `result<T>`; frame from `default_allocator()`; see [coroutine.md](coroutine.md) |
| `cell.hpp` | `cell<T>`, `ref_cell<T>` | Interior-mutability wrappers matching Rust's `Cell<T>`/`RefCell<T>` |
| `unsafe_cell.hpp` | `unsafe_cell<T>` | The primitive below `cell`: a value that changes through shared access (Rust's `UnsafeCell`) |
| `volatile_cell.hpp` | `volatile_cell<T>` | A value that hardware reads and writes too, such as a DMA descriptor; every access is volatile (Rust's `VolatileCell`) |
| `non_zero.hpp` | `non_zero<T>` | Integral wrapper statically known to never be `0`, matching Rust's `NonZero*` family |
| `wrapping.hpp` | `wrapping<T>` | Integral newtype whose arithmetic operators always wrap on overflow, matching Rust's `std::num::Wrapping<T>` |
| `saturating.hpp` | `saturating<T>` | Integral newtype whose arithmetic operators always clamp on overflow, matching Rust's `std::num::Saturating<T>` |
| `checked.hpp` | `checked<T>` | Integral newtype whose arithmetic is always explicitly fallible via `try_add/sub/mul/div/rem/neg/abs` returning `result<checked<T>>` |
| `bit_ops.hpp` | `count_ones`, `leading_zeros`, `trailing_zeros`, `swap_bytes`, `reverse_bits`, `rotate_left/right`, `next_power_of_two`, `div_ceil`, `ilog2/ilog10`, `checked_pow`, `checked_shl/shr` | Rust-style integer bit operations (compiler builtins where available); failures are `result` values (see [bit-ops.md](bit-ops.md)) |
| `split_field.hpp` | `split_field<Word, Value, N>`, `make_split_field` | A number whose bits are scattered over a word, as the immediates of instructions: told once, to write, read and match it |
| `code_buffer.hpp` | `code_buffer`, `code_patch` | Machine code that grows, with labels: distances are filled in, however an instruction set writes them |
| `executable_memory.hpp` | `writable_code`, `executable_code`, `live_code` | Memory for code that a program makes itself: never writable and executable at one address |
| `int_ops.hpp` | `checked_add/sub/mul/div/rem/neg/abs`, `wrapping_add/sub/mul`, `saturating_add/sub/mul`, `saturating_sum`, `saturating_product`, `overflowing_add/sub/mul`, `overflowing_result<T>`, `checked_cast<To>` | Free-function Rust-style checked/wrapping/saturating/overflowing integer arithmetic and range-checked numeric casts |
| `decimal.hpp` | `decimal`, `decimal_rounding` | Numbers of up to 38 digits for money and measurements, exact or rounded as you say |
| `big_uint.hpp` | `big_uint<Bits>`, `multiply`, `montgomery<Bits>` | Unsigned integers of any size, exact and in place, with text and bytes; arithmetic modulo an odd number (not for secrets) |
| `sized_int.hpp` | `sized_int<MaxBits>` | Integers of a width that is known only at run time, to compute with the constants of a program |
| `known_bits.hpp` | `known_bits`, `value_range` | What is certain about a number that is not known yet: single bits, or the lowest and the highest value |
| `convert.hpp` | `try_from<To>(from)`, `try_into<To>(from)`, `try_from_traits<To, From>`, `try_convertible<To, From>` | Rust `TryFrom`/`TryInto`: one fallible-conversion entry point returning `result<To>`; see [convert.md](convert.md) |
| `conversions.hpp` | `try_from_traits` specializations, `is_borrowing` (in `convert.hpp`) | Built-in conversions between library types (slices, arrays, vectors, strings, numeric wrappers, `optional`, weak pointers); owning results only, see [convert.md](convert.md) |
| `from.hpp` | `from<To>(x)`, `into<To>(x)`, `from_traits<To, From>`, `from_convertible<To, From>`, `default_value<T>()`, `default_traits<T>` | Rust `From`/`Into`/`Default`: infallible, lossless-only conversions and default values; owning targets only, see [convert.md](convert.md) |
| `as_ref.hpp` | `as_span(c)`, `as_mut_span(c)`, `as_bytes(c)`, `as_str(c)` | Rust `AsRef`/`AsMut`: named borrows of an lvalue contiguous container as a view; temporaries are rejected at compile time, see [convert.md](convert.md) |
| `hash.hpp` | `hash_one<H>(x)`, `hash_with(hasher, x)`, `hash_value(h, x)`, `hash_traits<T>`, `fnv1a_hasher`, `mix_hasher`, `hash<T, H>` | Rust `Hash`/`Hasher`: type-feeds-hasher split without `std::hash`; deterministic, not HashDoS-resistant (keyed SipHash: `siphash.hpp`), see [hash.md](hash.md) |
| `crc.hpp` | `crc<Params, Mode>`, `crc_params<...>`, `crc_mode`, `crc8`, `crc16_ccitt_false`, `crc16_xmodem`, `crc16_modbus`, `crc32`, `crc32c`, `crc32_mpeg2`, `crc64_xz`, `crc64_ecma182` | `constexpr` CRC engine for any catalogue CRC of 8-64 bits, bitwise or table-driven, with incremental `update` and zlib-style `resume` |
| `cobs.hpp` | `cobs_encode`, `cobs_decode`, `write_frame`, `frame_reader<Crc>` | Packets over a serial line: COBS and a CRC, back in step after lost bytes |
| `serial_link.hpp` | `serial_link<MaxPacket, Window, Crc>` | Packets over a serial line that loses and damages bytes, each delivered once and in order |
| `serial_settings.hpp`, `posix/serial_port.hpp`, `windows/serial_port.hpp` | `serial_settings`, `posix::serial_port`, `windows::serial_port` | Serial ports: speed, format, control lines (on a reactor: `io/serial_port.hpp`) |
| `galois.hpp` | `gf256<Poly, Generator, Mode>`, `gf_mode` | Arithmetic in GF(2^8), with tables or without |
| `reed_solomon.hpp` | `reed_solomon<Parity, Field, FirstRoot>` | Corrects damaged bytes, twice as many if it is known where they are |
| `png.hpp` | `png_reader`, `write_png`, `picture` | Reads every kind of PNG and writes them, in the caller's memory |
| `jpeg.hpp` | `jpeg_reader`, `write_jpeg` | Reads baseline and progressive JPEG and writes baseline, in the caller's memory |
| `audio.hpp` | `load_samples`, `store_samples`, `mix_into`, `finish_mix`, `resampler`, `make_resample_filter` | Sound: sample formats, mixing, other sample rates, in integers |
| `wav.hpp` | `read_wav_info`, `write_wav_header`, `ima_adpcm_state` | WAV files, and IMA ADPCM: four bits for a sample |
| `flac.hpp` | `read_flac_info`, `flac_info::read_block`, `find_flac_block` | Reads FLAC, in the caller's memory |
| `qoi.hpp` | `read_qoi`, `write_qoi` | The same for QOI files: larger, and many times faster |
| `pixel_convert.hpp` | `convert_picture`, `conversion`, `blend` | Pictures from one of 18 pixel formats to another, with dithering |
| `indexed_picture.hpp` | `index_picture`, `make_palette`, `gray_palette`, `indexed_picture` | Pictures with a palette, in 1, 2, 4 or 8 bits |
| `yuv.hpp` | `convert_yuv`, `make_yuv`, `yuv_picture` | Pictures of cameras and videos: I420, NV12, NV21, YUYV, UYVY |
| `color_math.hpp` | `to_hsv`, `to_color`, `srgb_to_linear`, `linear_to_srgb`, `premultiply` | Calculates with colours, in integers |
| `qr_code.hpp` | `qr_code<MaxVersion>`, `qr_protection` | Makes QR codes, without allocating |
| `erasure_code.hpp` | `erasure_encode`, `erasure_update`, `erasure_rebuild`, `erasure_workspace` | Blocks that are lost come back from the others, as in RAID |
| `secded.hpp` | `secded_encode`, `secded_decode`, `secded_state` | One wrong bit of a word is corrected and two are noticed, as in ECC memory |
| `bch.hpp` | `bch<M, T>` | Corrects up to `T` wrong bits, as for NAND flash |
| `digest.hpp` | `sha256`, `sha384`, `sha512`, `sha1`, `hmac_sha256`… and their hashers, `crypto_library` | Digests and HMAC, by your crypto library (reloco's own code is not for security) |
| `aead.hpp` | `aes_128_gcm`, `aes_256_gcm`, `chacha20_poly1305`, `nonce_sequence` | Encryption that notices changes, by your crypto library (reloco's own code is not for security) |
| `xts.hpp` | `aes_128_xts`, `aes_256_xts` | Encrypts the sectors of a disk (AES-XTS), by your crypto library only |
| `ascon.hpp` | `ascon_aead128`, `ascon_hash256`, `ascon_hasher`, `ascon_xof128`, `ascon_cxof128` | Ascon (NIST SP 800-232): encryption and hashes for small devices; reloco's own code, not for security |
| `hkdf.hpp` | `hkdf_sha256`, `hkdf_extract`, `hkdf_expand` | Keys from a shared secret (RFC 5869) |
| `password.hpp` | `hash_password`, `verify_password`, `needs_rehash`, `scrypt`, `pbkdf2_sha256` | Stores passwords so that a thief of the list cannot read them, and makes keys from passwords, by the crypto library of your choice; the built-in code is **not meant for security** |
| `cose.hpp` | `cose_sign1`, `cose_verify1`, `cose_mac0`, `cose_verify_mac0`, `cose_encrypt0`, `cose_decrypt0`, `cose_message`, `cose_key` | Signed, authenticated and encrypted messages in CBOR (RFC 9052), by your crypto library (reloco's own code is not for security) |
| `cwt.hpp` | `cwt_claims`, `write_cwt_claims` | Tokens in CBOR (RFC 8392): who somebody is and until when (reloco's own cryptography is not for security) |
| `suit.hpp` | `suit_open`, `suit_manifest`, `suit_processor`, `suit_device`, `suit_sign`, `write_suit_update` | Signed manifests for updates (IETF SUIT): which image for which device, from where, how to check it; [guide](firmware-update.md) (reloco's own cryptography is not for security) |
| `cbor_item.hpp` | `cbor_item_reader`, `cbor_item_writer`, `cbor_find` | CBOR in memory, item by item, with hardly any state: for formats built on it; for documents see `cbor.hpp` |
| `msgpack.hpp` | `msgpack_writer`, `msgpack_reader` | MessagePack in steps, with the events of CBOR and JSON; see [CBOR and JSON](cbor-json.md) |
| `data_event.hpp` | `data_event`, `buffer_sink`, `string_sink` | What the readers of CBOR, JSON and MessagePack return, and where their writers write to |
| `random.hpp` | `splitmix64`, `xoshiro256ss`, `pcg32`, `next_u64`, `uniform_below`, `uniform_in`, `uniform_unit`, `bernoulli`, `shuffle` | Small deterministic non-cryptographic generators (UniformRandomBitGenerator-compatible) and unbiased range helpers |
| `keyed_hash.hpp` | `keyed_hash<T>`, `table_hash_key`, `set_table_hash_key` | Hash functor for tables whose keys come from outside: SipHash with a random key |
| `siphash.hpp` | `siphash13_hasher`, `siphash24_hasher`, `basic_siphash_hasher<C, D>`, `siphash_key` | Keyed SipHash hashers for hash tables fed untrusted keys (HashDoS resistance) |
| `xxhash.hpp` | `xxh64_hasher`, `xxh64(bytes, seed)` | XXH64, bit-identical to the reference xxHash; fast on long inputs |
| `utf.hpp` | `utf_errors`, `decode_utf8`/`decode_utf16`, `encode_utf8`/`encode_utf16`, `utf16_chars`, `is_valid_utf16`, `utf8_to_utf16`/`utf16_to_utf8` and their `_length` | UTF-8/UTF-16 over plain views and spans (`char16_t`, `uint16_t`, 16-bit `wchar_t`), strict or U+FFFD-replacing |
| `unicode_graphemes.hpp` | `graphemes`, `next_grapheme`, `previous_grapheme`, `grapheme_count`, `grapheme_breaker`, `text_columns`, `first_columns` | What people see as one character (UAX #29), and the columns that text takes on a terminal |
| `unicode_lines.hpp` | `line_breaker`, `wrapped_lines` | Where lines of text may end (UAX #14), and text cut into lines that fit |
| `unicode_normalize.hpp` | `try_normalize`, `try_append_normalized`, `unicode_quick_check`, `unicode_form` | One way to write what can be written in several (UAX #15): NFC, NFD, NFKC, NFKD |
| `unicode_bidi.hpp` | `bidi_paragraph`, `bidi_run`, `bidi_direction`, `bidi_mirrored` | The order in which text is shown that has Hebrew or Arabic in it (UAX #9) |
| `bit_stream.hpp` | `bit_reader<Order>`, `bit_writer<Order>`, `bit_order` | Bounds-checked bit fields of 1-64 bits over a byte span, MSB-first (network, JPEG) or LSB-first (DEFLATE) |
| `flag_set.hpp` | `flag_set<E>`, `flag_set_traits<E>`, `RELOCO_FLAG_SET_OPERATORS(E)` | Rust `bitflags`: type-safe flag sets over a scoped enum with a declared valid-bit mask, see [flag-set.md](flag-set.md) |
| `error_context.hpp` | `error_chain<Depth>`, `chained_result<T, D>`, `with_context(result, note)` | Rust `anyhow::Context`: a heap-free error code plus static-string notes added by each layer, see [error-context.md](error-context.md) |
| `from_str.hpp` | `from_str<T>(text)`, `from_str_traits<T>`, `from_str_parsable<T>` | Rust `FromStr`/`str::parse`: text to a value (integers, `bool`, user types) returning `result<T>`, see [convert.md](convert.md) |
| `ordering.hpp` | `ordering`, `compare`, `then`, `then_with`, `reverse`, `min_by`, `max_by`, `min_by_key`, `max_by_key`, `clamp`, `compare_by`, `ordering_to_int`, `ordering_from_int` | Rust `Ordering` and the `cmp` helpers; see `docs/ordering-and-control-flow.md` |
| `control_flow.hpp` | `control_flow<B, C>`, `control_flow_none`, `iterator::try_for_each` | Rust `ControlFlow`: a loop callback result that either breaks with a value or continues |
| `range.hpp` | `range`, `range_inclusive`, `range_from`, `range_to`, `range_to_inclusive`, `range_full`, `bound<T>`, `resolve_range`, `is_range_bounds_v` | Rust range types; `span::try_slice(range)`, `vector::try_extend_from_within(range)`; see [range.md](range.md) |
| `range_compare.hpp` | `range_equal`, `range_equal_unordered`, `range_starts_with`, `range_mismatch`, `range_compare`, `range_compare_by_size` | Compares containers, also of different types, in order, in any order, or as words in a dictionary; see [range.md](range.md) |
| `fixed_point.hpp` | `fixed_point<Rep, FracBits>`, `taylor_eval<Rep, FracBits>` | Floating-point-free `Q(bits(Rep)-FracBits).FracBits` binary fixed-point number, with `pow` (exponentiation by squaring), exact integer `sqrt`, range-reduced Taylor-series `exp`, and a generic Horner's-method `taylor_eval(coefficients, x)` for any caller-supplied polynomial/series |
| `fixed_int.hpp` | `fixed_int<N, Signed>`, `fixed_uint<N>` | Arbitrary fixed-precision integer, `N` bits wide (power of two, >= 8) -- a plain alias for a native/compiler-extension integer type up to 128 bits, falling back to a portable software bignum (`detail::wide_int<N, Signed>`) beyond that; feedable to `fixed_point<Rep, FracBits>` as `Rep` |
| `atomic_ops.hpp` | `atomic::fetch_max`, `atomic::fetch_min`, `atomic::fetch_update` | Free functions filling the gaps between C++17 `std::atomic<T>` and Rust's `std::sync::atomic::Atomic*` API |
| `allocator.hpp` | `allocator_ref`, `allocator<Tag>`, `allocator_traits<Tag>`, `mem_block`, `usage_hint` | Type-erased allocator handle and the tag-based provider pattern backing it |
| `heap_allocator.hpp` | `heap_allocator_tag` | Stateless `allocator_traits` backend over the process heap (`new`/`delete`) |
| `default_allocator.hpp` | `default_allocator()`, `reloco_global_alloc` | Process-wide default allocator, overridable like Rust's `#[global_allocator]` |
| `concepts.hpp` | `has_try_create_v`, `has_try_allocate_v`, `has_try_construct_v`, `has_try_clone_v`, `has_try_clone_at_v` (+ C++20 concepts) | Detection traits for the fallible-construction protocol |
| `construction_helpers.hpp` | `construction_helpers` | Compile-time dispatcher picking the best construction/clone strategy for a type |
| `relocatable.hpp` | `is_trivially_relocatable<T>` (+ C++20 `trivially_relocatable`) | Marks types safely movable by copying bytes and abandoning the source |
| `send_sync.hpp` | `is_send<T>`, `is_sync<T>` (+ C++20 `sendable`/`syncable`) | Marks types sound to transfer to another thread (`is_send`) or share concurrently (`is_sync`), matching Rust's `Send`/`Sync` |
| `duration.hpp` | `duration`, `duration_converter<T>`, `duration_cast<T>` | Integer-only (no floating point), Rust `std::time::Duration`-like time span, convertible to `timespec`/`timeval`/kernel-specific types via a customization point |
| `instant.hpp` | `instant`, `instant_clock_traits<Tag>` | Opaque, monotonically non-decreasing point in time built on `duration`, matching Rust's `std::time::Instant`; clock source selectable (`RELOCO_INSTANT_CLOCK_TAG`) between built-in `clock_gettime` and a custom OS/kernel backend |
| [`tls_slot.hpp`](tls-slot.md) | `tls_slot<T>` | Zero-valid, lazily built thread-local cell for a complex object; init may allocate and fail, destroyed by its owning TLS block at thread exit; closure-scoped access |
| [`per_cpu_provider.hpp`](per-cpu-slot.md) | `per_cpu_provider<T, Tag>` | Zero-filled per-CPU block (`RELOCO_PER_CPU_MODEL`: single, thread-local stand-in, or a custom kernel backend); atomic-context access only; `RELOCO_PER_CPU_DECLARE`/`RELOCO_PER_CPU_DEFINE` give a provider one owning module across shared objects |
| [`per_cpu_slot.hpp`](per-cpu-slot.md) | `per_cpu_slot<T>` | Zero-valid per-CPU cell for an object with non-trivial but non-allocating, infallible init; never destroyed |
| `tls_provider.hpp` | `tls_provider<T, Tag>` | Tag-differentiated, fallible, allocator-aware thread-local storage, selectable (`RELOCO_TLS_MODEL`) between `thread_local`, pthread keys, a custom OS/kernel backend, or a single-threaded global; `RELOCO_TLS_DECLARE`/`RELOCO_TLS_DEFINE` give a slot one owning module across shared objects |
| [`call_location.hpp`](call_location.md) | `call_location`, `call_location_ref`/`debug_call_location_ref`, `release_call_location_ref` | Optional, compile-time-stripable `file:line` caller location for assert/fault-reporting APIs: `call_location_ref` is the thin, pointer-plus-`int` by-value currency (`none()` means "no location"), `current()` captures the real caller's location through any number of default-argument hops via `__builtin_FILE()`/`__builtin_LINE()` (or expands to `none()` when `RELOCO_ENABLE_CALL_LOCATION` is off); `release_call_location_ref` is a permanently empty companion type for an inter-module ABI boundary that must never vary in shape, with `RELOCO_CALL_LOCATION_DEFAULT_IF_DEBUG`/`RELOCO_CALL_LOCATION_DEFAULT_IF_RELEASE` giving exactly one of a paired overload's two parameters a default (selected build-wide by `RELOCO_CALL_LOCATION_DEBUG`) so an omitted-argument call is never ambiguous between the two; `unique_lock`/`shared_lock` detect and forward it to a `MutexT`/`SharedMutexT` that opts in |
| `mutex.hpp` | `mutex`, `recursive_mutex`, `error_checking_mutex`, `shared_mutex`, `condition_variable` | Backend-selected (`pthread`/`std`/custom) mutex/reader-writer-lock/condvar primitives, annotated for compiler thread-safety analysis |
| `unique_lock.hpp`, `shared_lock.hpp`, `lock_tags.hpp` | `unique_lock<MutexT>`, `shared_lock<SharedMutexT>`, `defer_lock`, `try_to_lock`, `adopt_lock` | Movable guards of a lock, as those of the standard library; see [Lock annotations](lock-annotations.md) |
| `atomic_context.hpp` | `RELOCO_MIGHT_SLEEP`, `RELOCO_ATOMIC_SCOPE` ... | Lets reloco-tidy find what may sleep where it must not; see [Atomic context](atomic-context.md) |
| `guarded_mutex.hpp` | `guarded_mutex<T, MutexT>` | A mutex that owns the value it protects, matching Rust's `std::sync::Mutex<T>` |
| `rw_lock.hpp` | `rw_lock<T, SharedMutexT>` | A reader-writer lock that owns the value it protects, matching Rust's `std::sync::RwLock<T>` |
| `thread.hpp` | `thread`, `thread_id`, `this_thread::get_id/yield`, `spawn`, `join_handle<R>`, `thread_builder` | Backend-selected (`pthread`/`std`/custom) OS thread primitive plus a Rust-like `spawn`/`JoinHandle<T>` layer built on `is_send`/`is_sync`, and a `thread_builder` for requesting a thread name/stack size, matching Rust's `std::thread::Builder` |
| `condvar.hpp` | `condvar`, `wait_timeout_result<Guard>` | Waits on a condition protected by a `guarded_mutex<T>`, matching Rust's `std::sync::Condvar` (guard in, guard out) |
| `spin_lock.hpp` | `spin_lock` | Busy-wait lock that never parks/blocks/syscalls, matching the `spin` crate's `spin::Mutex` (not part of Rust `std`); drop-in `MutexT` for `guarded_mutex<T, MutexT>`; no OS dependency, usable in interrupt handlers/before a scheduler exists/in a freestanding build |
| `channel.hpp` | `channel<T>`, `sender<T>`, `receiver<T>`, `sync_channel<T>`, `sync_sender<T>` | Multi-producer, single-consumer channel matching Rust's `std::sync::mpsc`, plus a bounded/rendezvous `sync_channel<T>` counterpart, built on `mutex.hpp` + `shared_ptr` + `is_send`/`is_sync` |
| `oneshot.hpp` | `oneshot_channel<T>`, `oneshot_sender<T>`, `oneshot_receiver<T>` | Single-value, single-sender/single-receiver channel; `send` consumes the sender, `recv`/`try_recv`/`recv_timeout` fail with `error::container_empty` if the sender is dropped unsent, so the receiver never blocks forever |
| `watch.hpp` | `watch_channel<T>`, `watch_sender<T>`, `watch_receiver<T>` | One sender keeps a value up to date; receivers read the latest and wait for changes (blocking `tokio::sync::watch`) |
| `broadcast.hpp` | `broadcast_channel<T>`, `broadcast_sender<T>`, `broadcast_receiver<T>` | Every receiver gets every value; one that falls more than the capacity behind is told how many it lost (blocking `tokio::sync::broadcast`) |
| `arc_swap.hpp` | `arc_swap<T>` | A `shared_ptr<T>` that threads replace while others load it without a lock (Rust's `arc-swap`) |
| `epoch_reclaim.hpp` | `epoch_collector`, `epoch_thread`, `epoch_pin`, `epoch_ptr<T>` | Values read by reference without a lock and freed once no reader can see them (Rust's `crossbeam-epoch`); handles are explicit, not thread-local |
| `address_map.hpp` | `address_map<T>`, `address_range<T>` | What an address belongs to, looked up without a lock while others add and remove ranges |
| `text_map.hpp` | `text_map<T>` | Ordered map with text keys: all that begin with something, completion, the longest key that a text begins with |
| `radix_map.hpp` | `radix_map<T>` | Sparse map from integers to values, read without a lock while others write (Linux's XArray) |
| `concurrent_hash_map.hpp` | `concurrent_hash_map<K, V, Hash, Equal, Shards>` | A hash map for many threads: lookups take no lock, writers lock one part |
| `work_pool.hpp` | `work_pool` | Loops, sums and sorting on all processors; work may borrow and nest (`rayon`) |
| `park.hpp` | `thread_handle`, `this_thread::current/park/park_timeout/sleep_for` | Rust-like `thread::park`/`park_timeout`/`sleep`/`Thread`, built on `tls_provider.hpp` + `futex.hpp` + `instant.hpp` + `shared_ptr` |
| `once_lock.hpp` | `once_lock<T>` | Write-once, read-many-times cell matching Rust's `std::sync::OnceLock<T>`, usable as a plain field/local (unlike `fallible_singleton.hpp`'s static, one-per-`T` global) |
| `once.hpp` | `once` | Runs a closure exactly once across racing callers, matching Rust's `std::sync::Once`; no heap allocation and no `mutex.hpp` dependency, usable in a freestanding/bare-kernel build |
| `lazy_lock.hpp` | `lazy_lock<T, F>` | Value lazily initialized at most once from a closure captured at construction, matching Rust's stable `std::sync::LazyLock<T, F>`; built directly on `once_lock<T>` |
| `once_cell.hpp` | `once_cell<T>` | Single-threaded write-once cell matching Rust's `std::cell::OnceCell<T>`; no atomics, never `Sync` (see [once-cell.md](once-cell.md)) |
| `markers.hpp` | `manually_drop<T>`, `phantom_data<T>` | Rust `ManuallyDrop` (value whose destructor never runs automatically) and `PhantomData` (zero-size type marker); see [markers.md](markers.md) |
| `lazy_cell.hpp` | `lazy_cell<T, F>` | Single-threaded lazily initialized value matching Rust's `std::cell::LazyCell<T, F>` (see [once-cell.md](once-cell.md)) |
| `poll.hpp` | `poll<T>`, `is_future_v`, `future_output_t` | Rust `Poll<T>` and a `Future` trait: ready or pending (see [poll-waker.md](poll-waker.md)) |
| `waker.hpp` | `waker`, `context` | Allocation-free wake callback and the polling context, matching Rust's `Waker`/`Context` |
| `poll_task.hpp` | `poll_task<T>` | C++20 adapter that drives a `task<T>` through `poll(context&)` |
| `executor.hpp` | `static_executor<N>` | C++20 fixed-capacity task executor: `try_spawn`, `run_until_idle`, `block_on` (see [executor.md](executor.md)) |
| `timer_queue.hpp` | `timer_queue<N>`, `sleep_until` | Fixed-capacity deadline table that wakes sleeping tasks as the clock advances |
| `time_zone.hpp` | `time_zone`, `local_time`, `local_match` | What the clocks of a place show: rules of POSIX and files of the time zone database |
| `cron.hpp` | `cron_schedule`, `cron_timer`, `calendar_clock` | Work at times of the calendar, written as in a crontab |
| `io/reactor.hpp` | `io::basic_reactor<Platform, Threading>`, `watch`, `timer`, `completion`, `strand`, `cancel_signal`, `cancel_slot`, `timeout_signal`, `work_guard` | Readiness reactor for user space and kernels: callbacks on fd/wait-object readiness, timers and posted work; `single_threaded` or `multi_threaded` (see [io-reactor.md](io-reactor.md)) |
| `io/tracer.hpp` | `io::reactor_tracer`, `io::trace_table<N>`, `io::stall_detector` | Which handlers of a reactor take long, and which operations never end; see [I/O reactor](io-reactor.md) |
| `io/events.hpp` | `io::io_events`, `io::interest`, `io::trigger` | Readiness bits (readable, writable, priority, error, hangup) and level/edge/oneshot triggering |
| `io/platform.hpp` | `io::reactor`, `RELOCO_IO_PLATFORM`, `RELOCO_IO_BACKEND_*` | The default platform for this build (epoll, kqueue, poll, select, `io_uring` or IOCP) and `io::reactor` on it |
| `io/epoll_platform.hpp`, `io/kqueue_platform.hpp`, `io/poll_platform.hpp`, `io/select_platform.hpp` | `io::epoll_platform`, `io::kqueue_platform`, `io::basic_poll_platform<N>`, `io::basic_select_platform<N>` | User-space reactor platforms; each needs only its own system header |
| `io/uring_platform.hpp` | `io::uring_platform`, `io::uring_request`, `io::uring_source` | Linux `io_uring` reactor platform: descriptor readiness, and whole operations |
| `io/uring_stream.hpp` | `io::uring_acceptor`, `io::uring_receiver`, `io::uring_buffer_pool`, `io::uring_buffer` | `io_uring` requests that go on by themselves: accepting, and receiving into buffers the kernel picks |
| `io/uring_files.hpp` | `io::uring_file_table`, `io::uring_file` | Files registered with an `io_uring` reactor |
| `io/iocp_platform.hpp` | `io::iocp_platform`, `io::iocp_request`, `io::windows_sync` | Windows completion port reactor platform: whole operations only |
| `io/op.hpp` | `io::io_op`, `io::submit` | Runs a request of `uring_platform` or `iocp_platform`, with a handler or as a C++20 awaitable |
| `io/async_sync.hpp` | `io::semaphore`, `semaphore_permit`, `semaphore_waiter`, `io::async_mutex`, `async_mutex_guard`, `async_mutex_waiter`, `io::acquire`, `io::lock` | Semaphore and mutex that callbacks and coroutines wait for (tokio's `Semaphore` and `Mutex`) |
| `io/async_channel.hpp` | `io::async_channel`, `async_watch`, `async_broadcast`, `io::async_send`, `async_receive`, `async_changed` | Channels that callbacks and coroutines wait on (tokio's `mpsc`, `watch` and `broadcast`) |
| `io/blocking_channel.hpp` | `io::blocking_send`, `io::blocking_receive` | The same `async_channel` from a thread that runs no reactor |
| `io/buffered.hpp` | `io::read_buffer`, `write_buffer`, `length_prefix`, `async_read_line`, `async_read_until`, `async_read_frame`, `async_read_exact`, `async_fill`, `async_write_buffered`, `async_flush` | Buffered reads and writes on a descriptor or a stream, and messages split by a delimiter or a length |
| `io/stream.hpp` | `io::is_async_reader_v`, `is_async_writer_v`, `stream_operation`, `socket_stream`, `async_finish` | What a type needs so that reads, writes, messages and copies work on it as on a descriptor |
| `io/network_sim.hpp` | `io::sim_network`, `sim_socket`, `sim_stream_pair`, `sim_stream` | Sockets and streams on a simulated network: they lose, delay, reorder and break, the same for the same seed |
| `io/memory_stream.hpp` | `io::memory_stream`, `memory_stream_pair` | Two connected streams in memory (tokio's `duplex`), for tests and between tasks |
| `io/http.hpp` | `io::async_read_head`, `async_read_body`, `append_chunk`, `http_head_format` | HTTP/1.1 messages from a descriptor or a stream |
| `io/tls.hpp`, `io/tls_openssl.hpp`, `io/tls_mbedtls.hpp`, `io/tls_botan.hpp`, `io/tls_schannel.hpp`, `io/tls_keychain.hpp` | `io::tls_stream`, `io::async_handshake`, `io::openssl_tls`, `io::mbedtls_tls`, `io::botan_tls`, `io::schannel_tls`, `io::keychain_client` | TLS on any stream, by OpenSSL, Mbed TLS, Botan, Windows or a session type of your own; include the header of the library you link |
| `io/https.hpp` | `io::tls_dialer`, `io::serve_https`, `io::https_connection_of` | `https` for `http_client`, and an HTTPS server |
| `io/sse.hpp` | `io::sse_reader`, `sse_headers`, `is_sse` | Server-sent events on HTTP connections |
| `io/websocket.hpp` | `io::async_read_message`, `append_message`, `append_compressed_message` | WebSocket messages from a descriptor or a stream |
| `io/mqtt.hpp` | `io::mqtt_client`, `mqtt_run`, `run_mqtt` | An MQTT client over TCP or TLS |
| `io/coap.hpp` | `io::coap_exchange`, `coap_request`, `coap_server` | CoAP over UDP: a request until it is answered, and a server |
| `io/modbus.hpp` | `io::modbus_client`, `modbus_call`, `modbus_request`, `modbus_server` | Modbus over TCP, a serial line or any other stream |
| `io/serial_port.hpp` | `io::serial_port`, `io::serial_transport` | A serial port as a stream |
| `io/can.hpp` | `io::can_open`, `async_receive_can`, `async_send_can`, `isotp_exchange`, `isotp_ask`, `isotp_server` | CAN frames, and messages over them (ISO-TP), on Linux |
| `io/uds.hpp` | `io::uds_exchange`, `uds_options` | A tester's requests over a CAN bus |
| `io/sntp.hpp` | `io::sntp_query`, `sntp_ask` | Asks a time server |
| `dbus.hpp`, `io/dbus.hpp` | `dbus::client`, `dbus::message_writer`, `dbus::reader`, `io::dbus_connection` | A client of D-Bus: calls, signals and services, without libdbus |
| `io/stun.hpp` | `io::stun_query`, `stun_ask` | Asks a STUN server by which address others see a socket |
| `io/retry.hpp` | `io::retry_operation`, `retry` | Tries an operation again, with pauses, time limits and a circuit breaker |
| `io/dns.hpp` | `io::system_resolver`, `dns_lookup`, `resolve`; `connect_host` and `tcp_dialer` with a `resolver_config` | Name lookup on the reactor itself, without threads |
| `io/dns_tls.hpp` | `io::dns_over_tls` | The same over TLS (RFC 7858), with your TLS library: nobody on the way can read or change what is asked |
| `io/mdns.hpp` / `net/mdns.hpp` | `mdns::responder`, `mdns::browser`, `mdns::host_query`, `mdns_runner`, `mdns_run` | Offers and finds services and host names on the local network (mDNS and DNS-SD, as Bonjour and Avahi); the protocol also without sockets |
| `io/sockets.hpp` | `io::tcp_listen`, `udp_bind`, `async_accept`, `async_tcp_connect`, `async_receive_from`, `async_send_to`, `resolve_operation`, `resolve`, `tcp_connector`, `connect_any` | The sockets of `net/socket.hpp` on a reactor, name lookup on a `blocking_pool`, and connecting to whichever address answers first |
| `io/unix_sockets.hpp` | `io::unix_listen`, `unix_datagram_bind`, `async_unix_connect`, `async_write_with_fds`, `async_read_with_fds`, `async_receive_from`, `async_send`, `async_send_to` | Unix sockets on a reactor: connecting, datagrams, and passing descriptors |
| `io/file.hpp` | `io::file`, `async_open`, `async_read_at`, `async_write_at`, `async_sync_all`, `async_sync_data`, `async_file_size`, `async_set_file_size`, `async_read_file` | Files on a reactor: requests on `io_uring` and IOCP, a `blocking_pool` elsewhere |
| `io/server.hpp` | `io::serve`, `server_options`, `server_signals`, `accept_loop` | Accepts connections up to a limit, pauses when descriptors run out, and lets open connections finish at the end |
| `io/copy.hpp` | `io::async_copy`, `async_copy_both`, `async_send_file`, `splice_pipe` | Copies between streams, one or both ways, and sends files |
| `io/http_files.hpp`, `http_range.hpp` | `io::http_files`, `http_file_sender`, `http_download`; `http::answer_for`, `parse_range`, `media_type_of` | Files over HTTP: a server for a directory, with `ETag`s and ranges, and downloads that go on where they stopped |
| `io/interval.hpp` | `io::interval`, `tick`, `missed_ticks`, `interval_schedule` | Ticks at a steady rate, and what to do about missed ones (tokio's `interval`) |
| `io/task_group.hpp` | `io::task_group`, `io::try_when_all` | C++20 structured concurrency: tasks that stop at the first error and all end before the group does |
| `io/posix.hpp` | `io::posix_wakeup`, `io::posix_sync` | Async-signal-safe wakeup (eventfd or pipe) and the pthread locks the user-space platforms give `multi_threaded` |
| `io/manual_platform.hpp` | `io::manual_platform`, `io::manual_source` | Simulated-time platform with software wait objects, for testing reactor code |
| `io/fd_ops.hpp` | `io::read_some_operation`, `read_operation`, `write_some_operation`, `write_operation`, `accept_operation`, `connect_operation`, `io::async_read_some`, ... | C++17 descriptor and socket operations with completion handlers, run by caller-owned operation objects; nothing allocated |
| `io/async_fd.hpp` | `io::async_read_some`, `async_read`, `async_write_some`, `async_write`, `async_accept`, `async_connect` | The same operations as C++20 awaitables |
| `io/signals.hpp` | `io::signal_set<Reactor>`, `io::wait_signal` | POSIX signals delivered on the reactor through a handler (C++17) or `co_await` (C++20); changes a signal's action only for signals you add |
| `io/blocking_pool.hpp` | `io::blocking_pool`, `io::blocking_op`, `io::run_blocking` | A fixed set of threads for work that blocks; its result comes back through the reactor |
| `io/child.hpp` | `io::wait_child_operation`, `io::async_wait_child` | Waits for a `posix::child` to end, through a pidfd or a kqueue |
| `io/handle_wait.hpp` | `io::handle_waiter`, `io::wait_handle` | Waits on a reactor for a Windows handle to be signaled |
| `io/file_watch.hpp` | `io::file_watcher`, `io::file_change`, `io::file_events` | Changes of files and directories (inotify, kqueue, `ReadDirectoryChangesW`) |
| `io/coroutine.hpp` | `io::wait_ready`, `io::sleep_until`, `io::sleep_for`, `io::schedule`, `io::with_timeout`, `io::with_deadline`, `io::when_all`, `io::when_any`, `io::spawn` | C++20 awaitables that let a `task<T>` wait on a reactor, each with an optional `cancel_signal`, plus timeouts and combinators |
| `hint.hpp` | `hint::spin_loop()` | Architecture spin-wait hint (`pause`/`yield`/...) for busy-wait loops, matching Rust's `std::hint::spin_loop()`; no OS dependency, usable in a freestanding/bare-kernel build |
| `wait_group.hpp` | `wait_group` | Waits for an unknown-in-advance number of cloned handles to all be dropped, matching crossbeam-utils's `WaitGroup`; built on `shared_ptr` + `futex.hpp` |
| `semaphore.hpp` | `semaphore` | Counting semaphore on a futex word (C++20 `std::counting_semaphore` for C++17); no system call when uncontended |
| `latch.hpp` | `latch` | Single-use countdown on a futex word (C++20 `std::latch` for C++17); no allocation, unlike `wait_group` |
| `barrier.hpp` | `barrier` | Threads wait until all of them have arrived (Rust's `std::sync::Barrier`) |
| `event.hpp` | `event`, `auto_reset_event` | Manual- and auto-reset one-bit signals on a futex word; no system call when nobody waits |
| `cancellation.hpp` | `cancellation_source`, `cancellation_token` | Cooperative cancellation: `is_cancelled`/`check()` and an interruptible `wait_for` |
| `backoff.hpp` | `backoff`, `retry_backoff` | Exponential spin-wait backoff, and capped, optionally jittered delays between retries |
| `token_bucket.hpp` | `token_bucket` | Rate limiter allowing bursts; exact integer refill, caller-supplied clock |
| `histogram.hpp` | `histogram<Precision, Bits, Count>` | Counts values, such as latencies, in fixed memory without locks, and gives percentiles within a known relative error (HdrHistogram) |
| `scope.hpp` | `scope`, `thread_scope`, `scoped_join_handle<R>` | Matches Rust's `std::thread::scope`: spawns threads guaranteed to finish before `scope()` returns, so they may safely borrow references to the caller's stack frame |
| `scope_guard.hpp` | `scope_guard<Callable>`, `RELOCO_DEFER(fn)` | Zero-allocation RAII scope-exit guard matching Rust's `scopeguard`/Go's `defer`; runs a captured callable exactly once on destruction unless `cancel()`ed |
| `commit.hpp` | `tx_guard<T, RollbackFn>`, `shadow_tx<T>`, `checkpoint_guard<T>` | Zero-allocation transactional RAII guards: rollback-on-drop (`tx_guard`), deferred shadow-copy write-back (`shadow_tx`), and live-value checkpoint/restore (`checkpoint_guard`) |
| `epoch.hpp` | `epoch_trackable`, `epoch_handle<T>`, `epoch_guard<T>`, `epoch_t` | O(1), 8-byte generation-counter "weak pointer" for statically-allocated/RTOS memory pools, detecting stale handles after a slot is recycled; the resolved `epoch_guard<T>`'s `get()`/`operator->` `RELOCO_ASSERT` unless `is_alive()` |
| `uninit.hpp` | `uninit<T>` | Storage for a `T` that may not be initialized (Rust: `MaybeUninit<T>`); every accessor is `RELOCO_UNSAFE`, and `assume_init()` covers externally-filled memory (e.g. DMA) |
| `seqlock.hpp` | `guarded_seqlock<T, MutexT = mutex>` | Fuses `guarded_mutex`-style hardware exclusion for writers with a lock-free, sequence-counter-verified snapshot read path for readers, matching the Linux kernel's `seqlock(9)` |
| `intrusive_iteration.hpp` | `isolated_node_tx<Container, T>`, `extract_if_iterator<Container, Pred>` | Typestate-enforced RAII handle for safely detaching a node from one intrusive container (e.g. `boost::intrusive::list`) and relinking/disposing it elsewhere, plus the `iterator_adaptor`-based `extract_if()` pipeline that produces one |
| `boost_intrusive_adapter.hpp` | `reloco::extract_if(Container&, Pred)`, `boost_intrusive::push_back_inserter()`, `push_front_inserter()`, `insert_inserter()`, `default_delete_disposer<T>()` | Reloco-style overlay for `boost::intrusive` containers: promotes `extract_if_iterator` to a reusable factory function and adds stock `Inserter`/`Disposer` factories for `isolated_node_tx::relink_to()`/`release_to()`; no hard Boost dependency itself (duck-typed), also works on reloco's own `intrusive_c_*`/`intrusive_hash_table`/`intrusive_rbtree`/`intrusive_splay_tree` containers |
| `boost_intrusive_safe_list_hook.hpp`, `boost_intrusive_safe_set_hook.hpp`, `boost_intrusive_safe_bs_set_hook.hpp`, `boost_intrusive_safe_avl_set_hook.hpp`, `boost_intrusive_safe_unordered_set_hook.hpp` | `boost_intrusive::safe_list_hook<Options...>`/`safe_list_member_hook<Options...>`, `safe_set_hook`/`safe_set_member_hook`, `safe_bs_set_hook`/`safe_bs_set_member_hook` (also backs `splay_set`/`splay_multiset`), `safe_avl_set_hook`/`safe_avl_set_member_hook`, `safe_unordered_set_hook`/`safe_unordered_set_member_hook` | One header per Boost.Intrusive hook family (base-hook and member-hook variants each), all hardcoding `link_mode<safe_link>`; each derivative's destructor checks "still linked" via `RELOCO_ASSERT` (portable to `RELOCO_KERNEL`, honors reloco's own assert configuration) instead of relying solely on Boost's own `NDEBUG`-compiled-out `BOOST_ASSERT` |
| `boost_intrusive_safe_list.hpp` | `boost_intrusive::safe_list<T, Options...>` | Container-level complement to the node-level `safe_*_hook` family above: a `boost::intrusive::list<T, Options...>` derivative adding `extract_if()`/`iter()` as member functions (instead of the free-function forms in `boost_intrusive_adapter.hpp`); adds no data members/virtual functions, so it is exactly as cheap as `boost::intrusive::list` itself, and inherits its move-only semantics unchanged |
| `boost_intrusive_safe_interval_list.hpp` | `boost_intrusive::safe_interval_list<T, StartOf, EndOf>`, `make_safe_interval_list<T>(start_of, end_of)`, `interval_gap<Address>` | `safe_list<T>` derivative for address-sorted interval lists (the classic "list of VM areas"/free-region-tracker shape): `find_containing(address)`, `find_overlap(start, end)`, `find_gap(space_start, space_end, min_size, alignment)` (first-fit, `result<T*>`/`result<interval_gap<Address>>`-returning, `error::not_found` on failure), `find_random_gap(space_start, space_end, min_size, alignment, rng)` (ASLR-style: uniformly picks one of the valid aligned placements across *every* fitting gap, weighted by slot count, driven by a caller-supplied templated `rng()` callable), `for_each_gap(space_start, space_end, visit)` (the public gap enumerator `find_gap()`/`find_random_gap()` are built on, for custom placement policies), `try_resize(node, new_start, new_end, resizer)` (or the `try_resize(node, new_end, resizer)` shorthand keeping the current start) to grow/shrink/move an already-tracked interval in place, failing with `error::already_exists` instead of mutating anything if the new range would collide with a neighbor, `try_rebase(node, new_start, rebaser)` to relocate an already-tracked interval to a new base address while keeping its size unchanged (built on `try_resize()`, failing with `error::invalid_argument` on address overflow), `insert_sorted(node)` to maintain the ordering invariant the searches rely on, and `merge_adjacent(validator, merger, disposer)` to coalesce chained contiguous/compatible neighbors (`disposer` matches `isolated_node_tx::release_to()`'s own convention) |
| `boost_intrusive_safe_interval_bs_set.hpp`, `boost_intrusive_safe_interval_avl_set.hpp` | `boost_intrusive::safe_interval_bs_set<T, StartOf, EndOf, Options...>`/`make_safe_interval_bs_set<T>(start_of, end_of)`/`bs_set_interval_start_compare<T, StartOf>`, `safe_interval_avl_set<T, StartOf, EndOf, Options...>`/`make_safe_interval_avl_set<T>(start_of, end_of)`/`avl_set_interval_start_compare<T, StartOf>` | Tree-based siblings of `safe_interval_list` above, built on `boost::intrusive::bs_set`/`avl_set` instead of `boost::intrusive::list`, offering the exact same API surface (`find_containing`, `find_overlap`, `find_gap`, `find_random_gap`, `for_each_gap`, `try_resize` (both overloads), `try_rebase`, `merge_adjacent`) plus a runtime `*_interval_start_compare` heterogeneous comparator (one distinct type per container family, to avoid an ODR clash if a program uses both; passed via `boost::intrusive::compare<>`) that orders by `StartOf` and also accepts a raw `Address` key, so `lower_bound`/`upper_bound`/`find` work directly against an address without constructing a dummy `T`; `insert_sorted(node)` returns `result<T*>` here (not `void`) since the tree's `insert_unique()` rejects a duplicate `start_of()` with `error::already_exists`; `find_containing()` and `insert_sorted()`/`try_resize()`/`try_rebase()`'s repositioning are `O(log n)` (vs. the list version's `O(n)`), while `find_overlap()`/`try_resize()`'s own overlap check/`merge_adjacent()` remain `O(n)` linear scans in both |
| [`test.hpp`](testing.md) | `RELOCO_TEST(suite, name)`, `RELOCO_CHECK_EQ` and others, `RELOCO_REQUIRE_OK` and others, `test::context`, `test::show<T>`; `test_short_names.hpp` has `CHECK_EQ` and so on | Unit tests without exceptions or a heap of their own: finds memory that is not freed, prints results with their errors |
| [`test_cases.hpp`](testing.md#one-body-for-several-tests) | `RELOCO_TEST_EACH(suite, name, table)`, `RELOCO_TEST_TYPES(suite, name, int, char)`, `RELOCO_TEST_WITH(Fixture, suite, name)` | A test for each row of a table or each type, and fixtures |
| [`test_faults.hpp`](testing.md#every-failure-once), [`test_fault_plan.hpp`](testing.md#what-can-fail) | `RELOCO_TEST_EVERY_FAULT(suite, name)`, `RELOCO_FAULT_EXPECT`, `RELOCO_INJECT(Tag, nth(3))`, `test::fault_plan`; `--faults` | Repeats a test with another allocation, device call or fault point that fails each time, and lists the points that never failed |
| [`fault_points.hpp`](testing.md#one-chosen-failure) | `fault::fd_write`, `fault::socket_connect`, `fault::thread_start` and others | The calls of the system in reloco that a test can let fail |
| [`test_negative.hpp`](testing.md#what-has-to-be-refused) | `RELOCO_TEST_REJECTS(suite, name, table)`, `RELOCO_TEST_DAMAGED(suite, name, good, cut \| flip_bits)`, `RELOCO_TEST_MUST_FAIL`, `RELOCO_TEST_NOTICES` | Inputs that have to be refused, a good input with every kind of damage, and tests of tests |
| [`test_random.hpp`](testing.md#random-inputs) | `RELOCO_TEST_RANDOM(suite, name, 1000)`, `RELOCO_TEST_STEPS(Fixture, suite, name, with_faults(1000), &Fixture::push, ...)`, `RELOCO_SHOW(value)`, `test::fuzz(options, bytes)`; `--choices` | Tests with many random inputs or steps, also with faults; prints the smallest input that fails; takes the bytes of a fuzzer |
| [`test_process.hpp`](testing.md#what-has-to-stop-the-program) | `RELOCO_CHECK_STOPS(text, expression)`, `RELOCO_TEST_HAS_PROCESSES` | Checks that an assertion fails, in a process of its own; `--each-alone` |
| [`test_compile.hpp`](testing.md#what-must-not-compile) | `RELOCO_CASE(name)`; `reloco_test_must_not_compile()` in CMake | Code that the compiler has to refuse, or `reloco-tidy` to report |
| [`test_junit.hpp`](testing.md#running-them) | `junit_report`: `add(test)`, `write_to(string)`, `write(path)` | The report behind `--junit`, for CI systems |
| [`test_files.hpp`](testing.md#a-folder-of-files) | `RELOCO_TEST_FILES(suite, name, "folder")` | A test over a folder of files, with the expected answers in a file |
| [`test_runner.hpp`](testing.md#without-an-operating-system), [`test_main.hpp`](testing.md#running-them) | `test::run(options)`, `test::list(options)`, `test::write_running_test(output)`, `RELOCO_TEST_MAIN()` | Run the tests of `test.hpp` on a target, or as a program with a command line |
| `fault_injection.hpp` | `fault_injector<Tag, Args...>`, `fault_armed<Tag, Args...>()`, `RELOCO_FAULT_FAIL(Tag, error)`, `RELOCO_FAULT_FAIL_AS(Tag, Type, error)`, `fault_record`, `RELOCO_FAULT_POINT(Tag)`, `RELOCO_FAULT_POINT_ARGS(Tag, ...)`, `RELOCO_FAULT_TAG(name)`, `RELOCO_FAULT_INJECTOR(var, Tag, ...)` | Header-based, opt-in (`RELOCO_ENABLE_FAULT_INJECTION`) fault injection framework for deterministically reproducing concurrency races in single-threaded tests; caller-owned, stackable scoped control blocks, backed by unowned `tls_provider<void *, ...>` pointer(s) -- one shared TLS slot for the whole program by default, or one per `Tag` under `RELOCO_FAULT_INJECTION_UNLIMITED_TLS` -- the framework itself never allocates |
| `fault_injection_patterns.hpp` | `RELOCO_FAULT_MUTATE`, `RELOCO_FAULT_SET`, `RELOCO_FAULT_SPY`, `RELOCO_FAULT_FIRE_N`, `RELOCO_FAULT_FIRE_ONCE`, `RELOCO_FAULT_WHEN`, `RELOCO_FAULT_SKIP_N`, `RELOCO_FAULT_NTH`, `RELOCO_FAULT_EVERY_N`, `RELOCO_FAULT_TOGGLE`, `RELOCO_FAULT_INCREMENT` | Convenience macros, built entirely on `fault_injection.hpp`'s own public/`detail` API, for common and more advanced fault-arming patterns: overwrite/mutate/toggle/nudge a single exposed value, count firings, fire only the first *N* times (or once) or only after skipping the first *N*, fire on exactly one or every *N*'th hit, or fire only when a predicate over the exposed arguments holds |
| [`model.hpp`](model-checking.md) | `model::explore(body)`, `model::run_threads(fs...)`, `model::tracked<T>`, `model::options`, `model::report` | With `RELOCO_MODEL_CHECK`: runs a small test of threads in every order that matters, with every value a load may return (Rust's `loom`); finds races, deadlocks, lost wake-ups, missing memory orders and uses of freed memory |
| [`linearizable.hpp`](model-checking.md#whether-a-container-is-linearizable) | `linearizable::history<Op, Result, Threads, Calls>`, `linearizable::recorder`, `linearizable::check` | Whether what threads got from a shared object could come from one call after the other |
| `sync_atomic.hpp` | `sync_atomic<T>`, `sync_fence(order)` | `std::atomic<T>` and `std::atomic_thread_fence`, or the checked ones of `model.hpp` |
| `cache_line.hpp` | `cache_line_size` | The alignment that keeps atomics on cache lines of their own; set by `RELOCO_CACHE_LINE_SIZE` |
| `property.hpp` | `property::check(choices, body)`, `property::source`, `property::replay`, `property::check_bytes` | Property testing: many random inputs, and the first that fails made as small as possible (Rust's `proptest`); without allocating |
| `lifetime.hpp` | `RELOCO_LIFETIMEBOUND`, `RELOCO_OWNER`, `RELOCO_POINTER`, `RELOCO_UNSAFE`, ... | Compiler-specific lifetime/ownership/safe-buffers annotation macros |
| `rvalue_safety.hpp` | `RELOCO_BLOCK_RVALUE_ACCESS` | Deletes rvalue accessors that would otherwise dangle past a temporary |
| `reloco_config.hpp` | (user override header hook) | How to override library-wide defaults from `detail/porting/reloco_user_config.hpp` |
| `command_line.hpp` | `command_line` | The arguments of a program as string views, with lookups for flags and their values (Rust's `std::env::args`) |
| `gdb_printers.hpp` | | Puts the [GDB pretty printers](gdb-pretty-printers.md) into a program |
| `reloco_extern.hpp`, `reloco_compile.hpp` | `RELOCO_TYPE_INSTANCE` | For a [shared library](shared-library.md): instances of templates in one place, and all code that is no template |

## `expected<T, E>` / `result<T>`

`include/reloco/expected.hpp`, `include/reloco/error.hpp`

A `std::expected`-like, allocation-free value-or-error type, usable in
C++17 (no dependency on the standard library's own `<expected>`).
`reloco::result<T>` is `reloco::expected<T, reloco::error>` — the one error
type every fallible reloco operation returns (see
[Fallible construction](fallible-construction.md)).

```cpp
reloco::result<int> parse(std::string_view s) noexcept {
  if (s.empty())
    return reloco::unexpected(reloco::error::invalid_argument);
  return 42;
}
```

Beyond `has_value()`/`value()`/`error()`/`value_or()` and the chaining
methods `transform`/`map`, `map_err`, `and_then`, `or_else`, both
`expected<T, E>` and the `expected<void, E>` specialization also provide
Rust `Result<T, E>`-parity methods:

- `unchecked_value()`/`unchecked_error()` — access with no check at all,
  for hot loops: test `has_value()` once outside the loop, then read inside
  without the per-access assert. Undefined behavior on the wrong state;
  rvalue overloads are deleted so no reference can dangle.
- `is_ok()`/`is_err()` — boolean queries, aliases of `has_value()`/`!has_value()`.
- `unwrap()`/`unwrap_err()` — like `value()`/`error()`, but named to match
  Rust; asserts (traps) on the wrong state.
- `expect(msg)`/`expect_err(msg)` — like `unwrap()`/`unwrap_err()`, but
  `msg` (a runtime `const char *`, not required to be a string literal) is
  used as the assertion failure message for a more actionable trap site.
- `is_ok_and(f)`/`is_err_and(f)` — `true` if the value/error is present
  *and* `f` applied to it returns `true`; `f` is not invoked otherwise.
- `map_or(default, f)`/`map_or_else(default_fn, f)` — apply `f` to the
  value if present, else return `default`/invoke `default_fn()`.
- `inspect(f)`/`inspect_err(f)` — invoke `f` with the value/error for a
  side effect (e.g. logging) if present, otherwise do nothing. Unlike
  Rust's consuming, chainable `inspect`, these are `void`-returning and
  non-chaining: `expected<T, E>` has no dedicated copy/move constructor
  (only a generic converting one), and `expected<void, E>` has neither, so
  a faithful consume-and-return-`Self` signature isn't available uniformly
  across both specializations.
- `unwrap_or(fallback)` — alias of `value_or(fallback)`.
- `unwrap_or_default()` — returns the value, or a default-constructed `T`
  if in the error state (SFINAE-disabled unless `T` is nothrow default
  constructible; not available on `expected<void, E>`, which has no `T`).
- `and_(other)`/`or_(other)` — Rust's `Result::and`/`or`, renamed because
  `and`/`or` are reserved words in C++: return `other` if this is a value
  (`and_`) or an error (`or_`), otherwise keep this result. They evaluate
  `other` eagerly; prefer `and_then`/`or_else` when computing it is costly.
- `flatten(res)` — free function collapsing `expected<expected<T, E>, E>`
  into `expected<T, E>`.
- `as_deref()` / `as_deref_mut()` — Rust's `Result::as_deref`/`as_deref_mut`
  for an `expected` holding a pointer-like value: an
  `expected<Pointee &, E>` that keeps the error as is. A
  null pointer inside a success value fails `RELOCO_ASSERT`. Lvalue-only.
- `ok()` / `err()` — Rust's `Result::ok`/`err`: the value or the error as an
  `optional` (a copy from an lvalue, moved from an rvalue). `result<T &>` also
  has `copied()`, the same as `cloned()`.

## `error`

`include/reloco/error.hpp`

`error_name(e)` returns the enumerator's identifier as a static string (`"out_of_range"`) for logs; its body lives
in `error.ipp` so it is emitted once per program. For a descriptive sentence use `error_category().message()`.
`result<T>::context(note)` and the `RELOCO_TRY_CTX` / `RELOCO_RETURN_IF_ERROR_CTX` macros add a note while
propagating, see [Error context](error-context.md).

reloco has exactly **one** error type in the entire library: `reloco::error`,
a plain `enum class`. Every fallible operation anywhere in reloco -- every
`try_*` container mutator, every allocator call, `weak_ptr::lock()`, the
fallible-construction protocol (`concepts.hpp`) -- returns
`reloco::result<T>` (`expected<T, error>`) or `result<void>`. No type
defines its own scoped error enum, and `concepts.hpp`'s detection traits
only recognize a `try_*` member that itself returns `reloco::result<...>`,
so this is enforced rather than just a convention.

| Member | Meaning |
|---|---|
| `allocation_failed` | The allocator failed to provide/grow/shrink a memory block. |
| `in_place_growth_failed` | `allocator_ref::expand_in_place` could not grow a block without moving it. |
| `unsupported_operation` | The operation is not supported by this concrete type/backend (e.g. a `function_ref`/`function` invoked with the wrong signature, an allocator tag that doesn't implement an optional operation). |
| `out_of_range` | A value fell outside the range required by the operation (a parsed number, a duration, a size argument) -- distinct from `out_of_bounds`, which is specifically about container indices/iterators. |
| `invalid_argument` | An argument failed a precondition check unrelated to range/bounds (a malformed string, a null callback, mismatched key/value in `flat_set`). |
| `already_exists` | Insertion failed because an equivalent key/element is already present (`flat_set::try_insert`, `flat_map::try_insert`). |
| `empty_pointer` | A smart pointer (`unique_ptr`, `shared_ptr`, `value_ptr`, ...) was empty when a non-empty one was required. |
| `pointer_expired` | A `weak_ptr::lock()` failed because the last owning `shared_ptr` has already released the object. |
| `no_owner` | An operation requiring an owning handle was attempted on a non-owning one. |
| `out_of_bounds` | A container index/iterator fell outside `[0, size())` (see `out_of_range` for non-index range checks). |
| `deadlock` | A locking operation detected it would deadlock (e.g. recursive non-recursive lock acquisition) and failed instead of blocking forever. |
| `invalid_owner` | An operation was attempted by a thread/handle that does not own the resource it is trying to operate on (e.g. unlocking a mutex you don't hold). |
| `still_locked` | An operation requiring an unlocked resource found it still locked (e.g. destroying/reclaiming a lock that is still held). |
| `not_locked` | An operation requiring a locked resource (unlocking, asserting exclusive access) found it was not locked. |
| `timed_out` | A bounded-wait operation (a timed lock acquisition) did not complete within its deadline. |
| `try_again` | The operation could not complete right now for a transient reason and may succeed if retried (contended non-blocking lock acquisition). |
| `not_initialized` | The object/subsystem was used before the initialization step its protocol requires (a two-phase `try_construct` shell that was never followed through, see `concepts.hpp`). |
| `container_empty` | An operation requiring at least one element (`front`/`back`/`pop_back`) was called on an empty container. |
| `not_found` | A lookup (`flat_set::try_find`, `flat_map::try_find`, ...) found no matching key/element. |
| `integer_overflow` | An arithmetic computation (a size/capacity calculation) would overflow its integer type. |
| `division_by_zero` | A division or remainder operation was attempted with a zero divisor (`checked_div`/`checked_rem`, see `int_ops.hpp`). |
| `capacity_exceeded` | A fixed-capacity container (`inline_vector`, `inline_flat_set`, `inline_flat_map`, `inplace_function`, ...) has no room left for another element and, unlike a heap-backed container, cannot grow. |
| `invalid_state` | The operation is not valid given the object's current state (a moved-from object, or an operation attempted in the wrong phase of a multi-step protocol). |
| `permission_denied` | An OS- or allocator-level access-control check failed (e.g. `mmap` with insufficient permissions). |
| `interrupted` | The underlying operation was interrupted (e.g. by a signal) and may be safely retried. |
| `resource_exhausted` | A system-imposed resource limit unrelated to heap memory (a handle/descriptor count, a thread count) was reached. |
| `busy` | The resource is currently in use by someone else and the operation could not proceed non-blockingly; distinct from `still_locked`/`not_locked` (lock state specifically) and `try_again` (any transient retryable failure). |
| `io_error` | A lower-level I/O operation (e.g. one performed by an allocator backend) failed for a reason not otherwise covered by a more specific member. |
| `operation_canceled` | The operation was explicitly canceled before it could complete. |
| `security_violation` | A trust/security boundary check on data from another, untrusted or compromised execution context failed (e.g. `reloco_ipc_ring.h`/`.hpp`'s spoofed-index detection). Unlike every other member above, this is not transient or locally recoverable: the caller must treat the shared resource as compromised and stop using it rather than retry. |
| `page_fault` | Accessing memory across a trust boundary (e.g. a user-space pointer handed to a syscall handler) would require resolving a page fault -- possibly blocking on demand-paging/swap-in -- and the calling context forbade that (a `_nofault` accessor, used e.g. with page faults disabled, in interrupt/atomic context, or while holding a spinlock). Distinct from `security_violation`: the address may be perfectly valid, just not resident/mapped right now. |
| `bad_file_descriptor` | `EBADF`: a handle/descriptor is not open or not valid for this operation. |
| `not_a_directory` | `ENOTDIR`: a path component that must be a directory is not one. |
| `is_a_directory` | `EISDIR`: the operation is not allowed on a directory. |
| `name_too_long` | `ENAMETOOLONG`: a file/path name exceeds the system limit. |
| `no_space` | `ENOSPC`: the device or file system has no space left. |
| `file_too_large` | `EFBIG`: the file would exceed the maximum file size. |
| `too_many_open_files` | `EMFILE`: the per-process open-handle limit was reached. |
| `read_only_filesystem` | `EROFS`: a write was attempted on a read-only file system. |
| `directory_not_empty` | `ENOTEMPTY`: the directory still has entries. |
| `cross_device_link` | `EXDEV`: a link/rename would cross file-system boundaries. |
| `too_many_links` | `EMLINK`: the link-count limit of a file was reached. |
| `symlink_loop` | `ELOOP`: too many levels of symbolic links. |
| `text_file_busy` | `ETXTBSY`: the executable/text file is being written or executed. |
| `invalid_seek` | `ESPIPE`: seeking is not possible on this kind of handle (pipe, socket). |
| `not_a_tty` | `ENOTTY`: a terminal/device control operation was applied to the wrong kind of handle. |
| `no_such_device` | `ENODEV`: the device does not exist or does not support the operation. |
| `no_such_process` | `ESRCH`: no process (or thread) matches the given id. |
| `no_child_process` | `ECHILD`: there is no child process to wait for. |
| `argument_list_too_long` | `E2BIG`: the argument/environment list exceeds the system limit. |
| `executable_format_error` | `ENOEXEC`: a file is not in a recognized executable format. |
| `broken_pipe` | `EPIPE`: writing to a pipe/socket whose reader is gone. |
| `owner_dead` | `EOWNERDEAD`: the previous owner of a robust lock died while holding it. |
| `state_not_recoverable` | `ENOTRECOVERABLE`: protected state is permanently inconsistent after an owner died. |
| `no_lock_available` | `ENOLCK`: the system has no lock records left. |
| `identifier_removed` | `EIDRM`: the IPC identifier (queue, semaphore, segment) was removed. |
| `no_message` | `ENOMSG`: no message of the requested type is available. |
| `connection_refused` | `ECONNREFUSED`: the peer actively refused the connection. |
| `connection_reset` | `ECONNRESET`: the peer reset the connection. |
| `connection_aborted` | `ECONNABORTED`: the connection was aborted locally. |
| `not_connected` | `ENOTCONN`: the socket is not connected. |
| `already_connected` | `EISCONN`: the socket is already connected. |
| `address_in_use` | `EADDRINUSE`: the address is already bound. |
| `address_not_available` | `EADDRNOTAVAIL`: the address is not available on this machine. |
| `host_unreachable` | `EHOSTUNREACH`: no route to the host. |
| `network_unreachable` | `ENETUNREACH`: no route to the network. |
| `network_down` | `ENETDOWN`: the network is down. |
| `operation_in_progress` | `EINPROGRESS`: a non-blocking operation was started and has not completed yet. |
| `message_too_large` | `EMSGSIZE`: the message is larger than the protocol/socket allows. |
| `not_a_socket` | `ENOTSOCK`: a socket operation was applied to a non-socket. |
| `protocol_error` | `EPROTO`: a protocol violation was detected. |
| `protocol_not_supported` | `EPROTONOSUPPORT`: the protocol is not supported. |
| `address_family_not_supported` | `EAFNOSUPPORT`: the address family is not supported. |
| `illegal_byte_sequence` | `EILSEQ`: an invalid or incomplete multibyte/wide character sequence. |
| `bad_message` | `EBADMSG`: a message is malformed or cannot be parsed. |

The last 44 rows are counterparts of classic POSIX `errno` values (named in each row), so code that talks to an OS, file system or socket layer can keep the precise reason instead of collapsing it into `invalid_argument` or `io_error`. They were appended, so older numeric values are unchanged; `to_errno`/`from_errno` (`error_errno.hpp`) and `error_category()` (`error_std.hpp`) translate them.

Locks, initialization, I/O and protocols all use this one enum instead of
introducing their own. A few members, such as `no_owner` and `still_locked`,
are returned by no type of reloco itself: they are there for your code and for
the translations above.

### `<system_error>` interop (`error_std.hpp`)

`include/reloco/error_std.hpp` (opt-in; not included by `error.hpp` or any
other reloco header) makes `reloco::error` satisfy
`std::is_error_code_enum`, so it implicitly converts to `std::error_code`:

```cpp
#include <reloco/error_std.hpp>

std::error_code ec = reloco::error::not_found;      // implicit conversion
throw std::system_error(reloco::error::deadlock);   // ADL-found make_error_code
```

`reloco::error_category()` returns the singleton `std::error_category`
(`name() == "reloco"`) backing that conversion; its `message(int)` mirrors
the one-line descriptions in the table above. `reloco::error` also
satisfies `std::is_error_condition_enum` (via `make_error_condition`), so
it converts to `std::error_condition` too, and a `reloco::error`-based
`std::error_code` compares equal to `std::error_condition(reloco::error::x)`
directly:

```cpp
std::error_code ec = reloco::error::busy;
assert(ec == std::error_condition(reloco::error::busy));
```

`error_category_impl::equivalent()` (used for the `error_code ==
error_condition` comparison above) compares by `name()` string content
(`"reloco"`) instead of category-object identity, so the comparison still
works even if the category singleton ended up duplicated across a
shared-library boundary.

`reloco::error` is also plugged into the standard POSIX/`errno` bridge:
`error_category_impl::default_error_condition(int)` maps several members
(`allocation_failed`, `invalid_argument`, `out_of_range`, `out_of_bounds`,
`already_exists`, `deadlock`, `timed_out`, `try_again`,
`unsupported_operation`, `capacity_exceeded`, `permission_denied`,
`interrupted`, `busy`, `io_error`, `operation_canceled`,
`integer_overflow`, `division_by_zero`, `security_violation`, and every `errno` counterpart) onto the closest matching `std::errc` value, so a
`reloco::error`-based `std::error_code` compares equal to that generic
condition *and* to any other category's code that reports the same
`errno`-derived condition (e.g. one built from `errno` via
`std::generic_category()`):

```cpp
std::error_code ec = reloco::error::timed_out;
assert(ec == std::errc::timed_out);

std::error_code errno_ec(ETIMEDOUT, std::generic_category());
assert(ec == errno_ec);
```

Members with no sufficiently precise POSIX equivalent (e.g. `not_found`,
`pointer_expired`) keep the default identity condition and only compare
equal to themselves. This does not change
how reloco itself reports errors -- every `try_*` operation still returns
`reloco::result<T>` -- it is purely a bridge for code that also needs to
hand a `reloco::error` to, or compare it against, `std::error_code`/
`std::error_condition`-based APIs.

### Plain `errno` interop (`error_errno.hpp`)

`include/reloco/error_errno.hpp` (opt-in; not included by `error.hpp` or
any other reloco header) provides `reloco::to_errno(error) -> int`, a
single `constexpr`, allocation-free function mapping every
`reloco::error` member onto the closest matching POSIX `errno` macro:

```cpp
#include <reloco/error_errno.hpp>

int rc = reloco::to_errno(reloco::error::timed_out); // ETIMEDOUT
reloco::error e = reloco::from_errno(ENOENT);         // error::not_found
```

`from_errno(int)` is the best-effort reverse: every errno maps onto the closest
`reloco::error` and anything unrecognized (including `0`) becomes
`error::io_error`, so it is lossy and `from_errno(to_errno(e))` is not always
`e`. Both take the *positive* errno value; a kernel whose convention is
`-EINVAL` negates before/after the call.

Unlike `error_std.hpp`, this header depends only on `<cerrno>` -- no
`<system_error>`, no `<string>`, no heap allocation, and no out-of-line
`.ipp` body -- so it is just as usable from a `RELOCO_KERNEL`/freestanding
build (e.g. translating a `reloco::result<T>` failure into the `int` a
syscall handler returns) as from hosted userspace code that would rather
not pull in `<system_error>` just to get a plain `errno` value. Every
member maps to *some* `errno` value (unlike `error_std.hpp`'s
`default_error_condition`, which leaves some members as an unmapped
identity condition instead); see `error_errno.hpp`'s own file docs for the
reasoning behind each approximated mapping (e.g. `pointer_expired` ->
`ESTALE`, `container_empty`/`not_found` -> `ENOENT`).

## `span<T>`

`include/reloco/span.hpp`

Non-owning view over a contiguous range of `T`, with the checked/`try_*`/
`unsafe_*` tri-tier convention on every element/subrange accessor
(`operator[]`/`at()`, `try_at()`/`try_first()`/`try_last()`/`try_subspan()`,
`unsafe_at()`/...). See [Hardened containers](hardened-containers.md).

Rust `slice`-inspired algorithms operate directly on the viewed buffer (no
copy): `contains(value)` does a linear scan; `sort()`/`sort_by(Compare)`
sort in place with `std::stable_sort` (preserving relative order of equal
elements); `sort_unstable()` uses `std::sort` when stability isn't needed;
`binary_search(value)`/`binary_search_by(value, less)` assume the span is
already sorted and return an `optional<std::size_t>` index of a matching
element (empty if none is found); `binary_search_by_key(wanted, key)` does the
same on a span sorted by `key(element)` (e.g. structs ordered by an id field).
`chunk_by(same)` splits the span into maximal runs where `same(previous, next)`
holds for each neighbouring pair (Rust `slice::chunk_by`): grouping equal
values, or splitting into ascending runs, without copying. The returned range
borrows the span and the predicate, so keep the span alive while iterating.

More Rust slice methods: `split_inclusive`/`rsplit_inclusive`, `rsplitn`,
`rchunks_exact` (with `rchunks_exact_remainder`), `select_nth_unstable_by_key`,
`try_get_disjoint_mut(array<size_t, N>)` (`N` mutable references at once;
`error::out_of_bounds` or `error::invalid_argument` for a repeated index),
`try_concat()`/`try_join(separator)` for a span of slices (one allocation), and
for byte spans `trim_ascii*` and `escape_ascii()`. The free function
`as_flattened` views a span of `array<T, N>` as one span of `T`.

```cpp
int values[] = {5, 3, 1, 4, 2};
reloco::span<int> view(values);
view.sort();
assert(view.contains(3));
assert(*view.binary_search(3) == 2);
```

## `array<T, N>`

`include/reloco/array.hpp`

Fixed-size, stack- or member-embeddable owning array. Same tri-tier element
access as `span`, plus `as_span()` to hand out a borrowed, checked view
without exposing the underlying storage directly. Storage alignment is
`alignment_of<T>`-controlled (see [Over-alignment](alignment.md)) for
SIMD-friendly over-alignment.

## `basic_string_view<CharT, TraitsT>` (`string_view`, `wstring_view`)

`include/reloco/string_view.hpp`

Non-owning, checked view over character data — `std::string_view`, plus the
tri-tier convention (`front()`/`try_front()`/`unsafe_front()`, etc.),
rejection of dangling prvalue `std::basic_string` temporaries at the
constructor, and interop with both `std::basic_string_view` and
`std::basic_string`. Storage is a self-contained pointer/size pair (not a
wrapped `std::basic_string_view`); comparisons and prefix/suffix checks are
implemented directly against `TraitsT`, and only substring/character-class
search delegates to `std::search`/`std::find_first_of`.

Rust `str` methods include `rmatches`/`rmatch_indices`, `rsplit_terminator`,
`split_ascii_whitespace`, `trim_ascii*` (Rust's whitespace set, without
vertical tab), `char_indices`, `encode_utf16`, `escape_default`/
`escape_unicode`, and `floor_char_boundary`/`ceil_char_boundary`.

## `basic_string<CharT, TraitsT>` (`string`, `wstring`)

`include/reloco/string.hpp`

Move-only, allocator-backed, growable character buffer — the fallible,
allocator-explicit analogue of `std::string`. No small-string optimization:
every non-empty instance holds exactly one heap allocation, obtained and
released through a bound `reloco::allocator_ref`.

```cpp
auto s = reloco::string::try_create(reloco::string_view("hello"));
if (!s)
  return; // s.error() is a reloco::error.
auto ok = s->try_append(reloco::string_view(" world"));
assert(s->view() == "hello world");
```

Construction and cloning:

| Function | Behavior |
|---|---|
| `try_create(view_type sv = {})` | Builds from `sv` using `default_allocator()` |
| `try_allocate(allocator_ref alloc, view_type sv = {})` | Builds from `sv` using an explicit allocator |
| `try_clone(allocator_ref alloc)` / `try_clone()` | Fallible deep copy, explicit or own allocator |
| `try_clone_at(allocator_ref alloc, basic_string *storage, const basic_string &source)` | Fallible deep copy directly into uninitialized storage |

Because it implements this protocol itself (see
[Fallible construction](fallible-construction.md)), `basic_string` composes
with anything built on `has_try_create_v`/`construction_helpers`:
`reloco::unique_ptr<reloco::string>::try_create(...)` just works.

Mutation: `try_reserve`, `shrink_to_fit`, `try_assign`, `try_append`,
`try_push_back`, `pop_back`/`try_pop_back`, `try_insert`,
`erase`/`try_erase`, `try_resize`, `clear`, `try_shrink_to`. Every fallible
one returns `reloco::result<void>`. The UTF-8 operations of Rust's `String`
take character boundaries: `try_insert_str`, `try_insert_char`,
`try_push_char`, `pop_char` (an `optional<char32_t>`), `try_remove_char`;
`try_from_utf8(bytes)` validates before copying.

Element access follows the same checked/`try_*`/`unsafe_*` tri-tier
convention as `string_view`/`span`/`array`: `operator[]`/`at()`/`front()`/
`back()` assert; `try_at()`/`try_front()`/`try_back()` return
`reloco::result<...>`; `unsafe_at()`/`unsafe_front()`/`unsafe_back()`/
`unsafe_c_str()` are `RELOCO_UNSAFE` escape hatches.
`data()` is always safe (points at a shared static null character when
empty, never `nullptr`). `view()` and implicit conversions to
`reloco::string_view`/`std::string_view` provide borrowed access; explicit
`operator std::basic_string<CharT, TraitsT>()` converts to an owning
standard-library string when one is actually needed at a boundary.

`reloco::is_trivially_relocatable<basic_string<CharT, TraitsT>>` is always
`true` (see [Trivial relocation](relocatable.md)).

## `basic_sso_string<CharT, TraitsT>` (`sso_string`, `wsso_string`)

`include/reloco/sso_string.hpp`

Move-only, allocator-backed, growable character buffer with a **small-string
optimization (SSO)**: strings of at most `sso_capacity` characters (15 by
default) live entirely inline inside the object and never allocate; growing
past that inline capacity transparently falls back to a heap allocation,
exactly like `basic_string`. `shrink_to_fit()` moves a string that has
shrunk back down to `sso_capacity` or fewer characters back into the inline
buffer, releasing the heap allocation.

`basic_sso_string` implements the exact same API as `basic_string` --
`try_create`/`try_allocate`/`try_clone`/`try_clone_at`, the same fallible
mutators (`try_reserve`, `shrink_to_fit`, `try_assign`, `try_append`,
`try_push_back`, `pop_back`/`try_pop_back`, `try_insert`, `erase`/
`try_erase`, `try_resize`, `clear`), and the same checked/`try_*`/`unsafe_*`
element-access tiers. Additionally, `is_inline()` reports whether the
current content lives inline or on the heap, and `sso_capacity` is a
`static constexpr` member exposing the compile-time inline limit.

```cpp
auto s = reloco::sso_string::try_create(reloco::string_view("hello"));
if (!s)
  return; // s.error() is a reloco::error.
assert(s->is_inline()); // "hello" fits inline, no allocation happened.
```

The inline capacity is a single process-wide compile-time constant, not a
template parameter: define `RELOCO_SSO_STRING_CAPACITY` (via a compiler
`-D` flag or `reloco_user_config.hpp`, see
[`reloco_config.hpp`](#reloco_confighpp)) to override the default of 15
characters.

Because the inline buffer is self-referencing while a `basic_sso_string` is
small (its `data()` can point inside the object itself),
`reloco::is_trivially_relocatable<basic_sso_string<CharT, TraitsT>>` is
always `false` -- unlike `basic_string`. Containers that branch on
`is_trivially_relocatable` (`vector`, `inline_vector`, `flat_set`,
`flat_map`, ...) always use their safe, per-element move path for
`basic_sso_string` elements, never `memcpy`.

Prefer `basic_sso_string` over `basic_string` when most expected values are
short and avoiding an allocation for them matters more than keeping the
type trivially relocatable; prefer `basic_string` when relocatability
matters (e.g. as the element type of a frequently grown/erased
`vector`/`flat_set`) or values are typically longer than the inline
capacity.

## `vector<T>`

`include/reloco/vector.hpp`

Move-only, allocator-backed, growable dynamic array — the fallible,
allocator-explicit analogue of `std::vector`. Every instance holds at most
one heap allocation, obtained and released through a bound
`reloco::allocator_ref`.

```cpp
auto v = reloco::vector<int>::try_create();
if (!v)
  return; // v.error() is a reloco::error.
auto ok = v->try_push_back(1);
ok = v->try_insert_at(0, 0);
assert((*v)[0] == 0 && (*v)[1] == 1);
```

Construction and cloning:

| Function | Behavior |
|---|---|
| `try_create(size_type initial_cap = 0)` | Builds, optionally reserving capacity, using `default_allocator()` |
| `try_allocate(allocator_ref alloc, size_type initial_cap = 0)` | Builds, optionally reserving capacity, using an explicit allocator |
| `try_clone(allocator_ref alloc)` / `try_clone()` | Fallible deep copy, explicit or own allocator |
| `try_clone_at(allocator_ref alloc, vector *storage, const vector &source)` | Fallible deep copy directly into uninitialized storage |

Because it implements this protocol itself (see
[Fallible construction](fallible-construction.md)), `vector<T>` composes
with anything built on `has_try_create_v`/`construction_helpers`:
`reloco::unique_ptr<reloco::vector<int>>::try_create(...)` just works.
Element construction (`try_emplace_back`/`try_insert_at`) and cloning both
delegate to `construction_helpers`, so element types that implement their
own fallible-construction protocol compose transparently; trivially
copyable element types with no custom `try_clone` take a single-`memcpy`
fast path when cloning.

Mutation: `try_reserve`, `shrink_to_fit`, `try_emplace_back`, `try_push_back`,
`try_pop_back`, `try_resize`, `try_insert_at`, `try_erase_at`, `clear`. Every
fallible one returns `reloco::result<...>`. Growth prefers
`allocator_ref::expand_in_place` first; when that fails it either
byte-relocates the whole buffer in one `reallocate` call (when
`is_trivially_relocatable_v<T>`) or falls back to move-constructing each
element into a freshly allocated block.

`try_resize(count)` / `try_resize(count, value)` grow or shrink the vector
to exactly `count` elements, reserving storage first if growing. Shrinking
destroys the trailing elements; growing default-constructs (`try_resize`)
or copy-constructs `value` into (`try_resize(count, value)`) each new slot.
`try_resize(count)` requires `T` to be default-constructible (a
`static_assert`); use the `value`-taking overload otherwise. When `T` is
trivially default-constructible/trivially copyable, the newly added range
is bulk zero-filled with a single `std::memset` or filled via a plain
assignment loop, instead of dispatching `construction_helpers::try_construct`
per element.

### Uninitialized elements (`*_for_overwrite`)

Zero-filling a buffer that is about to be overwritten anyway (a received
network packet, a DMA (direct memory access) staging area, an assembled
frame) wastes time. `try_resize_for_overwrite(count)` sets the size
**without writing any element**, and `try_append_for_overwrite(count)` does
the same at the end and returns a `span<T>` over the new tail for you to
fill. `vector`, `sso_vector` and `inline_vector` also have
`try_create_for_overwrite(count)` (and `vector`/`sso_vector`
`try_allocate_for_overwrite(alloc, count)`) which build the container that
way from the start.

```cpp
auto buf = reloco::vector<std::uint8_t>::try_create_for_overwrite(1500);
if (!buf) return buf.error();
std::size_t n = read_packet(buf->data(), buf->size()); // overwrites the bytes
buf->try_resize_for_overwrite(n);                      // shrink to what arrived
```

The contract is **write before you read**: the new elements hold unspecified
bytes. To keep that safe, `T` must be trivially default-constructible and
trivially destructible (checked with a `static_assert`), so no object is
ever half-built and shrinking needs no destructor calls. Debug builds (no
`NDEBUG`, or `RELOCO_DEBUG`) fill the new elements with the byte `0xA5` so a
read-before-write shows up in tests; release builds leave them untouched.
`secure_vector` deliberately has no such operation, because it must always
hold initialized memory that it can wipe.

Element access follows the same checked/`try_*`/`unsafe_*` tri-tier
convention as `span`/`array`/`string`: `operator[]`/`front()`/`back()`
assert (there is no separately named `at()` — `operator[]` itself is the
checked tier); `try_at()`/`try_front()`/`try_back()` return
`reloco::result<...>`; `unsafe_at()`/`unsafe_data()` are
`RELOCO_UNSAFE` escape hatches. `data()`/`front()`/
`back()` assert the vector is non-empty; `try_data()`/`try_front()`/
`try_back()` fail with `error::container_empty` instead.

Rust `Vec` counterparts: `pop()` and `pop_if(pred)` return the last element as
an `optional<T>`; `try_extract_if<Container>(range, pred)` moves the matching
elements of a range into a new container (eager: room is reserved first, so a
failure changes nothing); `try_resize_with(n, f)`, `try_shrink_to(min_cap)`,
and `try_append(std::move(other))`, which moves every element of another
vector of `T` and leaves it empty.

`reloco::is_trivially_relocatable<vector<T>>` is always `true` regardless of
`T` (see [Trivial relocation](relocatable.md)): the vector's own handle is
just an `allocator_ref` plus a pointer and two sizes, with no
self-reference into its own storage.

Every allocation requests `alignment_of<T>`-controlled alignment (see
[Over-alignment](alignment.md)) rather than plain `alignof(T)`, and
`data()`/`unsafe_data()`/`begin()` carry a matching `RELOCO_ASSUME_ALIGNED`
hint for the optimizer.

## `inline_vector<T, Capacity>`

`include/reloco/inline_vector.hpp`

Move-only, fixed-capacity, allocator-free growable array — `vector<T>`'s
counterpart for when the maximum element count is known at compile time
and heap allocation must be avoided entirely. Elements live directly
inside the object, in a raw `alignas(reloco::effective_alignment_v<T>)
std::byte` buffer sized for exactly `Capacity` elements (see
[Over-alignment](alignment.md)); unlike `array<T, N>`, `T` need not be
default-constructible, and `size()` is tracked independently of
`capacity()`. `Capacity` must be greater than zero — there is no
zero-capacity specialization.

```cpp
reloco::inline_vector<int, 4> v;
auto ok = v.try_push_back(1);
ok = v.try_insert_at(0, 0);
assert(v[0] == 0 && v[1] == 1);
```

Mutation mirrors `vector<T>` (`try_emplace_back`, `try_push_back`,
`try_pop_back`, `try_resize`, `try_insert_at`, `try_erase_at`, `clear`),
except there is no growth to fall back on: `try_emplace_back`/
`try_insert_at`/`try_resize` fail with `error::capacity_exceeded` once
`size() == capacity()` (respectively `count > capacity()`), instead of
allocating more space. Element construction and cloning delegate to
`construction_helpers` exactly like `vector<T>`, so nested element types
that implement their own fallible-construction protocol compose
transparently.

Cloning follows the same dual-tier shape as `vector<T>`:
`try_clone(allocator_ref alloc)` / `try_clone()` / `try_clone_at(...)`.
`try_clone(alloc)` forwards the given allocator to nested fallible
elements even though `inline_vector` itself never allocates; trivially
copyable element types with no custom `try_clone` take a single-`memcpy`
fast path.

Element access follows the same checked/`try_*`/`unsafe_*` tri-tier
convention as `vector`/`span`/`array`.

`inline_vector<T, Capacity>` can be "upgraded" to a heap-backed `vector<T>`
via `try_to_vector`, for callers that reach the fixed `Capacity` but need
to keep growing:

| Function | Behavior |
|---|---|
| `try_to_vector(allocator_ref alloc) const &` / `try_to_vector() const &` | Clones every element into a new `vector<T>`, leaving `*this` untouched |
| `try_to_vector(allocator_ref alloc) &&` / `try_to_vector() &&` | Moves every element out into a new `vector<T>`, consuming `*this` (left empty either way) |

`reloco::is_trivially_relocatable<inline_vector<T, Capacity>>` is
conditional on `is_trivially_relocatable_v<T>` (see
[Trivial relocation](relocatable.md)): unlike `vector<T>`'s heap pointer,
`inline_vector`'s storage is embedded directly in the object, so relocating
it via `memcpy` is only safe when every contained `T` is too.

## `sso_vector<T, InlineCapacity>`

`include/reloco/sso_vector.hpp`

Move-only, allocator-backed, growable dynamic array with a small-size
optimization (SSO): up to `InlineCapacity` elements live directly inside
the object, in the same kind of raw `alignas(reloco::effective_alignment_v<T>)
std::byte` buffer `inline_vector<T, Capacity>` uses; growing past
`InlineCapacity` transparently promotes to a heap allocation obtained
through a bound `reloco::allocator_ref`, exactly like `vector<T>`, and
`shrink_to_fit` demotes back to the inline buffer once `size()` fits within
`InlineCapacity` again. It sits between `vector<T>` and `inline_vector<T,
Capacity>`: unlike `inline_vector`, there is no hard capacity ceiling --
`try_push_back`/`try_emplace_back`/`try_insert_at` never fail with
`error::capacity_exceeded`, they simply grow onto the heap instead.
`InlineCapacity` must be greater than zero, and is a required template
parameter (there is no default), since a sensible inline capacity depends
on `T`.

```cpp
reloco::sso_vector<int, 4> v; // no allocation yet
auto ok = v.try_push_back(1); // still inline
ok = v.try_push_back(2);
assert(v.is_inline());
```

Construction, cloning, mutation, and element access all follow the same
protocol/shape as `vector<T>` (`try_allocate`/`try_create`/
`try_clone`/`try_clone_at`, `try_reserve`/`shrink_to_fit`,
`try_emplace_back`/`try_push_back`/`try_pop_back`/`try_resize`/
`try_insert_at`/`try_erase_at`/`clear`, checked/`try_*`/`unsafe_*` tri-tier
element access) -- see [`vector<T>`](#vectort) above for the full
breakdown. The one addition is `is_inline()`, which reports whether
`*this` currently holds its elements in the embedded buffer rather than a
heap allocation.

Because `try_reserve` has no existing heap allocation to
`expand_in_place`/`reallocate` the first time it promotes from inline to
heap, that particular growth step always allocates fresh and
move/`memcpy`'s the (at most `InlineCapacity`) inline elements across, the
same as `inline_vector`'s relocation logic; once heap-backed, growth
behaves exactly like `vector<T>`.

`reloco::is_trivially_relocatable<sso_vector<T, InlineCapacity>>` is always
`false`, regardless of `T` (see [Trivial relocation](relocatable.md)): a
small instance's internal pointer points into its own embedded buffer, so
relocating the object via `memcpy` would leave that pointer dangling into
the old location -- the same rationale `basic_sso_string` (see
[`basic_sso_string`](#basic_sso_stringcchart-traitst-sso_string-wsso_string))
documents for its own specialization.

## `outline_vector<T>`

`include/reloco/outline_vector.hpp`

Non-owning, growable-up-to-capacity dynamic array over a caller-supplied
byte buffer -- `vector<T>`'s non-owning counterpart, for backing bytes
`reloco` doesn't control (a memory-mapped region, a hardware DMA buffer, an
arena slab the caller manages directly, ...). Unlike every other reloco
vector flavor, `outline_vector<T>` is bound to a `span<std::byte>` exactly
once, at construction, and is afterwards **immovable and non-copyable**:
there is no default constructor, no rebind/reset method, and no move
constructor or move assignment operator either, since there is no
well-defined way to "steal" a borrowed span out from under whoever actually
owns it.

```cpp
alignas(reloco::effective_alignment_v<int>) std::byte buffer[sizeof(int) * 4];
reloco::outline_vector<int> v(reloco::span<std::byte>(buffer));
auto ok = v.try_push_back(1);
ok = v.try_insert_at(0, 0);
assert(v[0] == 0 && v[1] == 1);
// buffer itself is still the caller's to reuse once `v` is destroyed.
```

The bound span's capacity (`storage.size() / sizeof(T)`, computed once at
construction) is fixed for the object's entire lifetime:
`try_reserve`/`try_emplace_back`/`try_push_back`/`try_insert_at`/
`try_resize` fail with `error::capacity_exceeded` once `size() ==
capacity()` (respectively `count > capacity()`), exactly like
`inline_vector<T, Capacity>` -- there is no allocator to grow into.
`storage.data()` must already satisfy `effective_alignment_v<T>`; this is
checked with `RELOCO_ASSERT` (active even when `NDEBUG` is defined) at
construction time, since -- unlike `allocator_ref::allocate` -- there is no
allocator here to request a specific alignment from. Element construction
delegates to `construction_helpers` exactly like `vector<T>`/
`inline_vector<T, Capacity>`, passing `default_allocator()` for any nested
`T` that implements its own fallible-construction protocol.

Element access follows the same checked/`try_*`/`unsafe_*` tri-tier
convention as `vector`/`inline_vector`/`span`/`array`.

There is no `try_create`/`try_allocate`/`try_clone`/`try_clone_at`: binding
a caller-owned span can never itself fail (there is nothing to allocate),
so the plain constructor is sufficient, and a fallible deep copy would need
a *second* caller-owned destination span the type has no way to ask for on
its own.

`reloco::is_trivially_relocatable<outline_vector<T>>` is deliberately *not*
specialized: the primary template's `std::is_trivially_copyable<T>`
fallback already evaluates to `false` (copy is deleted), correctly
reporting that `outline_vector<T>` may neither be moved nor relocated by
any means.

## `vec_deque<T>`

`include/reloco/vec_deque.hpp`

Move-only, allocator-backed double-ended queue backed by a single
contiguous ring buffer -- the fallible, allocator-explicit analogue of
Rust's `std::collections::VecDeque` (not `std::deque`, which uses
fixed-size chunks). Push/pop/insert/erase at either end run in amortized
O(1); random access is O(1).

```cpp
auto d = reloco::vec_deque<int>::try_create();
if (!d)
  return; // d.error() is a reloco::error.
auto ok = d->try_push_back(2);
ok = d->try_push_front(1);
ok = d->try_insert_at(2, 3); // logically [1, 2, 3]
assert((*d)[0] == 1 && (*d)[1] == 2 && (*d)[2] == 3);
```

Construction/cloning mirror `vector<T>`: `try_create(initial_cap = 0)`,
`try_allocate(alloc, initial_cap = 0)`, `try_clone(alloc)`/`try_clone()`,
`try_clone_at(alloc, storage, source)`.

Mutation: `try_reserve`, `try_emplace_front`/`try_push_front`,
`try_emplace_back`/`try_push_back`, `try_pop_front`, `try_pop_back`,
`try_emplace_at`/`try_insert_at` (Rust `VecDeque::insert`), `try_erase_at`
(shortest-shift removal), `try_swap_remove_back`/`try_swap_remove_front`
(O(1) order-breaking removal), `rotate_left`/`rotate_right` (Rust
`VecDeque::rotate_left`/`rotate_right`, O(min(mid, len - mid)), zero
allocations), `truncate`, `clear`, `try_append(vec_deque &&)`.

Access: `operator[]`/`front()`/`back()` (checked tier, assert in bounds),
`try_at()` (returns `reloco::result<...>`), `contains(value)` (Rust
`slice::contains` equivalent), `as_slices()` (returns the up-to-two
contiguous `span<T>` chunks making up the logical range, second span empty
unless the ring buffer has wrapped), `try_make_contiguous()` (unwraps the
ring buffer in place, `head_ == 0`, returning a single `span<T>`).

`reloco::is_trivially_relocatable<vec_deque<T>>` is always `true`
regardless of `T`, for the same reason as `vector<T>`: its handle is just
an `allocator_ref` plus a pointer and three sizes, with no self-reference
into its own storage.

See [Deque containers](deque-containers.md) for the ring-buffer engine
design, wrap-around handling, and how `try_insert_at`/`rotate_left`/
`rotate_right` compose.

## `inline_vec_deque<T, Capacity>`

`include/reloco/inline_vec_deque.hpp`

`vec_deque<T>`'s fixed-capacity, allocator-free counterpart, exactly
mirroring how `inline_vector<T, Capacity>` relates to `vector<T>`:
elements live in an embedded ring buffer sized for exactly `Capacity`
elements, reusing `inline_vector.hpp`'s `detail::inline_vector_storage<T,
Capacity>` byte-buffer helper. `Capacity` must be greater than zero.

```cpp
reloco::inline_vec_deque<int, 4> d;
auto ok = d.try_push_back(2);
ok = d.try_push_front(1);
assert(d[0] == 1 && d[1] == 2);
```

Same mutation/access surface as `vec_deque<T>` (`try_push_front`/
`try_push_back`/`try_insert_at`/`try_erase_at`/`try_swap_remove_back`/
`try_swap_remove_front`/`rotate_left`/`rotate_right`/`as_slices`/
`try_make_contiguous`/`contains`), but every capacity-growing call fails
with `error::capacity_exceeded` once `size() == Capacity` instead of
allocating. `capacity()`/`full()` report the fixed `Capacity`.
`try_clone(alloc)`/`try_clone()`/`try_clone_at(...)` provide fallible deep
copying (there is nothing for `inline_vec_deque` itself to allocate, but a
nested `T` might). `try_to_vec_deque(alloc)`/`try_to_vec_deque()` "upgrade"
to a heap-backed `vec_deque<T>` once `Capacity` is reached, mirroring
`inline_vector<T, Capacity>::try_to_vector()` -- the `const &`-qualified
overload clones every element, the `&&`-qualified overload moves them out
and leaves `*this` empty.

`reloco::is_trivially_relocatable<inline_vec_deque<T, Capacity>>` is
conditional on `is_trivially_relocatable<T>` (unlike `vec_deque<T>`'s
unconditional specialization): its storage is embedded directly in the
object rather than behind a heap pointer.

## `outline_vec_deque<T>`

`include/reloco/outline_vec_deque.hpp`

`vec_deque<T>`'s non-owning counterpart, exactly mirroring how
`outline_vector<T>` relates to `vector<T>`: elements live in a
caller-supplied, caller-owned `span<std::byte>` bound exactly once at
construction; `outline_vec_deque<T>` never allocates, deallocates, or
frees that memory. There is no default constructor, no rebind, and --
like `outline_vector<T>` -- no move constructor/assignment either, since
there is no sound way to steal a borrowed span.

```cpp
alignas(int) std::byte buffer[sizeof(int) * 4];
reloco::outline_vec_deque<int> d(reloco::span<std::byte>(buffer));
```

Growth is capped at `storage.size() / sizeof(T)`, computed once at
construction; beyond that, mutation fails with `error::capacity_exceeded`.
There is no `try_create`/`try_allocate`/`try_clone`/`try_clone_at` (binding
a span can never fail), and no `is_trivially_relocatable` specialization
(the primary template's `std::is_trivially_copyable<T>` fallback already
reports `false` since copy is deleted).

## `sso_vec_deque<T, InlineCapacity>`

`include/reloco/sso_vec_deque.hpp`

`vec_deque<T>`'s small-size-optimized counterpart, exactly mirroring how
`sso_vector<T, InlineCapacity>` relates to `vector<T>`: up to
`InlineCapacity` elements live in an embedded ring buffer; growth beyond
that promotes to an `allocator_ref`-backed heap allocation, unwrapping and
linearizing the inline ring buffer in the process. `InlineCapacity` must
be greater than zero.

```cpp
auto d = reloco::sso_vec_deque<int, 4>::try_create();
```

Construction/cloning mirror `sso_vector<T, InlineCapacity>`:
`try_allocate(alloc, initial_cap = 0)`, `try_create(initial_cap = 0)`,
`try_clone(alloc)`/`try_clone()` (reuses this deque's own allocator),
`try_clone_at(alloc, storage, source)`. `is_inline()` reports whether
`*this` is still using its embedded buffer.

`reloco::is_trivially_relocatable<sso_vec_deque<T, InlineCapacity>>` is
unconditionally `false` regardless of `T`, for the same reason as
`sso_vector<T, InlineCapacity>`: a small instance's data pointer points
into its own embedded buffer.

## `ring_buffer<T>`

`include/reloco/ring_buffer.hpp`

Move-only, allocator-backed, growable circular buffer for byte/POD
streaming I/O: `T` must be `std::is_trivially_copyable`. Unlike
`vec_deque<T>`, the API is built around bulk transfer and zero-copy
framing rather than per-element construction.

```cpp
reloco::ring_buffer<char> rb;
auto ok = rb.try_reserve(64);
std::ignore = rb.try_write(reloco::span<const char>("hello", 5));
char out[5];
std::size_t n = rb.read(reloco::span<char>(out, 5)); // n == 5, consumes
```

Bulk transfer: `try_write(span<const T>)` (lossless), `write_overwrite`
(lossy, evicts oldest), `read(span<T>)` (consuming), `read_slices()`/
`write_slices()` (up to two contiguous spans, for `writev`/`readv`-style
zero-copy I/O), `peek`, `make_contiguous()` (Rust `VecDeque::
make_contiguous`), `transfer_to(dest)` (drains directly into another ring
buffer).

Single-element mutation: `push_back_overwrite`/`push_front_overwrite`
(lossy, never fail), `try_pop_front`/`try_pop_back`, `push_back`
(`std::back_inserter` support).

Access: `operator[]`/`front()`/`back()` (checked tier), `try_at`/
`try_front`/`try_back` (fallible tier), same tri-tier convention as every
other reloco container.

Heterogeneous object I/O: `try_write_object`/`write_object_overwrite`/
`try_write_span` (write a different trivially copyable `U` across
elements of `T`), `try_read_object`/`try_peek_object` (the reverse).

Frame decoding: `try_consume_frame<Header>(validator, processor)` and
`try_peek_frame` (zero-copy, length-prefixed protocol parsing directly
against the buffer, self-healing on corruption), `try_write_frame_evicting`
(write side: evicts complete frames to make room instead of shredding
data), `try_read_frame<Header>(get_total_size)` (linearizes and returns
one contiguous span per frame).

Search: `find(value, offset)`, `find_sequence(seq, offset)`,
`consume_until(predicate)`.

Zero-copy allocation: `allocate_contiguous`/`allocate_slices` (writable
spans) plus `commit(count)`, `try_allocate_object<U>()`,
`align_write_head(alignment)`. `begin_write(limit)` returns a `write_tx`
RAII transaction (`std::move(tx).commit(n)` consumes it; zero-overhead
rollback if never committed).

`reloco::is_trivially_relocatable<ring_buffer<T>>` is always `true`
regardless of `T`: its handle is just an `allocator_ref` plus a pointer
and three sizes.

See [Ring buffers](ring-buffer.md) for the full engine design, the
frame-parsing contract, and how `write_tx` composes.

## `inline_ring_buffer<T, Capacity>`

`include/reloco/ring_buffer.hpp`

`ring_buffer<T>`'s fixed-capacity, allocator-free counterpart: elements
live in an embedded byte array sized for exactly `Capacity` elements.
Unlike `inline_vector`/`inline_vec_deque`, this type **is** copyable
(copy construction/assignment deep-copy via `read_slices()` +
`try_write()`), since `T` is always trivially copyable. Every
growing operation fails with `error::capacity_exceeded` once
`size() == Capacity`. Movable (steals nothing -- copies the inline
elements and resets the source, since storage can't be stolen from an
embedded array).

`reloco::is_trivially_relocatable<inline_ring_buffer<T, Capacity>>` is
conditional on `is_trivially_relocatable<T>`: its storage is embedded
directly in the object.

## `outline_ring_buffer<T>`

`include/reloco/ring_buffer.hpp`

`ring_buffer<T>`'s non-owning counterpart, bound once to a caller-supplied
`span<U>` at construction (cross-casting: `U` need not equal `T`, as long
as the byte length divides evenly). Never copyable or movable -- there is
no sound way to steal a borrowed span. Growth is capped at the bound
span's byte capacity divided by `sizeof(T)`.

```cpp
alignas(char) std::byte buffer[64];
reloco::outline_ring_buffer<char> rb(reloco::span<std::byte>(buffer));
```

## `sso_ring_buffer<T, InlineCapacity>`

`include/reloco/ring_buffer.hpp`

`ring_buffer<T>`'s small-size-optimized counterpart: up to
`InlineCapacity` elements live in an embedded byte array; growth beyond
that promotes to an `allocator_ref`-backed heap allocation, linearizing
the inline data in the process. `is_inline()` reports whether `*this` is
still using its embedded buffer. Not copyable (use `try_clone`), movable
(steals the heap pointer if spilled, else copies inline elements).

`reloco::is_trivially_relocatable<sso_ring_buffer<T, InlineCapacity>>` is
unconditionally `false` regardless of `T`: a small instance's data pointer
points into its own embedded buffer.

## `ring_buffer_ref<T>`

`include/reloco/ring_buffer.hpp`

An independent, copyable cursor over any of the ring buffer flavors above:
takes an immutable borrow of a source buffer's current `data_`/`head_`/
`len_`/`cap_` and copies that state, so calling `consume()`/`read()` on
the reference advances only its own cursor without modifying the source.
Useful for speculative/lookahead frame parsing. Can also wrap raw external
memory directly via its `span<T>`-taking constructors.

```cpp
reloco::ring_buffer<char> rb;
reloco::ring_buffer_ref<char> cursor(rb); // independent snapshot
```

## `spsc_ring_buffer<T>` / `inline_spsc_ring_buffer<T, Capacity>` / `outline_spsc_ring_buffer<T>` / `heap_spsc_ring_buffer<T>`

`include/reloco/atomic_ring_buffer.hpp`

Lock-free, single-producer/single-consumer queue for trivially copyable
`T`, cache-line-split to avoid false sharing between producer and
consumer. Capacity must be a power of two (`inline_spsc_ring_buffer`
`static_assert`s it at compile time; `outline_spsc_ring_buffer` rounds the
bound span's capacity down; `heap_spsc_ring_buffer::try_initialize` rounds
up). Every container in this family is unconditionally non-copyable and
non-movable.

```cpp
reloco::heap_spsc_ring_buffer<int> q;
auto ok = q.try_initialize(16);
std::ignore = q.try_push(42); // producer thread
auto tx = q.begin_read();     // consumer thread
```

Producer API: `write_slices(min_space)`, `commit(count)`,
`try_write(span<const T>)`, `try_push(value)`, `try_write_object<U>`,
`try_emplace<U>` (an unsafe placement-new, marked `RELOCO_UNSAFE`),
`begin_write(min_space)` (returns a `write_tx` that `std::move(tx).commit(n)` consumes).

Consumer API: `read_slices(min_elements)`, `consume(count)`,
`try_read_object<U>`, `try_peek_object<U>`, `try_consume_frame<Header>`
(mirrors `ring_buffer<T>::try_consume_frame`), `read_with(func)`,
`consume_while(predicate)`, `begin_read(min_elements)` (returns a
`read_tx` that `std::move(tx).consume(n)` consumes).

`heap_spsc_ring_buffer<T>` default-constructs inert; call
`try_initialize(capacity)` once before use.

See [Lock-free SPSC ring buffers](atomic-ring-buffer.md) for the full
design writeup, including the demand-driven cache-refresh strategy behind
`write_slices`/`read_slices`.

## `mpmc_queue<T>` / `inline_mpmc_queue<T, Capacity>` / `outline_mpmc_queue<T>` / `heap_mpmc_queue<T>`

`include/reloco/mpmc_queue.hpp`

Bounded, lock-free, multi-producer/multi-consumer FIFO (Vyukov's design).
Elements need a `noexcept` move constructor and destructor. Capacity is a
power of two, at least 2: `inline_mpmc_queue` `static_assert`s it and is
constant-initialized at namespace scope; `outline_mpmc_queue` rounds the
span of `mpmc_queue_cell<T>` down; `heap_mpmc_queue::try_initialize` rounds
up. Non-copyable and non-movable.

```cpp
reloco::inline_mpmc_queue<int, 64> q;
std::ignore = q.try_push(42);  // any thread
auto v = q.try_pop();          // any thread: result<int>
```

`try_push`/`try_emplace` fail with `error::capacity_exceeded`, `try_pop`
with `error::container_empty`; neither ever waits for another thread, so
both are safe from interrupt handlers. Also `capacity()`, `size_approx()`,
`empty_approx()`.

See [Lock-free MPMC queue](mpmc-queue.md) for the algorithm and its
progress guarantees.

## `btree_map<Key, Mapped, Compare, B>` / `btree_set<T, Compare, B>`

`include/reloco/btree_map.hpp`, `include/reloco/btree_set.hpp`

Ordered containers backed by a B-tree: up to `2B - 1` elements per node,
always balanced, few allocations, fast range scans. They have the same API
as `tree_map`/`tree_set`, except:

- elements need a `noexcept` move constructor;
- any insertion or removal invalidates iterators and references;
- `append` is the fallible `try_append`.

A failed `try_insert` changes nothing, and removal never allocates. Nothing
recurses.

```cpp
auto set = reloco::btree_set<std::uint32_t>::try_create();
std::ignore = set->try_insert(7);
for (auto v : set->range(reloco::range_from<std::uint32_t>{5})) { /* ... */ }
```

See [B-tree containers](btree.md).

## `boxed_slice<T>`

`include/reloco/boxed_slice.hpp`

Fixed-size, allocator-backed owned array with no spare capacity, matching
Rust's `Box<[T]>`. The allocation-free-of-slack counterpart to `vector<T>`:
once constructed, `boxed_slice<T>` can never grow/shrink and holds exactly
`size()` elements, so it never wastes capacity headroom and is one word
smaller than `vector<T>` (no separate capacity field). Move-only, with the
same checked/`try_*`/`unsafe_*` tri-tier element access as every other
reloco container.

```cpp
auto bs = reloco::boxed_slice<int>::try_create(4, 0); // 4 elements, all 0
```

Construct via `try_allocate`/`try_create` (default-constructs every
element), their `(count, value)` overloads (copy-constructs `value` into
every element), or `try_from_vector(vector<T> &&)` (Rust's
`Vec::into_boxed_slice`), which moves an already-built `vector<T>`'s
elements into a freshly, exactly-sized allocation and drops any spare
capacity it was holding.

## `binary_heap<T, Compare = std::less<T>>`

`include/reloco/binary_heap.hpp`

Allocator-backed priority queue matching Rust's
`std::collections::BinaryHeap<T>`: a thin wrapper around `vector<T>`
maintaining the standard binary heap invariant via `<algorithm>`'s
`push_heap`/`pop_heap`/`make_heap`/`sort_heap`. With the default
`Compare = std::less<T>` it's a max-heap (`try_pop()`/`peek()` return the
greatest element first, matching both `std::priority_queue` and Rust's
`BinaryHeap` defaults); pass `std::greater<T>` for a min-heap.

```cpp
auto heap = reloco::binary_heap<int>::try_create();
heap.value().try_push(5);
heap.value().try_push(9);
assert(heap.value().peek() == 9);
auto top = heap.value().try_pop(); // 9, restoring the heap invariant
```

`try_push(value)` inserts and restores the invariant; `try_pop()` removes
and returns the top element, failing with `error::container_empty` when
empty; `peek()`/`try_peek()` are the checked/fallible tier for reading the
top without removing it. `into_sorted_vec()` consumes the heap and returns
its elements as a `vector<T>` in ascending order. Iteration
(`begin()`/`end()`) walks unspecified heap order, not sorted order,
matching Rust's `BinaryHeap::iter()`, and is `const`-only since mutating an
element in place could silently break the invariant.

`try_peek_mut()` returns a guard over the top element that may be changed
freely; the element sinks to its place when the guard ends, and
`std::move(guard).pop()` removes it instead (Rust's `PeekMut`). Also
`from_vec`, `into_vec`, `as_slice`, `retain`, `try_append(std::move(other))`,
`try_drain()` (eager: returns the elements as a vector) and
`try_shrink_to_fit()`.

## `digraph`

`include/reloco/digraph.hpp`

Allocator-backed directed graph over dense `std::size_t` node indices,
purpose-built for lock-order/witness-style dependency tracking (see
FreeBSD's `witness(4)` and Linux's `lockdep`): nodes are allocated in order
by `try_add_node()` (identified by the index it returns), and
`try_add_edge(from, to)` records a directed edge `from -> to` only if doing
so does not close a cycle -- if `to` can already reach `from`, the new edge
would create one (in witness/lockdep terms, a lock-order inversion that
could deadlock), so it is rejected with `error::deadlock` and the graph is
left unchanged.

```cpp
auto g_res = reloco::digraph::try_create();
reloco::digraph g = std::move(g_res.value());
auto a = g.try_add_node().value(); // lock class A
auto b = g.try_add_node().value(); // lock class B
auto c = g.try_add_node().value(); // lock class C
g.try_add_edge(a, b); // "A observed locked before B"
g.try_add_edge(b, c); // "B observed locked before C"

auto rejected = g.try_add_edge(c, a); // would close A -> B -> C -> A
assert(rejected.error() == reloco::error::deadlock);
auto cycle = g.try_find_path(a, c); // {a, b, c}, useful for a diagnostic
```

`try_add_edge` fails with `error::out_of_bounds` if either node does not
exist, and with `error::deadlock` for a self-loop (`from == to`) or a
cycle-closing edge; adding an already-present edge succeeds without
duplicating it. `has_edge`/`try_remove_edge` query/retract a single edge;
nodes are never removed (matching lock-class identifiers, which persist
for the registering subsystem's lifetime). `try_is_reachable(from, to)`
and `try_find_path(from, to)` (shortest node sequence, or
`error::not_found`) answer reachability queries -- typically used after a
`try_add_edge` rejection, as `try_find_path(to, from)`, to recover the
existing path that together with the rejected edge forms the cycle.
`try_clone`/`try_clone(alloc)` deep-copy every node's adjacency list.

Every traversal is iterative (an explicit worklist `vector<size_type>`,
never recursion), so `digraph` stays safe to use from a kernel/freestanding
build (`RELOCO_KERNEL`) with a bounded stack. There is deliberately no
generic weighted-shortest-path/traversal-algorithm layer: reloco never uses
floating point, so this module stays scoped to what integer-weighted,
allocator-fallible reachability queries can express.

## `flat_set<T, Compare = std::less<T>>`

`include/reloco/flat_set.hpp`

Sorted, unique-element set backed directly by a `vector<T>`: a contiguous,
`std::lower_bound`-searched array kept in ascending `Compare` order rather
than a node-based tree. `try_insert`/`try_remove` are the only mutators and
return `reloco::result<...>`; `contains`/`try_find` do not allocate or
mutate. `begin()`/`end()`/`cbegin()`/`cend()` are read-only (mutating
through an iterator would break the sort invariant).

`try_reserve(n)` pre-allocates room for `n` elements so a bulk load does
not reallocate repeatedly (fixed-capacity `inline_flat_set` fails with
`error::capacity_exceeded` if `n` is too large); `shrink_to_fit()` returns
unused capacity afterwards. Both are available on every flat container.

```cpp
auto s = reloco::flat_set<int>::try_create();
if (!s)
  return;
auto ok = s->try_insert(2);
ok = s->try_insert(1);
assert(s->contains(1) && s->contains(2));
```

`reloco::flat_set<T, Compare>` is trivially relocatable exactly when
`Compare` is (see [Trivial relocation](relocatable.md)): it wraps a
`vector<T>`, which is unconditionally relocatable regardless of `T`, so
only the (usually stateless, hence trivially relocatable) `Compare`
matters. It has `container_ref_traits`/`collection_view_traits` adapters
(see below): as an associative `mutable_container_ref` source
(`key_type == element_type == T`), and as a read-only
(`collection_view_traits::is_mutable == false`) collection view, since
mutating an element in place could break the sort order.

## `flat_map<Key, Mapped, Compare = std::less<Key>>`

`include/reloco/flat_map.hpp`

Sorted, unique-key map backed directly by a `vector<std::pair<Key,
Mapped>>`: `flat_set`'s key/value counterpart, kept in ascending `Compare`
order over `.first` rather than a node-based tree. `flat_set` and
`flat_map` share a common base, `detail::flat_container_base<Storage,
Compare, KeyOf>` (`include/reloco/detail/flat_container_base.hpp`), which
implements insertion, removal, lookup, iteration, and cloning once for
both `vector`- and `inline_vector`-backed storage; `flat_map` only adds the
key/value-specific surface described below.

```cpp
auto m = reloco::flat_map<int, std::string>::try_create();
if (!m)
  return;
auto ok = m->try_insert(2, "two");
ok = m->try_insert(1, "one");
auto found = m->try_at(1);
assert(found && *found == "one");
```

`try_insert(Key key, Mapped mapped)` is a fallible-insertion convenience
that fails with `error::already_exists` if `key` is already present, or
propagates the underlying storage's allocation failure; `try_at(const
K &key)` (mutable and `const`-qualified overloads) looks up `key` and
returns a reference to just the mapped value on success or
`error::not_found` otherwise. Mutating the mapped value through the
mutable `try_at` overload is always safe: unlike mutating a key, it cannot
break the sort invariant. There is deliberately no `operator[]`: unlike
`std::map`, reloco has no way to silently insert a default-constructed
value on a missing key without either allocating fallibly or aborting, both
of which conflict with the library's explicit-fallibility design — use
`try_insert`/`try_at` instead.

`reloco::flat_map<Key, Mapped, Compare>` is trivially relocatable exactly
when `Compare` is, for the same reason as `flat_set`. It has
`container_ref_traits`/`collection_view_traits` adapters: as an
associative `mutable_container_ref` source (`key_type == Key`,
`element_type == Mapped`), and as a read-only
(`collection_view_traits::is_mutable == false`) collection view of
`(Key, Mapped)` pairs.

## `inline_flat_set<T, Capacity, Compare = std::less<T>>`

`include/reloco/inline_flat_set.hpp`

`flat_set`'s allocation-free counterpart: a sorted, unique-element set
backed directly by an `inline_vector<T, Capacity>` instead of a `vector<T>`,
built on the same `detail::flat_container_base` shared with `flat_set`.
There is no `try_allocate`/`try_create` factory to reserve extra capacity
with (`Capacity` itself is the fixed reserved capacity, fixed at compile
time) — only a default constructor is available, and `try_insert` fails
with `error::capacity_exceeded` once `size() == Capacity`. Everything else
(`try_insert`, `try_remove`, `contains`, `try_find`, `clear`, iteration,
`try_clone(alloc)` / `try_clone()`) behaves exactly like `flat_set`.

```cpp
reloco::inline_flat_set<int, 4> s;
auto ok = s.try_insert(2);
ok = s.try_insert(1);
assert(s.contains(1) && s.contains(2));
```

`reloco::is_trivially_relocatable<inline_flat_set<T, Capacity, Compare>>`
is conditional on **both** `is_trivially_relocatable_v<T>` and
`is_trivially_relocatable_v<Compare>` (unlike `flat_set`, whose `vector<T>`
storage is unconditionally relocatable, `inline_flat_set`'s
`inline_vector<T, Capacity>` storage embeds `T` directly, so its
relocatability already depends on `T` — see `inline_vector<T, Capacity>`
above). It has the same `container_ref_traits`/`collection_view_traits`
adapters as `flat_set`.

Like `inline_vector`, `inline_flat_set<T, Capacity, Compare>` can be
"upgraded" to a heap-backed `flat_set<T, Compare>` via `try_to_flat_set`,
for callers that reach the fixed `Capacity` but need to keep growing:

| Function | Behavior |
|---|---|
| `try_to_flat_set(allocator_ref alloc) const &` / `try_to_flat_set() const &` | Clones every element into a new `flat_set<T, Compare>`, leaving `*this` untouched |
| `try_to_flat_set(allocator_ref alloc) &&` / `try_to_flat_set() &&` | Moves every element out into a new `flat_set<T, Compare>`, consuming `*this` (left empty either way) |

## `inline_flat_map<Key, Mapped, Capacity, Compare = std::less<Key>>`

`include/reloco/inline_flat_map.hpp`

`flat_map`'s allocation-free counterpart: a sorted, unique-key map backed
directly by an `inline_vector<std::pair<Key, Mapped>, Capacity>`. As with
`inline_flat_set`, there is no allocator-taking factory (only a default
constructor), and `try_insert`/`try_insert_at` fail with
`error::capacity_exceeded` once `size() == Capacity`. Otherwise it exposes
the same `try_insert(key, mapped)`/`try_at(key)` surface as `flat_map`
(including the same rationale for omitting `operator[]`).

```cpp
reloco::inline_flat_map<int, std::string, 4> m;
auto ok = m.try_insert(1, "one");
auto found = m.try_at(1);
assert(found && *found == "one");
```

`reloco::is_trivially_relocatable<inline_flat_map<Key, Mapped, Capacity,
Compare>>` is conditional on `is_trivially_relocatable_v<Key>`,
`is_trivially_relocatable_v<Mapped>`, **and**
`is_trivially_relocatable_v<Compare>` all holding, for the same
embedded-storage reason as `inline_flat_set`. It has the same
`container_ref_traits`/`collection_view_traits` adapters as `flat_map`.

Like `inline_flat_set`, `inline_flat_map<Key, Mapped, Capacity, Compare>`
can be "upgraded" to a heap-backed `flat_map<Key, Mapped, Compare>` via
`try_to_flat_map`, mirroring `inline_vector::try_to_vector`'s dual
clone/consume tiers:

| Function | Behavior |
|---|---|
| `try_to_flat_map(allocator_ref alloc) const &` / `try_to_flat_map() const &` | Clones every (key, mapped) entry into a new `flat_map<Key, Mapped, Compare>`, leaving `*this` untouched |
| `try_to_flat_map(allocator_ref alloc) &&` / `try_to_flat_map() &&` | Moves every (key, mapped) entry out into a new `flat_map<Key, Mapped, Compare>`, consuming `*this` (left empty either way) |

## `tree_set<T, Compare = std::less<T>>`

`include/reloco/tree_set.hpp`

Sorted, unique-element set backed by an allocator-managed, unbalanced
binary search tree (`detail::tree_base<T, Compare, KeyOf>`,
`include/reloco/detail/tree_base.hpp`) rather than `flat_set`'s contiguous
`vector<T>`: every element lives in its own single-allocation node, so
insertion/removal never shifts other elements and never invalidates
references to elements that are not themselves removed — the trade-off is
`O(log n)` average (`O(n)` worst case, since it is unbalanced)
insert/find/remove instead of `flat_set`'s cache-friendly `O(n)`
insert/`O(log n)` binary-search find. See [Tree containers](
tree-containers.md) for the node layout and engine design.

```cpp
auto s = reloco::tree_set<int>::try_create();
if (!s)
  return;
auto ok = s->try_insert(2);
ok = s->try_insert(1);
assert(s->contains(1) && s->contains(2));
```

`reloco::tree_set<T, Compare>` is trivially relocatable exactly when
`Compare` is: the container's own members (a node pointer, a size, and an
`allocator_ref`) never point into `*this`, so relocating its bytes is
always safe regardless of `T` — every element lives in a separately
allocated node untouched by a byte-copy of the container object itself.
It has a `container_ref_traits` adapter (associative
`mutable_container_ref` source, `key_type == element_type == T`), but no
`collection_view_traits` adapter: unlike `flat_set`, a tree has no `O(1)`
`at(index)`/`data()` to offer.

Because the tree is always kept in ascending `Compare` order, `tree_set`
also exposes Rust `BTreeSet`-flavored `try_first`/`try_last`/
`try_pop_first`/`try_pop_last`, `retain`, `append`, and `is_subset`/
`is_superset`/`is_disjoint` — see [Tree containers](tree-containers.md#rust-btreesetbtreemap-flavored-api-surface)
for the full table.

## Map views shared by every map

`map`, `flat_map`, `btree_map` and `flat_hash_map` all have Rust's
`keys()` and `values()` (views that iterate the map in place),
`contains_key`, `try_get_key_value(key)` (the stored key and the value) and
`try_entry_or_default(key)`. `flat_hash_map::get_disjoint_mut(array<K, N>)`
returns `N` mutable references at once (`nullopt` for an absent key). It traps
when two keys name the same entry, as Rust panics.

## `tree_map<Key, Mapped, Compare = std::less<Key>>`

`include/reloco/tree_map.hpp`

`tree_set`'s key/value counterpart: a sorted, unique-key map backed by the
same `detail::tree_base` engine over `std::pair<Key, Mapped>` nodes.
Exposes the same `try_insert(key, mapped)`/`try_at(key)` (mutable and
`const` overloads) surface as `flat_map`, plus the Rust-`entry`-flavored
`try_entry_or_insert`/`try_entry_or_insert_with`/`try_entry_and_modify`; it
also has no `operator[]`, for the same fallibility rationale as `flat_map`.

```cpp
auto m = reloco::tree_map<int, std::string>::try_create();
if (!m)
  return;
auto ok = m->try_insert(2, "two");
ok = m->try_insert(1, "one");
auto found = m->try_at(1);
assert(found && *found == "one");
```

`reloco::tree_map<Key, Mapped, Compare>` is trivially relocatable exactly
when `Compare` is, for the same reason as `tree_set`. It has a
`container_ref_traits` adapter (associative `mutable_container_ref`
source, `key_type == Key`, `element_type == Mapped`), but no
`collection_view_traits` adapter, for the same reason as `tree_set`.

Because the tree is always kept in ascending `Compare` order over `Key`,
`tree_map` also exposes Rust `BTreeMap`-flavored `try_first_key_value`/
`try_last_key_value`/`try_pop_first`/`try_pop_last`, `retain(pred)` (where
`pred` takes `(const Key &, Mapped &)`), `append`, `lower_bound`/`upper_bound`,
`range`/`range_mut` (Rust `BTreeMap::range`, taking any [`range`](range.md)
type) and `into_keys`/`into_values` — see [Tree
containers](tree-containers.md#rust-btreesetbtreemap-flavored-api-surface)
for the full table.

## `flat_hash_set<T, Hash = std::hash<T>, KeyEqual = std::equal_to<T>>`

`include/reloco/flat_hash_set.hpp`

Unordered, unique-element set backed by an open-addressing, linear-probing
hash table over a single `vector<optional<T>>` (`detail::flat_hash_base<T,
Hash, KeyEqual, KeyOf>`, `include/reloco/detail/flat_hash_base.hpp`),
matching Rust's `HashSet<T>`. Unlike `tree_set` (ordered by `Compare`,
node-based storage), iteration order is unspecified and depends on hash
values and insertion/removal history, but lookup/insert/remove are `O(1)`
average case instead of `O(log n)`. See [Flat hash containers](
flat-hash-containers.md) for the storage/deletion/growth design.

```cpp
auto s = reloco::flat_hash_set<int>::try_create();
if (!s)
  return;
auto ok = s->try_insert(2);
ok = s->try_insert(1);
assert(s->contains(1) && s->contains(2));
```

`reloco::flat_hash_set<T, Hash, KeyEqual>` is trivially relocatable exactly
when both `Hash` and `KeyEqual` are: its own members (a `vector<optional<
T>>`, a size, a mask, and `Hash`/`KeyEqual` themselves) are trivially
relocatable regardless of `T`, since `vector<U>` is unconditionally
trivially relocatable for any `U`. It has a `container_ref_traits` adapter
(associative `mutable_container_ref` source, `key_type == element_type ==
T`), but no `collection_view_traits` adapter: like a tree, a hash table has
no `O(1)` `at(index)`/`data()` to offer (elements are not laid out in
insertion order).

`flat_hash_set` also exposes `try_take` (Rust `HashSet::take` equivalent:
removes and returns the matching element), `retain`, and `is_subset`/
`is_superset`/`is_disjoint` — see [Flat hash containers](
flat-hash-containers.md#rust-hashsethashmap-flavored-api-surface) for the
full table.

## `flat_hash_map<Key, Mapped, Hash = std::hash<Key>, KeyEqual = std::equal_to<Key>>`

`include/reloco/flat_hash_map.hpp`

`flat_hash_set`'s key/value counterpart: an unordered, unique-key map
backed by the same `detail::flat_hash_base` engine over `std::pair<Key,
Mapped>` slots, matching Rust's `HashMap<K, V>`. Exposes the same
`try_insert(key, mapped)`/`try_at(key)` (mutable and `const` overloads)
surface as `tree_map`/`flat_map`, plus the Rust-`entry`-flavored
`try_entry_or_insert`/`try_entry_or_insert_with`/`try_entry_and_modify` and
`try_remove_entry` (Rust `HashMap::remove_entry` equivalent); it also has
no `operator[]`, for the same fallibility rationale as `flat_map`/
`tree_map`.

```cpp
auto m = reloco::flat_hash_map<int, std::string>::try_create();
if (!m)
  return;
auto ok = m->try_insert(2, "two");
ok = m->try_insert(1, "one");
auto found = m->try_at(1);
assert(found && *found == "one");
```

`reloco::flat_hash_map<Key, Mapped, Hash, KeyEqual>` is trivially
relocatable exactly when both `Hash` and `KeyEqual` are, for the same
reason as `flat_hash_set`. It has a `container_ref_traits` adapter
(associative `mutable_container_ref` source, `key_type == Key`,
`element_type == Mapped`), but no `collection_view_traits` adapter, for
the same reason as `flat_hash_set`.

## `lru_cache<Key, Mapped, Hash = std::hash<Key>, KeyEqual = std::equal_to<Key>>`

`include/reloco/lru_cache.hpp`

A fixed-capacity, unique-key cache that evicts its least-recently-used
entry once full, matching Rust's de-facto `lru` crate's `LruCache<K, V>`.
Built from a stable-index `vector<optional<node>>` slab (each node holding
one `Key`/`Mapped` pair plus intrusive `prev`/`next` list links) and a
`flat_hash_map<Key, size_type>` index for O(1) average-case lookup;
unlike `flat_hash_map`'s own backward-shift deletion, removal here never
relocates other live entries, since the intrusive list's indices must stay
stable.

- `try_put(key, value)` — inserts, or overwrites+promotes if @p key is
  already present; evicts the current LRU entry first if already at
  `capacity()`, matching `LruCache::put`.
- `try_get(key)` — looks up and promotes to most-recently-used, matching
  `LruCache::get_mut`.
- `try_peek(key)` / `try_peek_mut(key)` — look up without promoting,
  matching `LruCache::peek`/`::peek_mut`.
- `contains(key)` — never promotes, matching `LruCache::contains`.
- `try_remove(key)` — removes and returns the value, matching
  `LruCache::pop`.
- `begin()`/`end()` — a `const_iterator` walking every entry from most- to
  least-recently-used, matching `LruCache::iter()`.

```cpp
auto cache_res = reloco::lru_cache<int, reloco::string>::try_create(2);
if (!cache_res)
  return;
auto &cache = *cache_res;
std::ignore = cache.try_put(1, reloco::string("one"));
std::ignore = cache.try_put(2, reloco::string("two"));
std::ignore = cache.try_get(1);           // promotes 1 -- 2 is now LRU
std::ignore = cache.try_put(3, reloco::string("three")); // evicts 2
assert(!cache.contains(2));
assert(cache.contains(1) && cache.contains(3));
```

Capacity is fixed at `try_create(capacity, alloc)` and never grows: once
allocated, every subsequent `try_put`/`try_get`/`try_peek`/`try_remove`
call is itself allocation-free. Because the intrusive list needs a `Key`
to evict the tail's index entry, and the index needs its own owned `Key`
for hashing, **`Key` must be copy-constructible** (`Mapped` need not be —
it is only ever moved); this is the one place `lru_cache` asks more of
`Key` than the rest of reloco's containers.

`reloco::lru_cache<Key, Mapped, Hash, KeyEqual>` is trivially relocatable
exactly when both `Hash` and `KeyEqual` are, for the same reason as
`flat_hash_map`.

`flat_hash_map` also exposes `retain(pred)` (where `pred` takes `(const
Key &, Mapped &)`) — see [Flat hash containers](
flat-hash-containers.md#rust-hashsethashmap-flavored-api-surface) for the
full table.

## `intrusive_hash_hook<T>` / `intrusive_hash_table<T, Hook, KeyOf, Hash = std::hash<Key>, KeyEqual = std::equal_to<Key>>`

`include/reloco/intrusive_hash_table.hpp`

A unique-key hash table that never allocates -- the odd one out among
reloco's map/set family, matching Linux's `hlist_head`/`hlist_node`
(`<linux/list.h>`) or Boost.Intrusive's `unordered_set` rather than any
other reloco container. Every other map/set *owns* its element storage;
`intrusive_hash_table` owns nothing at all, which is the point: it is
meant for code that must run before an allocator subsystem is up (early
kernel boot, an interrupt handler, a porting layer's own internals --
see `include/reloco/detail/porting/README.md`). Nodes are ordinary caller-owned objects
(`static`, stack, a caller-managed pool) that embed an
`intrusive_hash_hook<T>` as a *named member* (not a CRTP base, so one
object type can carry independent hooks for several different tables):

```cpp
struct my_node {
  int key;
  reloco::intrusive_hash_hook<my_node> hook;
};
struct my_node_key_of {
  const int &operator()(const my_node &n) const noexcept { return n.key; }
};
using my_table = reloco::intrusive_hash_table<my_node, &my_node::hook, my_node_key_of>;

std::array<my_node *, 16> buckets{};
auto table_res = my_table::try_create(reloco::span<my_node *>(buckets.data(), buckets.size()));
if (!table_res)
  return;
auto &table = *table_res;

my_node a{1, {}};
std::ignore = table.try_insert(a);
assert(table.contains(1));
table.remove(a); // O(1): no hashing/bucket-chain walk needed
```

- `try_create(buckets)` — adopts a caller-owned `span<T *>` bucket array
  (zeroing every slot), failing with `error::invalid_argument` if empty.
- `try_insert(node)` — fails with `error::already_exists` on a duplicate
  key; `RELOCO_ASSERT`s @p node is not already linked into *this* or any
  other table.
- `try_find(key)` / `contains(key)` — hash+walk one bucket chain, same
  asymptotic cost as `flat_hash_map`.
- `try_remove(key)` — hashes+walks to find the node, then unlinks it.
- `remove(node)` — O(1) unlink given a node reference already in hand
  (matching Linux's `hlist_del`), via the hook's own `pprev` link -- no
  hashing or bucket-chain walk. Prefer this over `try_remove(key)`
  whenever the caller already has the node (e.g. from a prior
  `try_find`).
- `rehash(new_buckets)` — the caller-driven growth protocol (see below).
- `suggest_bucket_count_for_insert(n, min_buckets, max_buckets,
  elements_per_bucket = 1)` / `suggest_bucket_count_for_remove(n,
  min_buckets, max_buckets, elements_per_bucket = 1)` — purely advisory
  sizing hints for the caller's *next* `rehash()`: target an average
  chain length of `elements_per_bucket` at the projected `size() + n`
  (insert) or `size() - min(n, size())` (remove), clamped to the
  inclusive `[min_buckets, max_buckets]` range the caller considers
  sensible for their platform. Raising `elements_per_bucket` above `1`
  trades bucket-array size for longer chains -- e.g. 100 projected
  elements only need 25 buckets at `elements_per_bucket == 4` rather
  than 100 at the default `1`. Never touch the table or allocate --
  `intrusive_hash_table` cannot pick that range itself, since it never
  owns its own bucket storage; the result is never rounded to a power of
  two either, since `index_for` uses plain modulo, not a power-of-two
  mask, so any bucket count works. Both always compute the tight,
  path-independent linear fit described above; for an *amortized* growth
  curve instead (fewer rehashes overall, at the cost of some slack in
  the bucket array) see `bucket_growth.hpp`'s standalone
  `linear`/`doubling_then_ratio`/`fixed_ratio`/`sqrt_curve` strategies,
  callable directly against `bucket_count()`/`size()` independently of
  these two convenience methods.
- `clear()` — unlinks every node and zeroes every bucket;
  `bucket_count()` is unchanged.
- `begin()`/`end()`/`cbegin()`/`cend()` — forward iteration over every
  currently linked node (order unspecified, like every other reloco hash
  container), plus `iterator_to(node)` (rehashes @p node's key to locate
  its bucket, `RELOCO_ASSERT`ing it is linked) and `erase(iterator)`
  (O(1) unlink, returning an iterator to the following node, matching
  `std::list::erase`). This is exactly the `begin()`/`end()`/
  `erase(iterator)` surface `extract_if_iterator`/`isolated_node_tx`
  (`intrusive_iteration.hpp`) need from a `Container`, so
  `intrusive_hash_table` is usable with `extract_if()` the same way
  `boost::intrusive::list` is.

Growing the bucket array is a two-step, caller-driven protocol rather
than something `try_insert` ever does on its own: the caller allocates a
*new*, larger `span<T *>` however it likes -- critically, **without**
holding whatever lock guards concurrent access to the table, since
allocation may be slow/contended -- then calls `rehash(new_buckets)`,
which re-threads every currently linked node into the new array. Only
that O(n) relinking pass needs to happen while holding the lock:

```cpp
auto new_storage = allocate_bucket_array(old_bucket_count * 2); // outside the lock
{
  auto guard = table_mutex.lock(); // held only for the relink below
  std::ignore = table.rehash(reloco::span<my_node *>(new_storage, new_count));
} // old bucket array (now unreferenced) may be freed here
```

`rehash` itself never allocates either. Nothing in this file ever calls
an allocator, at any point.

`size()`/`empty()`/`bucket_count()`/`load_factor_permille()`/
`contains()`/const `try_find()` are all blocked on rvalue `*this` (a
dangling-reference footgun, since the table is a non-owning `RELOCO_POINTER`
view), and `try_insert`/`remove` explicitly reject rvalue node arguments
too, matching the library-wide rvalue-safety convention (see [Lifetime
and safety annotation macros](#lifetime-and-safety-annotation-macros)).

`load_factor_permille()` reports load as parts-per-thousand (e.g. `1500`
for an average chain length of `1.5`) rather than a `float` -- like every
other reloco diagnostic accessor, it is integer-only, since kernel/
bare-metal code (this file's whole reason to exist) frequently cannot use
the FPU at all without extra save/restore ceremony.

Unlike every other reloco container, `intrusive_hash_table` has no
`try_clone`: cloning would require deciding where the clone's nodes live,
which is exactly the decision this whole file exists to leave to the
caller.

## `intrusive_rbtree_hook<T>` / `intrusive_rbtree<T, Hook, KeyOf, Compare = std::less<Key>>`

`include/reloco/intrusive_rbtree.hpp`

The ordered counterpart to `intrusive_hash_table`: a unique-key red-black
tree that never allocates, matching Linux's `struct rb_node`
(`<linux/rbtree.h>`) or Boost.Intrusive's `set`. Classic CLRS red-black
balancing (`parent`/`left`/`right` links plus one `red` bool per node, no
sentinel "nil" node -- `nullptr` is treated as black throughout, the
null-aware style Linux's `rbtree.c` uses instead of a shared mutable
sentinel, which a header-only design has no good place to keep anyway).
Worst-case height stays `O(log n)` by construction, unlike
`detail::tree_base`'s deliberately unbalanced BST. Nodes embed an
`intrusive_rbtree_hook<T>` as a named member (not a CRTP base):

```cpp
struct my_node {
  int key;
  reloco::intrusive_rbtree_hook<my_node> hook;
};
struct my_node_key_of {
  const int &operator()(const my_node &n) const noexcept { return n.key; }
};
using my_tree = reloco::intrusive_rbtree<my_node, &my_node::hook, my_node_key_of>;

my_tree tree;
my_node a{1, {}};
std::ignore = tree.try_insert(a);
assert(tree.contains(1));
tree.remove(a); // no re-walk needed, node already in hand
```

- `try_insert(node)` — fails with `error::already_exists` on a duplicate
  key; `RELOCO_ASSERT`s @p node is not already linked into *this* or any
  other tree.
- `try_find(key)` / `contains(key)` — `O(log n)` walk from the root, same
  asymptotic cost as `tree_set`/`tree_map`.
- `try_remove(key)` — walks to find the node, then unlinks+rebalances it.
- `remove(node)` — unlinks+rebalances a node reference already in hand (no
  re-walk needed to *locate* it, unlike `try_remove(key)`).
- `try_first()`/`try_last()`/`try_pop_first()`/`try_pop_last()` — Rust
  `BTreeSet`-flavored smallest/greatest accessors, matching
  `detail::tree_base`'s own.
- `begin()`/`end()`/`iterator_to(node)`/`erase(iterator)`/`erase(first,
  last)` — ascending `Compare`-order iteration; exactly the surface
  `extract_if_iterator`/`isolated_node_tx` (`intrusive_iteration.hpp`)
  needs from a `Container`, so `intrusive_rbtree` is usable with
  `extract_if()` the same way `intrusive_hash_table` is. The range form
  matches `std::set::erase(first, last)`, unlinking every node in
  `[first, last)` one at a time and returning @p last.
- `lower_bound(key)`/`upper_bound(key)`/`bounded_range(lo, hi,
  left_closed = true, right_closed = false)` — `std::set`/
  `boost::intrusive::set`-flavored ordered range queries, plain
  `O(log n)` walks that never restructure the tree. `bounded_range`
  defaults to the half-open `[lo, hi)` convention.
- `find_containing(addr, end_of)` / `find_overlap(lo, hi, end_of)` /
  `find_gap(min_size, lo, hi, end_of)` — address-space/VM-subsystem
  helpers that treat each node's `KeyOf{}` key as the start of a `[start,
  end_of(node))` range (`end_of` is any `key_type(const T &)`-callable
  supplying the end). **Require every node's range to be non-overlapping
  and sorted by start** — true by construction for a VMA/address-space
  tree, where live mappings can never overlap — which is what lets
  `find_containing`/`find_overlap` stay plain `O(log n)` walks (no
  per-subtree max-end augmentation needed, unlike a general overlapping-
  interval tree) and lets `find_gap` do an `O(k)` first-fit linear scan
  for the first free span of at least `min_size` within `[lo, hi)`.
  `find_containing` is Linux's `find_vma()`/FreeBSD's
  `vm_map_lookup_entry()`; `find_gap` is the `mmap`/
  `get_unmapped_area`/`vm_map_findspace` free-space-search primitive.
  None of the three restructure the tree.
- `erase_and_dispose(iterator, disposer)` / `erase_and_dispose(first,
  last, disposer)` / `remove_and_dispose(node, disposer)` /
  `try_remove_and_dispose(key, disposer)` / `clear_and_dispose(disposer)`
  — `boost::intrusive::set`-flavored removal that also invokes a
  caller-supplied `void(T &)` `disposer` on each removed node (e.g. to
  return its storage to a pool); `clear()` is `clear_and_dispose` with a
  no-op disposer.
- `clear()` — unlinks every node, `O(n)` iterative (no recursion, so a
  degenerate/huge tree cannot blow the call stack).
- `splice(source, first, last)` / `splice(source)` — moves every node in
  `[first, last)` (or the whole `source` tree, for the no-range overload)
  out of another tree of the *same* concrete type and into `*this`, one
  `try_insert` at a time; a source node whose key already exists in
  `*this` is left untouched in `source` (`std::map::merge` semantics).
  Returns the count of nodes actually moved.
- `splice_replace(source, first, last, disposer)` /
  `splice_replace(source, disposer)` — same move, but on a key conflict
  the *existing node already in `*this`* is unlinked and passed to
  `disposer` so the incoming `source` node can always take its place;
  every node in the range always leaves `source`.
- `splice_discard(source, first, last, disposer)` /
  `splice_discard(source, disposer)` — same move, but on a key conflict
  the *source* node is unlinked and passed to `disposer` instead,
  leaving `*this`'s existing node untouched.
  All three require `&source != this` (`RELOCO_ASSERT`-checked) and walk
  the range node-by-node rather than relinking whole subtrees, since
  every moved node needs a real `try_insert` to stay correctly balanced.

Like `intrusive_hash_table`, every accessor is blocked on rvalue `*this`
(a dangling-reference footgun, since the tree is a non-owning
`RELOCO_POINTER` view), and has no `try_clone` -- cloning would require
deciding where the clone's nodes live, exactly the decision this whole
file exists to leave to the caller. Everything above except
`try_insert`/the red-black fixups is implemented once, in the
balancing-agnostic CRTP base `detail::intrusive_bst_base`
(`detail/intrusive_bst_base.hpp`) shared with `intrusive_splay_tree`
below -- an implementation detail, not part of the public API.

## `intrusive_splay_tree_hook<T>` / `intrusive_splay_tree<T, Hook, KeyOf, Compare = std::less<Key>>`

`include/reloco/intrusive_splay_tree.hpp`

A self-adjusting, non-allocating, unique-key binary search tree -- the
splay-tree counterpart to `intrusive_rbtree`, matching FreeBSD's `SPLAY_*`
macros (`sys/sys/tree.h`) or Boost.Intrusive's `splaytree`/`splay_set`.
Same hook-based, caller-owned-node shape as `intrusive_rbtree`, but
`intrusive_splay_tree_hook<T>` carries no color/balance metadata at all
(only `parent`/`left`/`right`) -- instead, every successful access
(`try_find`, `try_insert`, `remove`) *splays* the node up to the root via
Sleator-Tarjan bottom-up rotations, giving an amortized `O(log n)` bound
across any sequence of operations (the Balance Theorem) in exchange for
working-set locality, with a single worst-case access still possibly
`O(n)` -- unlike `intrusive_rbtree`'s strict per-operation worst case.

```cpp
using my_tree = reloco::intrusive_splay_tree<my_node, &my_node::hook, my_node_key_of>;
```

- Because splaying restructures the tree on every successful (or
  unsuccessful) search, the non-`const` (`&`-qualified) `try_find`/
  `try_first`/`try_last`/`remove` splay, unlike every other reloco
  associative container's `try_find`. `contains(key)` and the `const &`
  -qualified overloads of `try_find`/`try_first`/`try_last` are a plain,
  non-restructuring walk instead, for callers that only hold a `const
  intrusive_splay_tree &` or would rather not pay a rotation cost.
  Overload resolution picks the splaying version automatically for a
  non-`const` tree and the read-only peek for a `const` one. These `const
  &` overloads still return `result<T &>` -- a
  mutable reference, the same as their splaying counterparts -- rather
  than `result<const T &>`: the tree doesn't own its nodes, so
  `const`-qualifying the tree itself says nothing about node mutability,
  and returning `const T &` would only force every caller into a
  `const_cast`.
- `try_remove(key)`/`remove(node)` splay the target to the root, then
  join its left/right subtrees (splaying the left subtree's maximum to
  its own root first) -- the standard splay-tree deletion-by-join.
- `begin()`/`end()`/`iterator_to(node)`/`erase(iterator)`/`erase(first,
  last)` — plain `++`/`--` never splays (it only follows existing links),
  so iterating the whole tree does not itself restructure it; only
  `try_find`/`try_insert`/`remove`/`erase` do (each erased node is still
  splayed-then-joined, as in single-element `erase`). **Caveat**: an
  `end()` iterator obtained before an intervening splay caches a
  now-stale root pointer (only used by `operator--`) -- don't mix
  mutation with a previously held `end()` iterator.
- `try_first()`/`try_last()`/`try_pop_first()`/`try_pop_last()`: the
  non-`const` `try_first`/`try_last` also splay the found node to the
  root, same as `try_find`; their `const &` overloads are a
  non-restructuring peek instead, like `contains`.
- `lower_bound(key)`/`upper_bound(key)`/`bounded_range(lo, hi,
  left_closed = true, right_closed = false)` — same shape as
  `intrusive_rbtree`'s own (inherited, unchanged, from the shared
  `detail::intrusive_bst_base`): plain `O(log n)` walks, never splaying.
- `find_containing(addr, end_of)`/`find_overlap(lo, hi, end_of)`/
  `find_gap(min_size, lo, hi, end_of)` — same VM-subsystem address-space
  helpers as `intrusive_rbtree`'s own (also inherited unchanged): plain
  walks, never splaying.
- `erase_and_dispose(iterator, disposer)` / `erase_and_dispose(first,
  last, disposer)` / `remove_and_dispose`/`try_remove_and_dispose`/
  `clear_and_dispose` — same `boost::intrusive::set`-flavored
  disposer-invoking removal as `intrusive_rbtree`'s own (also inherited
  unchanged); splaying still happens as part of the underlying unlink.
- `clear()` — same `O(n)` iterative, no-recursion teardown shape as
  `intrusive_rbtree::clear`.
- `splice`/`splice_replace`/`splice_discard` — same shape as
  `intrusive_rbtree`'s own (inherited, unchanged, from the shared
  `detail::intrusive_bst_base`); each moved node is still `try_insert`ed
  into `*this`, so it is splayed to the root as usual.

Same rvalue-blocking and no-`try_clone` conventions as
`intrusive_rbtree`/`intrusive_hash_table`, for the same reasons.

## Intrusive C list and queue adapters

`include/reloco/intrusive_c_list.hpp`,
`include/reloco/intrusive_c_list_head.hpp`,
`include/reloco/intrusive_c_slist.hpp`,
`include/reloco/intrusive_c_stailq.hpp`,
`include/reloco/intrusive_c_tailq.hpp`

The `intrusive_c_*` adapters expose BSD list, Linux list-head, singly linked
list, singly linked tail-queue, and doubly linked tail-queue layouts as C++
ranges. Nodes and hooks remain caller-owned; the associated hook-layout and
hook-access types customize how each adapter reaches a node's links.

## `contiguous_iterator<T, BoundsPolicy>`

`include/reloco/contiguous_iterator.hpp`

`contiguous_iterator` is a bounds-aware random-access iterator over
contiguous storage. `static_bounds_policy` uses a compile-time bound, while
`dynamic_bounds_policy` obtains the bound from a container.

## `iter()` / `iterator_adaptor<Derived, Item>` (`Fuse`, `Zip`, `Map`, `Filter`, `Enumerate`, `Take`, `Skip`, `Chain`, `Peekable`, `Flatten`, `StepBy`, `Dedup`, `Intersperse`, `Windows`, `Merge`, `from_fn`, `once`, `repeat`, `successors`, `iota`, `empty`)

`include/reloco/iterator.hpp`

Lazy, zero-allocation iterator adaptors mirroring Rust's
`std::iter::Iterator` adapter chain. `reloco::iter(range)` wraps any type
with `begin()`/`end()` (a `vector`, `span`, `flat_map`, plain array, ...)
as an adaptor that is, at the same time:

- **A Rust-style pull iterator**: `next()` returns `optional<Item>`,
  empty once exhausted, matching `Iterator::next(&mut self) -> Option<Item>`
  exactly -- polling `next()` again after exhaustion keeps returning empty
  rather than being undefined behavior (every adaptor in this file already
  behaves as if `.fuse()`d; see below).
- **A C++ range**: `begin()`/`end()` return a single-pass
  `std::input_iterator_tag` cursor plus a distinct sentinel type, so every
  adaptor chain is directly usable in a range-for loop.

```cpp
std::vector<int> v{1, 2, 3, 4, 5, 6};

for (auto &x : reloco::iter(v).filter([](int &x) { return x % 2 == 0; }))
  x *= 10; // real, mutable reference into `v` -- {1, 20, 3, 40, 5, 60}

int sum = reloco::iter(v)
              .filter([](int &x) { return x % 2 == 0; })
              .map([](int &x) { return x / 10; })
              .fold(0, [](int acc, int &x) { return acc + x; }); // 2+4+6 = 12
```

**Item shape.** An adaptor that only *borrows* from an underlying range
(`iter(range)` itself, `filter`, `take`, `skip`, `fuse`, `chain`) has
`item_type = std::reference_wrapper<T>` (or `<const T>`), so `next()`
returns `optional<std::reference_wrapper<T>>`, not the `optional<T &>` that
lookups such as `variant<Ts...>::as<T>()` return.
The range-for cursor transparently unwraps this back to a plain `T &`
before handing it to the loop body, so callers only see the
`reference_wrapper` if they call `next()` directly. An adaptor that
*produces new values* (`map`, `enumerate`, `zip`) has a plain, owned
`item_type` instead (the callable's return type, or a `std::pair` of the
upstream item types). `iterator_adaptor` also exposes `value_type`: the
*unwrapped* element type (`T`, whether `item_type` is `T` itself or
`std::reference_wrapper<T>`) -- the type callables/predicates passed to
`.map()`/`.filter()`/`.min_by_key()`/etc. actually see, and the type used
by value-producing terminal ops like `.min()`/`.sum()`.

Callables that consume items (`map`, `for_each`, `fold`, `rfold`, `try_fold`,
`try_for_each`, `filter_map`, `find_map`, `map_while`) receive an owned item
as an rvalue (Rust: `Self::Item` by value), so a closure may take it by
value and consume it, and a borrowed item as `T &`. Predicates (`filter`,
`any`, `all`, `position`, `take_while`, `skip_while`, ...) see the item as an
lvalue (Rust: `&Self::Item`).

**Adapters** (each moves `*this` into the new adaptor, matching Rust's
`self`-by-value adapter methods -- the original binding is left
moved-from and should not be reused):

| Method | Rust/itertools equivalent | Behavior |
| --- | --- | --- |
| `.fuse()` | `Iterator::fuse()` | Guarantees "empty stays empty"; matters only when wrapping a foreign `next_impl()` that might not already guarantee it. |
| `.zip(other)` | `Iterator::zip()` | Pairs items from both sides; stops as soon as either is exhausted. |
| `.map(f)` | `Iterator::map()` | Applies `f` to every (unwrapped) item. |
| `.filter(pred)` | `Iterator::filter()` | Yields only items for which `pred` is `true`. |
| `.enumerate()` | `Iterator::enumerate()` | Pairs every item with its zero-based `std::size_t` position. |
| `.take(n)` | `Iterator::take(n)` | Yields at most `n` items, then stops. |
| `.skip(n)` | `Iterator::skip(n)` | Discards the first `n` items (lazily, on the first `next()` call, matching Rust). |
| `.chain(other)` | `Iterator::chain()` | Yields every item of `*this`, then every item of `other` (both sides must share `item_type`). |
| `.peekable()` | `Iterator::peekable()` | Adds `.peek()`: look at the next item without consuming it; repeated `.peek()` calls (with no intervening `.next()`) return the exact same item. |
| `.flatten()` | `Iterator::flatten()` | Item must itself have `begin()`/`end()` (e.g. a `vector<vector<int>>`'s items); yields every inner element in order, skipping empty inner ranges. |
| `.flat_map(f)` | `Iterator::flat_map()` | `.map(f).flatten()` in one step; `f` returns a range per item. |
| `.step_by(n)` | `Iterator::step_by(n)` | Yields every `n`-th item, starting with the first (`n` must be `> 0`; asserted). |
| `.dedup()` | itertools `Itertools::dedup()` | Collapses consecutive equal items (via `==` on the unwrapped `value_type`) down to a single copy; non-consecutive duplicates are left alone. |
| `.intersperse(sep)` | itertools `Itertools::intersperse()` | Inserts a copy of `sep` between every pair of adjacent items; a 0- or 1-item source yields no separator at all. |
| `.windows<N>()` | Rust slice `windows(N)` | Yields overlapping `std::array<value_type, N>` snapshots (`{0,1,2}`, `{1,2,3}`, ...); yields nothing if fewer than `N` items are available (`N` must be `> 0`; asserted). |
| `.merge(other)` | itertools `Itertools::merge()` | Merges two already-sorted (ascending, by `<`) same-`item_type` sources into one sorted stream, like the merge step of mergesort. |
| `.rev()` | `Iterator::rev()` | Iterates from the back. Needs a double-ended source (see below). |
| `.take_while(pred)` | `Iterator::take_while()` | Yields items until `pred` first returns `false`, then stops for good (the failing item is consumed and dropped). |
| `.skip_while(pred)` | `Iterator::skip_while()` | Drops the leading items for which `pred` is `true`, then yields everything else without testing again. |
| `.map_while(f)` | `Iterator::map_while()` | `f` returns an `optional<U>`; yields the contained `U` values until `f` first returns an empty optional, then stops for good. |
| `.filter_map(f)` | `Iterator::filter_map()` | `f` returns an `optional<U>`; yields the contained `U` values and skips empty results (a `filter` and `map` in one step). |
| `.cycle()` | `Iterator::cycle()` | Repeats the whole sequence forever; the source must be copyable (a copy is kept to restart from), and an empty source stays empty. Always pair with `.take(n)` or another early stop. |

**Double-ended iteration (backwards).** Some sources know where their end
is, so you can take items from either side -- the way a deque or `std::vector` lets you
read the last element. `next_back()` takes the last remaining item, and
`.rev()`, `.nth_back(n)`, `.rfold(init, f)` and `.rfind(pred)` are the
backwards versions of `for`-loops, `.nth()`, `.fold()` and `.find()`. An
iterator is *double-ended* when it provides `next_back_impl()`; the trait
`is_double_ended_v<It>` tells you at compile time. Sources: `iter(range)` over a
bidirectional range (all reloco containers, `std::vector`, arrays) and `iota`.
Adapters that forward it when their source has it: `map`, `filter`, `fuse`,
`chain` (and `rev` itself). `take`, `skip`, `enumerate`, `zip`, `take_while`
and friends are *not* double-ended, because they would need to know the
length; asking for `.rev()` on them is a compile-time error rather than a
silent wrong answer.

```cpp
std::vector<int> v{1, 2, 3, 4};
for (auto &x : reloco::iter(v).rev()) { /* 4, 3, 2, 1 */ }
auto last_even = reloco::iter(v).rfind([](int x) { return x % 2 == 0; }); // 4
```

**Error-aware terminal operations.** reloco reports failure with `result<T>`
instead of exceptions, so these let a pipeline stop at the first error:

- `.try_fold(init, f)`: like `.fold()`, but `f(acc, item)` returns a
  `result<Acc>`; the first error stops the loop and is returned.
- `.collect<Container>()`: appends every item to a default-constructed
  `Container` through `try_push_back` (e.g. `vector<int>`) and returns
  `result<Container>`, so running out of capacity or memory is an error value,
  not a crash. Items that are `std::reference_wrapper`s are copied.
- `.unzip(a, b)`: for an iterator of `std::pair<A, B>` (such as the result of
  `.zip()`), appends the first halves to `a` and the second halves to `b`,
  returning `result<void>`.
- `.try_collect<Container>()`: for an iterator of `result<T>` (for example a
  `.map()` whose step can fail), collects the `T` values and stops at the first
  error item, returning it; Rust's `collect::<Result<C, E>>()`.
- `.into_extend(container)`: appends the remaining items to an existing
  container (Rust `Extend`); `from_iter<Container>(it)` is the free-function
  spelling of `.collect<Container>()` (Rust `FromIterator`).
- `.find_map(f)`: runs `f(item)` (returning an `optional`) and yields the first
  non-empty result, combining a search with a transformation.

```cpp
auto total = reloco::iter(v).try_fold(0, [](int acc, int x) { return checked_add(acc, x); });
auto doubled = reloco::iter(v).map([](int x) { return x * 2; }).collect<reloco::vector<int>>();
```

**Terminal (consuming) operations**: `.for_each(f)`, `.fold(init, f)`,
`.count()`, `.nth(n)`, `.all(pred)`, `.any(pred)`, `.find(pred)`,
`.last()`, `.min()`, `.max()`, `.min_by_key(f)`, `.max_by_key(f)`,
`.sum<Acc = value_type>()`, `.product<Acc = value_type>()` -- all Rust
`Iterator`/itertools methods of the same name, all draining `*this`.
`.min()`/`.max()`/`.min_by_key()`/`.max_by_key()` return an empty
`optional<value_type>` for an empty source; ties keep the *first*
encountered extremum, matching Rust. `.sum()`/`.product()` return `Acc{}`
(the additive/multiplicative identity) for an empty source and default
`Acc` to `value_type` (pass an explicit `Acc` when accumulating into a
wider type, e.g. `.sum<std::int64_t>()` over `int` items).

**Lvalue-only `next()`/`begin()`/`end()`.** Unlike the adapter-construction
methods, `next()` and `begin()`/`end()` are `&`-qualified with an explicit
`= delete`d rvalue overload, matching `rvalue_safety.hpp`'s
`RELOCO_BLOCK_RVALUE_ACCESS` convention every reloco container's own
`begin()`/`end()` already follows: an adaptor's C++ cursor holds a pointer
back into the adaptor object itself (to call `next()` through it on every
`operator++`), so handing back a live cursor from a temporary adaptor
(`reloco::iter(v).map(f).begin()`) would dangle the instant that temporary
is destroyed at the end of the full expression. This does *not* get in the
way of `for (auto &x : reloco::iter(v).map(f))`: the range-for loop binds
the range-expression to a hidden `auto &&` local first (lifetime-extending
the temporary adaptor chain for the loop's duration), so `begin()`/`end()`
are always called through that lvalue. `reloco::iter(range)` itself follows
the same rule one level up: it only accepts an lvalue `range` (a deleted
forwarding-reference overload rejects a temporary container with a clear
"use of deleted function" diagnostic, since the adaptor stores plain C++
iterators into `range`'s own storage).

No allocation, no exceptions, no RTTI: every adaptor stores its upstream
adaptor(s)/iterators and callable(s) inline by value.

### Writing a generating (source) iterator

`iterator_adaptor` is a CRTP base, not a closed set of adaptors: any class
publicly derived from `iterator_adaptor<Derived, Item>` that implements
`optional<Item> next_impl() noexcept` (called once per `next()`/cursor
increment; never called again once it has returned empty) is a full
citizen of the adaptor chain -- `.map()`/`.take()`/range-for/etc. all work
on it for free, infinite generators included (pair one with `.take(n)` or
another early-stopping adaptor, exactly like Rust's own infinite iterators):

```cpp
class fibonacci : public reloco::iterator_adaptor<fibonacci, std::uint64_t> {
public:
  using item_type = std::uint64_t;

  optional<item_type> next_impl() noexcept {
    auto value = a_;
    auto next = a_ + b_;
    a_ = b_;
    b_ = next;
    return value;
  }

private:
  std::uint64_t a_{0}, b_{1};
};

for (auto x : fibonacci{}.take(10)) // 0, 1, 1, 2, 3, 5, 8, 13, 21, 34
  ...
```

Six ready-made source iterators (Rust's `std::iter` free functions) cover
the common cases without a hand-written class:

| Function | Rust equivalent | Behavior |
| --- | --- | --- |
| `from_fn(f)` | `std::iter::from_fn()` | Calls `optional<Item> f()` on every `next()`, forwarding its result as-is -- `f` itself decides when to stop. |
| `once_item(value)` | `std::iter::once()` | Yields exactly one item (a move of `value`), then stops. |
| `repeat(value)` | `std::iter::repeat()` | Infinite stream of copies of `value`; always pair with `.take(n)` or another early-stopping adaptor. |
| `successors(first, f)` | `std::iter::successors()` | Seeded with `optional<T> first`; each next item is `f(previous)`, stopping once `first`/`f(...)` is empty. |
| `iota(start, end)` | `std::iter::successors`/Python's `range()` | Yields the half-open integral range `[start, end)`, one value per `next()` (`T` must be integral; asserted). |
| `empty<T>()` | `std::iter::empty()` | Always immediately exhausted; a neutral placeholder wherever a concrete iterator type is required. |

```cpp
int n = 0;
auto counter = reloco::from_fn([n]() mutable -> reloco::optional<int> {
  return n < 5 ? reloco::optional<int>(n++) : reloco::nullopt;
}); // 0, 1, 2, 3, 4

auto powers = reloco::successors(reloco::optional<int>(1), [](int &prev) {
  return prev <= 32 ? reloco::optional<int>(prev * 2) : reloco::nullopt;
}); // 1, 2, 4, 8, 16, 32, 64

for (int i : reloco::iota(0, 5)) // 0, 1, 2, 3, 4
  ...
```

### Itertools-style adaptors

The `.peekable()`/`.flatten()`/`.flat_map()`/`.step_by()`/`.dedup()`/
`.intersperse()`/`.windows<N>()`/`.merge()` adaptors above round out the
adapter chain with the common "itertools" operations that need no
allocation or caller-supplied storage (unlike itertools' `unique()`,
`sorted()`, `group_by()`, or the Cartesian-product family, which need a
hash set/buffer/caller-supplied storage and are deliberately not provided
here, matching this library's allocation-averse design):

```cpp
std::vector<int> v{1, 2, 3};
auto it = reloco::iter(v).peekable();
assert(*it.peek() == 1); // look ahead without consuming
assert(*it.peek() == 1); // idempotent
auto first = it.next(); // consumes the peeked item -- 1

std::vector<std::vector<int>> vv{{1, 2}, {3}, {}, {4, 5}};
for (int x : reloco::iter(vv).flatten()) // 1, 2, 3, 4, 5 (empty inner range skipped)
  ...

for (int x : reloco::iter(v).flat_map([](int x) { return std::vector<int>{x, x * 10}; }))
  ... // 1, 10, 2, 20, 3, 30

for (int x : reloco::iter(v).step_by(2)) // every 2nd item, starting with the first
  ...

std::vector<int> d{1, 1, 2, 2, 2, 3, 1, 1};
for (int x : reloco::iter(d).dedup()) // 1, 2, 3, 1 (only consecutive duplicates collapse)
  ...

for (int x : reloco::iter(v).map([](int x) { return x; }).intersperse(0)) // 1, 0, 2, 0, 3
  ...

for (auto window : reloco::iter(v).map([](int x) { return x; }).windows<2>())
  ...; // {1,2}, {2,3}

std::vector<int> a{1, 3, 5}, b{2, 4, 6};
for (int x : reloco::iter(a).map([](int x) { return x; })
                 .merge(reloco::iter(b).map([](int x) { return x; })))
  ...; // 1, 2, 3, 4, 5, 6 (both sides must already be sorted ascending)

auto sum = reloco::iter(v).map([](int x) { return x; }).sum(); // 6
auto biggest = reloco::iter(v).map([](int x) { return x; }).max(); // optional<int>(3)
```

Also from Rust: the adaptors `scan(state, f)`, `inspect(f)`, `by_ref()` (pulls
from the iterator in place, so it can go on afterwards), `cloned()` and
`copied()`; the consumers `position`, `partition<Container>`, `reduce`,
`max_by`/`min_by` (with a `less` predicate), `is_sorted`/`is_sorted_by`/
`is_sorted_by_key`, `cmp` (a `reloco::ordering`), `eq`/`ne`/`lt`/`le`/`gt`/`ge`
and `try_rfold`; and on `peekable`, `next_if`, `next_if_eq` and `peek_mut`.
`rposition` is not provided: Rust needs `ExactSizeIterator` for it.

## `sso_flat_set<T, InlineCapacity, Compare = std::less<T>>`

`include/reloco/sso_flat_set.hpp`

A sorted, unique-element set backed by `sso_vector<T, InlineCapacity>`
instead of `vector<T>`: it holds up to `InlineCapacity` elements inline
without allocating, and transparently promotes to heap storage once that
capacity is exceeded. Unlike `inline_flat_set`, `try_insert` never fails
with `error::capacity_exceeded` — growth past `InlineCapacity` just
allocates, exactly like `flat_set`. Otherwise it exposes the same surface
as `flat_set` (`try_insert`, `try_find`, `contains`, `try_remove`,
`try_clone`, etc.), including the same allocator-taking `try_allocate`/
`try_create` factories.

```cpp
auto set = reloco::sso_flat_set<int, 4>::try_create();
auto ok = set->try_insert(42); // stays inline
auto grown = set->try_insert(1000); // may promote to heap once size > 4
assert(set->contains(42));
```

`reloco::is_trivially_relocatable<sso_flat_set<T, InlineCapacity, Compare>>`
is unconditionally `false`, since it wraps `sso_vector`, which is itself
never trivially relocatable (its inline buffer is self-referencing). It has
the same `container_ref_traits`/`collection_view_traits` adapters as
`flat_set`.

## `sso_flat_map<Key, Mapped, InlineCapacity, Compare = std::less<Key>>`

`include/reloco/sso_flat_map.hpp`

`flat_map`'s SSO-backed counterpart: a sorted, unique-key map backed by
`sso_vector<std::pair<Key, Mapped>, InlineCapacity>`. Like `sso_flat_set`,
it never fails with `error::capacity_exceeded` — it stays inline up to
`InlineCapacity` entries and transparently promotes to heap storage beyond
that. It exposes the same `try_insert(key, mapped)`/`try_at(key)` surface
as `flat_map` (including the same rationale for omitting `operator[]`).

```cpp
auto map = reloco::sso_flat_map<int, std::string, 4>::try_create();
auto ok = map->try_insert(1, "one");
auto found = map->try_at(1);
assert(found && *found == "one");
```

`reloco::is_trivially_relocatable<sso_flat_map<Key, Mapped, InlineCapacity,
Compare>>` is unconditionally `false`, for the same reason as
`sso_flat_set`. It has the same `container_ref_traits`/
`collection_view_traits` adapters as `flat_map`.

## `basic_inline_string<Capacity, CharT, TraitsT>` (`inline_string<Capacity>`, `inline_wstring<Capacity>`)

`include/reloco/inline_string.hpp`

Fixed-capacity, inline-allocated character buffer mirroring
`reloco::basic_string`'s fallible-mutation and tri-tier access convention,
without ever allocating or throwing. Unlike `basic_string`, it is trivially
copyable and movable (it holds no heap resource), and
`reloco::is_trivially_relocatable<basic_inline_string<...>>` is
unconditionally `true`.

```cpp
auto s = reloco::inline_string<32>::try_create(reloco::string_view("hello"));
if (!s)
  return; // s.error() is a reloco::error.
auto ok = s->try_append(reloco::string_view(" world"));
assert(s->view() == "hello world");
```

Every mutating operation that can exceed `Capacity` (`try_assign`,
`try_append`, `try_insert`, ...) returns `reloco::result<void>` instead of
trapping or reallocating — there is no growth path, unlike `basic_string`.
Self-aliasing appends/inserts (e.g. `s.try_append(s.view())`) are handled
correctly by temporarily materializing the overlapping source view, exactly
as `basic_string` does. Read-only access follows the same checked/`try_*`/
`unsafe_*` convention as `basic_string`/`string_view`, including a
`RELOCO_UNSAFE` `unsafe_c_str()` for interop with
null-terminated-string APIs.

Like the other fixed-capacity types, `basic_inline_string<Capacity, CharT,
TraitsT>` can be "upgraded" to a heap-backed `basic_string<CharT,
TraitsT>` via `try_to_string(allocator_ref alloc)` / `try_to_string()`,
which copy the current content into a new growable string, leaving `*this`
untouched (there is no consuming `&&` overload: unlike `vector`/
`inline_flat_set`/`inline_flat_map`, `basic_inline_string` is trivially
copyable, so there is no move-vs-clone distinction to make).

## `optional<T>`

`include/reloco/optional.hpp`

Zero-allocation, conditionally-present value wrapper replacing
`std::optional<T>` by eliminating undefined behavior on empty access.
Storage is inline (no heap allocation), and construction/assignment/`swap`
compose with `is_trivially_relocatable<T>` for zero-overhead moves where `T`
permits it.

```cpp
reloco::optional<int> maybe;
assert(!maybe.has_value());
maybe = 42;
assert(maybe.value() == 42);
```

Access follows the checked/fallible/unsafe convention used throughout
reloco: `value()`/`operator*`/`operator->` use `RELOCO_ASSERT` to trap on
empty access; `try_value()` returns `result<T &>` and
`ok_or(error)` bridges directly into a `result<T>` pipeline; `unsafe_value()`/
`unsafe_ptr()` are marked `RELOCO_UNSAFE`, debug-only-checked
escape hatches. `emplace(...)` destroys any held value and constructs a new
one in place, returning a borrowed reference to it.
`reloco::is_trivially_relocatable<optional<T>>` follows `T`'s own
relocatability.

Rust `Option`-inspired methods round out the fallible/`&`-qualified
mutation surface: `take()` moves the value out, leaving `*this` empty, and
returns it as a fresh `optional<T>`; `replace(value)` moves `value` in and
returns whatever was previously held (empty or not); `get_or_insert(value)`/
`get_or_insert_with(factory)` insert only if empty (the latter's `factory`
is never invoked when a value is already present) and return a reference to
the now-present value.

```cpp
reloco::optional<int> opt;
int &v = opt.get_or_insert_with([] { return 42; });
assert(v == 42);
reloco::optional<int> old = opt.replace(7);
assert(*old == 42 && *opt == 7);
```

`Ok(expected<T, E>)`/`Err(expected<T, E>)` free functions bridge a
`result<T>` back into an `optional`, mirroring Rust's `Result::ok()`/
`Result::err()`: `Ok` keeps the value and discards the error on failure;
`Err` keeps the error and discards the value on success.

```cpp
reloco::result<int> parsed = parse(s);
reloco::optional<int> value = reloco::Ok(parsed);
reloco::optional<reloco::error> failure = reloco::Err(parsed);
```

Two free functions mirror Rust's `bool::then`/`bool::then_some`:
`then(condition, f)` invokes `f()` only if `condition` is `true`, wrapping
its result in an `optional`; `then_some(condition, value)` always evaluates
`value` (an ordinary argument) but only keeps it if `condition` is `true` --
prefer `then()` when constructing the value has a cost worth skipping.

```cpp
reloco::optional<int> maybe = reloco::then(x > 0, [&] { return compute(x); });
```

Further Rust `Option<T>`-parity additions round out the API:

- `is_some()`/`is_none()` — aliases of `has_value()`/`!has_value()`.
- `is_some_and(f)` — `true` if a value is present *and* `f` applied to it
  returns `true`; `f` is not invoked when empty.
- `unwrap()` — alias of `value()`. `expect(msg)` — like `unwrap()`, but
  `msg` (a runtime `const char *`) is used as the assertion failure
  message.
- `unwrap_or(fallback)` — alias of `value_or(fallback)`.
  `unwrap_or_default()` — returns the value, or a default-constructed `T`
  if empty (SFINAE-disabled unless `T` is nothrow default constructible).
  `unwrap_or_else(f)` — returns the value, or invokes `f()` (no arguments)
  if empty.
- `map_or(default, f)`/`map_or_else(default_fn, f)` — apply `f` to the
  value if present, else return `default`/invoke `default_fn()`.
- `insert(value)` — unconditionally (re)constructs the held value from
  `value`, discarding any previous one, and returns a reference to it
  (unlike `get_or_insert`, which only inserts when empty); an alias of
  `emplace(value)` under Rust's name for this operation.
- `zip(other)` — if both `*this` and `other` hold a value, returns an
  `optional<std::pair<T, U>>` containing both; otherwise an empty
  `optional`.
- `logical_xor(other)` — Rust's `Option::xor`, renamed since `xor` is a
  reserved alternative operator token in C++: returns whichever of
  `*this`/`other` holds a value if exactly one of them does, otherwise an
  empty `optional<T>`.
- `flatten(opt)` — a free function (not a member, since C++ cannot
  partially specialize a member function on `T` itself being an
  `optional`) collapsing a nested `optional<optional<T>>` into an
  `optional<T>`, empty if either layer is empty.
- `is_none_or(f)` — `true` if empty, otherwise whether `f(value)` is `true`
  (the mirror of `is_some_and`). `inspect(f)` — calls `f(value)` for a side
  effect such as logging, if present.
- `take_if(pred)` — like `take()`, but only moves the value out when
  `pred(value)` returns `true`; otherwise leaves it in place.
- `and_(other)`/`or_(other)` — Rust's `Option::and`/`or` (renamed, since
  they are reserved words in C++): `other` if this holds a value (`and_`) or
  if it is empty (`or_`). Eager; use `and_then`/`or_else` to compute lazily.
- `ok_or_else(f)` — like `ok_or`, but the error is produced by calling `f()`
  only when empty.
- `transpose(x)` — free function swapping the two layers:
  `optional<expected<T, E>>` becomes `expected<optional<T>, E>` and back.
  Useful when each step of a loop may be absent or may fail.
- `as_deref()` / `as_deref_mut()` — Rust's `Option::as_deref`/`as_deref_mut`
  for an `optional` of a pointer-like type (raw pointer, `unique_ptr`,
  `value_ptr`, ...): an `optional<const Pointee &>` (or a
  writable one), empty when the optional is empty or the pointer is null.
  It borrows from the `optional`, so it works on lvalues only. Containers
  are not dereferenced to views; use `as_span` (`as_ref.hpp`) for that.
- `get_or_insert_default()`, and the free function `unzip(optional<pair>)`;
  `optional<T &>::copied()`.

## `variant<Ts...>` / `overloaded<Fs...>`

`include/reloco/variant.hpp`

A genuine `std::variant<Ts...>` (public inheritance, inherited
constructors, no additional data members -- it converts to/from and
interoperates with `std::variant<Ts...>` and everything that accepts one)
with a small set of Rust-inspired ergonomics layered on top. Nothing
`std::variant` already provides (`index()`, `get`/`get_if`,
`holds_alternative`, `visit`, comparisons, exception-safe assignment) is
re-derived; only genuine gaps are added:

- `match(fs...)` — Rust `match`-expression equivalent: dispatches to
  whichever callable in `fs...` accepts the currently active alternative,
  built from an ad-hoc overload set and `std::visit` under the hood --
  the "overloaded-lambda-set visitor" idiom every C++17 `std::variant`
  user ends up hand-rolling. As with `std::visit`, the call is ill-formed
  unless the overload set is callable with every alternative in `Ts...`
  (no silent "no match" case, matching Rust's requirement that a `match`
  be exhaustive). Available on `&`/`const &`/`&&` overloads.
- `is<T>()` — alias of `std::holds_alternative<T>(*this)`, matching the
  naming other Rust-inspired reloco APIs use (`is_ok`/`is_some`, etc.).
  `is<T>(pred)` — Rust `Option::is_some_and`-style overload: `true` if
  the active alternative is a `T` *and* `pred` applied to it returns
  `true`; `pred` is not invoked otherwise.
- The reloco checked/fallible/unsafe tri-tier access convention (see
  `optional.hpp`), which `std::variant` itself only offers a
  throwing/fallible pair for:
  1. **Checked (Default):** `get<T>()` behaves like `std::get<T>(*this)`,
     but uses `RELOCO_ASSERT` to trap on a mismatched alternative instead
     of throwing `std::bad_variant_access` -- reloco is exception-averse
     elsewhere, so a throwing-only checked accessor doesn't fit the rest
     of the library. Available on `&`/`const &`/`&&` overloads.
  2. **Fallible:** `try_get<T>()` returns
     `result<T &>` (`const T` on the `const &`
     overload) -- present and bound to the active alternative if it
     holds a `T`, `reloco::unexpected(error::not_found)` otherwise -- matching
     `optional<T>::try_value()`'s established convention for bridging a
     "maybe absent" reference-returning accessor into a `result<T>`
     pipeline. `as<T>()` is the `optional`-returning sibling of the same
     tier: like `std::get_if<T>(this)`, but bridges into
     `optional_ref<T>` instead of a raw pointer.
  3. **Unsafe:** `unsafe_get<T>()` is explicitly marked
     `RELOCO_UNSAFE` and only checked via
     `RELOCO_DEBUG_ASSERT`, exactly like `optional<T>::unsafe_value()`.

`reloco::overloaded<Fs...>` (with its deduction guide) -- the "ad-hoc
overload set out of any number of callables" building block `match()`
itself is built on -- is also exposed standalone, for direct use with
`std::visit` on a plain `std::variant`.

```cpp
reloco::variant<int, std::string> v(42);

int doubled = v.match([](int i) { return i * 2; }, [](const std::string &s) { return (int)s.size(); });
assert(doubled == 84);

if (auto as_int = v.as<int>())
  assert(as_int.value() == 42);
```

`is_trivially_relocatable<variant<Ts...>>` follows every `Ts`'s own
relocatability, exactly like `is_trivially_relocatable<std::variant<Ts...>>`
(see `relocatable_std.hpp`), since `reloco::variant<Ts...>` adds no data
members over the base.

## `function_ref<R(Args...)>`

`include/reloco/function_ref.hpp`

Non-owning, zero-allocation, type-erased borrow of any callable (lambdas,
function pointers, functors, member-invocable objects), storing exactly two
pointers (a context payload and a trampoline function). It has no default
constructor and can never be null, and is built from two converting
constructors instead of one universal-reference one:

- A plain function (a function pointer, or a bare function name, which decays
  to one) is bound *by value*. Functions have static storage duration and can
  never dangle.
- A stateful callable (a lambda, functor, or any other object with
  `operator()`) is bound through a plain (non-forwarding) reference
  parameter. Because template argument deduction against a plain reference
  parameter can only ever succeed for an lvalue, binding a temporary callable
  directly (e.g. an inline lambda) is a hard compile error on every
  compiler -- not just under Clang's `RELOCO_LIFETIMEBOUND` dataflow checks.
  Name the callable first instead.
- A bound member function (`&T::method` plus a `T` instance) is bound via the
  `nontype<&T::method>` tag (the same `nontype_t` idiom standardized for
  `std::function_ref`): the member pointer is a compile-time, non-type
  template argument baked into the trampoline rather than stored at runtime,
  since its own size is implementation-defined and generally larger than a
  single pointer. Only the bound object's address is stored, preserving the
  two-pointer size invariant. The same tag also binds a free function
  (`nontype<my_free_fn>`), for call sites that want one uniform spelling
  regardless of whether the target is a free or a member function.

```cpp
void call_it(reloco::function_ref<int(int)> f) { assert(f(1) == 2); }
auto add_one = [](int x) { return x + 1; };
call_it(add_one);

struct counter { int value = 0; int add(int x) { return value += x; } };
counter c;
reloco::function_ref<int(int)> bound(reloco::nontype<&counter::add>, c);
assert(bound(5) == 5);
```

Prefer `function_ref` over `reloco::function<R(Args...)>` at a call boundary
that does not need to store the callable past the call: it never allocates
and has no ownership overhead, at the cost of the caller owning the bound
callable's lifetime for the duration of the call.

## `inplace_function<Signature, Capacity = 32>`

`include/reloco/inplace_function.hpp`

Zero-allocation, fixed-capacity, move-only callable wrapper: a deterministic
alternative to `std::function` that stores the type-erased callable entirely
inline in a `Capacity`-byte buffer. If a functor exceeds `Capacity` or its
alignment requirement, construction fails to compile via `static_assert`
rather than silently falling back to heap allocation.

```cpp
reloco::inplace_function<int(int)> f = [](int x) { return x + 1; };
assert(f(1) == 2);
```

`operator()` is the checked tier (`RELOCO_ASSERT`s if empty);
`unsafe_invoke()` is the unsafe tier, marked `RELOCO_UNSAFE`, that
skips the empty check. reloco-tidy reports invoking a moved-from instance
(a use after move). Relocation
(move/swap) uses `is_trivially_relocatable<Functor>` to skip the
move-constructor/destructor pair for the stored callable when possible.

## `def_function_ref<R(Arg0, Args...), GeneratorCapacity = 32>`

`include/reloco/def_function_ref.hpp`

Partially-applies and *owns* a `function_ref<R(Arg0, Args...)>`'s first
argument, presenting a reduced `R(Args...)` call signature. Unlike
`function_ref` itself, the first-argument source is always stored inside the
object -- either a fixed value or a zero-argument generator callable invoked
fresh on every call -- held inline in a `reloco::inplace_function<Arg0(),
GeneratorCapacity>` (never heap-allocated). Move-only, constructed
exclusively through its two static factories (never a public constructor),
which keeps the "fixed value" and "generator" cases unambiguous:

```cpp
int add(int base, int x) { return base + x; }

auto bound = reloco::def_function_ref<int(int, int)>::from_value(add, 10);
assert(bound(5) == 15);

int next = 0;
auto gen = [&next]() mutable noexcept { return next++; };
auto counting = reloco::def_function_ref<int(int, int)>::from_generator(add, gen);
assert(counting(100) == 100); // base = 0
assert(counting(100) == 101); // base = 1
```

Because it exposes `operator()(Args...)`, a named `def_function_ref` lvalue
binds directly to a `function_ref<R(Args...)>` parameter through that type's
ordinary stateful-callable constructor -- no conversion operator needed:

```cpp
int call_with_five(reloco::function_ref<int(int)> f) { return f(5); }
assert(call_with_five(bound) == 15); // `bound` substitutes its owned 10 as the first argument
```

## `function_ptr_adapter<Fn>` / `as_function_ptr<Fn>`

`include/reloco/function_ptr_adapter.hpp`

Produces a plain C function pointer that forwards to a bound plain function
`Fn`, silently discarding any trailing arguments the destination function
pointer type requires but `Fn` doesn't need. Solves a narrower problem than
`function_ref`: some C APIs expect an actual function pointer with no room for
a side-channel context argument, while the callback a caller wants to install
only cares about a leading prefix of the parameters. Because the generated
trampoline is itself a plain, context-free function, only a compile-time-known
plain function can be adapted this way -- `Fn` is a non-type template
argument, never a lambda with captures or a functor (use `function_ref` /
`def_function_ref` when a context pointer is available at the call site).

`as_function_ptr<Fn>` is an empty, stateless proxy with a templated conversion
operator to any function pointer type whose leading parameters `Fn` can be
invoked with; the target signature is deduced from the conversion context, so
no explicit signature needs to be spelled out at the call site:

```cpp
void foo(int a, int b) { ... }

void (*f)(int, int, int, int) = reloco::as_function_ptr<foo>;
f(1, 2, 3, 4); // calls foo(1, 2); the trailing 3, 4 are discarded
```

A `static_assert` fires at the conversion site (not inside the generated
trampoline) if the target type has fewer parameters than `Fn` requires, or if
`Fn` isn't invocable with the target's leading parameters.

## `stack_allocator` / `stack_allocator_tag` / `stack_allocator_context`

`include/reloco/stack_allocator.hpp`

`allocator_traits<stack_allocator_tag>` backend implementing a bump-pointer
(arena) allocator over a single caller-owned buffer: `allocate` advances an
offset into the buffer and never frees individual blocks, only the whole
arena at once via `stack_allocator_context::reset()`. `reallocate` and
`advise` are intentionally unimplemented; `allocator_ref::can_reallocate()`/
`can_advise()` detect their absence and report `false`/
`error::unsupported_operation` automatically.

```cpp
alignas(std::max_align_t) std::byte buffer[1024];
reloco::stack_allocator arena(reloco::stack_allocator_context(buffer, sizeof(buffer)));
auto vec = reloco::vector<int>::try_allocate(arena.ref());
arena.context()->reset(); // Reclaim the entire arena at once.
```

Use `stack_allocator` for a scoped or per-frame arena backing any reloco
container that takes an `allocator_ref` (`vector<T>`, `basic_string`,
`flat_set<T>`, ...), instead of `heap_allocator_tag`, when allocation must
be deterministic and bounded to a caller-owned buffer.

## `arena_allocator` / `arena_allocator_context` / `arena_mark`

`include/reloco/arena_allocator.hpp`

Bump allocation like `stack_allocator`, but across a chain of blocks taken
from an upstream `allocator_ref` (default `default_allocator()`), so it
only fails when the upstream does. Requests larger than the block size get
a block of their own. Single frees are ignored, except that freeing,
shrinking or growing the newest allocation moves the bump pointer, so a
growing `vector` reuses its tail. `allocate`, `deallocate`,
`expand_in_place` and `reallocate` are all supported.

```cpp
reloco::arena_allocator arena{reloco::arena_allocator_context(16 * 1024)};
reloco::vector<int> v(arena.ref());
const reloco::arena_mark m = arena.context()->mark();
// ... scratch allocations ...
arena.context()->rewind(m);  // frees everything since the mark
arena.context()->reset();    // keeps one block, frees the rest
arena.context()->release();  // returns every block (also done by the destructor)
```

Objects are not destroyed for you: everything allocated must be dead
before `reset`, `rewind` or destruction. Unallocated block space is
poisoned under AddressSanitizer. The context is not thread-safe, and moving
it invalidates `allocator_ref`s taken earlier.

## `unique_ptr<T>`

`include/reloco/unique_ptr.hpp`

Move-only, allocator-backed smart pointer. `try_allocate(allocator_ref,
Args...)`/`try_create(Args...)` allocate the box and then resolve the best
available construction strategy for `T` via
`construction_helpers::try_construct` (see
[Fallible construction](fallible-construction.md)) — so any `T` that
implements `try_construct`/`try_allocate`/`try_create`, or is simply
nothrow-constructible from `Args...`, works with no extra glue code.

```cpp
auto ptr = reloco::unique_ptr<widget>::try_create(arg1, arg2);
if (ptr)
  (*ptr)->do_something();
```

`operator*`/`operator->`/`get()` are checked (`RELOCO_ASSERT` on null);
`unsafe_get()` skips that check and is marked `RELOCO_UNSAFE`. As Rust's
`Box`, a `const unique_ptr` gives `const T &`, a non-const one `T &`;
`try_get()`/`try_get_mut()` return `result<const T &>`/`result<T &>`, and
`std::move(p).into_inner()` moves the object out (`Box::into_inner`).
No copy constructor: use `T`'s own `try_clone`/`try_clone_at` explicitly for
a deep copy. `reloco::is_trivially_relocatable<unique_ptr<T>>` is always
`true`, regardless of `T` (see [Trivial relocation](relocatable.md)).

## `shared_ptr<T>` / `weak_ptr<T>` / `enable_shared_from_this<T>`

`include/reloco/shared_ptr.hpp`

Reference-counted, allocator-backed smart pointer. `shared_ptr<T>` is
copyable (sharing ownership, incrementing a refcount) and movable;
`weak_ptr<T>` observes without extending the object's lifetime, and
`lock()`s back into a `shared_ptr<T>` (or `error::pointer_expired` if the
object is already gone). Object construction goes through
`construction_helpers::try_construct`, exactly like `unique_ptr`, so the
same `try_construct`/`try_allocate`/`try_create`/nothrow-constructible tiers
apply.

Two allocation layouts are available, mirroring `std::allocate_shared` vs.
`std::make_shared`:

```cpp
// Single allocation (object + control block together); recommended default.
auto ptr = reloco::try_create_combined_shared<widget>(arg1, arg2);

// Object and control block allocated separately: the object's storage is
// freed as soon as the last shared_ptr releases it, independently of any
// surviving weak_ptr (which only keeps the small control block alive).
auto ptr2 = reloco::try_create_shared<widget>(arg1, arg2);
```

### Custom deleters

Why: sometimes the object is not yours to `delete` -- it came from a C API, a pool or an arena, or tearing it down
needs more than a destructor (unregister, flush, close a handle). A custom deleter lets `shared_ptr` own such an
object and still release it exactly once, when the last owner goes away. Deleters are type-erased in the control
block, so the `shared_ptr<T>` type does not change and deleter-owned pointers mix freely with every other `shared_ptr<T>`.

```cpp
// Adoption: wrap an object that something else allocated. The deleter is the ONLY cleanup that runs, so it must
// destroy the object and release its storage. Only the control block is allocated (from the default allocator here).
// Arguments: the object, then the deleter (a lambda, functor or function pointer; nothrow, nothrow-movable).
widget *raw = pool_acquire();
auto ptr = reloco::try_adopt_shared(raw, [](widget *w) noexcept { pool_release(w); });
if (!ptr) {
  // Control-block allocation failed (or raw was null). `raw` was NOT adopted and the deleter did NOT run:
  // you still own `raw` and must release it yourself.
  pool_release(raw);
  return;
}

// Explicit allocator for the control block: same call with an allocator_ref first.
auto ptr2 = reloco::try_adopt_shared(my_allocator, raw2, [](widget *w) noexcept { pool_release(w); });

// Construct-with-deleter: reloco allocates and constructs the object (like try_allocate_shared), and the deleter runs
// as a finalizer when the last owner releases it -- BEFORE ~widget() and before the storage is freed. Use it for
// side effects tied to the object's end of life (unregister, log, flush), not to free the memory.
// Arguments: the allocator, the deleter, then the constructor arguments of widget.
auto ptr3 = reloco::try_allocate_shared_with_deleter<widget>(
    my_allocator, [](widget *w) noexcept { registry_remove(w); }, 42);
```

The deleter must be nothrow move-constructible and callable as `noexcept` `deleter(T *)` (enforced with
`static_assert`). An empty, non-final functor such as a captureless lambda adds no space to the control block. The
deleter may run on whichever thread drops the last reference, so its thread-safety is the caller's responsibility.
It stays alive across aliasing constructors and `*_pointer_cast`s, and `weak_ptr` observers do not delay it.

`try_allocate_shared`/`try_allocate_combined_shared` take an explicit
`allocator_ref`; `try_create_shared`/`try_create_combined_shared` use
`default_allocator()`. `static_pointer_cast`/`dynamic_pointer_cast`/
`const_pointer_cast`/`reinterpret_pointer_cast` mirror the `std::shared_ptr`
casts. `operator*`/`operator->`/`get()` are checked; `unsafe_get()` skips
the null check and is marked `RELOCO_UNSAFE`; `try_get()`
returns `result<const T &>`. Every owner reaches the object shared, as
Rust's `Arc` derefs to `&T`: `operator*` gives `const T &`, and state that
changes lives in an atomic, a lock or a cell inside `T`. `reloco::is_trivially_relocatable<shared_ptr<T>>`
and `<weak_ptr<T>>` are always `true`, regardless of `T` (see
[Trivial relocation](relocatable.md)).

## `rc<T>` / `weak_rc<T>` / `enable_rc_from_this<T>`

`include/reloco/rc.hpp`

Single-threaded reference-counted, allocator-backed smart pointer,
matching Rust's `std::rc::Rc<T>`/`std::rc::Weak<T>`. Structurally identical
to `shared_ptr<T>`/`weak_ptr<T>` -- same two allocation layouts
(`try_allocate_rc`/`try_create_rc` for a separate control block,
`try_allocate_combined_rc`/`try_create_combined_rc` for a single
allocation), same checked/fallible/unsafe access tiers, same
`static_pointer_cast`/`dynamic_pointer_cast`/`const_pointer_cast`/
`reinterpret_pointer_cast` overloads, same `enable_rc_from_this<T>`/
`rc_from_this()` self-borrow idiom -- except its refcounts are plain
`std::size_t` increments/decrements instead of `std::atomic<std::size_t>`
operations, which is unsound if an `rc<T>`/`weak_rc<T>` is ever shared
across threads but noticeably cheaper when it never is.

```cpp
auto ptr = reloco::try_create_combined_rc<widget>(arg1, arg2);
reloco::rc<widget> shared = ptr.value();
reloco::weak_rc<widget> observer = shared;
```

Pick `rc<T>` over `shared_ptr<T>` purely for performance, whenever the
shared object only ever lives on one thread; switch to `shared_ptr<T>` the
moment it might cross a thread boundary. The two are unrelated types with
independent control blocks and cannot share ownership of the same object.

### Rust `Rc` helpers

Why: code ported from Rust, or code that needs "copy only if shared"
semantics, wants to ask how many owners exist and to mutate in place when it
is the only one.

```cpp
auto a = reloco::try_create_combined_rc<config>(...).value();
auto observer = reloco::downgrade(a);   // weak_rc
auto b = a;
a.strong_count();                        // 2
a.weak_count();                          // 1 (enable_rc_from_this's hidden one is not counted)
a.is_unique();                           // false
reloco::ptr_eq(a, b);                    // same allocation?

auto m = a.try_make_mut();               // clone-on-write: copies if shared, in place if unique
auto v = std::move(b).unwrap_or_clone(); // result<config>: moves out if last owner, else copies
```

`try_get_mut()` only succeeds when the `rc` is the sole owner;
`try_unwrap()` moves the value out only for a sole owner (`error::invalid_state`
otherwise). `try_allocate_cyclic_rc`/`try_create_cyclic_rc` (Rust's
`Rc::new_cyclic`) pass the constructor a `weak_rc` to the object being built,
so it can store a back pointer to itself; locking that weak during
construction fails with `error::pointer_expired`.
`std::move(a).into_inner()` drops this owner and moves the value out if it was
the last. `rc` derefs to `const T &` only, as Rust's `Rc`.
`shared_ptr`/`weak_ptr` have the same counting subset (`strong_count`,
`weak_count`, `is_unique`, `ptr_eq`, `downgrade`, `weak_ptr::upgrade`) and the
same unique-access operations, made atomic as Rust's `Arc`: `try_get_mut`,
`try_make_mut`, `try_unwrap`, `into_inner` (of threads dropping the last owners,
exactly one gets the value), `unwrap_or_clone`, and
`try_allocate_cyclic_shared`/`try_create_cyclic_shared`.

## `byte_reader` / `byte_writer` / `endian.hpp`

`include/reloco/byte_cursor.hpp`, `include/reloco/endian.hpp`

Sequential, bounds-checked binary parsing and serialization. `byte_reader`
reads integers (`try_read_le<T>()`/`try_read_be<T>()`), byte views, C strings
(`try_read_until`), LEB128 varints and length-prefixed sub-records
(`try_split`); `byte_writer` writes the same into a fixed buffer, with
`try_reserve`/`try_patch` for back-patched length fields. Every operation is
all-or-nothing and fails with `error::out_of_bounds` instead of overrunning.
Integers and enums only (no floating point). Guides: [Byte cursors](byte-cursor.md),
[Endian](endian.md).

## `intrusive_ptr<T>` / `intrusive_ref_counted<Derived, Counter>`

`include/reloco/intrusive_ptr.hpp`

Reference-counted pointer whose refcount is stored in the object itself.
`intrusive_ptr<T>` is one word, `intrusive_ref_counted<Derived, Counter>` is
the ready-made CRTP base (atomic by default, `local_refcount` for
single-threaded use), and `intrusive_ptr_traits<T>` lets legacy types with
their own retain/release be managed too. Create objects with
`try_create_intrusive<T>(args...)`/`try_allocate_intrusive<T>(alloc, args...)`.
There is no weak pointer; `intrusive_from_this()` re-creates an owning
pointer from inside the object. Full guide: [Intrusive pointers](intrusive-ptr.md).

## `bytes` / `bytes_mut`

`include/reloco/bytes.hpp`

An immutable, reference-counted, cheaply-cloneable byte buffer (`bytes`)
and its growable, exclusively-owned mutable counterpart (`bytes_mut`),
matching the shape of Rust's `bytes` crate `Bytes`/`BytesMut`. Both are
allocator-backed and hold no self-references, so `is_trivially_relocatable`
is `true` for each.

`bytes_mut` is a move-only, `std::byte` buffer that grows the same way
`vector<T>` does for trivially relocatable `T` -- prefer
`allocator_ref::expand_in_place`, then `allocator_ref::reallocate`, and
only fall back to a fresh allocation + `memcpy` + deallocate:

```cpp
auto buf = reloco::bytes_mut::try_create(); // or try_allocate(alloc, initial_cap)
if (buf) {
  buf->try_put_u8(0xFF);
  buf->try_put_u32_be(0xDEADBEEF);
  buf->try_put_slice(reloco::span<const std::byte>(payload, payload_len));
}
```

`try_push`, `try_put_slice`/`try_extend_from_slice`, and the endian-aware
`try_put_u8`/`try_put_u16_le`/`try_put_u16_be`/`try_put_u32_le`/
`try_put_u32_be`/`try_put_u64_le`/`try_put_u64_be` (Rust `BufMut`-flavored)
all grow the buffer on demand via `try_reserve`, failing with
`result<void>` on allocation failure rather than throwing. `data()`/
`as_span()` expose the current contents; `clear()` resets the length
without releasing the allocation.

`bytes_mut::try_freeze() &&` consumes the buffer and converts it into an
immutable `bytes` without copying the byte payload: it moves the existing
heap pointer into a freshly allocated `rc<detail::bytes_storage>` control
block (that small control-block allocation is itself unavoidable -- it is
what makes the buffer shareable -- but the potentially large payload is
never copied, unlike a plain `vector<T>`-to-owned-copy conversion):

```cpp
reloco::result<reloco::bytes> frozen = std::move(*buf).try_freeze();
```

`bytes` clones by bumping an `rc<T>` refcount (never copying the payload),
and slices are the same O(1) operation, sharing the same backing
allocation while only adjusting a local pointer/length pair:

```cpp
reloco::bytes clone = *frozen;              // refcount bump, no copy
reloco::bytes view = frozen->slice(1, 4);    // shares storage
reloco::bytes front = frozen->split_to(2);   // Rust Bytes::split_to
reloco::bytes rest = frozen->split_off(2);   // Rust Bytes::split_off
```

`try_copy_from(span<const std::byte>, allocator_ref)` allocates a fresh
`bytes` and copies the given span into it (the usual entry point when data
does not already live in a `bytes_mut`). Checked `operator[]` and fallible
`try_at`/`try_slice`/`try_split_to`/`try_split_off` round out bounds-safe
access; `operator==`/`operator!=` compare contents, not identity.

Unlike the real `bytes` crate, `bytes_mut` does not support
`split_to`/`split_off`/`unsplit` (those would require the same shared,
refcounted storage `bytes` uses, turning every mutation into an
alias-check), and `bytes` has no `Buf`-style stateful advancing-cursor
reader -- only the `BufMut`-style `try_put_*` writers on `bytes_mut`. Both
gaps can be layered on top of `as_span()` if/when needed.

## `function<R(Args...)>`

`include/reloco/function.hpp`

Type-erased, allocator-backed callable wrapper (reloco's `std::function`
counterpart). `try_allocate(allocator_ref, F)`/`try_create(F)` wrap any
callable convertible to `R(Args...)`, choosing the cheapest storage tier at
construction time: a bare function pointer (or captureless lambda) stored
directly with no allocation, a small-object-optimization inline buffer
(`function<R(Args...)>::soo_capacity` bytes, alignment up to
`alignof(std::max_align_t)`), or a single heap allocation for anything
larger.

```cpp
auto fn = reloco::function<int(int)>::try_create([captured](int v) noexcept {
  return captured + v;
});
if (fn)
  int result = (*fn)(41);
```

Move-only: `try_clone()` performs an explicit fallible deep copy, failing
with `error::unsupported_operation` if the captured callable is not
`std::is_nothrow_copy_constructible_v` (or if the function is empty).
`operator()` asserts non-empty; `try_call(Args...)` is the checked
alternative, failing with `error::container_empty` instead -- and if `R` is
itself a `result<U>`, `try_call`'s own result is flattened rather than
double-wrapped. `reloco::is_trivially_relocatable<function<R(Args...)>>` is
always `false`: the captured callable may live inline in the SOO buffer, so
relocating the wrapper by copying bytes is only as safe as the (erased)
captured type itself (see [Trivial relocation](relocatable.md)).

## `type_id` / `type_id_of<T>()`

`include/reloco/type_id.hpp`

Opaque, process-wide type identity established without RTTI, matching
Rust's `std::any::TypeId`. `type_id::of<T>()` (or the free-function alias
`type_id_of<T>()`) returns the address of a per-instantiation static data
member as `T`'s identity -- no `typeid`/`<typeinfo>`, no mangled-name
string, no runtime registration. `T` is never decayed for you (unlike
`any::is<T>()`), so `type_id::of<int>()` and `type_id::of<const int>()` are
distinct identities.

```cpp
auto id = reloco::type_id::of<int>();
if (id == reloco::type_id::of<int>())
  // ...
```

A default-constructed `type_id` is a distinct "no type" sentinel
(`operator bool()` is `false`), never equal to `type_id::of<T>()` for any
`T` -- what a type-erased container like `any` returns from its own
`type_id()` accessor when empty. Unlike Rust's own `TypeId` (deliberately
`Eq`/`Hash` only, no `Ord`), reloco also provides
`operator<`/`operator<=`/`operator>`/`operator>=` (via `std::less<const
void *>`, so ordering is at least well-defined and total within a process)
so a `type_id` can be used directly as a `flat_set`/`flat_map` key;
`std::hash<reloco::type_id>` is specialized too, for
`std::unordered_map`/`unordered_set` interop.

`type_id::name()` returns an optional, game-engine-style (Unreal/EnTT
convention) human-readable debug name for `T`, or `nullptr` if none is
registered -- registering a name is always opt-in, never automatic (no
`__PRETTY_FUNCTION__`/`__FUNCSIG__` string-mangling trick), and never
affects equality/ordering/hashing, which are always based solely on the
identity, not the name:

```cpp
reloco::type_id::of<int>().name();          // "int"
reloco::type_id::of<my_widget>().name();    // nullptr, unless registered
```

Register a name for a type with `RELOCO_TYPE_ID_NAME(T, "name")` (usable
at global scope or inside `namespace reloco`, but not inside any other
namespace -- C++ only allows specializing `reloco::type_id_tag` from a
namespace enclosing `reloco`, so name a user type by its qualified name at
global scope; does not end in `;` -- add one at the call site):

```cpp
RELOCO_TYPE_ID_NAME(my_widget, "my_widget");
RELOCO_TYPE_ID_NAME(mylib::widget, "mylib::widget"); // still at global scope
```

Names are already registered out of the box for every fundamental type
(`bool`, the integer/character types, `float`/`double`/`long double`,
`std::nullptr_t`), for `reloco::type_id` itself, and for a handful of
"classic" reloco types: `reloco::error`, `reloco::ordering`,
`reloco::string`/`wstring`, `reloco::string_view`/`wstring_view`, and
`reloco::sso_string`/`wsso_string` (each registered alongside its own
type's definition, in its own header, not centralized in `type_id.hpp`,
matching how this codebase's `std::hash<reloco::X>` specializations are
likewise defined alongside each `X`).

The identity trick relies on every translation unit that instantiates
`type_id_tag<T>` for the same `T` sharing one symbol; a consumer
building a shared library with `-fvisibility=hidden` can otherwise end up
with a separate, non-merged copy per shared object, silently breaking
`type_id`/`any::is<T>()` equality for a `T` shared across that boundary.
Define `RELOCO_ENABLE_EXPORT` (see `reloco_config.hpp`) to opt in to
keeping that symbol at default visibility regardless of the ambient
`-fvisibility` setting; it is opt-in, and a no-op on backends without an
equivalent attribute (e.g. MSVC), since it only matters when `type_id`/
`any` values for a shared `T` actually cross a shared-object boundary.
This only takes effect for a `T` that itself has default visibility (a
fundamental type like `int` always qualifies; an ordinary consumer class
under `-fvisibility=hidden` needs its own explicit default-visibility
annotation too), since a template instantiation's visibility is the
minimum of the template's own and each argument's. `RELOCO_SHARED` forces
`RELOCO_EXPORT` on as well, since every module of such a program sits on a
shared-object boundary.

`RELOCO_TYPE_ID_NAME` lifts that restriction for one type without
exporting the type itself: its specialization carries `RELOCO_EXPORT`
directly, and GCC/Clang do not reduce an attribute written on an explicit
specialization by `T`'s own visibility. Registering a name for a hidden
`T` therefore also gives it one process-wide `type_id` whenever
`RELOCO_EXPORT` is active. A `T` in an anonymous namespace stays TU-local
regardless (internal linkage beats visibility).

`-fvisibility-inlines-hidden` (and Clang's
`-fvisibility-inlines-hidden-static-local-var`) does not affect any of
this: it hides each module's copy of the inline `type_id::of<T>()`, never
the `tag` static data member, and every copy returns the address of the
same merged `tag`.

## `any`

`include/reloco/any.hpp`

Type-erased, allocator-backed single-value container (reloco's `std::any`
counterpart), with no dependency on RTTI: type identity is established via
`reloco::type_id` (see `type_id.hpp` above) instead of
`typeid`/`<typeinfo>`. `try_allocate(allocator_ref, T)`/`try_create(T)` wrap
a copy/move of any decayed, constructible type, choosing the cheapest
storage tier at construction time: a small-object-optimization inline
buffer (`any::soo_capacity` bytes, alignment up to
`alignof(std::max_align_t)`), or a single heap allocation for anything
larger. `try_allocate(allocator_ref, std::in_place_type<T>, args...)`/
`try_create(std::in_place_type<T>, args...)` construct `T` in place instead,
avoiding the extra move/copy. As Rust's `Any: 'static`, the value must borrow nothing that dies
before the program ends: every constructor takes it `RELOCO_REQUIRE_STATIC`,
and reloco-tidy reports a view of a local or of an object's data put into an
`any`. Store an owning value instead (a `reloco::string`, not a view of one).

```cpp
auto value = reloco::any::try_create(42);
if (value && value->is<int>())
  int n = value->get<int>();
```

Move-only: `try_clone()` performs an explicit fallible deep copy, dispatching
through `construction_helpers::try_clone_at` (see `construction_helpers.hpp`)
-- the held type's own `try_clone`/`try_allocate`/`try_create` if it
implements one, falling back to plain nothrow copy-construction -- and
failing with `error::unsupported_operation` if none of those apply (or if
the instance is empty). `is<T>()` reports whether the instance is non-empty
and holds exactly `std::decay_t<T>`. Access follows the usual tri-tier
convention: `get<T>()` asserts non-empty and type-matching; `try_get<T>()` is
the checked alternative, returning `result<T &>`
(failing with `error::container_empty` if empty, or `error::invalid_argument`
on a type mismatch); `unsafe_get<T>()` skips the check entirely (only a
`RELOCO_DEBUG_ASSERT`). `reloco::is_trivially_relocatable<any>` is always
`false`: the held value may live inline in the SOO buffer, so relocating
the wrapper by copying bytes is only as safe as the (erased) held type
itself (see [Trivial relocation](relocatable.md)).

A parallel, Rust-flavored surface mirrors Rust's `std::any::Any` trait on
top of the same dispatch: `type_id()` (Rust's `Any::type_id`) returns the
held value's `reloco::type_id` (the "no type" sentinel if empty) --
`type_id().name()` additionally gives an optional debug name if one was
registered for the held type (see [`type_id`](#type_id--type_id_oft)
above), `nullptr` otherwise; `downcast_ref<T>()`/`downcast_mut<T>()` (Rust's `Any::downcast_ref`/
`downcast_mut`) return `optional<const T &>`/`optional<T &>` instead of
asserting; and
`downcast<T>() &&` (Rust's `Any::downcast`, consuming) moves the held `T`
out into a `result<T>` (`error::container_empty`/`error::invalid_argument`
on failure) rather than Rust's `Result<Box<T>, Box<dyn Any>>`, since every
fallible reloco operation returns `reloco::result<T>` and handing back the
original, differently-typed `any` on failure would require a second error
type.

## `collection_view<T>` / `mutable_collection_view<T>` / `collection_view_traits<Container>`

`include/reloco/collection_view.hpp`

Type-erased, non-owning views over an *adapted* sequence container
(`reloco::span<T>`, `reloco::array<T, N>`, `std::array<T, N>`,
`std::span<T>`, ...), matching `allocator_ref`'s customization-point shape:
a two-word handle (an untyped context pointer plus a `const vtable *`), no
virtual base class, no RTTI, no allocation of its own. There is
deliberately no structural detection ("any type that happens to have
`size()`/`begin()`/`end()`"): a container type is only usable through these
views once someone specializes `collection_view_traits<Container>` for it,
exactly like `allocator_ref` requires an explicit `allocator_traits<Tag>`
specialization. Every required accessor must be supplied explicitly by the
adapter author; optional capabilities (contiguous `data()` access, mutable
access) are switched on by required `static constexpr bool` flags
(`has_data`, `is_mutable`) on the traits specialization, mirroring how
`allocator_ref::can_expand_in_place()`/`can_reallocate()`/`can_advise()`
report an optional backend operation.

`collection_view<T>` is *unconditionally read-only*: every accessor
(`size`/`empty`/`at`/`try_at`/`unsafe_at`/`data`/`try_data`/`unsafe_data`/
`for_each`) returns or visits `const T &`/`const T *`, regardless of
whether the bound container or `T` itself is `const`-qualified.
`mutable_collection_view<T>`, derived from `collection_view<T>`, is the
*only* way to obtain write access: its converting constructor additionally
requires the adapter's `is_mutable` flag and a non-`const` lvalue container,
and it adds `T &`/`T *`-returning overloads of `at`/`try_at`/`unsafe_at`/
`data`/`try_data`/`unsafe_data`/`for_each` alongside the read-only ones it
inherits.

```cpp
reloco::array<int, 3> a{1, 2, 3};

reloco::collection_view<int> view(a);       // read-only
int total = 0;
view.for_each([&](const int &v) { total += v; });

reloco::mutable_collection_view<int> mview(a); // requires a non-const array
mview.at(0) = 100;                             // a[0] == 100
```

Both converting constructors are `explicit`: binding a container is always
a deliberate, visible step at the call site, never an implicit conversion.
Neither view allocates, copies, or owns the underlying container: like
`span`/`allocator_ref`, the referenced container must outlive every view
built from it.

Built-in `collection_view_traits` adapters ship for `reloco::span<T>`,
`reloco::array<T, N>`, `std::array<T, N>`, and `std::span<T>` (the last
gated behind `RELOCO_HAS_STD_SPAN`). No adapters for owning/node-based
containers (`std::vector`, `std::list`, `std::map`, ...) are provided yet;
see the `collection_view_traits` primary template's documentation for the
full contract required to add one.

## `mutable_container_ref<T, Key = void>` / `container_ref_traits<Container>`

`include/reloco/container_ref.hpp` (core, no built-in adapters),
`include/reloco/container_ref_std.hpp` (opt-in `std::vector`/`std::map`
adapters)

Type-erased, non-owning handle allowing *structural* mutation of an adapted
container (growing, inserting, erasing, clearing) as well as
indexed/keyed access to its existing elements -- unlike
`mutable_collection_view`, which only mutates elements already present and
never resizes the container. Same customization-point shape as
`allocator_ref`/`collection_view`: a container is only usable here once
someone specializes `container_ref_traits<Container>` for it; there is no
structural detection.

`mutable_container_ref<T, Key = void>` is an alias picking between two
implementations based on whether `Key` is `void`:

- `mutable_container_ref<T>` (`Key = void`): a *sequence* container handle
  (`container_ref_traits<Container>::is_associative == false`). Offers
  `try_push_back`/`try_push_front`/`try_insert_at(index,
  value)`/`try_erase_at(index)`/`clear()`, `for_each(Fn)` (implemented
  generically over `at`/`size` -- no separate trait hook needed, since this
  contract targets index-addressable "vector-like" containers), and
  `at`/`try_at`/`unsafe_at(index)` for existing elements.
- `mutable_container_ref<T, Key>` (`Key` other than `void`): an
  *associative* container handle (`is_associative == true`). Offers
  `try_insert_at(key, value)`/`try_erase(key)`/`clear()`, `for_each(Fn)`
  (via a required trait-level iteration hook, since there is no index
  concept to fall back on), and `at`/`try_at`/`unsafe_at(key)` for existing
  entries.

```cpp
std::vector<int> v{1, 2, 3};
reloco::mutable_container_ref<int> ref(v);
ref.try_push_back(4);          // v == {1, 2, 3, 4}
ref.try_insert_at(0, 0);       // v == {0, 1, 2, 3, 4}
ref.at(0) = 100;                // v == {100, 1, 2, 3, 4}
```

Every fallible trait function the adapted container cannot support (e.g. a
container with no efficient front-insertion, or inserting a key that
already exists) must still be implemented by the traits specialization --
it simply reports that through its own `result<void>` (e.g.
`reloco::unexpected(error::unsupported_operation)`, `error::already_exists`,
`error::not_found`) rather than being gated by a separate capability flag.

`container_ref_std.hpp` is deliberately a separate header from
`container_ref.hpp`: its `std::vector<T>`/`std::map<Key, Value>` adapters
wrap standard-library operations that allocate and may throw, which the
rest of reloco avoids; only a caller who explicitly `#include`s this header
opts into that behavior. Every adapter function in it wraps the
underlying call in `try`/`catch (...)`, converting any thrown exception
into `reloco::unexpected(error::allocation_failed)` -- except under
`-fno-exceptions` (`RELOCO_HAS_EXCEPTIONS == 0`), where the call is made
unguarded instead, since `try`/`catch` isn't valid syntax in that mode.

## `sink` / `Display<T>` / `Debug<T>`

`include/reloco/fmt.hpp`

A type-erased, zero-allocation output sink (`sink`: opaque `ctx` pointer +
stateless `write`/`put`/`push_back` callback, deliberately laid out to
match microfmt's own `sink` over the same `reloco::string_view`) plus two
opt-in customization points, matching Rust's `std::fmt::Display` and
`std::fmt::Debug`:

- `Display<T>`: how `T` renders itself for user-facing display.
- `Debug<T>`: how `T` renders itself for debugging/diagnostics.

Same customization-point shape as `collection_view_traits<Container>`:
both templates are intentionally left undefined, and a specialization must
supply `static void format(const T &value, const reloco::sink &out) noexcept;`.
`has_display_v<T>`/`has_debug_v<T>` SFINAE-detect whether a valid
specialization exists.

reloco itself never specializes `Display`/`Debug` for any of its own types
and this header contains no formatting code of any kind -- adapting a type
(and writing the formatting logic) is left entirely to the consumer, e.g. a
higher-level formatting library bridging its own customization points to
these.

```cpp
struct point { int x, y; };

template <> struct reloco::Display<point> {
  static void format(const point &p, const reloco::sink &out) noexcept {
    out.write("(");
    out.put(static_cast<char>('0' + p.x));
    out.write(", ");
    out.put(static_cast<char>('0' + p.y));
    out.write(")");
  }
};

static_assert(reloco::has_display_v<point>);
static_assert(!reloco::has_debug_v<point>);
```

## `value_ptr<T>` / `value_ref<T>`

`include/reloco/value_ptr.hpp`, `include/reloco/value_ref.hpp`

Non-owning pointer/reference wrappers that document a borrowed relationship
without taking ownership, and reject binding to prvalue temporaries at
compile time so a borrow can never quietly outlive its source. `value_ptr`
is nullable (`operator bool`, defaults to null); `value_ref` is always
non-null and convertible to/from `value_ptr`. See
[Lifetime safety](lifetime-safety.md).

## `checked_value<T>`

`include/reloco/checked_value.hpp`

Move-only wrapper giving Rust-like use-after-move checking to any nothrow
move-constructible `T` (plus a `T *` partial specialization with an
additional null check on dereference). A moved-from instance is poisoned:
further access asserts and traps, on every compiler; reloco-tidy also
reports the use after move statically. See
[Lifetime safety](lifetime-safety.md). `reloco::is_trivially_relocatable<
checked_value<T>>` mirrors `T`'s own relocatability; `checked_value<T *>` is
always relocatable (see [Trivial relocation](relocatable.md)).

## `cell<T>` / `ref_cell<T>`

`include/reloco/cell.hpp`

Interior-mutability wrappers matching Rust's `std::cell::Cell<T>`/
`std::cell::RefCell<T>`: both allow mutating the wrapped value through a
shared (`const`) reference, deliberately opting out of the ordinary
`const`/non-`const` reference rules every other reloco container enforces.
Both are single-threaded only (`!Sync`, in Rust's terms); see `mutex.hpp`
for a thread-safe alternative.

`cell<T>` has no runtime bookkeeping: `set(T)`/`replace(T)` only ever move
the value in and out, so they work for any `T`, callable through a `const
cell<T>&`:

```cpp
const reloco::cell<int> c(1);
c.set(2);                 // mutation through a const reference
const int old = c.replace(3);
assert(old == 2 && c.get() == 3);
```

`get()` additionally requires a `noexcept` copy constructor (Rust's `T:
Copy` bound), since it is the only accessor that hands back a copy rather
than moving; `take()` requires `T` to be default constructible (Rust's `T:
Default` bound on `Cell::take`) and replaces the value with `T()`,
returning the previous one. As in Rust, `swap(other)` exchanges two cells'
values, `update(f)` sets the value to `f(get())`, `get_mut()` and
`into_inner()` reach the value through exclusive access or by value,
`as_ptr()` gives its address, and `cell<T>::from_mut(value)` views a plain
value as a cell (`cells_of(span)` does the same for a slice).

`ref_cell<T>` instead borrows a reference to `T` in place, tracking the
borrow state at runtime: at most one exclusive borrow (`mut_guard`), or any
number of concurrent shared borrows (`ref_guard`), may be outstanding at
once. `try_borrow()`/`try_borrow_mut()` are the fallible tier, returning
`result<ref_guard>`/`result<mut_guard>` with `error::busy` on conflict;
`borrow()`/`borrow_mut()` are the checked tier that `RELOCO_ASSERT` instead,
matching Rust's own panicking `RefCell::borrow()`/`borrow_mut()`. Both guard
types are move-only RAII types that release their borrow on destruction,
and reloco-tidy reports use-after-move of a guard, as for any owned value.
`get_mut()` bypasses borrow tracking entirely for callers that already hold
an exclusive `ref_cell&` (Rust's `RefCell::get_mut()`, which borrows `&mut
self` at compile time instead). `as_ptr()` (Rust's `RefCell::as_ptr()`) gives
the value's address with no borrow counted: taking it is safe, reading through
it is unsafe, for a protocol of the caller's own (readers a gate admits while
no exclusive borrow writes what they read).

The rest of Rust's `RefCell` surface is there too, each trapping on a
conflicting borrow as Rust panics: `replace(value)`, `replace_with(f)`,
`swap(other)`, `take()` and `into_inner()`; `try_borrow_unguarded()` is the
unsafe uncounted shared borrow. A guard's `clone()` (`Ref::clone`) counts one
more shared borrow, and `map_split(f)` (`Ref::map_split`/`RefMut::map_split`)
splits a borrow into two parts. Copying a `ref_cell` is Rust's `clone`: it
borrows the source and gives a fresh, unborrowed cell (assignment is
`clone_from`); moving one requires that nothing borrows it.

```cpp
reloco::ref_cell<std::string> rc(std::string("hello"));
{
  auto shared = rc.try_borrow();
  assert(shared.has_value() && **shared == "hello");
  auto conflict = rc.try_borrow_mut();
  assert(!conflict.has_value() && conflict.error() == reloco::error::busy);
}
auto exclusive = rc.borrow_mut(); // checked tier: traps instead of failing
*exclusive = "world";
```

## `cow<T>` / `cow_traits<T>`

`include/reloco/cow.hpp`

Clone-on-write wrapper matching Rust's `std::borrow::Cow<'a, T>`: holds
either a borrowed reference to a `T` it doesn't own, or an owned `T` it
does, and defers the (fallible) clone until the borrowed case is actually
mutated. Move-only -- copying a `cow<T>` would either have to silently
clone (fallible, surprising for a copy constructor) or silently alias
(unsound), so `try_clone()` provides an explicit fallible deep copy
instead.

Which state a `cow<T>` starts in is selected by overload resolution, not a
tag type:

```cpp
std::string original = "hello";
reloco::cow<std::string> borrowed(original);            // const T&: borrowed
reloco::cow<std::string> owned(std::string("owned"));   // T&&: owned

assert(borrowed.is_borrowed());
assert(owned.is_owned());

auto &mutated = borrowed.to_mut(); // clones on first mutation, then owned
mutated += " world";
assert(borrowed.is_owned());
```

`get()`/`operator*`/`operator->` read through either state without
cloning. `to_mut()` clones-if-borrowed and returns a mutable reference,
transitioning `*this` to owned. `into_owned()` is rvalue-qualified and
consumes `*this`, returning a `T` by value (cloning only if still
borrowed). `try_clone()` performs an explicit deep copy regardless of
state.

The clone step itself is a customization point: `cow_traits<T>::try_clone`
defaults to forwarding to `construction_helpers::try_clone<T>` (the same
tiered `try_clone(alloc)`/`try_clone()`/copy-construct dispatch used
elsewhere in reloco), but can be specialized per-`T` to override how (or
whether) a borrowed value is cloned into an owned one:

```cpp
template <>
struct reloco::cow_traits<my_type> {
  static reloco::result<my_type> try_clone(reloco::allocator_ref alloc,
                                            const my_type &source) {
    return my_custom_clone(alloc, source);
  }
};
```

## `non_zero<T>`

`include/reloco/non_zero.hpp`

Rust `NonZeroU8`/`NonZeroI32`/... equivalent: wraps an integral `T` that is
statically known to never be `0`. The invariant is checked once, at
construction, rather than re-checked on every use, so it also documents
"this parameter is never zero" directly in a function signature. Follows
reloco's tri-tier construction convention: `try_create(value)` returns
`result<non_zero<T>>`, failing with `error::invalid_argument` for a `0`
argument; `unsafe_create(value)` is a debug-only-checked escape hatch for a
caller that has already proven the value is non-zero. `get()` and the
implicit conversion to `T` are always sound and `constexpr`.

```cpp
auto nz = reloco::non_zero<int>::try_create(4);
assert(nz.has_value());
int quotient = 100 / nz.value(); // implicit conversion to T
assert(!reloco::non_zero<int>::try_create(0).has_value());
```

Rust's `NonZero` arithmetic, without compiler builtins: `checked_add`/
`saturating_add` (unsigned), `checked_mul`/`saturating_mul`, `checked_pow`/
`saturating_pow`, `leading_zeros`, `trailing_zeros`, `count_ones`,
`is_power_of_two`, `ilog2`, `ilog10`, and for signed types `is_positive`,
`is_negative`, `checked_abs`, `checked_neg`, `unsigned_abs`; `min_value()`/
`max_value()`. The checked forms return `optional<non_zero>`.

## `int_ops.hpp`

`include/reloco/int_ops.hpp`

Free functions porting Rust's four explicit integer-arithmetic families to
`result<T>`/plain-`T` return types, plus a generic range-checked numeric
cast. No new class -- these mirror Rust's inherent integer methods
(`i32::checked_add`, `checked_div`, ...) directly, the same way
`wrapping<T>`/`saturating<T>` (below) build on top of them for
operator-overloaded newtypes:

- `checked_add/sub/mul/div/rem(a, b)` return `result<T>`, failing with
  `error::integer_overflow` (or `error::division_by_zero` for `div`/`rem`
  with a zero divisor) instead of invoking undefined behavior (signed) or
  silently wrapping (unsigned).
- `checked_neg(a)` returns `result<T>`, failing for signed
  `numeric_limits<T>::min()` and for any nonzero unsigned `T`.
- `checked_abs(a)` (signed `T` only) returns `result<T>`, failing for
  `numeric_limits<T>::min()`.
- `wrapping_add/sub/mul(a, b)` always return a `T`, with well-defined
  modulo-2^N wraparound (applied to signed types via a two's-complement
  bit-pattern reinterpretation, matching Rust's `wrapping_*`).
- `saturating_add/sub/mul(a, b)` always return a `T`, clamped to
  `[numeric_limits<T>::min(), numeric_limits<T>::max()]`.
- `overflowing_add/sub/mul(a, b)` always return an `overflowing_result<T>`
  (a `{T value; bool overflowed;}` pair).
- `checked_cast<To>(from)` converts an integral value to a different
  integral type `To`, failing with `error::integer_overflow` if it doesn't
  fit, matching Rust's `TryFrom`/`TryInto` for integers. Correct across
  every signed/unsigned and differing-width combination -- comparisons are
  widened to `intmax_t`/`uintmax_t` rather than narrowed into `From`/`To`
  directly, which would itself be able to overflow.

There is deliberately no `checked_div`/`checked_rem`/`checked_cast`
*operator* overload anywhere in reloco -- only `wrapping<T>`/`saturating<T>`
overload `+`/`-`/`*` (see below), since division and casting have no
sensible implicit wrap/saturate fallback.

```cpp
auto sum = reloco::checked_add<int32_t>(a, b);
if (!sum.has_value()) { /* handle reloco::error::integer_overflow */ }

auto q = reloco::checked_div<int>(10, 0);
assert(q.error() == reloco::error::division_by_zero);

auto narrowed = reloco::checked_cast<int8_t>(int32_t{300});
assert(!narrowed.has_value()); // doesn't fit in int8_t
```

Note: like `wrapping<T>`/`saturating<T>` below, every function here is
marked `constexpr` (always legal), but a call that goes through
`result<T>`'s `expected<T, error>` internals can't actually be *evaluated*
as a constant expression under C++17 specifically (`result<T>` isn't a
C++17 literal type) -- only C++20 and later can `static_assert` on the
outcome of e.g. `checked_add`.

## `atomic_ops.hpp`

`include/reloco/atomic_ops.hpp`

Free functions, in the `reloco::atomic` namespace, filling the handful of
gaps between C++17 `std::atomic<T>` and Rust's
`std::sync::atomic::Atomic*` API surface. There is deliberately no
`reloco::atomic<T>` wrapper type: Rust's `load`/`store`/`swap`/
`compare_exchange(_weak)`/`fetch_add`/`fetch_sub`/`fetch_and`/`fetch_or`/
`fetch_xor` already exist on `std::atomic<T>` with equivalent semantics, so
wrapping them again would add naming differences only, not capability --
per this project's own rule, a Rust API that doesn't extend anything over
what the standard library already provides isn't ported. Only the two
genuine gaps are ported, as free functions taking a `std::atomic<T> &`:

- `atomic::fetch_max(a, val, order)`/`atomic::fetch_min(a, val, order)`
  atomically replace `*a` with `std::max(*a, val)`/`std::min(*a, val)`,
  returning the *previous* value, matching Rust's `AtomicT::fetch_max`/
  `fetch_min`. `std::atomic<T>::fetch_max`/`fetch_min` only became
  standard in C++26; on an older standard library these fall back to a
  portable `load`+`compare_exchange_weak` retry loop (and simply forward
  to the native member function when it's already available). Defined for
  integral and pointer `T`, exactly like `std::atomic<T>::fetch_add`.
- `atomic::fetch_update(a, success_order, failure_order, f)` repeatedly
  reads `*a`, calls `f(current)` -- a callable returning `optional<T>`
  (see `optional.hpp`) -- and attempts to `compare_exchange_weak` the
  result in, retrying with the freshly observed value on a CAS failure.
  It stops immediately, without storing, if `f` returns an empty
  `optional<T>` ("give up"), and returns `expected<T, T>`: the value
  immediately before the successful update on success, or the last value
  `f` was given when it gave up, as the "error" -- exactly matching Rust's
  `AtomicT::fetch_update(set_order, fetch_order, f) -> Result<T, T>`
  (`f: FnMut(T) -> Option<T>`). `std::atomic<T>` has no equivalent
  CAS-loop convenience at any C++ version, so this one is a genuine
  capability gap rather than a naming difference. Two convenience
  overloads exist: a 3-argument one taking a single `order` used for both
  the success and (downgraded, where required) failure order, and a
  2-argument one defaulting to `std::memory_order_seq_cst`.

```cpp
std::atomic<int> counter{5};
int previous = reloco::atomic::fetch_max(counter, 10); // previous == 5, counter == 10

auto result = reloco::atomic::fetch_update(counter, [](int current) -> reloco::optional<int> {
  if (current >= 20)
    return reloco::optional<int>(); // give up, don't store
  return reloco::optional<int>(current + 1);
});
if (result)
  use(result.value()); // value immediately before the update
else
  use(result.error()); // last value `f` saw before giving up
```

## `wrapping<T>` / `saturating<T>`

`include/reloco/wrapping.hpp`, `include/reloco/saturating.hpp`

Rust `std::num::Wrapping<T>`/`std::num::Saturating<T>` equivalents: integral
newtypes whose `+`/`-`/`*`, unary `-`, and `++`/`--` operators always
resolve overflow a specific way, instead of relying on the caller
remembering to call the right free function from `int_ops.hpp` at every
arithmetic expression:

- `wrapping<T>` always wraps modulo-2^N (`wrapping_add`/`wrapping_sub`/
  `wrapping_mul`), exactly like plain unsigned arithmetic, but also for a
  signed `T` (avoiding the undefined behavior plain `T` arithmetic would
  invoke on signed overflow).
- `saturating<T>` always clamps to `[numeric_limits<T>::min(),
  numeric_limits<T>::max()]` (`saturating_add`/`saturating_sub`/
  `saturating_mul`) instead of overflowing.

Both get `get()` and an implicit conversion to `T` (so they compare/print
like a plain integer), a `std::hash` specialization, and are usable in a
`constexpr` context for values within range (an overflowing/saturating
operation internally goes through `checked_add`/`checked_sub`/
`checked_mul`'s `result<T>`, which isn't a literal type under C++17, so
only the non-overflowing, `get()`-only paths are guaranteed `constexpr`
under C++17 specifically). Neither type overloads `/`/`%` (division by
zero has no wrapping/saturating equivalent to fall back to) — use
`int_ops.hpp`'s free functions directly for division.

```cpp
reloco::wrapping<uint8_t> counter(250);
counter += reloco::wrapping<uint8_t>(10);
assert(counter.get() == 4); // wrapped, not UB or clamped

reloco::saturating<uint8_t> health(200);
health -= reloco::saturating<uint8_t>(255);
assert(health.get() == 0); // clamped to the type's minimum
```

## `checked<T>`

`include/reloco/checked.hpp`

A third integral newtype alongside `wrapping<T>`/`saturating<T>`, for
arithmetic that has no defined "always succeeds" answer worth baking into
an operator overload. `checked<T>` wraps a `T` and exposes
`try_add`/`try_sub`/`try_mul`/`try_div`/`try_rem`/`try_neg`/`try_abs`
(mirroring `int_ops.hpp`'s `checked_*` free functions), each returning
`result<checked<T>>` instead of a plain `checked<T>` -- deliberately named
methods rather than operator overloads, so a caller can't silently drop
the failure the way `a + b` discarding a `result<T>` return value would
(reloco's `[[nodiscard]]` on `expected<T, E>` still catches that mistake,
but a named `try_*` method reads as fallible at the call site the same way
every other `try_*` operation in reloco does). `try_div`/`try_rem` fail
with `error::division_by_zero` for a zero divisor; `try_abs` is signed-`T`
only, matching Rust (which has no `checked_abs` for unsigned integers).

```cpp
reloco::checked<int32_t> a(std::numeric_limits<int32_t>::max());
auto sum = a.try_add(reloco::checked<int32_t>(1));
assert(!sum.has_value());
assert(sum.error() == reloco::error::integer_overflow);

auto chained = reloco::checked<int>(10).try_div(reloco::checked<int>(2)).and_then(
    [](reloco::checked<int> half) { return half.try_mul(reloco::checked<int>(3)); });
assert(chained.value() == 15);
```

## `fixed_point<Rep, FracBits>`

`include/reloco/fixed_point.hpp`

A `Q(bits(Rep)-FracBits).FracBits` binary fixed-point number -- for
fractional quantities (decay factors, ratios, load averages, ...) on
freestanding/no-FPU targets that can never touch floating point, exactly
the same motivation `duration.hpp`'s own docs give for avoiding
`std::chrono::duration`'s floating-point-period conversions. `Rep` is a
plain integral storage type (or, once a native integer isn't wide enough,
a `fixed_int<N, Signed>` -- see `fixed_int.hpp` below); `FracBits` is how
many of `Rep`'s low bits represent the fraction -- `fixed_point<std::uint32_t,
11>` matches the classic Unix/Linux `calc_load()` `FIXED_1`/`FSHIFT`
convention (`Q21.11`) almost exactly.

`from_raw(Rep)`/`raw()` move a pre-scaled bit pattern in/out directly;
`from_int(value)`/`to_int()` convert to/from a plain integer (`to_int()`
truncates toward zero, never undefined behavior); `fractional_percent()`
renders the fractional part as a rounded `0..=100` integer, a
floating-point-free way to format a value the way `/proc/loadavg` does
(`"<to_int()>.<fractional_percent()>"`). `+`/`-`/`*`/`/` and the usual
comparisons operate on the scaled representation directly -- `*`/`/` use
a widened intermediate (`fixed_int.hpp`'s `next_wider_t<Rep>`, recursively
double-width all the way up) so the scale doesn't lose precision, but
every operator is otherwise plain, unchecked arithmetic: silent
wraparound/truncation on overflow, and dividing by a zero `fixed_point` is
undefined behavior, exactly matching plain integer `+`/`-`/`*`/`/`'s own
existing failure modes (see `int_ops.hpp` for explicit `checked_*`
alternatives for *integers*; this header deliberately does not duplicate
that machinery for the scaled fixed-point domain, matching
`wrapping<T>`/`saturating<T>`'s own choice not to overload `/`/`%` at
all). `fixed_point::pow(base, exponent)` raises `base` to `exponent` via
exponentiation by squaring (`O(log exponent)` multiplications) -- the
operation a geometric decay/compounding computation (an exponential
moving average fast-forwarded over many elapsed sampling quanta at once,
compound interest, ...) needs.

`sqrt()` is exact integer square-root math (the classic binary
"digit-by-digit" algorithm over the widened raw bit pattern -- no series,
no approximation error beyond `Rep`'s own fixed-point quantization);
defined as `0` for a negative value (signed `Rep` only) instead of
undefined behavior. `exp()` (`e^x`) has no such closed-form algorithm, so
it range-reduces its argument (`e^x = (e^(x/2^k))^(2^k)`, choosing `k` so
`|x/2^k| <= 1`, the same "scaling and squaring" trick real floating-point
`expm1`/matrix-exponential implementations use) and evaluates a 16-term
`1/n!` Taylor series over the reduced argument via `taylor_eval` (below);
both use a fixed, not adaptive/error-bounded, iteration count -- treat
them as a convenient approximation, not a numerically-rigorous `<cmath>`
replacement.

`taylor_eval(coefficients, x)` is the free function template `exp()`
itself is built on, exposed because it is independently useful: it
evaluates `coefficients[0] + coefficients[1]*x + coefficients[2]*x^2 + ...`
at `x` via Horner's method (`coefficients.size() - 1` multiply-adds, not a
separate `pow` per term) over *any* caller-supplied `span<const
fixed_point<Rep, FracBits>>` -- not tied to `exp()`'s own `1/n!` table at
all, so a caller with its own precomputed series (`sin`/`cos`/`log1p`/a
curve fit, ...) can reuse it directly; an empty `coefficients` evaluates
to `0`.

```cpp
using q21_11 = reloco::fixed_point<std::uint32_t, 11>;

auto decay = q21_11::from_raw(1884); // ~0.92, Linux's own EXP_1 constant
auto decayed_many_steps = q21_11::pow(decay, 1000); // O(log 1000), not 1000 multiplications

auto load = q21_11::from_int(2) + q21_11::from_raw(472); // ~2.23
assert(load.to_int() == 2);
assert(load.fractional_percent() == 23);

auto root = q21_11::from_int(2).sqrt();      // ~1.41421 (exact floor at this Q-format's precision)
auto e = q21_11::from_int(1).exp();          // ~2.71828

reloco::array<q21_11, 2> coefficients{q21_11::from_int(2), q21_11::from_int(3)};
auto linear = reloco::taylor_eval(reloco::span<const q21_11>(coefficients), q21_11::from_int(4)); // 2 + 3*4 == 14
```

## `fixed_int<N, Signed>`

`include/reloco/fixed_int.hpp`

An arbitrary fixed-precision integer, `N` bits wide (`N` must be a power
of two, at least 8), feedable to `fixed_point<Rep, FracBits>` as `Rep`
once `N` outgrows whatever native integer width the target compiler
offers. For every `N` a mainstream compiler can plausibly represent
natively -- 8/16/32/64 bits always, 128 bits when the `__int128`/
`unsigned __int128` compiler extension is available (`RELOCO_HAS_INT128`,
detected via the portable `__SIZEOF_INT128__` feature-test macro) --
`fixed_int<N, Signed>` is a plain alias for that native type, no wrapper,
no overhead. Only once `N` exceeds what the compiler natively offers
(`N >= 256`, or `N == 128` without the `__int128` extension) does it fall
back to `detail::wide_int<N, Signed>`, a portable, software,
two's-complement, 32-bit-limb bignum implementing the same
`+`/`-`/`*`/`/`/`%`/comparisons/shifts/`&`/`|`/`^`/`~` surface a native
integer has (schoolbook multiply, shift-subtract long division -- `O(N)`/
`O(N^2)`, not single-instruction, but otherwise a drop-in `Rep`).
`fixed_uint<N>` is `fixed_int<N, false>` spelled out.

`fixed_point<Rep, FracBits>` itself places no upper bound on `Rep`'s
width: its own widened `*`/`/` intermediate is `fixed_int.hpp`'s
`next_wider_t<Rep>`, an open-ended chain (`8 -> 16 -> 32 -> 64 -> 128 ->
256 -> 512 -> ...`) that recurses into `wide_int` only once (and exactly
as far as) the native chain runs out -- so picking a wider `fixed_int<N>`
as `Rep` is enough to get more precision everywhere `fixed_point` already
works, including `sqrt()`/`exp()`/`taylor_eval`.

```cpp
using u256 = reloco::fixed_uint<256>;
using big_q = reloco::fixed_point<u256, 64>;

auto a = big_q::from_int(1'000'000'000);
auto b = big_q::from_int(3);
auto product = a * b; // exact, no 64-bit overflow despite the huge scale
assert(product.to_int() == u256(3'000'000'000));
```

## `allocator_ref` / `allocator<Tag>` / `allocator_traits<Tag>`

`include/reloco/allocator.hpp`

Type-erased, two-word handle (`allocator_ref`) to an allocator backend
described by a `Tag` + `allocator_traits<Tag>` specialization — no virtual
base class, no vtable-carrying inheritance. Every operation
(`allocate`/`deallocate`/`expand_in_place`/`reallocate`/`advise`) returns
`reloco::result<T>` and is marked `RELOCO_UNSAFE` (raw sized
pointers, no bounds-tracked alternative). See
[Extending reloco](extending.md) for how to add a new backend.

## `heap_allocator_tag` / `default_allocator()`

`include/reloco/heap_allocator.hpp`, `include/reloco/default_allocator.hpp`

`heap_allocator_tag` is the stateless, built-in backend over the process
heap. `default_allocator()` is the process-wide default `allocator_ref`
(similar to Rust's `#[global_allocator]`): out of the box it returns the
heap backend, but an application can replace it wholesale by defining
`RELOCO_DEFAULT_ALLOCATOR_CUSTOM` — see the header's own documentation for
the exact override recipe (a customization-header include cycle makes it
slightly more involved than a plain `reloco_user_config.hpp` define).

`reloco_global_alloc` is `RELOCO_EXPORT`-annotated so a custom hook's
function-local `static` state stays one shared instance across a
`-fvisibility=hidden` shared-library boundary — see the
[`type_id`](#type_id--type_id_oft) note above and `RELOCO_ENABLE_EXPORT` in
`reloco_config.hpp`; the built-in, stateless heap-backed default has no
such state to share, so this only matters for a custom hook shared across
that boundary.

## `pool_allocator<Lock>` / `pool_allocator_tag<Lock>` / `pool_allocator_context<Lock>` / `null_mutex`

`include/reloco/pool_allocator.hpp`

Fixed-block-size `allocator_traits` backend: hands out blocks of exactly
one runtime-configured `block_size`/`block_alignment` (not a template
parameter — construct one `pool_allocator` per size class needed), carved
out of slabs obtained from an upstream `allocator_ref`. Rejects any request
bigger than `block_size` or more aligned than `block_alignment` with
`error::allocation_failed`, exactly like asking a fixed-size slab allocator
(FreeBSD's `uma_zone`, Linux's `kmem_cache`) for something outside its
zone.

```cpp
reloco::pool_allocator<> pool(64, alignof(std::max_align_t),
                              reloco::default_allocator(), 65536);
auto vec = reloco::vector<int>::try_allocate(pool.ref());
```

All bookkeeping — the free-block list and the list of slabs themselves
(for teardown) — is threaded intrusively through the blocks'/slabs' own
memory (the first `sizeof(void*)` bytes of a free block, or of a slab,
link to the next one): no separate tracking allocation is ever made. Each
slab reserves exactly one whole block's worth of space at its front for
that per-slab link. Slab size is configured as an exact `slab_bytes` byte
count (not a block count), so a caller can size each slab request to
whatever granularity matters to the upstream allocator (e.g. a page or
huge page) rather than an arbitrary number of blocks; the number of
*usable* blocks per slab (`slab_bytes / block_size - 1`, after reserving
the header block) is derived from it.

When the free list is empty, allocation releases the pool's internal
`Lock` *before* calling into the (potentially slow/blocking) upstream
allocator, and only reacquires it to splice the newly obtained slab's
blocks onto the free list — the "unlock, allocate, relock" discipline a
kernel slab allocator needs to avoid holding a spinlock across a call that
might block or itself try to acquire a sleepable lock. `Lock` (the one
template parameter) defaults to `null_mutex`, a no-op satisfying the same
`lock()`/`unlock()`/`try_lock()` surface as `reloco::mutex`/
`reloco::spin_lock` (either is a drop-in `Lock` for a genuinely
multi-threaded pool); keep the default when the pool is only ever touched
from a single thread or under some other external synchronization.

`pool_allocator<Lock>` is neither copyable nor movable — it only ever
exposes a type-erased `allocator_ref` via `.ref()`, so nothing needs (or
is able) to relocate the pool itself once other code may already hold
that handle (a real `Lock` like `reloco::mutex` is not movable/copyable
either). Construct it once, in place, for the lifetime it needs to serve;
its destructor returns every slab it is still holding back to the
upstream allocator. `expand_in_place`/`reallocate`/`advise` are
intentionally omitted (every block is a fixed size, so there is nothing
to grow/shrink in place) — `allocator_ref::can_reallocate()`/
`can_advise()` report their absence seamlessly.

## `bucket_allocator<Lock, BucketSizes...>` / `bucket_allocator_tag<Lock, BucketSizes...>` / `bucket_allocator_context<Lock, BucketSizes...>`

`include/reloco/bucket_allocator.hpp`

General-purpose `allocator_traits` backend combining a compile-time list
of `pool_allocator`s (see above), one per size "bucket", routing each
request to the smallest configured bucket that fits:

```cpp
reloco::bucket_allocator<reloco::null_mutex, 16, 32, 64, 128, 256> pool(
    alignof(std::max_align_t), reloco::default_allocator(), 65536);
auto vec = reloco::vector<int>::try_allocate(pool.ref());
```

`BucketSizes...` must be listed in strictly ascending order (a
`static_assert`, not a runtime check). Every bucket shares one
`alignment` (a constructor parameter, not part of `BucketSizes`) and one
upstream `allocator_ref` every bucket's own `pool_allocator_context<Lock>`
obtains its slabs from. A request that fits some bucket but whose
alignment exceeds `alignment` fails with `error::allocation_failed` --
that bucket's own pool rejects it, exactly like `pool_allocator` itself,
and it is not retried against upstream. A request bigger than the
*largest* configured bucket, however, is forwarded directly to the shared
upstream `allocator_ref` instead of failing -- once nothing configured
fits, there's no smaller size class left to round up to and reject
against, so falling back to upstream keeps `bucket_allocator` usable as a
general-purpose front end rather than one that hard-fails past its
configured range. Bucket selection is a plain linear scan bounded by
`sizeof...(BucketSizes)` -- deliberately simple and deterministic rather
than, say, a binary search, since the bucket count is expected to stay
small.

Deallocation's one subtlety: the `bytes` a caller passes back to
`deallocate()` is not always exactly the bucket size the block was
carved from (a container may record, and later hand back, any value
`<=` the actual capacity `allocate()` returned -- see `allocator.hpp`'s
`mem_block` contract). `deallocate()` re-runs the same bucket-selection
search to recover which bucket the block actually came from, then
forwards *that bucket's own exact block size* to it, since
`pool_allocator_context::deallocate_block` requires an exact match. If
`bytes` exceeds every bucket (the block was one of the direct-to-upstream
allocations above), `deallocate()` forwards straight to the upstream
`allocator_ref` instead, mirroring `allocate()`'s own fallback.

Unlike `pool_allocator` (whose fixed block size leaves no headroom to
grow into), `bucket_allocator` implements `expand_in_place`/`reallocate`:
a bucket's actual block size can exceed the `old_size` a caller records
for it (the same truncation `deallocate()` accounts for above), so
`expand_in_place` can grow a block in place, at no cost, as long as the
new size still fits the block's own bucket -- re-deriving the owning
bucket from `old_size` exactly like `deallocate()` does. This zero-copy
shortcut is compiled out under AddressSanitizer (`RELOCO_ASAN_ENABLED`)
so a sanitizer build keeps exercising `reallocate`'s real
allocate/copy/deallocate path instead of always taking it. `reallocate`
itself is a plain allocate-new/copy-`min(old_size, new_size)`-bytes/
deallocate-old sequence (it may land the new block in a different
bucket, the same bucket, or upstream directly). For a block that was one
of the direct-to-upstream allocations, both operations defer entirely to
the upstream `allocator_ref`'s own `expand_in_place`/`reallocate`
instead, failing if upstream doesn't support it.

`Lock` must always be given explicitly, even to pick the default
`null_mutex` (e.g. `bucket_allocator<null_mutex, 16, 32, 64>`): a
template parameter pack must be the last template parameter, so `Lock`,
preceding `BucketSizes...`, cannot itself default while still letting a
caller supply the (mandatory) bucket list after it. Neither copyable nor
movable, for the same reasons as `pool_allocator<Lock>`.

## `malloc_allocator<Lock>` / `malloc_allocator_tag<Lock>` / `malloc_allocator_context<Lock>`

`include/reloco/malloc_allocator.hpp`

General-purpose, variable-size `allocator_traits` backend providing
classic `malloc`/`free`/`memalign`/`realloc` semantics -- notably,
`free()` takes only a pointer, no explicit size -- by carving memory out
of "arenas" requested on demand from an upstream `allocator_ref`:

```cpp
reloco::malloc_allocator<> heap(reloco::default_allocator(), 65536);

// Direct malloc-style surface (free() needs no size):
auto blk = heap.malloc(128);
heap.free(blk->ptr);

// Or as a type-erased allocator_ref, like any other backend:
auto vec = reloco::vector<int>::try_allocate(heap.ref());
```

Unlike `pool_allocator`/`bucket_allocator` (one, or a fixed compile-time
list of, fixed block sizes), `malloc_allocator<Lock>` hands out blocks of
any runtime size/alignment from a single boundary-tag free list -- every
block, free or in-use, carries a size+in-use header at its front and a
matching footer at its end, so a neighbor in either direction can always
recover a block's extent without a side table, which is what lets
`free()` do without an explicit size. Every allocation also reserves one
hidden `size_t` immediately before the returned pointer, recording the
byte offset back to the block's header; this makes recovering a block's
header from nothing but a user pointer uniform for both naturally-aligned
and `memalign()`-style over-aligned requests, at the cost of that one
extra `size_t` of overhead per allocation.

This backend is meant for exactly the case `pool_allocator`/
`bucket_allocator` don't fit well: a short-lived, variable-size heap
needed only for early boot/bring-up or a bootloader stage, over whatever
backing store happens to be available this early (a fixed static pool via
`stack_allocator`, a bootloader-reserved region, or simply
`default_allocator()`) -- the upstream `allocator_ref` is used generically
and is not assumed to be fixed-size itself. Two behaviors follow from that
transient-heap framing:

- Arenas are requested from upstream lazily, each sized (via
  `default_arena_bytes`, a constructor parameter) to comfortably fit
  whatever request triggered the refill -- a single request too big for a
  `default_arena_bytes`-sized arena simply gets a bigger arena sized to
  fit it exactly, rather than being forwarded straight to upstream the way
  `bucket_allocator` forwards oversized requests.
- `free()` eagerly coalesces a freed block with any free neighbor in
  either direction, and if the result spans an *entire* arena's interior
  (the whole arena is idle again), that arena is returned to upstream
  immediately, rather than waiting for `malloc_allocator`'s own
  destructor the way `pool_allocator`'s slabs are. A transient heap that
  empties out partway through its lifetime gives that memory back
  promptly instead of holding it until teardown.

Each arena begins and ends with a tiny, permanently in-use "sentinel"
block (header+footer only, no payload) -- an ordinary minimum-size
in-use block, not a special case in the coalescing logic -- so a real
block at either end of an arena naturally fails to coalesce past it,
without ever needing an explicit arena-bounds check.

`expand_in_place`/`reallocate` are both supported (unlike `pool_allocator`,
whose fixed block size leaves no headroom to grow into): `expand_in_place`
absorbs an immediately-following free neighbor in place when there's
enough room; `reallocate` tries that first (only when the existing
pointer already satisfies the requested alignment, since in-place growth
never moves the block), then falls back to allocate-new/copy/free-old.
`advise` is intentionally unimplemented.

Like `pool_allocator`, every call into the upstream allocator happens
with this allocator's own `Lock` released first (the same "unlock,
allocate, relock" discipline, for the same reason: never call into a
potentially-blocking upstream allocator while holding the internal lock).
`Lock` defaults to `null_mutex`; pass `reloco::mutex`/`reloco::spin_lock`
for a genuinely multi-threaded heap.

`malloc_allocator<Lock>` is neither copyable nor movable, for the same
reasons as `pool_allocator<Lock>`/`bucket_allocator<Lock, BucketSizes...>`:
it only ever exposes a type-erased `allocator_ref` (via `.ref()`) plus its
own direct `malloc`/`memalign`/`free`/`realloc` surface.

## `semaphore` / `latch`

`include/reloco/semaphore.hpp`, `include/reloco/latch.hpp`

Futex-based (`futex.hpp`) counterparts of C++20's `std::counting_semaphore`
and `std::latch`, for C++17 and freestanding builds. Neither allocates or
is copyable; threads wait on the object's address.

- `semaphore(initial)`: `acquire()` sleeps until a unit is available,
  `try_acquire()` never blocks, `try_acquire_for(duration)` (when
  `instant::now()` exists) gives up after the timeout, and `release(n)` adds
  `n` units. A waiter counter lets `release` skip the wake system call when
  nobody sleeps. There is no fairness guarantee.
- `latch(expected)`: `count_down(n)` subtracts and the arrival that reaches
  zero wakes every waiter; `wait()`, `try_wait()` and `arrive_and_wait(n)`.
  Counting past zero asserts. Unlike `barrier` it never resets, and unlike
  `wait_group` the number of arrivals is known up front.

```cpp
reloco::semaphore slots(4);
slots.acquire();
use_shared_device();
slots.release();

reloco::latch ready(workers);  // each worker: ready.count_down();
ready.wait();                  // the coordinator
```

## `sparse_set<Index>` / `inline_sparse_set<Universe, Index>`

`include/reloco/sparse_set.hpp`

A set of small unsigned integers with O(1) `try_insert`, `erase`,
`contains` and `position`, whose members iterate as one gap-free array
(`dense()`, `begin()`/`end()`). `clear()` is O(1). `erase` moves the last
member into the freed slot and returns `{to, from}` so a parallel array of
per-member data can mirror it. `sparse_set` grows its key range through an
allocator (memory proportional to the largest key); `inline_sparse_set`
holds keys below `Universe` in fixed storage and returns
`error::out_of_range` for larger ones.

```cpp
reloco::inline_sparse_set<64> active;
(void)active.try_insert(7);
(void)active.try_insert(3);
for (const std::uint32_t id : active) { ... }  // 7, 3
```

## `string_interner`

`include/reloco/string_interner.hpp`

Stores each distinct string once and returns a dense 32-bit
`string_interner::symbol` (0, 1, 2, ... in interning order) that compares
and hashes like an integer. `try_intern(text)` returns the existing symbol
or copies the text into an internal `arena_allocator`; `find(text)` looks up
without interning; `resolve(symbol)` returns the text. Views from `resolve`
keep their address until `clear()` or destruction, even across moves of
the interner. Single strings cannot be removed. Failure leaves the
interner unchanged.

## `crc<Params, Mode>` and presets

`include/reloco/crc.hpp`

One `constexpr` engine for any CRC of 8 to 64 bits, described by its
catalogue parameters (`crc_params<T, Width, Poly, Init, RefIn, RefOut,
XorOut, Check>`; `Check` is verified at compile time). Presets: `crc8`
(SMBUS), `crc16_ccitt_false`, `crc16_xmodem`, `crc16_modbus`, `crc32`
(zlib/Ethernet), `crc32c` (Castagnoli), `crc32_mpeg2`, `crc64_xz`,
`crc64_ecma182`. `crc_mode::bitwise` (default) uses no table;
`crc_mode::table` uses a 256-entry `constexpr` table and is faster. Input is
any byte-like span.

```cpp
std::uint32_t whole = reloco::crc32::compute(bytes);
reloco::crc32 running;
running.update(header).update(payload);
std::uint32_t more = reloco::crc32::resume(whole).update(tail).value(); // zlib's crc32(prev, ...)
```

## `random.hpp`

`include/reloco/random.hpp`

Deterministic, non-cryptographic generators: `splitmix64`, `xoshiro256ss`
(with `from_state` and `jump()` for parallel streams) and `pcg32` (seed plus
stream selector). Each meets UniformRandomBitGenerator. Helpers taking any
of them: `next_u64`, `uniform_below(rng, bound)` (no modulo bias),
`uniform_in(rng, lo, hi)` (inclusive, any integer type, full ranges
included), `bernoulli(rng, part, of)` and `shuffle(span, rng)`. With
`RELOCO_ENABLE_FLOAT` there are `uniform_unit` (`[0, 1)` with 53 bits) and
`bernoulli(rng, p)`, too. Never use them for keys or nonces. structo's
`prng.hpp` derives from these and adds hardware seeding.

## `inline_id_allocator<Count>` / `id_allocator`

`include/reloco/id_allocator.hpp`

Hands out the integers below a limit, from a bitmap that is inside (`inline_id_allocator`) or in memory you provide
(`id_allocator`, `id_words_for(count)`).

- **`try_allocate`:** the lowest free id. **`try_allocate_next`:** the next one after the last, so that an id is not soon
  used again.
- **`reserve(id)`, `release(id)`, `contains(id)`:** one particular id. Releasing one that is not in use asserts.
- **`try_lease`:** an `id_lease`, which gives the id back at the end of its scope, or keeps it with `keep()`.

All operations are `const` and lock-free, so threads and interrupt handlers can share it.

## `interval_map<Key, T>` / `inline_interval_map<Key, T, N>`

`include/reloco/interval_map.hpp`

Values for ranges of keys, such as addresses. Both ends belong to a range (`range_inclusive`), and ranges do not
overlap. The entries are sorted in one block of memory: `find` is a binary search.

- **`try_assign(keys, value)`:** also over what is there, which is cut. **`try_insert`:** only where nothing is.
  **`try_erase`:** cuts out a range. All fail before anything is changed.
- **`find(key)`, `overlapping(keys)`, `covers(keys)`:** the entry at a key, those in a range, and whether there is one
  everywhere in it.
- **`find_gap`:** a free range of some size and alignment.

Neighbours with the same value become one entry, if values can be compared.

## `prefix_table<Address, T>` / `inline_prefix_table<Address, T, N>`

`include/reloco/prefix_table.hpp`

Values for prefixes of IPv4 or IPv6 addresses, integers or byte arrays. `find(address)` gives the longest prefix that
fits, with its length and value; `for_each_match` all that fit, the shortest first. An address with bits beyond its prefix
is `invalid_argument`; `prefix_of(address, length)` clears them.

## `unicode_graphemes.hpp`

`include/reloco/unicode_graphemes.hpp`

```cpp
for (const reloco::string_view g : reloco::graphemes(text)) draw(g);       // a flag, a family, an e with an accent
cursor = reloco::previous_grapheme(text, cursor);                         // for the left arrow and backspace
auto label = reloco::first_columns(name, 12);                             // cut off without cutting a character
```

A character that people see may be many code points. `next_grapheme` and `previous_grapheme` find where one ends and
begins, `grapheme_count` counts them, and `grapheme_breaker` takes code points one by one. `text_columns`,
`grapheme_columns` and `code_point_columns` tell how wide they are where all letters have the same width.

UTF-8, of Unicode 17.0, checked with all cases of its `GraphemeBreakTest.txt`. Nothing is allocated, and all of it is
`constexpr`. The tables are made by `scripts/gen-unicode-tables.py`.

With MSVC, compile with `/utf-8` if your program has such text in ordinary string literals: without it, `"\u4F60"` is
stored in the code page of the computer, and may become a question mark. This applies to all headers that take UTF-8.

## `unicode_lines.hpp`

`include/reloco/unicode_lines.hpp`

```cpp
for (const reloco::string_view line : reloco::wrapped_lines(text, 72)) print(line);
```

`wrapped_lines` gives lines of so many columns at most, without the spaces at their ends; a word that is too long for a
line is cut between characters. `line_breaker` gives all places where a line may or must end, for text that is measured
in another way, such as in pixels. It follows the rules of Unicode for all scripts, but Thai, Lao, Khmer and Burmese
would need a dictionary: they are only cut where there are spaces, or if they are too long.

UTF-8, of Unicode 17.0, checked with all cases of its `LineBreakTest.txt`. The table takes 16 KB; that of
`unicode_graphemes.hpp` comes with `wrapped_lines`.

## `unicode_normalize.hpp`

`include/reloco/unicode_normalize.hpp`

```cpp
auto name = reloco::try_normalize(typed, reloco::unicode_form::nfc, alloc);  // result<string>
```

An é is one code point, or an e and an accent: they look the same, but are other bytes. In one of the forms they are the
same. `nfc` is for text that is stored, sent or compared; `nfd` takes letters and marks apart; `nfkc` and `nfkd` also
make `ﬁ` to `fi` and `²` to `2`, for searching. `unicode_quick_check` tells without memory whether a text has a form
already, and `try_append_normalized` puts it at the end of a string.

UTF-8, of Unicode 17.0, checked with all of its `NormalizationTest.txt`. The tables take 57 KB. Very many marks on one
letter do not make it slow.

## `unicode_bidi.hpp`

`include/reloco/unicode_bidi.hpp`

```cpp
auto p = reloco::bidi_paragraph::try_create(text, reloco::bidi_direction::automatic, alloc);
auto runs = p->try_line(from, to, alloc);          // from left to right as they are shown
for (const reloco::bidi_run &r : *runs) draw(text.substr(r.position, r.size), r.is_right_to_left());
```

Text is stored as it is read, but Hebrew and Arabic are shown from right to left, with numbers and other words in them
from left to right. `bidi_paragraph` finds the level of each byte in the first paragraph of a text, and `try_line` the
order of the parts of one line; where lines end is for `unicode_lines.hpp` to say. `try_visual_line` gives a line as it is
shown, for terminals that do not do this themselves; it does not join Arabic letters. `bidi_mirrored` is what is shown
instead of a bracket that goes from right to left.

UTF-8, of Unicode 17.0, checked with all of its `BidiTest.txt` and `BidiCharacterTest.txt`. The tables take 14 KB. It
takes 20 bytes of memory for each code point while it works, and one for each byte afterwards. Text that is made to be
difficult, with brackets and isolates in each other, does not make it slow.

## `json_schema.hpp`

`include/reloco/json_schema.hpp`

```cpp
auto schema = reloco::json_schema::compile(*reloco::json::parse(text), {}, alloc);
auto verdict = schema->check(document, alloc);    // valid; or instance "/port", schema "#/properties/port/maximum"
```

JSON Schema says how a document has to be: which properties it has, of which types, and with which values. `compile`
turns a schema of draft 2020-12 into tables, once; `accepts` and `check` can then be used from several threads. Other
documents that it refers to are given to `compile`: nothing is ever downloaded.

It was checked with the official test suite. What is missing: `\p` and letters beyond ASCII within brackets in
patterns, which `compile` refuses, and vocabularies of one's own. `format` is not checked. A document cannot make it
recurse or run for ever; `json_schema_limits` says how much work is too much. Without `RELOCO_ENABLE_FLOAT`, JSON
numbers with a point cannot be read, but CBOR's can, and are compared exactly.

## `cddl.hpp`

`include/reloco/cddl.hpp`

```cpp
auto spec = reloco::cddl::compile("reading = {name: tstr .size (1..20), celsius: -50..150, ? tags: [+ tstr]}", {}, alloc);
auto verdict = spec->check(bytes, alloc);    // valid; or the offset in the CBOR, and the line of the specification
```

CDDL is the notation in which RFCs describe their CBOR: COSE, CWT, SUIT, SenML and others can be taken as they are.
`compile` turns a specification into tables, once; `accepts` and `check` can then be used from several threads, and read
CBOR as it came, without making a tree of it first. It knows RFC 8610, the grammar of RFC 9682, and of RFC 9165 `.plus`
for integers, `.cat`, `.det` and `.feature`. `.abnf` and other control operators are errors of `compile`.

A choice takes the first that fits, and a repetition all that it can get, as the RFC has it: `[* int, int]` fits
nothing. CBOR cannot make it recurse or run for ever; `cddl_limits` says how much work is too much.

## `xml.hpp` / `xml_document.hpp`

`include/reloco/xml.hpp`, `include/reloco/xml_document.hpp`

```cpp
reloco::xml_reader r(text, alloc);
auto menu = r.next_child(0);                                      // the root
while (auto dish = r.next_child(1)) {                             // the elements in it
  if (!*dish) break;
  auto price = r.attribute("price");
  if (!r.try_text(name)) break;
}

auto doc = reloco::xml_document::try_parse(text, alloc);          // or all of it
if (auto port = doc->root().find("host/port")) use(port->text());

reloco::xml_writer w(sink, alloc, 2);
w.declaration().begin("menu").begin("dish").attribute("price", 7).text("Soup").end().end();
```

The reader is strict: XML 1.0 (fifth edition) with Namespaces in XML, in UTF-8. Nothing recurses. The elements that are
open are in a stack from the allocator that is given, and `xml_limits` bounds it: 256 elements in each other, and 256
attributes and namespaces, unless you say otherwise. Names and texts are views of the document.

Entities are never expanded, other than `&lt;`, `&gt;`, `&amp;`, `&apos;`, `&quot;` and characters by number, so a
document can neither grow while it is read nor have other files read. A `<!DOCTYPE` with declarations of its own is
refused (`unsupported_operation`). The time for a document grows with its size alone: what is compared with all others,
such as the attributes of an element, is bounded by the limits. Checked with the W3C's conformance suite and against
Expat.

## `text_map<T>`

`include/reloco/text_map.hpp`

A radix tree: values for text keys, in the order of their bytes.

```cpp
reloco::text_map<handler> commands(alloc);
(void)commands.try_insert("show version", b);                              // already_exists if it is there
for (const auto e : commands.with_prefix("show ")) print(e.key);           // in order
commands.completion("sh");                                                // as far as it is clear: "show version"
if (auto e = commands.longest_prefix(line)) run(e->value);
```

- **`find`, `find_mut`, `contains`:** a key. The time goes with the length of the key, not with the number of keys, and
  there is no hash for which somebody could choose slow keys.
- **`with_prefix`, `from`, `between`, `begin`:** ranges of keys, in order; `first` and `last`.
- **`longest_prefix`, `for_each_prefix`:** the keys that a text begins with, for routes and rules.
- **`try_insert`, `try_assign`, `erase`, `take`, `erase_prefix`, `erase_if`:** if memory runs out nothing has changed, and removing
  needs none. Places of removed keys are used again.

It finds a key a little faster than a `btree_map<string, T>` (76 instead of 119 ns with 3000 commands, 279 instead of
330 ns with 85000 paths) and takes 10 to 20 % more memory.

## `radix_map<T>`

`include/reloco/radix_map.hpp`

A sparse map from `std::size_t` to `T` that threads read without a lock, for keys that come in groups, such as page
numbers. It is a tree with 64 places in each node, as deep as the largest key needs.

- **`find(guard, key)`, `next(guard, from)`:** a value, and the first key from `from` on, valid until the guard ends. The
  guard comes from an `epoch_thread` of the map's `epoch_collector` (`epoch_reclaim.hpp`).
- **`try_insert`, `try_insert_or_assign`, `erase`:** take a lock, so writers wait for each other but never for readers.
  What they take out is freed by the collector once nobody can be reading it.

`T` is Send and Sync and borrows nothing. A key far from all others needs a node of some 550 bytes for each 6 bits; use a
hash map for scattered keys.

## `typed_index<Tag>`, `index_vector<Id, T>` and `index_map<Id, T>`

`include/reloco/typed_index.hpp`

The number of a block and the number of a value are both 32 bits, and a program that mixes them up compiles. As a
`typed_index` with a tag of its own each is a type of its own. `index_vector` hands them out in order and takes no other
kind; `index_map` keeps something else about the same things, with one value for all that nobody has set.

```cpp
using block_id = reloco::typed_index<struct block_tag>;
using value_id = reloco::typed_index<struct value_tag>;

reloco::index_vector<block_id, block> blocks(alloc);
auto entry = blocks.try_push_back(block{});              // result<block_id>
blocks[*entry].size = 3;                                 // blocks[some_value_id] does not compile
for (const block_id b : blocks.ids()) ...

reloco::index_map<block_id, std::uint32_t> depth(0, alloc); // 0 for all that nobody has set
auto ok = depth.try_set(*entry, 1);
depth[*entry];                                           // 1
```

An index that was made without a number names nothing (`is_none`), and takes no more room for that. Using one, or one
that is too large, is an error of the program (`RELOCO_ASSERT`); a table is full with `capacity_exceeded`. `ids()` gives
all indices for a loop during which elements may be added.

## `list_pool<T>`

`include/reloco/list_pool.hpp`

A vector in each instruction for its operands costs an allocation and 24 bytes or more. A `pooled_list` is 32 bits, and
all elements are in the memory of the pool, in blocks of 4, 8, 16... numbers that are used again.

```cpp
reloco::list_pool<value_id> pool(alloc);
reloco::pooled_list<value_id> args;                 // a part of your struct
auto ok = pool.try_push_back(args, a);
ok = pool.try_append(args, more);
for (const value_id v : pool.view(args)) ...
pool.release(args);                                 // its memory is for other lists now
```

The name of a list is copied like a number: after a change through one copy the others must not be used. They then read
wrong numbers, but nothing outside of the pool. `edit` lends the elements to be changed, `try_insert`, `remove`,
`swap_remove` and `truncate` do what they say, `try_copy` makes a list of its own, and `clear` ends all of them at once.

## `interner<T, Id>`

`include/reloco/interner.hpp`

What `string_interner` does for text, for any value: types, constants, expressions. As the parts of a value are numbers
too, comparing two numbers compares whole structures (hash-consing).

```cpp
struct expression { op what; expr_id left, right; };             // with == and a std::hash
reloco::interner<expression, expr_id> all(alloc);
auto sum = all.try_intern({op::add, x, y});                      // result<expr_id>
auto same = all.try_intern({op::add, x, y});                     // the same number, and nothing new is stored
all[*sum].left;
```

Numbers are given in order from 0 on. `find` looks without storing, `truncate` forgets the newest ones to go back to an
earlier state. `std::hash` is the same in each run, so values that others choose need a hash with a key
(`keyed_hash.hpp`), or they may all land in one place.

## `scoped_map<Key, T>`

`include/reloco/scoped_map.hpp`

The names of a program: those of an inner block hide those outside until it ends.

```cpp
reloco::scoped_map<string_interner::symbol, variable> names(alloc);
auto ok = names.try_insert(x, global);
ok = names.push_scope();                                 // a block begins
ok = names.try_insert(x, local);
names.find(x);                                       // optional<variable &>: the local one
names.pop_scope();
names.find(x);                                       // the global one again
```

`try_insert` fails with `already_exists` only for a key of the same scope, and `find_here` looks only there. Leaving a
scope takes time for what was added in it, not for all there is.

## `undo_log<Change>` and `undo_vector<T>`

`include/reloco/undo_log.hpp`

Inferring types, searching, or a transaction in memory: change something, see whether it fits, and go back if not,
without copying everything first.

```cpp
reloco::undo_vector<type_id> types(alloc);
const auto before = types.snapshot();
auto ok = types.try_set(3, guess);
if (fits()) types.commit(before);
else types.roll_back(before);                    // all as it was, also what was added

// Any other structure: say what undoes a change, before making it.
struct change { std::uint32_t node, old_parent; };
reloco::undo_log<change> log(alloc);
RELOCO_RETURN_IF_ERROR(log.try_record({node, parent[node]}));
parent[node] = other;
log.roll_back(start, [&](const change &c) noexcept { parent[c.node] = c.old_parent; });
```

Snapshots are inside of each other. `commit` keeps the changes, which an outer snapshot can still undo; nothing is
recorded while there is none.

## `compressed_set`

`include/reloco/compressed_set.hpp`

A set of 32-bit numbers for indexes and filters: which documents have a word, which rows match, which blocks are free.
Sets are joined block by block, without looking at each number.

```cpp
reloco::compressed_set red(alloc);
RELOCO_RETURN_IF_ERROR(red.try_insert(3));                    // result<bool>: whether it is new
RELOCO_RETURN_IF_ERROR(red.try_insert_range(1000, 2000000));  // both included; takes about 1 KiB
RELOCO_RETURN_IF_ERROR(red.try_intersect(large));             // also try_unite, try_subtract, try_toggle
for (const std::uint32_t i : red) ...                         // the lowest first
red.count_common(large);                                      // without making a set of them
auto n = red.write(buffer);                                   // red.written_size() bytes
auto back = reloco::compressed_set::try_read(bytes, alloc);   // bad_message if they are wrong
```

Each block of 65536 numbers is a sorted list, a bit for each, or its rows of successive numbers. Lists and bits change
places by themselves; `try_optimize` also looks for rows, before a set is stored or kept. The format of `write` is the
portable one of Roaring bitmaps, which has libraries in most languages; `try_read` checks all of it, so it may come from
anybody. For numbers up to a few thousand `bit_set` is simpler and faster.

## `worklist` and `ordered_worklist`

`include/reloco/worklist.hpp`

Work that makes more work, until nothing changes any more: each number waits at most once.

```cpp
reloco::worklist todo(alloc);
RELOCO_RETURN_IF_ERROR(todo.try_resize(nodes.size()));     // for the numbers below that
todo.push_all();
while (const auto node = todo.pop()) {
  if (update(*node))
    for (const auto user : users_of(*node)) todo.push(user); // no matter whether it waits already
}
```

`push` tells whether the number did not wait already. An item may be added again as soon as it was taken.

## `bit_matrix`

`include/reloco/bit_matrix.hpp`

What interferes with, reaches, or depends on what.

```cpp
reloco::bit_matrix reaches(alloc);
RELOCO_RETURN_IF_ERROR(reaches.try_resize(blocks, blocks));    // rows and columns, all clear
reaches.set(from, to);
reaches.close();                                               // now also over others in between
for (const std::size_t to : reaches.ones(from)) ...
```

`unite_rows` adds one row to another, a word at a time, and tells whether anything was new, which is what an analysis
that runs until nothing changes needs.

## `compact_graph`

`include/reloco/compact_graph.hpp`

For a graph that is looked at much more often than it is made: all edges are in one array, and those of a node are a
`span`.

```cpp
reloco::compact_graph next(alloc);
RELOCO_RETURN_IF_ERROR(next.try_build(blocks.size(), edges));       // edges(node, visit), as in graph.hpp
for (const std::uint32_t to : next.edges_of(3)) ...

reloco::compact_graph previous(alloc);
RELOCO_RETURN_IF_ERROR(previous.try_build_reverse(next));           // who leads here

auto order = reloco::reverse_post_order(next, 0, room, memory);     // from node 0: each before those it leads to,
                                                                    // except where an edge leads back
```

It can be given to the functions of `graph.hpp`. The orders need no recursion and no allocation: the caller lends
room for the nodes and for two numbers each.

## `split_field<Word, Value>`

`include/reloco/split_field.hpp`

The immediates of RISC-V and Arm instructions, and the fields of many registers, are in several pieces. Told once,
the same description writes, reads and checks them, so that an assembler and a disassembler cannot differ.

```cpp
// The distance of a RISC-V branch: bits 4..1 of it are at bit 8, 10..5 at 25, 11 at 7, and 12 at 31.
inline constexpr auto branch_distance =
    reloco::make_split_field<std::uint32_t, std::int32_t>({{8, 4, 1}, {25, 6, 5}, {7, 1, 11}, {31, 1, 12}});

branch_distance.encode(0x00000063, -8);   // result: 0xFE000CE3
branch_distance.decode(0xFE000CE3);       // -8
branch_distance.encode(0x00000063, 3);    // invalid_argument: bit 0 has no place
branch_distance.encode(0x00000063, 4096); // out_of_range
```

With `constexpr` a description with pieces that overlap does not compile. `mask` gives the bits of the word that
belong to the field; the others tell which instruction it is.

## `code_buffer`

`include/reloco/code_buffer.hpp`

The part of an assembler that does not depend on the machine: bytes, labels, and references to labels that have no
place yet.

```cpp
inline constexpr auto branch_distance = reloco::make_split_field<...>(...);        // see split_field.hpp
constexpr auto to_branch = reloco::code_patch::field<branch_distance>();           // RISC-V: from its own start
constexpr auto rel32 = reloco::code_patch::relative<std::int32_t>(4);              // x86: from its own end

reloco::code_buffer code(alloc);
RELOCO_ASSIGN_OR_RETURN(const auto done, code.try_label());
RELOCO_RETURN_IF_ERROR(code.try_put_reference(done, to_branch, 0x00000063U));      // beq x0, x0, done
...
RELOCO_RETURN_IF_ERROR(code.try_bind(done));                                       // done is here: all are filled in
if (code.unresolved() == 0) use(code.bytes());
```

A `code_patch` says which bytes hold a distance, from where it is counted, and how it is written: as a plain number,
in a `split_field`, or by a function of your own, as for the two instructions of a far call. `try_bind` changes nothing
if one of the references cannot reach, so the caller can put a jump in between and try again. The reference section of
`executable_memory.hpp` tells how to run the result.

## `sized_int<MaxBits>`

`include/reloco/sized_int.hpp`

Computing with the constants of a program that is being compiled needs its widths, not those of the compiler: 1, 7,
32 or 100 bits, wrapping around where that program would.

```cpp
using number = reloco::sized_int<128>;
const number a = number::from_signed(12, -5);
const number b = number::from_unsigned(12, 4095);     // the same bits as -1
a + b;                                                // -6, in 12 bits
a.checked_add_unsigned(b);                            // integer_overflow
a.divide_signed(b);                                   // result: 5
a.sign_extended(100).to_signed();                     // result: -5
```

All widths up to `MaxBits` have the same type, take the same room and need no allocation. The operations for which the
sign matters are there twice; the lowest number by -1 is `integer_overflow`, not undefined.

## `known_bits` and `value_range`

`include/reloco/known_bits.hpp`

An optimizer, or a verifier, removes a check if it can show that it always holds. These two values carry what is known
through the operations of a program.

```cpp
using reloco::known_bits;
const auto x = known_bits::unknown(32);
const auto aligned = x & known_bits::constant(32, ~7U);          // the lowest three bits are 0
(aligned + known_bits::constant(32, 4)).trailing_zeros();         // 2: known to be 4 more than a multiple of 8

using reloco::value_range;
const auto byte = value_range::between(32, 0, 255);
const auto index = byte + value_range::constant(32, 1);           // 1 to 256
index.max_unsigned() < 300;                                       // so this access needs no check
```

Both are tested with everything that can be known about 4-bit numbers. Sums, differences and the bitwise operations of
`known_bits` are as exact as possible, as are sums and differences of ranges; products only never say anything wrong.
`value_range::from` and `value_range::bits` turn one into the other.

## `soa_vector<Ts...>`

`include/reloco/soa_vector.hpp`

A loop over one field of many records reads the others as well if they are in one structure. Here each field is a
column of its own.

```cpp
reloco::soa_vector<opcode, value_id, std::uint32_t> code(alloc);       // for each instruction
auto ok = code.try_push_back(opcode::add, x, 0U);
for (const opcode op : code.column<0>()) ...                           // a span
code.get<2>(5) = 7;
```

A record is added whole or not at all. `column<I>()` is a span, valid until the size changes; `swap_remove` moves the
last record to the place of the one that leaves.

## `writable_code`, `executable_code` and `live_code`

`include/reloco/executable_memory.hpp`

What a JIT compiler needs from the system, with the order of its steps in the types: only `try_seal` makes something
that can run from something that can be written, and uses the writable object up.

```cpp
RELOCO_ASSIGN_OR_RETURN(auto draft, reloco::writable_code::try_create(code.size()));
draft.bytes().first(code.size()).copy_from(code.bytes());              // see code_buffer.hpp
RELOCO_ASSIGN_OR_RETURN(const auto ready, std::move(draft).try_seal()); // no more writing
RELOCO_UNSAFE("the code at 0 is a function of this type, and `ready` outlives the call") {
  const int answer = ready.function<int()>(0)();
}
```

`live_code` has the same pages at two addresses, to add code while other parts run: on Linux, FreeBSD 13 and Windows,
elsewhere `try_create` gives `unsupported_operation`. Both make the caches agree where the processor does not. A kernel,
or another system, brings a `System` of its own.

## `work_pool`

`include/reloco/work_pool.hpp`

Spreads calculations over all processors, after Rust's `rayon`.

```cpp
reloco::work_pool pool;
(void)pool.start(7);                                      // 7 threads; the caller works too, so 8 at once

pool.for_each(pixels, [&](pixel &p) noexcept { p = shade(p); });                  // pixels: span<pixel>
pool.for_chunks(image, width, [&](std::size_t y, reloco::span<pixel> line) noexcept { draw(y, line); });
pool.for_range(n, [&](std::size_t begin, std::size_t end) noexcept { ... });      // any loop from 0 to n
auto total = pool.reduce(values, 0L, [](long sum, const int &v) noexcept { return sum + v; }, std::plus<>());
auto [a, b] = pool.join([&]() noexcept { return left(); }, [&]() noexcept { return right(); });
pool.sort(keys, scratch);                                 // scratch: as long as keys
```

Every call returns when all of its work is done, so the work may borrow from the caller, and only `start` allocates. Work
may use the pool again. A caller works on its own loop and never waits for work that has not begun, so without a free
thread it does everything itself. Functions may return `result<void>`: the first error ends the loop and is returned.
`reduce` always makes the same parts for the same size, so its result does not depend on the threads. Handing work over
takes some microseconds: give a `grain` if one element takes only nanoseconds.

## `concurrent_hash_map<K, V>`

`include/reloco/concurrent_hash_map.hpp`

A hash map for sessions, connections or cached results that all threads look up and some change.

```cpp
reloco::epoch_collector collector;                       // see epoch_reclaim.hpp
reloco::concurrent_hash_map<user_id, session> sessions(collector);
// each thread:
auto thread = collector.try_register();
{
  const auto pin = thread->pin();
  if (const auto s = sessions.find(pin, id)) use(*s);    // a reference, good until pin ends
  auto s = sessions.try_get_or_insert_with(pin, id, [&]() noexcept { return open_session(id); });
  auto n = sessions.try_update(pin, id, [](const session &old) noexcept { return next_of(old); });
}
auto added = sessions.try_insert(id, std::move(s));      // already_exists if there is one
sessions.erase(id);
```

Looking up takes no lock. Writers wait only for writers of the same part (`Shards`, 16 by default), and never while memory
is allocated or a value destroyed. Values do not change in the map: they are replaced, and freed once nobody can be
reading them. If others choose the keys, use `keyed_hash` as `Hash`. For numbers that are close together `radix_map`
needs less memory.

## `address_map<T>`

`include/reloco/address_map.hpp`

From a program counter to its function, for a profiler, an unwinder or a debugger, while a JIT compiler adds and
removes functions.

```cpp
reloco::epoch_collector collector;                         // see epoch_reclaim.hpp
reloco::address_map<function_info> functions(collector);
// each thread:
auto thread = collector.try_register();
{
  const auto pin = thread->pin();
  auto ok = functions.try_insert(pin, begin, size, info);
  if (const auto f = functions.find(pin, pc)) use(f->first, f->value);     // good until pin ends
}
```

What was found stays as long as the pin, even if the range is removed meanwhile. Adding and removing take time for all
ranges, so add many with one `try_insert_all`. For single numbers instead of ranges see `radix_map.hpp`.

## `slot_map<T>` / `slot_key`

`include/reloco/slot_map.hpp`

Stores values densely and hands out `slot_key`s (slot index plus
generation). Removing a value bumps its slot's generation, so every key to
it goes stale: `contains`, `try_get` and `remove` report it missing, also
after the slot holds a new value. Insert, lookup and removal are O(1);
removal moves the last value into the hole, so positions in `values()` change
while keys do not (`key_at(position)` maps back). A slot whose generation
would wrap is retired, so a stale key can never match again. A
default-constructed key is null.

```cpp
reloco::slot_map<texture> textures;
auto key = textures.try_insert(load("grass.png"));
if (auto tex = textures.try_get(*key)) bind(*tex);
textures.remove(*key);   // *key is stale from now on
```

## `bloom_filter<T, H>`

`include/reloco/bloom_filter.hpp`

`insert` sets `hash_count()` bits chosen by the value's hash;
`might_contain` returning `false` is exact, `true` is wrong with a
probability of about 0.62^(bits per value): 1% at the default 10 bits.
`try_create(expected_items, bits_per_item)` sizes it (integer arithmetic
only, no `<cmath>`); `try_create_with(bits, hashes)` sets it exactly.
`try_merge` forms the union of two filters of the same shape. Values cannot
be removed. Any `T` with `hash_traits<T>` works.

## `tlsf_allocator` / `tlsf_allocator_context`

`include/reloco/tlsf_allocator.hpp`

Two-Level Segregated Fit: free blocks sit in size classes indexed by two
bitmaps, so allocation and freeing take a bounded number of steps no matter
how many blocks exist, and freed blocks merge with free neighbours at once.
`add_pool(span)` hands it caller-owned memory; a context constructed with an
upstream allocator also takes pools of at least `grow_size` bytes from it
when no block fits, and returns them on `release()` or destruction.
Alignments up to `alignof(std::max_align_t)` are free; larger ones split the
padding off as a free block. `expand_in_place` and `reallocate` grow into a
free neighbour. Each allocation costs a two-pointer header, and a request is
served from the size class above it, so a pool cannot be filled by one
allocation of exactly its free size. Not thread-safe.

```cpp
alignas(std::max_align_t) static std::byte memory[256 * 1024];
reloco::tlsf_allocator heap{reloco::tlsf_allocator_context()};
(void)heap.context()->add_pool(memory);
reloco::vector<int> v(heap.ref());
```

## `adler32`

`include/reloco/adler32.hpp`

Adler-32 (RFC 1950), the checksum that ends zlib streams. Same interface as
the `crc` presets: `update(span)`, `update_byte`, `value()`, `reset()`,
`resume(value)` (continue zlib's `adler32(prev, ...)`) and one-shot
`compute(span)`; all `constexpr`.

```cpp
std::uint32_t sum = reloco::adler32::compute(bytes);
```

## `siphash.hpp` / `xxhash.hpp`

`include/reloco/siphash.hpp`, `include/reloco/xxhash.hpp`

Two more hashers for `hash.hpp`'s interface. `siphash13_hasher` (what Rust's
`HashMap` uses) and `siphash24_hasher` take a 128-bit `siphash_key`: with a
key picked randomly at startup, an attacker cannot craft colliding keys, so
use them for tables fed untrusted input. Without a key they offer no
protection. `xxh64_hasher`/`xxh64(bytes, seed)` produce the reference XXH64
value and are fast on long inputs, but are not keyed. `xxh32_hasher`/`xxh32(bytes,
seed)` are the 32-bit variant, the checksum of LZ4 frames. `hash_with(hasher,
value)` hashes with a configured hasher.

## `keyed_hash.hpp`

`include/reloco/keyed_hash.hpp`

`keyed_hash<T>` is the hash functor for tables whose keys come from outside:

```cpp
reloco::flat_hash_map<reloco::string_view, int, reloco::keyed_hash<reloco::string_view>> table;
```

`table_hash_key()` gives the program's key: random where reloco can ask the
system (`posix/entropy.hpp`), otherwise 0 until `set_table_hash_key(key)` is
called with 16 random bytes. A table keeps the key it was made with, also when
moved or cloned. `flat_hash_map`, `flat_hash_set` and `lru_cache::try_create`
also take a functor with a key of its own. `string_interner` is always keyed.

## `utf.hpp`

`include/reloco/utf.hpp`

Free functions over views and spans, alongside the owning strings' own
`try_append_utf16`/`try_to_utf16_into`: `decode_utf8`/`decode_utf16` (one
code point), `encode_utf8`/`encode_utf16`, `utf16_chars` (lazy code points),
`is_valid_utf16`, and `utf8_to_utf16`/`utf16_to_utf8` into a caller's span
(returning the units written, `error::out_of_bounds` if it is too small)
with `*_length` to size it. UTF-16 units may be `char16_t`, `std::uint16_t`
or a 16-bit `wchar_t` (Windows). `utf_errors::strict` (default) fails on
malformed input with `error::invalid_argument`; `utf_errors::replace`
substitutes U+FFFD, for unpaired surrogates in Windows file names or
on-disk UTF-16.

## `base64.hpp` / `hex.hpp`

`include/reloco/base64.hpp`, `include/reloco/hex.hpp`

Text encodings of binary data, into caller buffers:

- **base64:** `base64_encode(bytes, chars, variant)` and
  `base64_decode(string_view, bytes, variant)`. The variants are
  `standard`, `standard_unpadded`, `url` and `url_unpadded`. Size buffers
  with `base64_encoded_size` / `base64_decoded_max_size`.
- **hex:** `hex_encode(bytes, chars, hex_case)` and
  `hex_decode(string_view, bytes)`.

Decoding is strict: whitespace, bad padding, non-canonical trailing bits
and odd hex lengths are `error::invalid_argument`. A too-small output is
`error::capacity_exceeded`, and nothing is written.

```cpp
reloco::array<char, reloco::base64_encoded_size(16)> text{};
auto n = reloco::base64_encode(key.as_bytes(), text.as_span());
```

## `cobs.hpp`

`include/reloco/cobs.hpp`

COBS takes the zeros out of data, so that a zero can end each packet on a serial line. `write_frame(packet, out)` writes
a packet, its CRC, and the zero; `frame_bound(size)` is always enough room. `frame_reader` takes what is received in
pieces of any size and gives the packets, as views into its storage. After lost or damaged bytes it goes on with the
next packet; `dropped()` counts the frames that were damaged or longer than the storage. Both use `crc32` unless told
otherwise.

`cobs_encode` and `cobs_decode` are the coding alone.

## `serial_link<MaxPacket, Window, Crc>`

`include/reloco/serial_link.hpp`

The frames of `cobs.hpp` with numbers and acknowledgements: what a serial line loses or damages is sent again, so each
packet arrives once and in order, in both directions. Give `receive` what the line gave, write what `transmit` makes to
the line, and call it again at `next_timeout()`. It does no I/O and holds up to `Window` packets of `MaxPacket` bytes.

`send` gives `try_again` while the window is full. When the other end restarts, `receive` says `restarted`, and what it
had not acknowledged is gone. `attempts()` tells how often the link has tried in vain.

## Error correction

| Header | For | Undoes |
|---|---|---|
| `reed_solomon.hpp` | messages of up to 255 bytes with their parity | `Parity / 2` wrong bytes, or `Parity` at known places |
| `erasure_code.hpp` | many equal blocks: disks, packets | as many lost blocks as there are parity blocks |
| `bch.hpp` | pages of flash memory | `T` wrong bits |
| `secded.hpp` | single words in memory | one wrong bit; notices two |

```cpp
auto parity = reloco::reed_solomon<16>::encode(data);                    // send both
auto fixed = reloco::reed_solomon<16>::decode(data, parity.as_span());   // result<std::size_t>: how many were wrong
```

`decode` corrects data and parity in place, and leaves them alone if there is too much damage. Damage beyond the limit can
also look like a different valid message: add a CRC where that matters. `galois.hpp` has the arithmetic; with
`gf_mode::bitwise` it needs no tables.

## `flash_store<Flash>`

`include/reloco/flash_store.hpp`

Values under names of up to 64 bytes in flash memory. You provide `geometry`, `read`, `program` and `erase`; the store
allocates nothing and keeps no index in memory.

- **`open(flash)`:** finds what is there, and only reads.
- **`get`, `size_of`, `for_each`:** read through the names in all sectors, which suits tens or hundreds of settings.
- **`put`, `remove`:** if the power goes meanwhile, or the memory fails, the value is the old one or the new one, and
  the others are not touched. Putting the value that is already there writes nothing.

The sectors, two or more, are written in turn, so they wear alike, and each program unit is written once between two
erases, as memory with error correction demands. One sector is always spare. Keep what is in use well below what the
others hold: the fuller the store, the more often it erases; `no_space` says that no sector has room for a value.

## `inflate.hpp`

`include/reloco/inflate.hpp`

DEFLATE decompression with zlib and gzip framing:

- `inflate(in, out, work)`, `zlib_decompress(in, out, work)` and
  `gzip_decompress(in, out, work)` return `inflate_result{consumed,
  produced}`.
- `gzip_uncompressed_size(in)` reads a file's declared size.
- `work` is an `inflate_workspace` (about 3.3 KiB) the caller provides, so
  the tables stay off the stack.
- The whole output must fit in `out`.
- Corrupt data and checksum mismatches are `error::bad_message`; a
  too-small output is `error::capacity_exceeded`.

See [Compression and checksums](compression.md).

## `deflate.hpp`

`include/reloco/deflate.hpp`

- `deflate(in, out, work)`, `zlib_compress` and `gzip_compress` write a whole stream and return its size. A last argument
  picks `deflate_level::fastest`, `balanced` or `smallest`.
- `deflate_message` writes one message of a longer exchange, as WebSocket sends them; `inflate_message` reads it.
- `deflate_bound(size)` is always enough room; with less, the result may be `error::capacity_exceeded`.
- `work` is a `deflate_workspace` (about 164 KiB) or a smaller `basic_deflate_workspace<Bits>`.

See [Compression and checksums](compression.md).

## `digest.hpp`

`include/reloco/digest.hpp`

SHA-256, SHA-1 and HMAC:

- **`sha256(bytes)`, `sha1(bytes)`, `hmac_sha256(key, bytes)`, `hmac_sha1(key, bytes)`:** a `result` with the digest.
- **`sha256_hasher` and the like:** piece by piece, with `update` and `finish`.

Compare tags with `ct_eq` (`constant_time.hpp`). SHA-1 is broken: it is there for protocols such as WebSocket.

> **Warning:** without a crypto library, reloco's own code does this. That code is **not meant for security**: nobody
> reviewed it, and it is not hardened. Whatever needs to be secure must use a proper crypto library instead of the
> fallback. The same goes for `aead.hpp`, `hkdf.hpp`, `signature.hpp` and `key_exchange.hpp`.

To use your program's library, define one macro in the whole program and link the library: `RELOCO_CRYPTO_OPENSSL`,
`_MBEDTLS`, `_BOTAN`, `_WOLFSSL`, `_GCRYPT`, `_CNG`, `_COMMONCRYPTO`, or `RELOCO_CRYPTO_CUSTOM_HEADER` for anything else,
such as a kernel's. reloco never looks for a library by itself. `crypto_library()` names the one in use.

Mbed TLS is used through PSA. For a build of it without PSA (2.x and 3.x), define `RELOCO_CRYPTO_MBEDTLS_DIRECT` instead,
which calls its older functions; `io/tls_mbedtls.hpp` then does without PSA too, with TLS 1.2 only.

## `aead.hpp`, `hkdf.hpp`

`include/reloco/aead.hpp`, `include/reloco/hkdf.hpp`

```cpp
reloco::chacha20_poly1305 cipher(key);                        // or aes_256_gcm, with a crypto library
auto tag = cipher.seal(nonce, message, header);               // encrypts message in place; header is only protected
auto ok = cipher.open(nonce, message, header, *tag);          // or an error, and message is wiped
```

- A nonce must never be used twice with the same key: that gives the messages away. `nonce_sequence` counts them.
- The library is the one of `digest.hpp`. reloco itself has ChaCha20-Poly1305 only, and not for security: AES without the processor's help
  leaks its key through timing.
- `hkdf_sha256(salt, secret, purpose, out)` makes a key from a shared secret; use another `purpose` for each key.

## `lorawan.hpp`

`include/reloco/lorawan.hpp`, with `lorawan_region.hpp` and `lorawan_frame.hpp`

A device in a LoRaWAN network, without the driver for the radio. `poll` says what to do next, and your program tells
what came of it:

```cpp
namespace lorawan = reloco::lorawan;
lorawan::device<> node(lorawan::eu868, {0x70B3D57ED0000001, 0, app_key});
(void)node.join();
for (;;) {
  const auto todo = node.poll(reloco::instant::now());
  switch (todo.kind) {
  case lorawan::action_kind::store:    write_flash(node.state()); node.stored(); break;
  case lorawan::action_kind::transmit: radio_send(todo.radio, node.frame()); node.transmitted(time_of_last_bit()); break;
  case lorawan::action_kind::listen:   // from todo.at, for todo.symbols; then node.received(...) or node.silence(...)
  case lorawan::action_kind::wait:     sleep_until(todo.at); break;
  case lorawan::action_kind::nothing:  (void)node.send(1, measured); break;
  }
}
```

- LoRaWAN 1.0.4, which networks of 1.1 take too. Class A, and class C with `settings::always_listening`. All commands of
  the network are there: rate and power, channels, windows, time limits, the battery, the time (`ask_time`) and how well
  it is heard (`ask_link`). Not here: class B, multicast and LR-FHSS.
- `store` comes before anything that must not happen twice after a loss of power: the nonce of each join, one of 64
  messages, and after each answer. Give what you stored to `resume`. It has the keys of the session in it.
- It keeps to the part of the time that the region allows, and waits longer and longer between joins.
- `transmitted` needs the time to the millisecond, as the answer comes exactly 1 and 2 seconds later. Say in
  `settings::clock_error` how wrong the clock can be.
- With 72 channels (`us915`, `au915`), set `settings::sub_band` if the network listens on 8 of them, which most do: 2 for
  The Things Network.
- AES comes from your crypto library (see `digest.hpp`), or is your own class, such as for the hardware of the chip.
- A `region` is a plain structure that you can copy and change. What is allowed with your antenna in your country is for
  you to know.

## `cmac.hpp`

`include/reloco/cmac.hpp`

```cpp
auto mac = reloco::aes_128_cmac(key, message);             // result<array<std::byte, 16>>; the key has 16 bytes
reloco::aes_128_cmac_hasher h(key);                        // or piece by piece
mac = h.update(header).update(message).finish();
```

AES-CMAC (RFC 4493), which Bluetooth, LoRaWAN and payment cards use instead of an HMAC. Compare with `ct_eq`. The AES is
that of the crypto library that you choose (`RELOCO_CRYPTO_*`); without one it does not compile, as reloco has none of
its own.

## `ascon.hpp`

`include/reloco/ascon.hpp`

```cpp
reloco::ascon_aead128 box(key);                            // 16 bytes
auto tag = box.seal(nonce, message, header);               // in place; 16 bytes of nonce, never one twice
if (!box.open(nonce, message, header, *tag)) return;       // changed: the message is wiped
auto digest = reloco::ascon_hash256(bytes);
```

Ascon is what NIST chose for small devices (SP 800-232): a state of 40 bytes, no tables, and one function for encryption
and hashes. Also the hashes of any length, `ascon_xof128` and, with a name for each use, `ascon_cxof128`. Checked with
all test vectors of its designers.

> **Not for security.** This is always reloco's own code, which nobody reviewed. Where a crypto library was chosen
> (`RELOCO_CRYPTO_*`), it does not compile, unless `RELOCO_ASCON_BUILTIN` says that it is meant.

## `xts.hpp`

`include/reloco/xts.hpp`

```cpp
reloco::aes_256_xts disk(key);                                // 64 bytes: two independent keys
auto ok = disk.encrypt(sector, number);                       // in place; or decrypt
```

AES-XTS, as dm-crypt's `aes-xts-plain64`, for sectors of whole blocks of 16 bytes. It takes no more room than the data, so
it cannot notice changes: messages belong in `aead.hpp`.

It needs a crypto library (see `digest.hpp`), as reloco has no AES of its own. Without one, using it does not compile.

## `url.hpp`

`include/reloco/url.hpp`

- **`url_view::parse(text)`:** the parts of a URL as views: `scheme`, `host`, `port_or_default`, `path`, `query_pairs`
  and so on, as written.
- **`percent_decode`, `form_decode`, `percent_encode`:** escapes. Split first and decode afterwards.
- **`resolve_url(base, reference)`:** what a link or a redirect's `Location` means.

Parsing is strict (RFC 3986) and normalizes nothing.

## `decimal.hpp`

`include/reloco/decimal.hpp`

`decimal` is a number of up to 38 digits, for money, meters and measurements: 0.10 and 0.20 are 0.30.

- **`parse("19.99")`, `to_text()`:** the digits stay as they were written, also zeros at the end.
- **`plus`, `minus`, `times`:** exact, or `integer_overflow`.
- **`divided_by(other, scale, how)`, `times(other, scale, how)`, `rounded(scale, how)`:** with `scale` digits after the
  point, rounded once in the way that you say, such as `decimal_rounding::half_even`.
- **`share(i, count)`:** parts of an amount that make up the whole again, to the last cent.
- **`digits()`, `to_integer()`, `from_parts(1999, 2)`:** from and to integers.

Values are compared whatever their scale is: 2.5 == 2.50. There are no conversions from floats, and nothing allocates.

## `civil_time.hpp`

`include/reloco/civil_time.hpp`

`civil_time` is a date and time of day in UTC, for the years 0 to 9999.

- **`now()`, `from_unix(seconds, nanos)`, `from_parts(year, month, day, ...)`**, and back with `unix_seconds()`, `year()`
  and so on. `now()` is not available in a kernel.
- **`parse_rfc3339`, `to_rfc3339`:** `2026-12-26T17:21:14Z`. **`parse_http_date`, `to_http_date`:** the dates of HTTP
  headers.
- **`to_rfc3339(offset_minutes)`:** the same moment with an offset, `+01:00`.

## `cron.hpp`

`include/reloco/cron.hpp`

- **`cron_schedule::parse("30 2 * * mon-fri")`:** a schedule as in a crontab, with a field for seconds before it if you
  need one. `next_after(time)` finds the next time, and `matches(time)` tells whether one is now.
- **`cron_timer(schedule, now)`:** `wait(now)` says how long to sleep, and `take(now)` whether the work is due. Missed work
  is done once, and a clock that is set does not make it run again and again.
- **`calendar_clock(ticks_per_second)`:** the time of the calendar from the ticks of a `timer_queue`.

Times are in UTC, at a fixed offset from it, or those of a `time_zone`, which `matches`, `next_after` and `cron_timer` take.
Where clocks are set forward, what is left out is done at that moment; what comes twice is done once. If the field of the
hours begins with `*`, the work goes on as if clocks had not been set.

## `time_zone.hpp`

`include/reloco/time_zone.hpp`

- **`time_zone::parse("CET-1CEST,M3.5.0,M10.5.0/3")`:** the rule of a place, as in the variable `TZ`. No file is needed.
- **`time_zone::from_tzif(bytes)`:** a file of the time zone database, such as `/usr/share/zoneinfo/Europe/Paris`, with the
  changes of the past. It is checked once, and the bytes have to stay.
- **`to_local(time)`:** what clocks show, and with which offset; `to_rfc3339()` of it is `2026-12-26T18:21:14+01:00`.
- **`find(wall)`:** when clocks show that; once, twice, or never as they were set forward over it.
- **`at(time)`, `period_at(time)`, `next_change(time)`:** the offset, and how long it holds.

Nothing allocates. Files that count leap seconds (`right/`) are refused.

## `command_options.hpp`

`include/reloco/command_options.hpp`

`command_options` has a program's options declared once, as an array of `{"--rows", "-r", "N", "How many rows"}`:

- **`has(name)`, `value_of(name)`, `integer_of<T>(name)`, `positional(n)`:** look them up in a `command_line`.
- **`problem()`:** the first word that is wrong, with a message for the user.
- **`try_help(arguments, about)`:** the text of `--help`.

## `lz4.hpp`

`include/reloco/lz4.hpp`

LZ4 compression and decompression:

- **Blocks:** `lz4_compress_block(in, out, state)` and
  `lz4_decompress_block(in, out)`; size buffers with `lz4_compress_bound`.
- **Frames:** `lz4_compress_frame(in, out, state, options)` and
  `lz4_decompress_frame(in, out)`; size buffers with
  `lz4_compress_frame_bound`.
- `state` is a caller-provided `lz4_compress_state` (16 KiB).
- Frames carry XXH32 checksums and the content size.

See [Compression and checksums](compression.md).

## `cbor.hpp`

`include/reloco/cbor.hpp`

Streaming CBOR (RFC 8949), never allocating:

- **`cbor_writer(sink)`:** chained calls (`begin_object(n)`, `key`,
  `value`, `tag`, `bytes`, `float_bits`, ...) or `<<`. Uses preferred
  serialization (shortest integers and exact-width floats), definite or
  indefinite containers, and a sticky first error reported by `finish()`.
- **`cbor_reader(bytes)`:** `next()` returns `data_event`s (also end events
  for definite containers) and checks well-formedness. Also `skip()`,
  `consumed()` for sequences, and `decode_string` for chunked strings.

See [CBOR and JSON](cbor-json.md).

## `json_stream.hpp`

`include/reloco/json_stream.hpp`

Streaming JSON text (RFC 8259), never allocating:

- **`json_writer(sink, indent)`:** the same calls as `cbor_writer`; adds
  commas, colons and escapes. CBOR-only items follow RFC 8949 section 6.1.
- **`json_reader(text)`:** a strict pull parser returning `data_event`s.
  Numbers that are not 64-bit integers come as `number_text`, and escaped
  strings are copied out with `decode_string`.
- Floats need `RELOCO_ENABLE_FLOAT` (C library `snprintf`/`strtod`) to be
  read from text; without it `float_bits` is written in integer arithmetic
  for 2^-70 <= |x| <= 2^64.

See [CBOR and JSON](cbor-json.md).

## `json.hpp`

`include/reloco/json.hpp`

`json`: a JSON/CBOR document value in the style of nlohmann::json,
fallible and allocator-aware:

- **Building and changing:** `try_set`, `try_push_back`, `erase`, `clear`.
- **Reading:** `get<T>()` returns `result<T>`; const `operator[]` gives a
  missing-aware `json_cref` view; `value(key, fallback)`; `try_at` for a
  mutable reference.
- **Converting:** `parse`, `from_cbor`, `dump`, `to_cbor`, or `write` into
  any streaming writer; `read_from` a `msgpack_reader`.
- **No recursion:** destroying, cloning, comparing and writing are
  iterative.
- **Your own types:** `try_from(v)`, `get<T>()`, `get_to(v)`, and
  `try_set`/`try_push_back` taking them; see `json_serialize.hpp`.

See [CBOR and JSON](cbor-json.md).

## `json_serialize.hpp`

`include/reloco/json_serialize.hpp` (included by `json.hpp`)

Class serialization in the style of nlohmann::json:

- **Describing:** `RELOCO_JSON_FIELDS`, `..._WITH_DEFAULTS`,
  `..._INTRUSIVE`, `RELOCO_JSON_ENUM`; or ADL `to_json`/`from_json` hooks;
  or a `json_adapter<T>` specialization.
- **Built in:** integers, `bool`, strings, `string_view`, `optional`,
  sequences, `array<T, N>`, string-keyed maps, byte containers, `json`,
  `fixed_point` (exact, no FPU needed), and floats with
  `RELOCO_ENABLE_FLOAT`.
- **Streaming:** `write_data`/`read_data` with any writer or reader;
  `write_json`, `write_cbor`, `write_msgpack`, `read_json`, `read_cbor`,
  `read_msgpack` for whole documents.
  No allocation of their own.
- **`data_path`:** where a read failed, as a JSON Pointer.
- **Allocators:** reads take an allocator (`default_allocator()` unless
  given) for everything they allocate in the caller's value, separate from
  the document's.

See [CBOR and JSON](cbor-json.md#your-own-types).

## `toml.hpp`

`include/reloco/toml.hpp`

Reads TOML 1.1 (and 1.0) configuration files, and writes 1.0.

- **`read_toml(text, v)`:** into any type `json_serialize.hpp` converts; with a `data_path`, says which value did not
  fit.
- **`parse_toml(text)`:** as a `json` object.
- **`toml_document::parse(text, alloc, where)`:** also gives the line and column of an error; `to_json`, or `reader()`
  for its `data_event`s.
- **`write_toml(v, out)`:** writes a type or a `json` object, to a `string` or a `span<char>`.

See [CBOR and JSON](cbor-json.md#toml).

## `yaml.hpp`

`include/reloco/yaml.hpp`

Reads YAML 1.2 files.

- **`read_yaml(text, v)`:** into any type `json_serialize.hpp` converts; with a `data_path`, says which value did not
  fit.
- **`parse_yaml(text)`:** as a `json` value.
- **`yaml_document::parse(text, alloc, where)`:** also gives the line and column of an error; `to_json`, `reader()` for
  its `data_event`s, and `rest()`, the text after it, for files with several documents.

See [CBOR and JSON](cbor-json.md#yaml).

## `http.hpp`

`include/reloco/http.hpp`

HTTP/1.1 messages in the caller's memory. It allocates nothing and does no I/O; `io/http.hpp` connects it to a reactor.

- **`find_head(bytes, searched)`:** where the first head ends, once it is all there.
- **`parse_request(head, storage)`, `parse_response(head, storage)`:** views into the bytes; `storage` limits the
  number of headers. `headers.find(name)`, `count(name)` and `has_token(name, token)` ignore case.
- **`framing_of(head)`, `body_decoder`:** how long the body is, and its data without the chunk framing.
- **`keeps_alive`, `expects_continue`:** what the headers say about the connection.
- **`head_writer`:** writes a head, and refuses values that would add a line. `chunk_header` frames a chunk.

The parser refuses whatever two programs could read differently: bare `\n`, folded headers, a space before `:`, a
`Content-Length` that is repeated or comes with a `Transfer-Encoding`. Transfer codings other than `chunked` are
`unsupported_operation`.

`http_router.hpp` matches paths against patterns: `match_path("/users/:id", path, params)`. Whole servers and clients
are in [the I/O reactor](io-reactor.md#http-servers).

## `uuid`

`include/reloco/uuid.hpp`

A UUID (RFC 9562), 16 bytes in the order of its text.

- **`uuid::parse(text)`:** in either case, also in braces or after `urn:uuid:`; `from_str<uuid>` too. `uuid::literal` is
  for constants, which the compiler checks.
- **`to_chars()`:** the 36 characters, in lower case.
- **`from_random`, `from_time`, `from_name`:** versions 4, 7 and 5. You provide the random bytes, from
  `posix::fill_random` or a hardware generator.
- **`from_guid_bytes`, `to_guid_bytes`:** the order that EFI, GPT and Windows store.

It compares, orders and hashes (`hash.hpp`).

## `mqtt.hpp`

`include/reloco/mqtt.hpp`

The client's side of MQTT 3.1.1 and 5 in memory. Each function of `mqtt::session` writes one packet; `receive` takes one and
gives an `event`, which is then `answer`ed. On a reactor, use [`io/mqtt.hpp`](io-reactor.md#mqtt) instead.

For `at_least_once` and `exactly_once`, keep the message until the event `published`, and give it to `publish_again` on
the next connection. `topic_matches(filter, topic)` tells which subscription a message belongs to.

With `connect_options::version = version::v5`, messages can expire, name their type and say where the answer goes
(`publish_options`), a topic is sent once per connection and then as a number (`alias`), and the server gives its reasons
(`event::reason`, `refusal()`) and limits.

## `coap.hpp`

`include/reloco/coap.hpp`

HTTP's methods for small devices, over UDP. `message_writer` writes a message into a buffer: `begin`, options in the order
of their numbers, `payload_room` for `write_cbor` or anything else, `finish`. `message::parse` gives views into a
datagram: `path_is`, `find`, `payload`. Large things go in blocks: `block_option`. On a reactor, use
[`io/coap.hpp`](io-reactor.md#coap-and-modbus).

## `modbus.hpp`

`include/reloco/modbus.hpp`

`read_holding_registers(first, count)` and the like make a request, `rtu::write` or `tcp::write` put it into a frame, and
`registers_in` and `bits_in` read the answer. A device is a type with three functions, `check`, `read` and `write`;
`serve(request, device, out)` does what the request asks, as a whole or not at all. On a reactor, use
[`io/modbus.hpp`](io-reactor.md#coap-and-modbus).

## `isotp.hpp`

`include/reloco/isotp.hpp`

One end of a conversation over CAN: `send` takes a message, `transmit(now)` gives the next frame for the bus, and
`receive(frame, now)` takes one that came. No I/O, no clock and no allocation, so it also works in an interrupt handler.

## `uds.hpp`

`include/reloco/uds.hpp`

`read_data(out, id)`, `control_routine`, `request_download` and the like write a tester's request; `check_answer(request,
answer)` gives what the device says to it, `permission_denied` if it refuses (`refusal_in` tells why) and `try_again` if it
needs longer. In a device, `answer_writer` reads the request and writes the answer: `finish(content)` or `refuse(why)`. On
a reactor, use [`io/uds.hpp`](io-reactor.md#can-iso-tp-and-diagnostics).

## `j1939.hpp`

`include/reloco/j1939.hpp`

`start(now)` claims an address, `send(header, data)` takes a message, `transmit(now)` gives the next frame for the bus, and
`receive(frame, now)` takes one that came and gives a message when it is complete. Longer messages go in packets, to one
device or to all. No I/O, no clock and no allocation.

## `canopen.hpp`

`include/reloco/canopen.hpp`

```cpp
canopen::value<std::uint16_t> temperature;
const reloco::array<canopen::object, 2> all{canopen::object::constant(0x1000, 0, device_type),
                                            canopen::object::variable(0x2000, 0, temperature, canopen::access::read_only)};
canopen::object_table objects(all.as_span());
canopen::node<canopen::object_table> node(objects, options);
```

The node answers SDO requests, sends its heartbeat, and sends and takes PDOs; `sdo_client` is the other end. Both work like
the node of `j1939.hpp`. What the PDOs contain is fixed by the program. There are no SDO block transfers.

## `sntp.hpp`

`include/reloco/sntp.hpp`

`request(random)` makes the question, and `read_answer` gives the time, when that was, and by how much it may be off.
`sntp::clock` goes on from there. Nobody signs the answer, so do not base security on it. On a reactor, use
[`io/sntp.hpp`](io-reactor.md#the-time).

## `lwm2m.hpp`

`include/reloco/lwm2m.hpp`, `include/reloco/lwm2m_content.hpp`

`lwm2m::client` lets a server manage a device: LwM2M 1.1 over CoAP, without I/O or allocation. The device is a class of
yours with `next(path)`, which gives the resources in order, and `get(path)`; `set`, `set_part`, `execute`, `create`,
`remove` and `clear` may be left out.

```cpp
lwm2m::options o;
o.endpoint = "urn:imei:490154203237518";
lwm2m::client<> client(o, random, work);                 // work: bytes for the longest content, such as 1024

while (std::size_t n = client.poll(room, device, now())) send(room.first(n));      // at client.wake_at()
if (std::size_t n = client.handle(datagram, room, device, now())) send(room.first(n));
client.changed(lwm2m::path(3, 0, 9));                    // whoever observes it is told, when its time has come
client.set_lifetime(lifetime);                           // after the server has written it: /1/0/1
```

It registers and renews that, answers reads, writes, executions, discovery and composite operations, notifies observers
by their attributes (`pmin`, `pmax`, `gt`, `lt`, `st`), takes firmware in blocks, and bootstraps. All values of a message
are tried before the first one is set. Numbers with a fraction are `value::decimal(2150, 2)`, which is 21.50, without
floats. CoAP protects nothing: use DTLS, and give `handle` only what comes from the server. It has been tried with
the server of Eclipse Wakaama.

`lwm2m_content.hpp` has the formats alone: `content_writer` and `read_content`, for TLV, SenML JSON, SenML CBOR, CBOR,
plain text and bytes.

## `tpm2.hpp`

`include/reloco/tpm2.hpp`

`tpm2::client` talks to a TPM 2.0 through a transport of yours, a callable `result<size_t>(command, response)`: on Linux
it writes to `/dev/tpmrm0` and reads the answer, on a small device it drives the chip. No I/O of its own, no allocation.

```cpp
tpm2::client tpm(transport, work, seed);                  // 4096 bytes, and 32 random ones for the nonces
const auto nothing = tpm2::auth::password({});
auto storage = tpm.create_primary(tpm2::owner, nothing, tpm2::key_template::storage());

const tpm2::pcr_set boot{0, 2, 7};                         // a secret for this machine in this state
tpm2::policy when;
when.pcr(boot, digest);                                    // from tpm.pcr_digest(boot)
auto blob = tpm.create(storage->who, nothing, tpm2::key_template::sealed(when.digest()), {}, disk_key, room);

auto loaded = tpm.load(storage->who, nothing, *blob);      // after the next start
auto s = tpm.start_policy();
tpm.policy_pcr(*s, boot);
auto secret = tpm.unseal(*loaded, tpm2::auth::by(*s), out);
```

| Use | Functions |
|---|---|
| Measurements | `pcr_read`, `pcr_digest`, `pcr_extend`, `pcr_reset`, `quote` with `statement::parse` for whoever checks it |
| Keys and secrets | `create_primary`, `create`, `load`, `unseal`, `sign` (ECDSA P-256), `persist`, `find`, `find_key`, `flush` |
| Sessions | `start_session`, `start_policy`, `policy_pcr`, `policy_auth_value`, `policy_command`, `policy_any_of` |
| Non-volatile memory | `nv_define`, `nv_find`, `nv_read`, `nv_write`, `nv_increment`, `nv_counter`, `nv_undefine` |
| The chip | `startup`, `shutdown`, `self_test`, `random`, `stir`, `property`, `change_password` |

A failed call gives an `error`, and `last_code()` has the TPM's own. `auth::password` goes over the wires as it is; a
session proves the password instead. Bound to something with a password, it also hides secrets (`session::hide`), as
well as that password resists guessing. Sessions salted with a key of the TPM are not supported.

> **Warning**: without a `RELOCO_CRYPTO_*` macro, reloco's own code makes the digests of sessions and policies. It is
> NOT meant for security. Whatever needs to be secure must choose a proper crypto library (`digest.hpp`).

## `quic_packet.hpp`

`include/reloco/quic_packet.hpp`

The packets of QUIC version 1 (RFC 9000 and 9001), for whoever needs only these: a load balancer, a filter, a tool that
looks at traffic.

```cpp
auto head = quic::packet_head::parse(datagram, 8);         // kind, version, connection IDs, token; 8: size of ours
auto secrets = quic::initial_secrets(head->to);            // everybody can make these
quic::packet_keys theirs(secrets->client);
auto p = theirs.open(datagram.first(head->size), head->number_at, expected);    // in place: p->number, p->content
```

`packet_keys::seal` is the other way, `next_secret` is for a change of keys, `retry_tag` for retry packets, and `writer`
and `reader` have the variable-length numbers. Only AES-128-GCM with SHA-256, which every implementation has, by the
crypto library of a `RELOCO_CRYPTO_*` macro (`digest.hpp`): without one, `packet_keys` does not compile.

## `quic.hpp`

`include/reloco/quic.hpp`, `include/reloco/io/quic.hpp`, `include/reloco/io/quic_openssl.hpp`

A connection of QUIC version 1 (RFC 9000 to 9002), as client or server: streams that do not wait for one another, over
datagrams. It does no I/O and allocates nothing: give it the datagrams that come and the time, and send what it makes.

```cpp
auto context = io::openssl_tls::client();                  // the certificates it trusts, as for TLS
auto ok = context->set_protocols(names);                   // QUIC needs a protocol name (ALPN)
auto session = context->client_session("example.org");
quic::storage<8> memory;                                   // for 8 streams at once
quic::connection c(quic::side::client, io::openssl_quic(std::move(*session)), memory.rooms(), {}, seed);
ok = c.start(now());
while (std::size_t n = c.poll(out, now())) send(out.first(n));   // until 0; again at c.wake_at() or after handle
ok = c.handle(datagram, now());
for (auto e = c.next(); e.kind != quic::event_kind::none; e = c.next()) ...   // ready, readable, writable, closed ...
```

| | |
|---|---|
| `start`, `handle`, `poll`, `wake_at` | The network: datagrams in and out, and when to call `poll` if nothing comes |
| `next` | What has happened: `ready`, `readable`, `writable`, `reset`, `stopped`, `closed` |
| `open`, `write`, `read`, `consume` | Streams. `write` takes what fits, `read` shows what came, `consume` makes room for more |
| `reset`, `stop` | Give up sending on a stream; do not want what comes on it |
| `prioritize` | Which streams send first if not all can |
| `close`, `finished` | The end, with a code of your protocol |
| `quic::storage<Streams, Window, Packets>` | The memory: twice `Window` bytes for each stream, and records of what is on its way |

The handshake is made by a TLS library behind a small interface. `io::openssl_quic` is the one of OpenSSL 3.5 or later;
your own has `begin` and `advance`, and works on a `quic::handshake_link`. Packets are sealed by the crypto library of a
`RELOCO_CRYPTO_*` macro (`digest.hpp`), with AES-128-GCM only.

A server makes a connection for a first datagram whose `packet_head` is `initial`, and gives it the later ones whose `to`
is the connection's `id()`. Lost packets come again, the speed follows what the network carries (RFC 9002), and keys
change by themselves. Not there: 0-RTT, asking a client for a retry, and moving to another address on purpose.

`io/quic.hpp` does all that on a UDP socket. One `io::quic_endpoint` has the socket, for any number of connections as
client, as server or both, and an `io::quic_peer` runs each of them:

```cpp
auto socket = io::udp_bind({net::ipv4_address::any(), 4433});
io::quic_endpoint udp(r, *socket);
io::quic_peer peer(udp, c, server_address);                // a client's; the connection has not been started
while (auto e = co_await peer.next()) ...                  // and peer.open, write, read, consume ...

while (auto first = co_await udp.accept()) ...             // a server: a connection and a quic_peer(udp, c, *first)
```

In C++17 `start_next` and `start_accept` take handlers. The error after `closed` is `connection_reset`. A peer that is
destroyed says goodbye to the other side. All of it belongs to the thread of the reactor.

## `http3.hpp` / `qpack.hpp` / `io/http3.hpp`

`include/reloco/http3.hpp`, `include/reloco/qpack.hpp`, `include/reloco/io/http3.hpp`

HTTP/3 (RFC 9114) for servers and clients, on a connection of `quic.hpp`: what is lost of one request does not hold up
the others. Without I/O or allocation, and used as `http2.hpp` is.

```cpp
quic::storage<16> streams;                                      // 12 requests at once: HTTP/3 needs 4 for itself
quic::connection c(quic::side::server, tls, streams.rooms(), http3::for_server(12), seed);    // with ALPN "h3"
http3::storage<16> memory;
http3::session server(c, memory.rooms());
...                                                             // server.quic(): poll, handle, wake_at
while (auto e = server.next(now())) {
  if (e->kind == http3::event_kind::none) break;
  if (e->kind == http3::event_kind::request) {                  // e->method, target, authority, scheme, headers
    ok = server.respond(e->stream, 200, headers, false);
    n = server.write(e->stream, text, true);                    // the rest at the event `writable`
  }
}
```

The events are those of HTTP/2, and three more: `may_request`, when a `request` that was `busy` may go on, `promise`, for
a push (below), and `closed`, the end of the connection. `e->data` lies in the memory of the connection until the next call of `next`.

- The headers of a message may have half the window of a stream (`quic::storage`), and have to fit into `rooms::text`.
- `pause(stream)` leaves what comes where it is until `resume`; `go_away` lets what has begun go on.
- With memory for that, `http3::storage<18, 8192, 4096>`, headers that were sent before are remembered, and are a number
  the next time, in both directions. It takes two more streams of the connection. What this side sends never waits for
  the table, and secrets such as `cookie` and `authorization` are never put there.
- `qpack.hpp` alone: `encode` and `decode` use the table of the standard only; `encoder` and `decoder` remember.
- Whoever breaks the rules is told why, on that stream or for the connection; whoever takes back requests all the time
  is thrown out with `security_violation`.
- A browser asks by HTTP/3 only once it was told so: by the header `alt-svc: h3=":443"` of an answer by HTTP/2 or 1.1.

What is more urgent is sent first (RFC 9218): a client says so with `request_head::priority`, or later with
`prioritize`; a server keeps to it, and may change it for itself. `http_priority.hpp` reads and writes that header alone.

A server may answer what was not asked for yet, if the client has allowed that, with `allow_pushes` and
`for_client(pushes)`: `push(request, head)` gives a stream for `respond` and `write`. The client gets a `promise` on the
stream of the request, and then the events of the push with its number, `e->push`; `refuse_push` stops one. Browsers do
not allow it any more, so this is for programs that know each other.

`io::http3_connection` runs a session on an `io::quic_endpoint`, and `io::http3_client` waits for whole responses, as
those of `io/http2.hpp` do:

```cpp
io::quic_endpoint udp(r, socket);                               // one for all connections
io::http3_connection h3(udp, session, server_address);          // or, for a server, what `udp.accept()` gave
while (auto e = co_await h3.next()) ...                         // the events above, and h3.respond, write ...

io::http3_client client(h3);                                    // of a client
auto answer = co_await client.fetch({"GET", "/status", "example.org"}, {}, room);
```

## `text_search.hpp` / `suffix_array.hpp`

`include/reloco/text_search.hpp`, `include/reloco/suffix_array.hpp`

Searches whose time only grows with the length of the text, whatever is in it. In memory of the caller.

```cpp
constexpr reloco::substring_finder boundary("\r\n--frame");     // prepared once, and used often
std::size_t at = boundary.find(body);                           // or string_view::npos

reloco::pattern_storage<32> memory;                             // a node for each byte of the patterns, and one more
auto set = reloco::pattern_set::try_create(words, memory.rooms(), reloco::letter_case::ignored);
set->search(line, [&](const reloco::pattern_match &m) noexcept { ++count[m.pattern]; });    // all, also overlapping
auto first = set->find(line);                                   // the leftmost one, and of these the longest

auto index = reloco::suffix_array::try_create(text, order, scratch);    // for many searches in one text
for (std::uint32_t at : index->find("needle")) use(at);
```

| Class | For | Memory |
|---|---|---|
| `substring_finder` | One text; two-way algorithm | None |
| `pattern_set`, `pattern_scanner` | Many texts at once, also in pieces; Aho and Corasick | 32 bytes for each byte of the patterns, and 1 KiB |
| `suffix_array` | One text that is searched often; also its longest repetition | 4 bytes for each byte of the text, and 12 while it is made |

## `text_diff.hpp`

`include/reloco/text_diff.hpp`

What is different between two texts, as a list or as a patch that can be applied, and how far a word is from another. In
memory of the caller.

```cpp
RELOCO_ASSIGN_OR_RETURN(auto before, reloco::split_lines(old_text, lines_1.as_span()));
RELOCO_ASSIGN_OR_RETURN(auto after, reloco::split_lines(new_text, lines_2.as_span()));
RELOCO_ASSIGN_OR_RETURN(auto changes, reloco::diff(before, after, memory.as_span(), list.as_span()));
reloco::write_unified(before, after, changes, 3, out);          // as `diff -u`; out takes a string_view
auto done = reloco::apply_unified(before, patch, out);          // or back, with patch_direction::back

reloco::edit_distance("kitten", "sitting", memory.as_span());   // 3
reloco::closest("stauts", commands, memory.as_span());          // did you mean `status`?
```

- `diff` finds the fewest changes (Myers, in linear memory) of lines, bytes or anything with `==`. Two long texts with
  nothing in common take time in proportion to the product of their lengths.
- `apply_unified` looks for the nearest place where a part fits, if the lines have moved; `not_found` if there is none.

## `range_query.hpp`

`include/reloco/range_query.hpp`

The sum, the least or anything else of a part of a sequence, in a few steps. In memory of the caller.

```cpp
reloco::array<std::uint64_t, 1000> room{};
reloco::fenwick_tree<std::uint64_t> bytes(room.as_span());
bytes.add(17, 300);
bytes.sum(10, 20);                                            // of the values 10 to 19
bytes.find(5000);                                             // the value within which the sum reaches 5000

reloco::array<int, reloco::segment_tree<int>::memory_for(1000)> nodes;
reloco::segment_tree<int, reloco::range_min<int>> best(1000, nodes.as_span());
best.set(17, 4);
best.query(10, 20);                                           // the least of these
best.end_of(10, [](int least) { return least >= 5; });        // so far from 10 on all are 5 or more
```

| | Memory for n values | Change | Question | For |
|---|---|---|---|---|
| `fenwick_tree` | n | log n | log n | sums |
| `segment_tree` | 2 n to 4 n | log n | log n | whatever can be put together from its parts, in their order |
| `range_table` | n log n | no | 1 | the least, the largest, and what else may count a value twice |

## `max_flow.hpp`

`include/reloco/max_flow.hpp`

How much gets through a network of edges with limits, and where it is narrowest (Dinic). In memory of the caller.

```cpp
reloco::array<reloco::flow_edge, 3> pipes{{{0, 1, 10}, {1, 2, 4}, {0, 2, 3}}};
reloco::array<std::uint32_t, reloco::max_flow_memory_for(3, 3)> memory;
auto flow = reloco::max_flow(3, pipes.as_span(), 0, 2, memory.as_span());
flow->total();                    // 7; pipes[i].flow says how much goes through each
flow->is_before_cut(1);           // true: the edges from there to the others are the narrow place
```

## `assignment.hpp`

`include/reloco/assignment.hpp`

Who does what, so that all of it together costs the least (the Hungarian algorithm). In memory of the caller.

```cpp
const auto cost = [&](std::size_t seen, std::size_t known) noexcept { return distance(now[seen], before[known]); };
reloco::array<std::uint32_t, 16> known_of;
reloco::array<reloco::assignment_node, 17> memory;    // one more than there are columns
auto total = reloco::assign(now.size(), before.size(), cost, known_of.as_span(), memory.as_span());
```

Costs are `int32_t`, also negative. The time grows with rows * rows * columns.

## `sorting.hpp`

`include/reloco/sorting.hpp`

Numbers sorted without comparing them, many sorted parts made into one, and only the best few of many. In memory of the
caller.

```cpp
reloco::radix_sort(ids, scratch, counts);                      // scratch: as long as ids; counts: a radix_counts
reloco::radix_sort_by_key(events, scratch, counts, [](const event &e) { return e.time; });    // stable

reloco::run_merger<record, by_name> all(runs, memory);         // each of runs is a sorted span
while (auto r = all.peek()) {
  write(*r);
  all.pop();
  if (all.has_run_dry()) all.refill(read_more(all.last_run())); // an external sort
}

reloco::top_n<score> best(room);                               // as many as there is room for
for (const score &s : scores) best.add(s);
best.sorted();                                                 // the largest first
```

## `s3_fifo_cache.hpp`

`include/reloco/s3_fifo_cache.hpp`

A cache of a fixed size that keeps what is used again and again, even while a lot goes by that is used once (S3-FIFO).
Used as `lru_cache`, which one long scan empties.

```cpp
RELOCO_ASSIGN_OR_RETURN(auto blocks, reloco::s3_fifo_cache<block_number, block>::try_create(1000, alloc));
if (auto hit = blocks.try_get(17)) return hit->data;
RELOCO_RETURN_IF_ERROR(blocks.try_put(17, read(17)));      // may throw another one out
```

All memory is taken by `try_create`. A hit only counts, and moves nothing.

## `cuckoo_filter.hpp`

`include/reloco/cuckoo_filter.hpp`

"Certainly not there" or "probably there", as `bloom_filter`, but values can be removed again.

```cpp
RELOCO_ASSIGN_OR_RETURN(auto cached, reloco::cuckoo_filter<reloco::string_view>::try_create(10'000, alloc));
RELOCO_RETURN_IF_ERROR(cached.try_insert("a.html"));
if (!cached.might_contain(name)) return ask_the_server(name);       // certain
cached.remove("a.html");                                            // only what was inserted before
```

| | Bits for each value | Wrong "probably there" | Remove | Add later |
|---|---|---|---|---|
| `bloom_filter`, 10 bits | 10 | 1 % | no | yes |
| `cuckoo_filter`, 16-bit marks | 17 to 34 | 0.012 % | yes | yes |
| `cuckoo_filter`, 8-bit marks | 9 to 17 | 3 % | yes | yes |
| `fuse_filter`, 8-bit marks | 9 | 0.4 % | no | no |

## `fuse_filter.hpp`

`include/reloco/fuse_filter.hpp`

The same for a set that does not change, in the least memory (binary fuse filter).

```cpp
RELOCO_ASSIGN_OR_RETURN(auto bad, reloco::fuse_filter<reloco::string_view>::try_create(revoked, alloc));
if (!bad.might_contain(serial)) return {};                     // certain, after three looks at memory

file.write(bad.header(), bad.marks());                         // made on a computer, used on a device:
auto there = reloco::fuse_filter_view<reloco::string_view>::open(header, marks);     // no memory needed
```

## `consistent_hash.hpp`

`include/reloco/consistent_hash.hpp`

Which of several servers, disks or queues a key belongs to, so that nearly all keys stay where they are when one is added
or goes.

```cpp
const reloco::array<reloco::hash_node, 3> servers{{{101}, {102}, {103, 2}}};         // the third takes twice as much
auto at = reloco::pick_node(reloco::hash_one(name), servers.as_span());              // the number of one of them
reloco::pick_nodes(reloco::hash_one(name), servers.as_span(), copies.as_span());     // where to keep copies

reloco::jump_hash(reloco::hash_one(name), 16);                                       // 0 to 15, for numbered parts
```

With `pick_node` (rendezvous hashing) any of them may go; `jump_hash` is faster for many, but only the last one can go.

## `crdt.hpp`

`include/reloco/crdt.hpp`

Data that several devices change, each for itself and also without a connection, and that is the same on all once they
have heard from each other, in whatever order and however often.

```cpp
reloco::crdt_map settings(my_number, alloc);               // each device has a number that no other one has
(void)settings.try_set("name", value);
(void)settings.try_encode_since(their_version, message);   // for a device that has sent its settings.version()
auto changed = settings.try_merge(message);                // there: result<bool>, whether something was new
```

- **`crdt_map`:** bytes for text keys, of which the last change counts. The last one is that whose device had heard of
  more changes, so no clock is needed, and what came after another change always wins. With empty values it is a set.
  Removed keys leave a note until `forget_removed` is told what all devices know.
- **`crdt_counter`:** the sum of what each device has added.
- **`crdt_version`:** of which changes something knows, to ask for what is missing. A message that begins later than that
  is refused with `invalid_state`, so nothing is lost without notice.

Two devices must never have the same number, and one that went back to an old copy needs a new one: draw it from 64
random bits. Messages must come from devices that you trust to belong to the group; a damaged one is refused or changes
values, and does nothing worse. After an error nothing has changed.

## `crdt_text.hpp`

`include/reloco/crdt_text.hpp`

A text that several people edit at once, each on a device of their own.

```cpp
reloco::crdt_text text(my_number, alloc);
(void)text.try_insert(0, "Hello");
(void)text.try_encode_since(their_version, message);       // what the device with that try_version() does not know
auto r = text.try_merge(message, [&](const reloco::crdt_text_change &c) noexcept {
  (void)shown.try_replace(c.at, c.at + c.erased, c.inserted); // such as a text_buffer
});
```

- **Order:** what one types in one go stays together, in either direction, also if others type at the same place (the
  order of Fugue, by Weidner and Kleppmann).
- **`anchor`, `position`:** a place that stays at its letter whatever others do, for cursors and comments.
- **Saving:** `try_encode_since` with an empty version gives all of it; merge that into an empty text.
- Positions are bytes. Keep to the borders of characters (`utf8.hpp`), and the text stays UTF-8.

Erased text is kept, for those who have not heard of it. An edit takes 0.6 us in a text of 100000 edits, which is saved in
280 KB and loaded in 20 ms.

## `text_buffer.hpp`

`include/reloco/text_buffer.hpp`

A text that is edited, however long it is: to insert and erase anywhere, and to find a line, takes a few steps.

```cpp
RELOCO_ASSIGN_OR_RETURN(auto text, reloco::text_buffer::try_create(file, alloc));   // file is only looked at
RELOCO_RETURN_IF_ERROR(text.try_insert(5, "new"));
RELOCO_RETURN_IF_ERROR(text.try_replace(0, 3, "old"));
RELOCO_ASSIGN_OR_RETURN(auto line, text.line(17));                      // from where to where, without the \n
text.for_each_part(line.begin, line.end, [&](reloco::string_view s) noexcept { out.write(s); });
text.line_of(cursor);
```

- Positions are bytes, lines count from 0. After an error nothing has changed.
- What is inserted is kept until the end, also when it is erased again: after very much editing, start anew.

## `geometry.hpp`

`include/reloco/geometry.hpp`

Points in the plane, with integers and always exactly right, for any `int32_t`.

```cpp
reloco::side_of(a, b, p);                    // 1: left of the way from a to b, -1: right, 0: on it
reloco::do_cross(a, b, c, d);                // the line from a to b and that from c to d
reloco::is_inside(corners, p);               // of any polygon, also one with bays
auto hull = reloco::convex_hull(points.as_span(), room.as_span());
```

## `box_index.hpp`

`include/reloco/box_index.hpp`

Which of many rectangles overlap one, or are nearest to a point, without looking at all of them (an R-tree). In memory
of the caller. It is made once for all boxes.

```cpp
RELOCO_ASSIGN_OR_RETURN(auto index, reloco::box_index::try_create(boxes, memory));     // box_index::memory_for(n) nodes
index.for_each_in(screen, [&](std::uint32_t i) noexcept { draw(things[i]); });
auto hit = index.nearest(mouse, 100);        // not farther than 10 away: 10 * 10
```

## `nearest.hpp`

`include/reloco/nearest.hpp`

Finds what is most alike. Models for faces, voices, words or vibrations give a vector for each thing, and things that are
alike have vectors that are near:

```cpp
using people = reloco::nearest_index<reloco::nearest_cosine>;   // or nearest_squared, nearest_bits
std::vector<std::uint32_t> words(*people::words_for(1000));     // or any other memory: nothing is allocated here
auto known = people::try_create(128, vectors, words);           // for vectors of 128 numbers of 8 bits
auto number = known->add(face, work);                           // build_work() words of 8 bytes

reloco::array<reloco::nearest_found, 5> best{};
auto n = known->view().search(other_face, best, 50, work);      // {number, distance}, the nearest first
```

- The result is nearly right: 98 to 100 % of what a look at all gives, if the vectors come in groups, as those of models
  do. A larger effort (50 here) finds more and takes longer. Vectors without any order need much more of it.
- `nearest_scan<Metric>(vectors, query, out)` looks at all: exact, without an index, for up to some thousands.
- An index is two arrays. Written to flash or a file, `nearest_view::open(vectors, words)` searches in them where they
  are; it checks all links first, so that a damaged one does no harm.
- `to_int8` makes vectors of 8 bits from larger integers. For up to 8 numbers, see `kd_tree.hpp`.

## `kd_tree.hpp`

`include/reloco/kd_tree.hpp`

Which of many points are nearest to one, with 1 to 8 numbers each. It only puts the points in another order.

```cpp
const reloco::kd_tree<3> colors(palette.as_span());               // points: {{r, g, b}, number}
colors.nearest({{200, 30, 30}})->item;                            // the number of the most similar one
auto few_near = colors.nearest({{200, 30, 30}}, few.as_span());       // as many as there is room for
colors.for_each_within({{200, 30, 30}}, 100, visit);              // squares of distances
```

## `number_theory.hpp`

`include/reloco/number_theory.hpp`

Calculations with whole numbers of 64 bits that never overflow on the way. Not for secrets.

```cpp
reloco::mul_div(ticks, 1'000'000'000, frequency);          // nanoseconds: result, rounded to the nearest
reloco::nearest_fraction(48'000, 44'100, 100);             // 86 / 79 instead of 160 / 147: dividers, resampling
reloco::gcd(12, 18);                                       // also lcm
reloco::mod_inverse(3, 7);                                 // 5; also mod_mul, mod_pow
reloco::is_prime(18'446'744'073'709'551'557U);             // for certain
reloco::solve_congruences({2, 3}, {3, 5});                 // {8, 15}: 8 leaves 2 of 3 and 3 of 5
```

## `line_fit.hpp`

`include/reloco/line_fit.hpp`

The straight line that is nearest to many measured points (least squares). Exact until the result is rounded, with
integers only.

```cpp
reloco::line_fit clock;
for (auto s : samples) clock.add(s.local, s.remote);
clock.at(now);                                     // result: what the line says there
clock.slope(16);                                   // result: by how much it rises, in 1/65536
clock.remove(oldest.local, oldest.remote);         // for the last so many
```

## `curve.hpp`

`include/reloco/curve.hpp`

A function that is known at some points, and what it is between them. Integers only.

```cpp
static constexpr reloco::array<reloco::point2i, 4> table{{{1000, 9000}, {3000, 5500}, {10000, 2500}, {33000, 0}}};
RELOCO_ASSIGN_OR_RETURN(const auto temperature, reloco::curve::try_create(table.as_span()));
temperature.linear(4700);
temperature.smooth(4700);          // a cubic spline that never goes above or below both neighbours (Steffen)
```

## `sat_solver.hpp`

`include/reloco/sat_solver.hpp`

Yes or no for many variables so that many conditions hold, or the certainty that there is no way: which versions fit
together, which options exclude each other, plans, puzzles. It learns from each dead end (CDCL), in memory of the caller.

```cpp
// Variables count from 1; -2 is "not 2". Each clause says: at least one of these.
RELOCO_ASSIGN_OR_RETURN(auto s, reloco::sat_solver::try_create(3, memory));     // sat_solver::memory_for(3, 2, 4)
RELOCO_RETURN_IF_ERROR(s.try_add({1, 2}));
RELOCO_RETURN_IF_ERROR(s.try_add({-1, 3}));                       // if 1, then 3
RELOCO_ASSIGN_OR_RETURN(const bool possible, s.solve());
if (possible) use(s.value(3));
s.solve({-3}, 10'000);                                            // if it is not 3; timed_out after so many dead ends
```

Nobody knows a way that is always fast: give `solve` a limit if the clauses are not your own.

## `exact_cover.hpp`

`include/reloco/exact_cover.hpp`

Picks some of many choices so that everything is covered exactly once (Knuth's dancing links): tiles, shifts,
timetables, sudoku. One way or all of them.

```cpp
reloco::array<reloco::cover_node, reloco::exact_cover::memory_for(3, 6)> memory;    // 3 items, 6 in all choices
RELOCO_ASSIGN_OR_RETURN(auto floor, reloco::exact_cover::try_create(3, 0, memory.as_span()));
RELOCO_RETURN_IF_ERROR(floor.try_add(0, {0, 1}));          // choice 0 covers the items 0 and 1
RELOCO_RETURN_IF_ERROR(floor.try_add(1, {2}));
floor.solve(room, [&](reloco::span<const std::uint32_t> choices) noexcept { show(choices); return false; });
```

## `simplex.hpp`

`include/reloco/simplex.hpp`

The best amounts under limits (linear programming): what to make from what there is, how to mix, how to share. Exact,
with integers only; the results are fractions.

```cpp
// 3 a + 5 b as large as possible, with a <= 4, 2 b <= 12 and 3 a + 2 b <= 18; none is negative
RELOCO_ASSIGN_OR_RETURN(auto plan, reloco::simplex::try_create(3, 2, memory));  // simplex::memory_for(3, 2)
RELOCO_RETURN_IF_ERROR(plan.set_goal(goal));                                // {3, 5}
RELOCO_RETURN_IF_ERROR(plan.set_limit(0, first, 4));                        // {1, 0}, and so on
RELOCO_ASSIGN_OR_RETURN(auto outcome, plan.solve());                        // found, impossible or unlimited
plan.best();                                                                // 36 / 1
plan.value(1);                                                              // 6 / 1
```

For some tens of limits with small numbers: `integer_overflow` if a number needs more than 64 bits.

## `snmp.hpp`

`include/reloco/snmp.hpp`

`snmp::agent` turns a datagram of a manager into the answer, with what a MIB of yours has: a class with `next(name)`,
`get(name)` and, if something can be set, `set(name, value, commit)`. `write_trap` makes notifications.

| Version | Who may ask | |
|---|---|---|
| 1, 2c | whoever sends the community | in clear text; off until `read_community` is set |
| 3 | `options::users` | signed with HMAC-SHA-256, encrypted with AES-128 if `options::cipher` does that |

`net-snmp` asks it so: `snmpwalk -v3 -u name -l authPriv -a SHA-256 -A password -x AES -X other device 1.3.6.1`. Keys come
from passwords with `key_from_password`; count `boots` up at every start. Signing is by the crypto library that
`digest.hpp` uses: reloco's own code is not for security.

## `dbus.hpp`

`include/reloco/dbus.hpp`, `include/reloco/io/dbus.hpp`

The messages of D-Bus and a program's end of a connection to a bus, without libdbus. `dbus::client` knows nothing of
sockets; `io::dbus_connection` runs it on a stream, with calls that wait for their answers.

| | |
|---|---|
| `dbus::call`, `bus_call`, `signal_of`, `reply_to`, `error_to` | What a message is about |
| `dbus::message_writer` | Adds values as the signature says: `add`, `add_variant`, `open`, `open_variant`, `close` |
| `dbus::reader` | Reads values: `read`, `number`, `text`, `list`, `structure`, `variant`, `skip` |
| `dbus::read_message`, `message_size` | Checks and reads the bytes of a message |
| `dbus::client` | `start`, `next`, `send`, `write`, `refuse` |
| `dbus::socket_path`, `system_bus` | Where a bus is |
| `io::dbus_connection` | `start`, `call`, `start_call`, `send`, `on_message`, `on_end` |

To offer an object call `RequestName` and answer what `on_message` gets. Descriptors are not passed along.

## `ptp.hpp`

`include/reloco/ptp.hpp`

A `ptp::port` takes the datagrams of ports 319 and 320 and the times at which the hardware saw them, and says what to
send. If a better clock is in the network, it measures how far its own is from that one; a `ptp::servo` makes a step
and a change of speed of it. Otherwise it leads. With stamps from the network hardware clocks agree to some 10 ns, with
those that a program takes itself to some 10 us. Set `proportional` and `integral` lower for the latter.

Nobody signs the messages, so anybody in the network can lead. Boundary and transparent clocks are not included, nor the
delay between neighbours that 802.1AS measures.

## `ble_host.hpp`

`include/reloco/ble_host.hpp`, `include/reloco/ble_gatt.hpp`, `include/reloco/ble.hpp`

A `ble::host` makes a device with a Bluetooth controller one that phones find and talk with, or one that finds others. It
takes the packets of the controller and says which ones to send; the serial line, the clock and the values are yours.

```cpp
enum : std::uint16_t { rate = 1, place };                                   // your numbers for the values
constexpr reloco::array<ble::characteristic, 2> pulse{{{rate, 0x2A37, ble::notify}, {place, 0x2A38, ble::read}}};
constexpr reloco::array<ble::service, 1> services{{{0x180D, pulse}}};

struct my_app : ble::application {                                          // what is left out is refused, or ignored
  ble::read_result read(ble::link_id, std::uint16_t, std::size_t offset, reloco::span<std::byte> out) noexcept {
    return ble::give("\x01", offset, out);
  }
};

ble::host<> host(mine, services);                                           // ble::options mine: name, address
(void)host.advertise(ble::advertisement().flags().name("Pulse").service(0x180D));

while (auto p = host.poll(app, now())) { send(p->type, p->bytes); }         // until nothing is left; at host.wake_at()
while (auto p = reader.take(bytes)) { host.received(*p, app); }             // ble::h4_reader<> reader; for a UART
(void)host.notify(link, rate, beat);                                        // false: nobody wants to know
```

`scan` and `connect` lead to another device; `find_services`, `find_characteristics`, `find_descriptors`, `read`,
`write` and `subscribe` ask it, one after the other, and each ends with `done`. Long values are read in as many messages
as they need, and written by others in parts if `options::long_write` has room. The functions of the application cannot
call the host: they note what is to be done afterwards.

Nothing is encrypted and pairing is refused, so whoever is near can read and write, unless the host has
[`ble_security.hpp`](#ble_securityhpp). L2CAP channels and extended advertising are not here. It has been tried with Google's Bumble, in both roles.

## `ble_security.hpp`

`include/reloco/ble_security.hpp`, `include/reloco/ble_crypto.hpp`

Devices that trust each other: they pair once, are encrypted from then on, and only then get at the values that need it.

```cpp
{control, 0x2A39, ble::write, {}, ble::protection::authenticated}           // a characteristic that needs it
mine.pairing.io = ble::io_capability::display;                              // it can show six digits
ble::host<1, 247, 3, 8, ble::security<ble::library_crypto>> host(mine, services);

struct my_app : ble::secure_application {
  bool random(reloco::span<std::byte> out) noexcept { return reloco::posix::fill_random(out).has_value(); }
  bool may_pair(ble::link_id) noexcept { return button_is_held; }           // false unless you say so
  reloco::span<const ble::bond> bonds() noexcept { return remembered; }
  void paired(ble::link_id, const ble::bond &b) noexcept { to_store = b; }  // instead of one with the same peer
  void show_number(ble::link_id, std::uint32_t n) noexcept { display(n); }  // to be typed on the phone
};
```

A phone pairs by itself when it meets such a value; `host.secure(link)` begins it from this side. `secured` or
`not_secured` tells how it ended.

| `protection` | When | Against |
|---|---|---|
| `encrypted` | One of the two has neither a display nor keys | Who listens, but not who was between the two while they paired |
| `authenticated` | A person compared six digits, or typed them | Also who was between them, but for one chance in a million |

- Only LE Secure Connections with keys of 16 bytes. Older devices, whose pairing can be listened to, are refused.
- Let others pair only for a moment after somebody pressed a button, and store bonds as you store keys.
- If `paired` comes for a device that was `authenticated` and now is not, ask before you take it: anybody can say that
  they are that device.
- Phones change their address every few minutes: the host knows them by their bond, and `is_from` tells you.
- AES and P-256 come from the crypto library (`RELOCO_CRYPTO_*`: OpenSSL, Mbed TLS, Botan, wolfSSL or libgcrypt); reloco
  has none of its own, so without one it does not compile. For the hardware of a chip, write a class like
  `library_crypto`.

Not here: pairing by NFC or a scanned code, signed writes, and an address of this device that changes. It agrees with the
examples of the specification, and has been tried with Google's Bumble in both roles, with no digits, compared digits and
typed digits.

## `lsm_store.hpp`

`include/reloco/lsm_store.hpp`

Keys and values in order, in flash memory or in a file, made for many writes: a log-structured merge tree. New values go to
a log and to memory, from there to sorted tables, and these are merged later.

```cpp
auto store = reloco::lsm_store<my_flash>::open(my_flash(...), reloco::lsm_settings{}, alloc);
(void)store->put(key, value);
auto value = store->find(key);                       // result<optional<span<const std::byte>>>, until the next call

reloco::lsm_batch batch(alloc);                      // all of it, or nothing
(void)batch.put(a, x);
(void)batch.remove(b);
(void)store->write(batch);

auto at = store->scan(from);                         // at->next(): result<optional<lsm_entry>>, in order
```

- **The memory** is a driver as for `flash_store.hpp`, and may have `sync()`. For a file it is `lsm_file` in
  `lsm_file.hpp`.
- **Loss of power:** each `write` is there whole or not at all. With `settings.sync` off it does not wait, and the last
  ones may be gone; `sync` and `flush` make all before them safe.
- **Merging** is done by the write that needs it, which then takes long. `maintain` does some when there is time, and
  `compact` all of it.
- **Space:** `reserve()` sectors stay free for merging, and `no_space` comes before they are needed. Removing still works
  then. Leave a fifth of the memory free, or merging gets expensive.
- **Wear:** sectors are written in turn. Those with values that never change stay where they are.
- **Limits:** keys up to a sixteenth of a sector and 1024 bytes; a key and its value fit into a sector.

| | `flash_store` | `database` | `lsm_store` |
|---|---|---|---|
| For | some settings | data that is read often | data that is written often |
| Memory | none | fixed, given by the caller | allocates: changes, filters, indices |
| Flash without a controller | yes | no | yes |
| Transactions | no | yes, they can read | batches |

In a file with 630000 entries of 116 bytes, in random order and without waiting for the disk, a `put` takes 17 us (10 of
them in the file system), a `find` 6 us, one for a key that is not there 1.2 us, and the next entry of a scan 0.3 us.
What comes in the order of the keys is written twice, to the log and to a table, and never merged.

## `network_sim.hpp` / `io/network_sim.hpp`

`include/reloco/network_sim.hpp`, `include/reloco/io/network_sim.hpp`

A network that exists only in a test. The same seed gives the same network, so a failure can be repeated.

| | Has | For |
|---|---|---|
| `network_sim` | `send`, `receive` and `due`, with the time that you give | Protocols without I/O: `quic.hpp`, `raft.hpp`, `lwm2m.hpp` |
| `io::sim_network`, `sim_socket` | UDP sockets on it | `coap_exchange`, `coap_server`, and your own code for sockets |
| `io::sim_stream_pair`, `sim_stream` | Two ends of a connection | All that takes a stream: HTTP, MQTT, TLS |

- **`network_conditions`:** delay, jitter, bandwidth, the largest datagram, and how many of 1000 are lost, doubled or
  damaged, for the whole network or one direction of a link.
- **`cut`, `cut_one_way`, `isolate`, `heal`:** links go away and come back.
- **`sim_stream_pair`:** `set_conditions` has bytes arrive late and in pieces; `reset` and `break_after(n)` break the
  connection, and `stall` has it hang without a word.

With `io::manual_platform`, whose time is simulated, a day passes in less than a second. A test that breaks a connection
after each of its bytes finds what goes wrong only at one of them:

```cpp
for (std::uint64_t n = 0; n < whole; ++n) {
  io::sim_stream_pair<reactor> line(r, n);
  (void)line.open(4096, alloc);
  line.break_after(n);
  run_client(r, line.first());     // and again on a connection that holds: is everything there, once?
}
```

The reactor has one thread.

## `raft.hpp`

`include/reloco/raft.hpp`

Raft: several machines agree on one sequence of commands, and go on as long as more than half of them run. It has no I/O,
clock or allocation: you carry the messages, which may be lost, doubled or late, and store the log.

```cpp
raft::node<my_log> node(1, log, seed);
ok = node.start(now);
ok = node.tick(now);                          // at node.due()
ok = node.receive(bytes, now);                // for each message that came
auto m = node.output(room);                   // what to send, until there is nothing
auto e = node.next();                         // what to apply, until there is nothing
auto where = node.propose(command);           // the leader; it counts once next() gives that term and index
```

| Member | What it does |
|---|---|
| `role`, `leader`, `term` | Who leads |
| `propose` | Adds a command; `invalid_state` on all but the leader |
| `read`, `can_read` | When the leader's state is safe to read, without a new entry |
| `applied_snapshot` | What to save with the state, to make the log short; who is far behind gets that |
| `add_member`, `remove_member`, `progress` | Changes who takes part, one by one; a member may be without a vote |
| `hand_over` | Lets another lead, before this one is switched off |

- What your log has to do is in the header: append, cut, read, a ballot, a snapshot, and `sync`. Nothing is promised to
  others before `sync` has returned. If the log fails the node stops for good.
- With 3 members one may fail, with 5 two. At most `raft::max_members`.
- Members are trusted: authenticate the messages.

## `flatbuffers.hpp`

`include/reloco/flatbuffers.hpp`

Reads FlatBuffers where they are, such as in flash, and writes them. Fields go by their number: their place in the
schema, from 0.

```cpp
// table Monster { pos:Vec3; mana:short = 150; name:string; weapons:[Weapon]; }
enum monster : std::uint16_t { pos, mana, name, weapons };

RELOCO_ASSIGN_OR_RETURN(const auto m, reloco::flatbuffer_table::open(bytes, "MONS"));
auto much = m.number<std::int16_t>(mana, 150);         // the default as in the schema
auto text = m.text(name);                              // result<string_view>, into the message
RELOCO_ASSIGN_OR_RETURN(const auto all, m.tables(weapons));
auto sword = all.find(0, string_view("Sword"));        // if the field 0 is their key

reloco::flatbuffer_writer w(buffer);                   // the inner things come first
const auto orc = w.text("Orc");
w.begin();
w.add<std::int16_t>(mana, 80, 150);
w.add(name, orc);
const auto root = w.end();
auto message = w.finish(root, "MONS");              // at the end of buffer
```

- Each place is checked when you go there, so any step can give `bad_message`, and a message from a stranger needs no
  check before. If you follow tables of the same type, count how deep: a hostile message can lead back to itself.
- `record` and `records` are for structs, `numbers<T>` and `texts` for lists; a union is its type in one field and a table
  in the next.
- `float` and `double` are their bits, unless `RELOCO_ENABLE_FLOAT` is defined.
- `basic_flatbuffer_writer<Fields>` is for tables with more than 64 fields. The writer allocates nothing.

## `protobuf.hpp`

`include/reloco/protobuf.hpp`

```cpp
struct point { std::int32_t x = 0; std::int32_t y = 0; };
RELOCO_PROTO_FIELDS(point, (1, x), (2, y))

auto n = reloco::write_proto(p, buffer);                 // result<std::size_t>
auto ok = reloco::read_proto(bytes, p, alloc);           // result<void>
```

`proto_sint`, `proto_fixed`, `proto_float` and `proto_double` choose the other ways to write a number; `vector` is
`repeated`, `optional` is `optional`, and a type with fields of its own is a message. No `map`, `oneof` or groups.

## `zstd.hpp`

`include/reloco/zstd.hpp`

`zstd_decoder::decompress(in, out)` takes a whole frame. `begin()` and `next(in, window)` take it block by block with
a window of the caller, which has to have `zstd_window_size(info)` bytes; for a small device, compress with a small one
(`zstd --zstd=wlog=14`). The decoder has about 10 KiB of tables: keep it off the stack.

What was compressed with a dictionary needs it again: `decompress(in, out, dictionary)`, or as the last argument of
every `next`. `zstd_read_header` tells the number of the one that is needed, and `zstd_dictionary_id` that of one.

## `zstd_compress.hpp`

`include/reloco/zstd_compress.hpp`

```cpp
static reloco::basic_zstd_workspace<12> work;                              // looks back 4 KiB
auto n = reloco::zstd_compress(log, out, work, reloco::zstd_level::balanced); // result<std::size_t>
```

One buffer into another; `zstd_bound(size)` bytes are always enough. The workspace decides how far back it looks for
repetitions, and how much memory the decoder needs for its window:

| `basic_zstd_workspace` | Window | Memory | C++ sources, `balanced` |
|---|---|---|---|
| `<10>` | 1 KiB | 19 KiB | 2.5 : 1 |
| `<12>` | 4 KiB | 40 KiB | 3.2 : 1 |
| `<14>` | 16 KiB | 133 KiB | 4.0 : 1 |
| `<16>`, the default | 64 KiB | 505 KiB | 4.5 : 1 |
| `<17>` | 128 KiB | 1001 KiB | 4.6 : 1 |
| `<20>` | 1 MiB | 4.7 MiB | 4.9 : 1 |

With the same window, `fastest` compresses better than `zstd -3`, and `balanced` about as well as `zstd -9`, but both
take several times as long as those. `smallest` takes five times as long as `balanced`, for one or two percent. Data
that comes in pieces may be compressed one by one: several frames in a row are one file for `zstd`.

### Many small messages

A small message has little to repeat. With a dictionary, it can repeat what others like it had:

```cpp
static reloco::basic_zstd_dictionary<12> words;                            // looks at 4 KiB of it; 34 KiB
if (auto r = words.load(trained); !r) return r.error();                    // once; then for all threads
auto n = reloco::zstd_compress(message, out, work, words, {reloco::zstd_level::balanced, false}); // no checksum
auto r = decoder.decompress(out.first(*n), back, trained);
```

`zstd --train samples/* --maxdict=4096 -o trained` makes one from messages; any bytes that are like them do as well,
such as a few messages in a row. For reports of a device in JSON, 473 bytes on average:

| Dictionary | Bytes | `zstd -3` | `zstd -19` |
|---|---|---|---|
| none | 198 | | |
| 4 KiB of messages | 90 | 113 | 90 |
| 4 KiB, trained | 80 | 91 | 81 |
| 60 KB, trained | 77 | 91 | 76 |

Both sides need the same dictionary, byte for byte. Messages have its number, unless `zstd_options::id` is `false`;
keep old ones for as long as there are old messages. The decoder reads the codes of a trained dictionary again for each
frame.

## `heatshrink.hpp`

`include/reloco/heatshrink.hpp`

`heatshrink_decoder` takes and gives pieces of any size, with a window of the caller; `heatshrink_compress` packs something
as a whole, for which no window is needed. Both sides must use the same `heatshrink_format`. The data has no check: add a
CRC or a signature.

## `hpke.hpp`

`include/reloco/hpke.hpp`

```cpp
auto start = to_device.begin(device_public_key, random_bytes, {info});   // sent first
auto tag = to_device.seal(image, header);                                // in place
```

HPKE with X25519, HKDF-SHA256 and a cipher of `aead.hpp`, all four modes. Anybody can encrypt for a public key, so sign what
you send, or use one of the modes with a key or secret of the sender.

**Without a crypto library, reloco's own code does this, which is not meant for security.** Choose a proper library instead
of that fallback.

## `signature.hpp` / `key_exchange.hpp`

`include/reloco/signature.hpp`, `include/reloco/key_exchange.hpp`

Ed25519, ECDSA with P-256 or P-384, and X25519 or ECDH with the same curves, by the crypto library that `digest.hpp` uses. If that library lacks one
of them, the program does not compile: there is no silent fallback. Mbed TLS has no Ed25519, and CNG only verifies
ECDSA.

**The built-in Ed25519 and X25519, used when no library is chosen, are not meant for security.** Choose a library, or a
device's own engine. There is no built-in code for P-256 and P-384.

## `spake2plus.hpp`

`include/reloco/spake2plus.hpp`

Pairs two devices by a short code, such as the one on a label (SPAKE2+, RFC 9383):

```cpp
auto key = reloco::spake2plus_key::from_password(code, salt, 10000);  // PBKDF2
auto record = key->record();                                          // what the device keeps: not the code

reloco::spake2plus_prover p(*key, names, random);                     // who knows the code; 40 random bytes
reloco::spake2plus_verifier v(*record, names, other_random);          // the device
auto x = p.begin();                                                   // three messages
auto r = v.answer(*x);
auto proof = p.finish(r->share, r->proof);                            // security_violation: another code
auto ok = v.finish(*proof);
// p.shared_key() and v.shared_key() are the same 32 bytes
```

- Whoever listens learns nothing about the code. Whoever plays a side can try one code per connection: count the
  failures, and stop after a few.
- `names` holds what both sides must agree on: the context, who they are, and the schedule. `spake2plus_schedule::matter`
  is the draft that Matter uses, with a key of 16 bytes.
- It needs OpenSSL, Mbed TLS 2 or 3, Botan 3.12, wolfSSL with `WOLFSSL_PUBLIC_MP`, or libgcrypt
  (`spake2plus_is_available`). With another library, or with none, it does not compile if it is used.

## `ml_kem.hpp` / `ml_dsa.hpp` / `lms.hpp`

`include/reloco/ml_kem.hpp`, `include/reloco/ml_dsa.hpp`, `include/reloco/lms.hpp`

What quantum computers do not break:

```cpp
reloco::ml_kem_768_key me(seed);                              // 64 random bytes; me.public_key(mine)
auto theirs = other.encapsulate(mine, random, ciphertext);    // an ml_kem_768_sender, with 32 random bytes
auto ours = me.decapsulate(ciphertext);                       // the same secret

reloco::ml_dsa_65_verifier v;
auto ok = v.verify(key, message, signature);

reloco::lms_verifier boot(key, signature);                    // HSS; both may stay in flash
boot.update(firmware);
if (!boot.finish()) { /* do not start it */ }
```

| | OpenSSL 3.5 | Botan 3.8 | libgcrypt 1.12 | wolfSSL | Mbed TLS, CNG, none |
|---|---|---|---|---|---|
| ML-KEM | yes | yes | yes | if built with it | no |
| ML-DSA | yes | yes | yes | no | no |
| LMS and HSS, checking only | yes | yes | yes | yes | yes |

- reloco has no ML-KEM or ML-DSA of its own: without a library that has them they do not compile. `can_use_ml_kem` and
  `can_use_ml_dsa` say so beforehand.
- Use ML-KEM together with X25519, with both secrets in one `hkdf`, as TLS does.
- `lms.hpp` needs SHA-256 only, which is `digest.hpp`'s.

**The built-in SHA-256, used when no library is chosen, is not meant for security.**

## `picture.hpp` / `png.hpp` / `qoi.hpp`

`include/reloco/picture.hpp`, `include/reloco/png.hpp`, `include/reloco/qoi.hpp`

Icons, boot logos and screenshots, without an allocation. A `picture` says where pixels are and what they are like, with
any number of bytes from one row to the next. The formats are named after the bytes in memory, or after the bits of a
little-endian number from the highest down:

- bytes: `gray8`, `gray_alpha8`, `rgb8`, `bgr8`, `rgba8`, `bgra8`, `argb8`, `abgr8`, `rgbx8`, `bgrx8`;
- bits: `rgb565`, `bgr565`, `rgb555`, `argb1555`, `argb4444`, `rgb332`, `xrgb2101010`, and `rgb565_be`, which most small
  displays want.

```cpp
static reloco::inflate_workspace work;
auto png = reloco::png_reader::open(file);
if (png && png->room(reloco::picture_format::bgra8) <= memory.size()) {
  auto logo = png->read(reloco::picture_format::bgra8, memory, work);          // result<picture>
}

reloco::picture screen;
screen.pixels = framebuffer; screen.width = 320; screen.height = 240; screen.format = reloco::picture_format::bgra8;
static reloco::basic_deflate_workspace<10> pack;                               // 11 KiB; the default packs better
auto size = reloco::write_png(screen, out, scratch, pack, reloco::deflate_level::fastest);
```

- All kinds of PNG are read, and converted to the format that you ask for. Gamma and colour profiles are ignored.
- Compare `room` with what you have before you get memory: a tiny file may declare a picture of any size.
- `write_png` needs `png_scratch(picture)` bytes besides the output, about as much as the pixels.
- `read_indexed` leaves a picture with a palette, or with few grays, as it is: 1 to 8 bits for a pixel.
- QOI needs only a `qoi_workspace` of 256 bytes, and is several times faster.

## `bpf.hpp`

`include/reloco/bpf.hpp`

Runs small programs of others in a kernel or a firmware, without trusting them: BPF (RFC 9669), as clang makes it.

```c
unsigned long long filter(const unsigned char *packet, unsigned long long size) {       // clang -O2 -target bpfel
  return size > 23 && packet[23] == 17;
}
```

```cpp
static reloco::bpf_verifier<4096> work;                     // 6 bytes for each instruction
auto program = work.verify(code);                           // expected<bpf_program, bpf_problem>

static reloco::bpf_machine<> machine;                       // 4.4 KiB; bpf_machine<1>: 0.6 KiB
reloco::array<reloco::bpf_region, 1> memory{{reloco::bpf_region::read_only(packet)}};
auto verdict = machine.run(*program, memory, 10000);        // result<std::uint64_t>
```

- A program can calculate, use the memory that it is given and its stack, and call your functions. It never has an
  address of this machine; each access is checked, and it is stopped after a number of instructions.
- It begins with the first function of its section. Calls to others in the same section work, constants in other
  sections don't: there is no loader for whole object files.
- `bpf_calls` are your functions. What they get are numbers: `bpf_memory::read` and `write` turn an address of the
  program into a span, if all of that is the program's.
- `verify` refuses what makes no sense, and tells where. Unlike Linux it does not prove that all accesses are good:
  they are looked at when they happen, and end the program with `permission_denied`.
- All instructions up to version 4 (`-mcpu=v4`), but not the old packet loads and references to maps.

## `wasm.hpp`

`include/reloco/wasm.hpp`

Runs plugins that nobody has to trust, in a program, a firmware or a kernel: WebAssembly 2.0, as clang, Rust, Zig and
others make it. It is an interpreter; nothing is allocated, and nothing recurses.

```cpp
namespace wasm = reloco::wasm;
auto plugin = wasm::program::load(code, words);             // expected<program, problem>: all of it is looked at

enum : std::uint32_t { log_text };
const reloco::array<wasm::host_function, 1> mine{{{"env", "log", "ii>", log_text}}}; // gets two i32, gives nothing
auto run = wasm::instance::make(*plugin, {mine}, more_words, memory);

const auto draw = plugin->find_function("draw");             // result<function_id>
if (draw) run->begin(*draw, 320, 240);
const auto how = run->finish(1'000'000, [&](std::uint32_t, wasm::instance &i) {
  const auto text = i.bytes(i.argument<std::uint32_t>(0), i.argument<std::uint32_t>(1));
  return text && log(*text) && i.give();                    // false: the plugin is over
});
if (how == wasm::stop::done) use(run->returned<std::int32_t>());
```

- A plugin can calculate, use its own memory, and call the functions that you give it. Each access is checked; what
  goes wrong is a `trap`, which ends only the plugin. Results are there only after `stop::done`.
- It costs the memory and the words that you give, and the steps that you allow. `run(steps)` comes back after so many,
  and goes on when it is called again; so a plugin that never ends stops nothing, and your functions can take their
  time before they `give` an answer.
- If a module has a function that runs first (`start`), `make` has begun it: `run` or `finish` it before `begin`.
- `words_for(stack)` and `memory_size()` tell how much an instance needs. The module itself can stay in flash. A page
  of memory has 64 KiB; linked with `-Wl,--page-size=1` (LLVM 21 or newer) a plugin has only the bytes that it needs.
- Floats work everywhere, and have the same bits everywhere. Without `RELOCO_ENABLE_FLOAT` they are calculated with
  integers, and no register for floats is touched; pass them as `fixed_point`: `wasm::value::f32(x)` and
  `returned<reloco::fixed_point<std::int32_t, 16>>()`.
- **Saved and continued**: `run->save(out)` writes down an instance at any pause, even within a function or while it
  waits for the host; `run->restore(in, work)` goes on from there in another instance of the same module, after a restart
  or on another processor. Memory that is 0 takes no room. What is read may be forged: before it runs, each call on the
  stack is checked against the module, which takes about as long as loading it. `save_with` and `restore_with` work
  piece by piece with functions of yours.
- [`demos/wasm_doom`](../demos/wasm_doom/README.md) plays Doom with it.
- Not here: vectors (SIMD), threads, exceptions, garbage collection, 64-bit addresses, tail calls, and modules
  that use each other's things. Limits: functions of 1 MiB with 16383 locals, and 255 parameters or results.

## `wasm_wasi.hpp`

`include/reloco/wasm_wasi.hpp`

Runs programs with a `main`, compiled for WASI (preview 1), by `wasm.hpp`:

```cpp
// clang --target=wasm32-wasip1 --sysroot=... -Os main.c        rustc --target wasm32-wasip1 main.rs
struct my_host {                                                // all that the program can reach
  result<std::size_t> write(unsigned stream, span<const std::byte> bytes) noexcept;  // 1: output, 2: errors
  result<std::size_t> read(span<std::byte> out) noexcept;
  result<void> random(span<std::byte> out) noexcept;
  std::uint64_t now(wasm::wasi::clock which) noexcept;
};
wasm::wasi::process p(host, {arguments, environment, files});   // files: names and bytes that you have
auto run = wasm::instance::make(*program, {wasm::wasi::functions}, words, memory);
const auto start = program->find_function("_start");
if (start) run->begin(*start);
const wasm::wasi::state s = p.run(*run, 1'000'000);             // done, exited, waits, out_of_steps, host_call, trap
```

- It can print, read input and the files that you give, know the time, sleep, get random bytes and end. Changes of
  files, sockets and signals give an error, as does a name with `..`.
- `waits`: it sleeps for `p.delay()`, or your host said `error::try_again`. Call `run` again; nothing else is held up.
- `wasm::wasi::functions_and(mine)` adds functions of your own.

## `jpeg.hpp`

`include/reloco/jpeg.hpp`

Photos, in and out, in the formats of `picture.hpp`:

```cpp
static reloco::jpeg_read_workspace work;                                       // 8 KiB
auto photo = reloco::jpeg_reader::open(file);
if (photo && photo->room(reloco::picture_format::rgb565) <= memory.size()) {
  auto p = photo->read(reloco::picture_format::rgb565, memory, work);          // result<picture>
}

static reloco::jpeg_write_workspace pack;                                      // 1.5 KiB
auto size = reloco::write_jpeg(frame, out, pack, {80, reloco::jpeg_colors::quarter});
```

- Baseline and progressive files, gray, YCbCr, RGB and CMYK, with any subsampling. Not: arithmetic coding, 12 bits, and
  files without loss.
- Compare `room` with what you have before you get memory: a tiny file may declare a picture of any size. A progressive
  file needs two more bytes for each value of the whole picture, a baseline one only 8 or 16 rows.
- `orientation()` says how to turn a photo; `read` leaves that to you.
- Colours that several pixels share are given to all of them as they are. Other programs smooth them, which shows at
  hard edges between strong colours.
- `write_jpeg` begins from the top: if the output is too small, that is `capacity_exceeded`, and a lower quality helps.

## `audio.hpp` / `wav.hpp` / `flac.hpp`

`include/reloco/audio.hpp`, `include/reloco/wav.hpp`, `include/reloco/flac.hpp`

Sound from files to a device, without floating point and without allocating:

```cpp
// A file.
auto info = reloco::read_flac_info(file);
if (!info || info->room() > memory.size()) { return; }                 // memory: span<std::int32_t>
auto block = info->read_block(file.subspan(info->data_at), memory);    // result<flac_block>
auto n = block->copy_to(samples);                                      // 16 bits: left, right, left, right

// To the rate of the device.
static constexpr auto filter = reloco::make_resample_filter(44100, 48000);
static reloco::resampler<2> convert(filter);                           // two channels
auto [used, made] = convert.run(samples, voice);                       // in frames

// Mixed with others.
array<std::int32_t, 960> sum{};
reloco::mix_into(sum, voice, 2, {reloco::unity_gain, 0});              // fades out
reloco::mix_mono_into(sum, effect, reloco::unity_gain, reloco::unity_gain / 2);
reloco::finish_mix(sum, out);                                          // what is too loud is clipped
```

- `load_samples` and `store_samples` know unsigned 8 bits, 16, 24 and 32 bits, floating point (its bits only: no
  register is used for it), A-law and mu-law.
- `make_resample_filter<Taps, Phases>` can run in the compiler. With 32 taps, tones up to 0.7 of what the lower rate
  can have stay as they are, with an error 80 dB below them, and what it cannot have is 70 dB lower. More taps reach further.
- WAV files: `wav_info::load` reads all these formats, and IMA ADPCM. To write one: `write_wav_header`, then the
  samples from `store_samples` or blocks from `write_ima_adpcm_block`.
- FLAC files with up to 8 channels and 4 to 32 bits. `out_of_bounds` means that more of the file is needed;
  `find_flac_block` finds the next block after damage, or the way in anywhere in a file.

## `pixel_convert.hpp` / `indexed_picture.hpp` / `yuv.hpp` / `color_math.hpp`

`include/reloco/pixel_convert.hpp`, `include/reloco/indexed_picture.hpp`, `include/reloco/yuv.hpp`,
`include/reloco/color_math.hpp`

Pictures in the format that something else wants. All of it works in integers and in your memory.

```cpp
auto shown = reloco::convert_picture(logo, reloco::picture_format::rgb565_be, out);        // result<picture>

reloco::conversion how;
how.background = reloco::color{255, 255, 255, 255};            // behind what is transparent
how.errors = numbers;                                          // conversion_errors(width) of them: dithers

constexpr auto grays = reloco::gray_palette<2>();              // an e-paper display
auto page = reloco::index_picture(photo, 2, grays, out, how);  // result<indexed_picture>

static reloco::palette_workspace work;
auto n = reloco::make_palette(screen, colors, work);           // the colours that fit best
auto small = reloco::index_picture(screen, 8, colors.as_span().first(*n), out, {}, work);
auto size = reloco::write_png(*small, file, scratch, pack);    // and stays a palette in the file

reloco::yuv_picture frame;
frame.bytes = buffer; frame.width = 640; frame.height = 480; frame.layout = reloco::yuv_layout::yuyv;
auto photo = reloco::convert_yuv(frame, reloco::picture_format::rgb8, out);
```

- `out` must not be where the picture is. `picture_size`, `indexed_size` and `yuv_size` say how much it needs.
- Give `index_picture` a `palette_workspace` if the palette is large: the result is the same, several times faster.
- `yuv_picture` has a matrix (BT.601, BT.709 or BT.2020) and a range, which nothing in the data tells: ask the camera.
- The numbers of a colour are not in proportion to its light. `srgb_to_linear` and `linear_to_srgb` convert them, for
  LEDs, and to add or scale colours so that it looks right.

## `mail.hpp` / `smtp.hpp` / `io/smtp.hpp`

`include/reloco/mail.hpp`, `include/reloco/smtp.hpp`, `include/reloco/io/smtp.hpp`

Mail from a device: `mail::writer` writes a message into your memory, and `smtp::client` gives it to a mail server.
Neither allocates or knows of sockets.

```cpp
reloco::mail::writer w(memory);
w.from({"Greenhouse 3", "greenhouse@example.org"}).to({"Ann", "ann@example.org"});
w.subject("Too hot").date(now).message_id("20261229-17", "example.org");
w.text("It is 41 °C.\n").attach("log.csv", "text/csv", log);
auto message = w.finish();
```

`io::smtp_connection` runs the client on a connection, here one that is encrypted from the start (port 465):

```cpp
reloco::smtp::client c(room, "device.example.org", reloco::smtp::privacy::encrypted);   // room: 1 KiB or more
io::smtp_connection mail(r, tls, c);                          // in C++17: start_greet(handler) and so on
if (auto e = co_await mail.greet(); !e) co_return e;
if (auto e = co_await mail.login({user, password}); !e) co_return e;
auto sent = co_await mail.send({"device@example.org", receivers}, *message);
(void)co_await mail.quit();
```

- Port 587 begins without encryption: `start_tls`, then the TLS handshake, then `encrypted` on a new
  `smtp_connection` with the same client. See the header.
- A password is never sent without encryption: `login` fails with `security_violation`.
- A refusal is `try_again` (4xx) or `permission_denied` (5xx); `last_reply` has the server's words. The connection can
  be used for the next message.
- With `envelope::codes` a message goes to those who are accepted; without it, to all or to nobody.
- Files larger than the memory: `writer::take` after each `add`, and `write` instead of `send`.
- If the connection breaks during `end`, nobody knows whether the server has the message.

## `ssh.hpp` / `io/ssh.hpp`

`include/reloco/ssh.hpp`, `include/reloco/io/ssh.hpp`

A remote shell for a device, for OpenSSH and other clients. `ssh_server` takes bytes and gives events and bytes; it
knows nothing of sockets and allocates nothing:

```cpp
reloco::ed25519_signer key(secret);                           // the host key: the same after each start
reloco::ssh_server server(key, random, in_room, out_room);    // 4 KiB each, yours
```

`io::ssh_connection` runs it on a connection:

```cpp
io::ssh_connection ssh(r, stream, server);
while (auto e = co_await ssh.next()) {                        // in C++17: start_next(handler)
  switch (e->kind) {
  case ssh_event_kind::login:   if (is_admin(e->user, e->key)) (void)ssh.allow(); break;
  case ssh_event_kind::shell:   if (ssh.allow()) { (void)ssh.write(prompt); } break;
  case ssh_event_kind::command: if (ssh.allow()) { run(e->text); } break;           // then ssh.finish(status)
  case ssh_event_kind::data:    keys_typed(e->data); break;
  case ssh_event_kind::closed:  ssh.disconnect(); break;
  case ssh_event_kind::disconnected: co_return;
  default: break;                                             // terminal, resized, signal, writable, ...
  }
}
```

| | Algorithms |
|---|---|
| Keys are agreed on with | `mlkem768x25519-sha256` if the crypto library has ML-KEM, `curve25519-sha256` |
| Host key | Ed25519, ECDSA P-256 or P-384 |
| Users log in with | Ed25519 or ECDSA P-256 keys, or a password |
| Messages are protected by | `aes256-gcm@openssh.com` |

- What asks something is refused unless `allow` is called before the next event.
- `write` takes what fits; keep the rest until the event `writable`.
- One shell or command for each connection. There are no forwarded ports and no file transfer, but you may answer the
  subsystem `sftp` yourself.
- `io::ssh_options::login` limits how long a login may take. Limit the connections with `io::server_options`.

It needs a crypto library with AES-GCM, X25519 and the kind of the host key: OpenSSL, Botan, libgcrypt, wolfSSL, or Mbed
TLS with an ECDSA host key. **Its security was not reviewed: do not open it to the internet.**

## `ssh_client.hpp`

`include/reloco/ssh_client.hpp`, `include/reloco/io/ssh.hpp`

The other side: runs a command on another machine, or a subsystem such as SFTP. `ssh_client` works as `ssh_server` does,
and `io::ssh_connection` runs either.

| Event | What to do |
|---|---|
| `host` | Compare `key` with the one that you know of the server, and `allow` |
| `login` | `log_in(user, password)` or `log_in(user, key)`; it comes again if that failed |
| `ready` | `run(command)`, `shell()` or `subsystem(name)`; a `terminal` before it if wanted |
| `started`, `refused` | The answer; `write` the input, and `end_input` |
| `data`, `error_output`, `exited`, `closed` | What the program says, and its `status` |

A question without an answer ends the connection: `permission_denied`. Keys are Ed25519 and ECDSA, there is no RSA. As
the server, it needs a crypto library.

## `http2.hpp` / `hpack.hpp` / `io/http2.hpp`

`include/reloco/http2.hpp`, `include/reloco/hpack.hpp`, `include/reloco/io/http2.hpp`

HTTP/2 (RFC 9113) for servers and clients: many requests at once on one connection. `http2::session` does the protocol,
without I/O or allocation; `io::http2_connection` runs it on any stream, and `io::http2_client` waits for whole
responses.

```cpp
http2::storage<32> memory;                                      // for 32 requests at once
http2::session session(http2::side::server, memory.rooms());
io::http2_connection h2(r, stream, session);
while (auto e = co_await h2.next()) {
  if (e->kind == http2::event_kind::request) {                  // e->method, target, authority, scheme, headers
    ok = h2.respond(e->stream, 200, {{{"content-type", "text/plain"}}}, false);
    n = h2.write(e->stream, text, true);                        // the rest at the event `writable`
  }
}

io::http2_client client(h2);                                    // with a session of http2::side::client
auto answer = co_await client.fetch({"GET", "/status", "example.org"}, {}, room);
if (answer && answer->status == 200) use(room.first(answer->size));
```

| Event | When |
|---|---|
| `request`, `response` | The headers of one; a response with a status below 200 is followed by another |
| `data`, `trailers` | A part of the body, and the headers after it; `end` says that nothing follows |
| `writable` | `write` may go on, or what was `busy`; for stream 0 that is `request` |
| `reset` | The other side gave up the stream; `refused`: it has done nothing for it |
| `going_away` | The other side takes no new requests |

- `write` says how much it took: what the other side allows and `output` has room for.
- `pause(stream)` has the other side send no more than `settings::window` of a stream until `resume`; the others go on.
- `go_away` ends the connection without losing requests: those that have begun go on.
- `http2_client` sends as many requests at once as the server allows, the others later, and a refused one again.
  `start_fetch(op, head, body, room, handler)` does the same in C++17, with an `io::http2_fetch`.
- Names of headers have to be in small letters. Wrong requests of others are answered by the session itself.
- Too many requests that are taken back, headers without end and the like end the connection: `security_violation` or
  `message_too_large`.
- Both sides have to know that this is HTTP/2: by ALPN "h2" with TLS (`application_protocol()`), or by agreement. There
  is no upgrade from HTTP/1.1, no server push, and priorities are ignored. `http_router` and `serve_http` are HTTP/1.1.

`hpack::encoder` and `hpack::decoder` are the compression of the headers (RFC 7541). Cookies and credentials never enter
its table.

## `sftp.hpp` / `io/sftp.hpp`

`include/reloco/sftp.hpp`, `include/reloco/io/sftp.hpp`

The files of another machine over SSH: the client's side of SFTP version 3, which OpenSSH and nearly all others have.
`sftp::client` does the protocol, without I/O or allocation; `io::sftp_connection` runs it on an `io::ssh_connection`
once the subsystem "sftp" has started.

```cpp
io::sftp_connection files(ssh, client);
ok = files.start();
auto file = co_await files.ask(sftp::open("/var/log/syslog"));
auto n = co_await files.ask(sftp::read(*file, 0, buffer));      // 0 at the end of the file
auto closed = co_await files.ask(sftp::close(*file));
```

| Request | Answer |
|---|---|
| `open(path, flags, mode)`, `open_directory(path)` | `handle` |
| `read(handle, offset, room)` | How many bytes came, 0 at the end |
| `read_directory(handle)` | `entries`, none at the end |
| `stat(path, follow)`, `stat_handle(handle)` | `attributes` |
| `real_path(path)`, `read_link(path)` | A path |
| `write(handle, offset, data)`, `sync`, `close` | |
| `set_attributes`, `remove`, `rename(from, to, replace)`, `make_directory`, `remove_directory`, `make_link(path, target)` | |

- `files.start_ask(op, request, handler)` does the same in C++17, with an `io::sftp_operation`.
- Any number of requests may wait at once. For a large file have several reads or writes of 32000 bytes on the way.
- Without an answer in `sftp_options::answer` a request ends with `timed_out`.
- The server's errors are `not_found`, `permission_denied`, `unsupported_operation`, and `io_error` for all others, such
  as a file that exists already. `rename` with `replace` and `sync` need OpenSSH's extensions, see `client::can`.

## `der.hpp` / `x509.hpp` / `x509_verify.hpp`

`include/reloco/der.hpp`, `include/reloco/x509.hpp`, `include/reloco/x509_verify.hpp`

```cpp
auto c = reloco::x509_certificate::parse(der);           // views into der; nothing is allocated
if (c && c->matches_host("api.example.com") && c->is_valid_at(now)) {
  auto ok = reloco::x509_check_issued(*c, authority);    // by the crypto library of signature.hpp
}
static reloco::rsa_verifier rsa;                         // rsa.hpp: some KiB, so not on the stack
auto ok = reloco::x509_check_issued(*c, authority, rsa); // the same, also for authorities with RSA keys
```

`der::reader` reads any ASN.1 in DER, value by value. The functions of `x509.hpp` say what a certificate says; whether to
trust it is for the program, or for the library of its TLS: there is no search for a chain and no revocation.
`der::read_ecdsa_p256` and `write_ecdsa_p256`, and the same for `p384`, turn signatures from the form of X.509 into that
of `signature.hpp` and back. `der::writer` writes any ASN.1 in DER, from the end to the start.

## `cms.hpp` / `cms_verify.hpp` / `cms_sign.hpp`

`include/reloco/cms.hpp`, `include/reloco/cms_verify.hpp`, `include/reloco/cms_sign.hpp`

Signed messages in CMS, also known as PKCS #7: `.p7s` files, S/MIME, signed firmware and kernel modules.

```cpp
auto m = reloco::cms_signed_data::parse(der);                      // views into der; nothing is allocated
auto signer = m->first_signer();
auto who = m->find_certificate(*signer);                           // then x509_check_issued: do you trust it?
auto ok = reloco::cms_check_signature(*signer, content, who->public_key());
auto made = reloco::cms_sign(me, certificate, content, room);      // me: a signer of signature.hpp
```

- The content may be in the message or apart. `cms_check_digest` is for content that comes in pieces.
- It checks what `x509_verify.hpp` can: ECDSA, Ed25519 and, with a `rsa_verifier`, RSA. It signs with ECDSA and Ed25519.
- Messages have to be DER. Encrypted ones are `unsupported_operation`.

**The built-in crypto, used when no library is chosen, is not meant for security.**

## Firmware files

| Header | Format | Data in a record |
|---|---|---|
| `ihex.hpp` | Intel HEX, all kinds of records | up to 255 bytes; written with up to 32 |
| `srecord.hpp` | Motorola S-records with addresses of 16, 24 or 32 bits | up to 252 bytes; written with up to 32 |
| `uf2.hpp` | UF2 | up to 476 bytes |

The readers of text take pieces of any size, as they come from a file or a serial line. `next(text)` says how much it
read, and gives at most one piece of the image, valid until the next call. `is_done()` says whether the file had its end.
What is damaged is `bad_message`, in `line()`.

`uf2_receiver` is for the other side of a USB drive: it takes sectors in any order, ignores those that are not for this
chip or were there before, and knows when the file is whole.

The formats find typing errors, not forgery: check the image, for example with `firmware_update.hpp`.

## `firmware_update.hpp`

`include/reloco/firmware_update.hpp`

`firmware_slots<Flash, Verifier>` keeps two signed images in flash. A download can go on after a loss of power (`missing`);
the boot loader's `choose` takes the newest good one, gives it a limited number of tries, and goes back to the other unless
the program says `confirm`.

## `flash_files.hpp`

`include/reloco/flash_files.hpp`

```cpp
auto fs = reloco::flash_files<my_flash>::open(my_flash(...), slots.as_span(), extents.as_span());
auto f = fs->create("config.new");
(void)fs->append(*f, text);
(void)fs->rename(*f, "config");                          // replaces the old one in one step
```

Files with names, written at their end and read anywhere, with the driver of `flash_store.hpp`. What was done is there
after a loss of power, and all sectors wear alike. It needs a slot for each file and an extent for each piece of one; small
pieces are joined when they move. No directories.

## `dfu.hpp`

`include/reloco/dfu.hpp`

`dfu_device(target)` answers the requests of USB DFU through `control(request, value, data)`; the target gets the firmware
piece by piece with `write` and then `finish`, where it should check a signature. structo has it as a USB gadget function.

## `glob.hpp` / `regex.hpp`

`include/reloco/glob.hpp`, `include/reloco/regex.hpp`

```cpp
if (glob_match_path("logs/**/*.txt", path)) ...
constexpr auto version = reloco::regex_of<32>("v?[0-9]+(\\.[0-9]+){2}");     // checked by the compiler
if (version.matches(text)) ...
```

Neither allocates or can be made to take forever by a pattern. `find` gives the first match, and the longest one there.
There are no captures and no references to groups.

## `fft.hpp`

`include/reloco/fft.hpp`

`fft<T, N>` transforms complex values in place, and `real_fft<T, N>` samples into `N / 2 + 1` frequencies. With
`fixed_point`, `forward` divides by the size so that nothing overflows.

## `flash_settings.hpp`

`include/reloco/flash_settings.hpp`

Typed values in a [`flash_store`](#flash_storeflash), as CBOR: `save_setting(store, "net/port", port, work)`,
`load_setting`, which leaves the default if there is none, and `for_each_setting(store, "net/", f)` for a group.

## `state_machine.hpp`

`include/reloco/state_machine.hpp`

A `state_chart` is a `constexpr` list of states, which can be within each other and have actions for entering and leaving,
and of transitions with guards and actions. `state_machine<Chart>` runs it. The compiler refuses a chart that makes no
sense, such as one with a state that nothing leads to.

## `filter.hpp`

`include/reloco/filter.hpp`

`biquad` (`biquad_lowpass`, `_highpass`, `_bandpass`, `_notch`), `fir` (`fir_lowpass`), `moving_average`,
`exponential_average`, and `pid`, which does not wind up and does not jump when the wish changes. For
signed `fixed_point` of up to 32 bits, and with `RELOCO_ENABLE_FLOAT` for `float` and `double`.

```cpp
using number = reloco::design_number;                                  // a fixed_point with 32 bits behind the point
constexpr auto smooth = reloco::biquad_lowpass<q16>(number::from_ratio(50, 1000));   // 50 Hz of 1000 samples a second
```

## `matrix.hpp` / `kalman.hpp`

`include/reloco/matrix.hpp`, `include/reloco/kalman.hpp`

```cpp
reloco::kalman<q16, 2> f(start, uncertainty);          // place and speed
f.predict(movement, noise);
if (auto r = f.correct(sensor, measured, variance); !r) { ... }   // one number, or several at a time
```

Matrices have a fixed size and live where they are declared. For signed `fixed_point`, and with
`RELOCO_ENABLE_FLOAT` for `float` and `double`.
`predict_to` and `correct_by` are for what is not linear (the extended filter), and `surprise` tells a measurement that
cannot be true.

## `metrics.hpp`

`include/reloco/metrics.hpp`

`counter` and `gauge` are one atomic number each. `prometheus_writer` writes them, and `histogram`s, as the text that
Prometheus collects, into a buffer; as a route of `io::http_server`:

```cpp
co_await co_await c.respond(200, reloco::prometheus_writer::content_type, *text);
```

## `retry.hpp`

`include/reloco/retry.hpp`

`retry_policy::next(error, now)` gives the pause before the next attempt, or nothing if the error will not go away
(`should_retry`), the attempts are used up, or the deadline is too near. A `circuit_breaker` keeps everybody from asking a
server that does not answer. On a reactor, use [`io/retry.hpp`](io-reactor.md#trying-again).

## `websocket.hpp`

`include/reloco/websocket.hpp`

WebSocket (RFC 6455) in the caller's memory, for servers and clients; `io/websocket.hpp` connects it to a reactor.

- **`check_request`, `write_response`; `make_key`, `write_request`, `check_response`:** the handshake, on the heads of
  `http.hpp`. A server that trusts cookies has to check `Origin` itself.
- **`message_reader`:** puts messages together from frames, up to the size of its storage. It checks masking, order,
  lengths and UTF-8; `close_code_for(error)` says what to close with.
- **`frame_prefix`, `apply_mask`, `close_data`, `parse_close`:** the parts, for writing frames.

A client needs a new mask for every frame, from a secure generator such as `posix::fill_random`.

Compression (`permessage-deflate`, RFC 7692) is up to you:

- **Server:** `accept_compression(request)` picks an offer, and `write_compression` adds the answer to the response.
- **Client:** `offer_compression` adds the offer to the request, `check_response(response, key, true)` allows it to be
  accepted, and `uses_compression(response)` tells whether it was.
- **Reading:** give `message_reader` a `decompressor`: room for one message, which also limits what a small frame can
  grow to, and an `inflate_workspace`. It then also takes messages that are not compressed.
- **Writing:** `deflate_message`, and `io::append_compressed_message` or a `frame_header` with `compressed`.

Each message is compressed alone, so a connection needs no memory for a window between them, and all connections of a
thread can share one `deflate_workspace`. Do not compress secrets together with text that others choose: the length tells
about the secret.

## `bit_reader<Order>` / `bit_writer<Order>`

`include/reloco/bit_stream.hpp`

The bit-level counterparts of `byte_cursor.hpp`: `read_bits(n)`/
`write_bits(v, n)` for fields of 0-64 bits, plus `read_bit`, `peek_bits`,
`skip_bits` and `align`. `bit_order::msb_first` (default; network
protocols, JPEG, structo's debug symbol table) or `bit_order::lsb_first`
(DEFLATE). Every operation is all-or-nothing; running out is
`error::out_of_bounds`, a value wider than its field `error::invalid_argument`.

## `event` / `auto_reset_event`

`include/reloco/event.hpp`

One-bit futex signals. `event` (manual reset): `set()` releases every
present and future `wait()` until `reset()`. `auto_reset_event`: each
`set()` lets one wait through (signals do not accumulate; use `semaphore`
for counts); `try_wait()` consumes a pending signal. Both have `wait_for`
where `instant::now()` exists and make no system call in `set()` when
nobody waits.

## `cancellation_source` / `cancellation_token`

`include/reloco/cancellation.hpp`

The owner keeps a `cancellation_source` and hands `token()`s to the work.
`cancel()` is a request: the work polls `is_cancelled()` or `check()`
(`error::operation_canceled`) where stopping is safe, and
`token.wait_for(d)` sleeps up to `d` but returns `true` at once on
cancellation, which makes poll intervals and retry delays interruptible. A
default-constructed token is never cancelled. Tokens refer to their source,
which must outlive them and cannot move.

## `io::basic_reactor<Platform, Threading>`

`include/reloco/io/reactor.hpp`

Runs callbacks when watched sources become ready, timers expire or work is
posted. The platform supplies the clock, the wait and the attach/detach of
watches, so the same core runs on epoll, kqueue, poll, select, `io_uring` and IOCP and, through
a kernel's own wait objects and timers, inside a kernel
([io-kernel-ports.md](io-kernel-ports.md)). Nothing allocates: every object
embeds its links and its callback (`inplace_function`,
`RELOCO_IO_HANDLER_CAPACITY` bytes).

- `open()`/`close()`, `now()`; `run()`, `run_until(t)`, `run_for(d)`,
  `run_one()`, `poll()`, `poll_one()` return how many callbacks ran. `run`
  returns when no work is left or after `stop()`; `restart()` clears the stop.
- `work_guard` keeps `run` going with nothing armed; `outstanding_work()`.
- `next_expiry()` is the earliest timer, for a kernel that drives the reactor
  with `poll()` and its own one-shot timer.
- `watch`: `on_ready(f)`, `arm(r, source, interest[, trigger])`,
  `rearm(interest[, trigger])`, `cancel()`, `attached()`, `armed()`.
- `timer`: `on_expiry(f)`, `start_at`, `start_after`, `start_periodic`,
  `cancel()`, `pending()`, `deadline()`, `overruns()`.
- `completion(r[, strand])`: `on_run(f)`, `post()` (lock-free, from any
  context, once per run), `cancel()`.
- `strand(r)`: objects with `set_strand(s)` never run concurrently.
- `cancel_signal(r)` / `cancel_slot`: see below.

`single_threaded` (default) takes no locks. With `multi_threaded`, many
threads may `run()` and objects may be used from any thread: one object's
callbacks never overlap, `cancel()` does not wait, destroying an object
waits for its callback running elsewhere. The locks come from
`Platform::sync`. `watch_base::notify`, `completion::post`,
`cancel_signal::emit` and `stop` are safe from any context, interrupt
handlers included.

## `io::cancel_signal` / `io::cancel_slot`

`include/reloco/io/reactor.hpp` (`reactor::cancel_signal`, `reactor::cancel_slot`)

A stop request answered on the reactor. `emit()` is lock-free and safe from
any context; every slot connected to the signal then runs its `on_cancel`
callback on the reactor, as an ordinary object (serialized, on its strand).
The signal is sticky until `reset()`: a slot connected after the emit runs at
once. `slot.disconnect()` drops a queued callback; destroying a slot
disconnects it. The signal must outlive its slots. Unlike
`cancellation_source`, which work polls or blocks on, this one runs code on
the reactor.

## `io::wait_ready` / `io::sleep_for` / `io::schedule` / `io::spawn`

`include/reloco/io/coroutine.hpp` (C++20)

Awaitables for `task<T>` on a reactor: `wait_ready(r, source, interest[,
cancel])` yields `result<io_events>`, `sleep_until(r, t[, cancel])` and
`sleep_for(r, d[, cancel])` yield `result<void>`, `schedule(r)` continues on
the reactor. A wait whose signal is emitted ends with
`error::operation_canceled`. Each awaitable holds its watch, timer or
completion inside the coroutine frame, so waiting allocates nothing more.
`spawn(r, task[, done])` runs a task detached: it starts from the reactor,
keeps `run()` going until it ends, then passes its `result<T>` to `done`.
`schedule(r, strand)` continues on a strand. `with_timeout(r, d, make[, cancel])` and `with_deadline` wrap a
wait built around their own signal and yield `timed_out` when the time runs out. `when_all(tasks...)` yields a
`tuple` of results; `when_any(stop, tasks...)` yields the first finisher's index and result, emitting `stop` for
the others.

## `io::fd_operation` / `io::async_read_some` and friends

`include/reloco/io/fd_ops.hpp` (C++17), `include/reloco/io/async_fd.hpp` (C++20)

Non-blocking descriptor operations: `async_read_some`, `async_read` (until full or end of file),
`async_write_some`, `async_write` (all), `async_accept` (a non-blocking, close-on-exec `owned_c_fd`) and `async_connect`.
In C++17 each runs on an operation object (`read_some_operation<R> op(r[, strand])`, ...) and ends with a call to
a `void(result<T>) noexcept` handler: exactly once, always from the reactor, never inside the starting call.
`op.cancel()`, `op.busy()`. In C++20 the same names take the reactor and are awaited. Both try the system call first,
wait on a oneshot watch only if it would block, take an optional `cancel_signal`, and never discard data a
cancelled operation had already moved. Socket writes use `MSG_NOSIGNAL` where available.

## `io::signal_set<Reactor>`

`include/reloco/io/signals.hpp`

`add(signo)`, `remove(signo)`, `clear()`; `async_wait(handler[, cancel])` hands the next signal's number to a
`void(result<int>) noexcept` handler on the reactor, `cancel()`, `busy()`; C++20 `co_await io::wait_signal(set[,
cancel])`. A self-pipe design: the async-signal-safe handler counts the signal per set and wakes the set's
`posix_wakeup`, so it works with every platform. Signals arriving between waits are kept. reloco installs a handler
only for signals added here, restoring the previous action when the last set removes it, and never touches any
other signal (not even `SIGPIPE`). Up to `RELOCO_IO_MAX_SIGNAL_SETS` sets; signals below 64.

## `io::timeout_signal`

`include/reloco/io/reactor.hpp` (`reactor::timeout_signal`)

A `cancel_signal` with a timer: `start_after(d)`/`start_at(t)` emit it when the time is up, `stop()`, `expired()`,
`signal()`, and `link(outer)` to follow another signal too. The C++17 way to put a timeout on any operation that
takes a cancel signal.

## `backoff` / `retry_backoff`

`include/reloco/backoff.hpp`

`backoff` thins out spin-wait loops: each `spin()` issues a burst of
`hint::spin_loop()` calls that doubles up to a cap (`is_saturated()` tells
when to consider sleeping instead). structo's `sync::backoff` derives from
it. `retry_backoff(initial, max, max_retries)` hands out delays between
retries: doubling up to `max`, none after `max_retries`, and with
`next_jittered(rng)` a uniform random delay up to the current one ("full
jitter"); `reset()` after a success.

## `token_bucket`

`include/reloco/token_bucket.hpp`

Holds up to `capacity` tokens and gains `refill_tokens` per
`refill_period`; `try_take(now, n)` takes tokens or refuses,
`time_until(now, n)` says how long to wait. Refill counts whole periods
exactly and keeps the partial one, so there is no drift. Every call takes
the current `instant` from the caller (overloads use `instant::now()` where
it exists); a clock going backwards adds nothing. Not thread-safe.

## `masked_byte_region<Size, NoncePolicy>`

`include/reloco/masked_byte_region.hpp`

`masked_byte_region` stores a fixed-size byte region behind a nonce-based
masking policy. `security::inline_nonce_storage` supplies an in-object nonce.
`byte_iterator` and `reference` provide element access through the masked
representation.

## Tamper-detecting values

`include/reloco/tamper.hpp`

`masked_integral` stores an integral value in an XOR-masked representation.
`tamper_proof_state` stores enum or boolean state using dual masked
representations. `tamper_bool_impl` provides the internal boolean
implementation.

## `obfuscated_string<N>` / `obfuscated_string_ref` / `RELOCO_OBFUSCATED_STR(str)`

`include/reloco/obfuscated_string.hpp`

`RELOCO_OBFUSCATED_STR("literal")` XOR-masks a string literal entirely at
compile time (`obfuscated_string<N>`'s `constexpr` constructor, keyed from
`__FILE__`/`__LINE__`/`__TIME__`), so only ciphertext is ever emitted into
`.rodata`/`.data` -- never the plaintext. It expands to an
immediately-invoked lambda returning `obfuscated_string<N>::decrypted_view`,
a neither-copyable-nor-movable RAII handle that decodes the plaintext into
an inline stack buffer and volatile-wipes it on destruction, matching
`masked_byte_region::wipe()`. `c_str()`/`view()` are `RELOCO_LIFETIMEBOUND`,
so `-Wdangling-gsl` flags storing the pointer/view past the end of the
decoding temporary's full expression. Obfuscation against static analysis
(`strings(1)`, disassembler string-xrefs), not cryptographic secrecy -- see
the file-level "Threat model" documentation.

`obfuscated_string_ref` is a non-template, type-erased handle (ciphertext
pointer + encoded size + key) for cases the template parameter `N` can't
reach: `RELOCO_DECLARE_OBFUSCATED_STR(name)`/`RELOCO_DEFINE_OBFUSCATED_STR(
name, "literal")` forward-declare and define such a global, still backed
by an internal-linkage `obfuscated_string<N>` constant in `.rodata`, now
addressable from any translation unit without naming `N`.
`obfuscated_string<N>::as_ref()` converts explicitly; the templated
converting constructor does so implicitly. `for_each_byte(visitor)`
(available on both `obfuscated_string<N>` and `obfuscated_string_ref`)
decodes and visits one plaintext byte at a time via the same volatile-read
technique, without ever materializing the plaintext as a contiguous
buffer -- the decode path `microfmt`'s `formatter<reloco::obfuscated_string<N>>`
uses to stream straight to a format sink.

## Fallible construction: `concepts.hpp` / `construction_helpers.hpp`

`include/reloco/concepts.hpp`, `include/reloco/construction_helpers.hpp`

`has_try_create_v<T, Args...>`, `has_try_allocate_v<T, Args...>`,
`has_try_construct_v<T, Args...>`, `has_try_clone_v<T>` (and its
`_allocator_aware`/`_self_contained` halves), and `has_try_clone_at_v<T>`
detect which of the five fallible-construction functions a type implements
(plus matching C++20 `concept`s). `construction_helpers::try_construct`/
`try_allocate`/`try_clone`/`try_clone_at` pick the most efficient available
strategy at compile time so generic code never hand-writes the `if
constexpr` dispatch itself. See
[Fallible construction](fallible-construction.md) for the full protocol,
and `unique_ptr.hpp`/`string.hpp` for two complete, real-world examples.

## `fallible_singleton<T>` / `atomic_fallible_singleton<T>`

`include/reloco/fallible_singleton.hpp`

Lazily, fallibly initialized singletons built on
`construction_helpers::try_construct`, avoiding the static initialization
order fiasco for globals with non-trivial, potentially-failing setup.
`fallible_singleton<T>::instance()` (or `instance(allocator_ref)`)
constructs `T` in static storage on first call and returns the same `T *`
thereafter; it is **not thread-safe**. `atomic_fallible_singleton<T>::
instance()` is the thread-safe counterpart, using a `futex.hpp`
`futex_word` state (`empty`/`initializing`/`ready`) instead of an
externally supplied lock: a `compare_exchange` picks a single winner to
run construction, every other concurrent caller blocks via `futex_wait`
until the winner publishes the outcome and wakes them via
`futex_wake_all` -- exactly like `once_lock<T>`'s slow path (see
`once_lock.hpp`). A failed construction reverts the state to allow a
later retry from any thread. See
[Fallible construction](fallible-construction.md#lazy-singletons-fallible_singleton-atomic_fallible_singleton)
for the full explanation.

Both classes are `RELOCO_EXPORT`-annotated so their storage stays one
shared, process-wide instance per `T` even across a `-fvisibility=hidden`
shared-library boundary -- see the [`type_id`](#type_id--type_id_oft) note
above and `RELOCO_ENABLE_EXPORT` in `reloco_config.hpp`; opt in with that
macro if `instance()` for a shared `T` is called from more than one shared
object.

## `mutex` / `recursive_mutex` / `error_checking_mutex` / `shared_mutex` / `condition_variable`

`include/reloco/mutex.hpp`

Backend-selectable synchronization primitives. `mutex`/`recursive_mutex`/
`shared_mutex` have an infallible `void lock()`/`unlock()` shape (`void
lock_shared()`/`unlock_shared()` for `shared_mutex`): any underlying OS/library
failure indicates a programming error (relocking a non-recursive mutex
already held by the calling thread, unlocking one not held, ...) -- undefined
behavior per the standard in the first place -- and is reported via
`RELOCO_ASSERT` rather than a `result<void>`, so they drop in cleanly as
`std::unique_lock<T>`'s `Mutex` template parameter (whose destructor calls
`unlock()` unconditionally, with no way to check a return value). Plus
`[[nodiscard]] bool try_lock()` and a `native_handle()` escape hatch.
Two built-in backends are selected automatically -- `RELOCO_MUTEX_BACKEND_PTHREAD`
(POSIX `pthread_mutex_t`/`pthread_rwlock_t`/`pthread_cond_t`) when
`<pthread.h>` is available, else `RELOCO_MUTEX_BACKEND_STD`
(`std::mutex`/`std::shared_mutex`/`std::condition_variable`, which covers
Windows out of the box) -- or forced by defining exactly one of them in
`reloco_user_config.hpp`. `error_checking_mutex` is the deliberate exception:
implemented once, generically, on top of whichever `mutex` backend is active
plus an `std::atomic<std::thread::id>` owner tag, so it's fully portable (no
glibc-specific `PTHREAD_MUTEX_ERRORCHECK`/`_NP` initializer macros), its
`[[nodiscard]] result<void> lock()` returns `error::deadlock` when the
calling thread already owns it, `unlock()` returns `error::invalid_owner`
from a non-owning thread, and `try_lock()` returns `false` (not an error)
when self-owned -- turning exactly the misuses that `mutex` asserts on into
a reportable, recoverable error instead.

Under `-fno-exceptions`, the `RELOCO_MUTEX_BACKEND_STD` backend's internal
`std::system_error` translation is compiled out (detected via the
`RELOCO_HAS_EXCEPTIONS` macro in `detail/compat.hpp`): the underlying
`std::mutex`/`std::shared_mutex` calls are made unguarded instead, since
`try`/`catch` isn't valid syntax in that mode and the standard library's own
throwing paths become terminating calls anyway. `RELOCO_MUTEX_BACKEND_PTHREAD`
is unaffected -- POSIX mutex calls never throw.

Defining `RELOCO_MUTEX_BACKEND_CUSTOM` suppresses both built-in backends
(including the generic `error_checking_mutex`) entirely: `mutex.hpp`
`#include`s a fixed path, `detail/porting/mutex.hpp`, at the exact point
the built-in backend would otherwise define these classes -- see
[Porting custom backends (`detail/porting/`)](#porting-custom-backends-detailporting)
below for the full mechanism. The application must supply
`mutex`/`recursive_mutex`/`error_checking_mutex`/`shared_mutex`/
`condition_variable` matching the same public API there, e.g. for Win32
`SRWLOCK`/`CRITICAL_SECTION`/`CONDITION_VARIABLE` or an RTOS's native
primitives (not ported here by design -- see the header's file-level doc
comment). See `RELOCO_MUTEX_BACKEND_STD`/`_PTHREAD`/`_CUSTOM` in
`reloco_config.hpp` for the exact selection mechanism.

`condition_variable::wait_for(locker, timeout, pred)` is a bounded
counterpart of `wait(locker, pred)`: blocks until `pred()` is `true` or a
`reloco::duration timeout` (`duration.hpp`) elapses, whichever comes
first, returning `result<bool>` (`pred()`'s final value, or
`error::not_locked` if `locker` doesn't own its lock). The
`RELOCO_MUTEX_BACKEND_PTHREAD` backend is built on `pthread_cond_timedwait`
against an absolute deadline computed via `duration_cast<struct
timespec>`; its underlying `pthread_cond_t` is initialized with
`pthread_condattr_setclock(CLOCK_MONOTONIC)` whenever the platform
advertises POSIX Clock Selection support (immune to concurrent wall-clock
adjustments, unlike `CLOCK_REALTIME`), falling back to `CLOCK_REALTIME`
where clock selection isn't supported (e.g. Darwin/macOS). Define
`RELOCO_MUTEX_NO_MONOTONIC_CLOCK` (see `reloco_config.hpp`) to force
`CLOCK_REALTIME` even where monotonic support would otherwise be detected.
The `RELOCO_MUTEX_BACKEND_STD` backend delegates directly to
`std::condition_variable::wait_for`.

`mutex`/`recursive_mutex`/`error_checking_mutex`/`shared_mutex` (both
backends) are annotated for
[Clang Thread Safety Analysis](https://clang.llvm.org/docs/ThreadSafetyAnalysis.html)
via the `RELOCO_CAPABILITY`/`RELOCO_ACQUIRE`/`RELOCO_RELEASE`/
`RELOCO_TRY_ACQUIRE` (and `_SHARED` variants) macros in `detail/compat.hpp`:
building with `-Wthread-safety` on Clang statically flags mismatched
lock/unlock pairs (e.g. a `lock()` with no matching `unlock()` on some
path, or an `unlock()` on a mutex not currently held) at compile time. On
GCC/MSVC, `RELOCO_HAS_ATTRIBUTE` reports these attributes as unsupported,
so the macros expand to nothing there -- zero cost, zero portability
impact. `detail/compat.hpp` also exposes `RELOCO_GUARDED_BY`/
`RELOCO_PT_GUARDED_BY`/`RELOCO_REQUIRES`/`RELOCO_REQUIRES_SHARED`/
`RELOCO_LOCKS_EXCLUDED`/`RELOCO_ASSERT_CAPABILITY`/
`RELOCO_ASSERT_SHARED_CAPABILITY`/`RELOCO_SCOPED_CAPABILITY`/
`RELOCO_NO_THREAD_SAFETY_ANALYSIS` for annotating application code that
guards its own data with these mutex types.

## `guarded_mutex<T, MutexT = mutex>`

`include/reloco/guarded_mutex.hpp`

A mutex that owns the value it protects, matching Rust's
`std::sync::Mutex<T>`. `mutex`/`recursive_mutex`/`shared_mutex` above
protect nothing by themselves -- there is nothing stopping code from
touching a separately-declared guarded variable without holding the lock
at all. `guarded_mutex<T>` closes that gap: the `T` lives inside the
`guarded_mutex<T>` itself, and the only way to reach it is through the
RAII `guard` returned by `lock()`/`try_lock()`.

```cpp
reloco::guarded_mutex<int> counter(0);
{
  auto g = counter.lock(); // blocks until acquired
  *g += 1;
} // lock released automatically here

auto g = counter.try_lock(); // result<guard>, fails with error::busy if held
if (g)
  **g += 1;
```

`lock()` blocks until acquired and returns a `guard` (the checked tier: it
cannot fail, matching Rust's own `Mutex::lock()` once poisoning is
disregarded, which reloco has no equivalent of since it never unwinds
through a held lock). `try_lock()` is the fallible tier, returning
`result<guard>` and failing with `error::busy` if already held elsewhere
-- matching Rust's own `Mutex::try_lock() -> Result<MutexGuard<T>,
TryLockError<...>>` more closely than an `optional<guard>` would (and
`error::busy` carries more information than a bare "empty" would).
`unsafe_get_mut()` bypasses locking entirely for callers that already hold
an exclusive `guarded_mutex&` (Rust's `Mutex::get_mut()`, which borrows
`&mut self` at compile time instead) -- C++ has no borrow checker to
enforce that exclusivity, hence the `unsafe_` name/annotation. `guard` is move-only and releases the
lock automatically on destruction, matching Rust's `MutexGuard<'a, T>`.

`std::move(m).into_inner()` consumes the mutex and returns the value (Rust's
`Mutex::into_inner`); no locking is needed because an rvalue mutex cannot be
locked by anyone else. `guard::map(f)` narrows a guard to part of the value:
`f` takes `T&` and returns a reference to a field, and the resulting
`mapped_guard` keeps the lock held until destroyed. Use it to hand out "a lock
on just this field" without exposing the rest. A `mapped_guard` can be waited on
with a `condvar` just like a `guard` (the `wait_while` predicate then receives the narrowed
value, so a waiter can sleep on one field). There is no poisoning (Rust's `PoisonError`), because reloco
never unwinds through a held lock.

The lock backend is a template parameter (`MutexT = mutex` by default);
any type providing `lock()`/`unlock()`/`try_lock()` with the same shape as
`reloco::mutex` works, including `recursive_mutex`. Only exclusive access
is modeled -- `shared_mutex`'s `lock_shared()`/`unlock_shared()` are not
exposed through `guarded_mutex<T>`; use `shared_mutex` directly for
reader/writer locking without an owned value, or `rw_lock<T>` below for an
owned value with reader/writer locking. This is the thread-safe
counterpart of [`cell<T>`/`ref_cell<T>`](#celltref_cellt) above, which are
`!Sync`-equivalent (single-threaded only) by design.

**Constructing the value (and mutex) in place.** `guarded_mutex<T> m(value)`
moves a ready-made `T` in. When `T` is expensive or non-movable, use
`guarded_mutex<T> m(std::in_place, args...)` to construct it directly from
`args...`, or `guarded_mutex<T> m(std::piecewise_construct,
reloco::forward_as_tuple(value_args...), reloco::forward_as_tuple(mutex_args...))`
(like `std::pair`) when the mutex backend also takes constructor arguments.

### `condvar` -- waiting for a condition (Rust's `Condvar`)

`include/reloco/condvar.hpp`

**Why:** `guarded_mutex` only lets you reach `T` through a `guard`, so
"sleep until the protected value satisfies a condition" (a queue becomes
non-empty, a flag flips) needs a condition variable that understands
`guard`. `condvar`'s waiting methods take the guard **by value** -- the lock
is released while the thread sleeps, and no stale guard can touch the value
in the meantime -- and return a fresh guard once the lock is re-acquired,
exactly like Rust's `Condvar::wait(guard) -> guard`.

**How:**

```cpp
reloco::guarded_mutex<std::deque<int>> queue;
reloco::condvar not_empty;

// consumer: the predicate returns true while we must KEEP waiting
auto g = not_empty.wait_while(queue.lock(), [](auto &q) { return q.empty(); });
int v = g->front();

// producer: notify while the lock is held
auto g = queue.lock();
g->push_back(1);
not_empty.notify_one(g);
```

| Method | Rust equivalent |
|--------|-----------------|
| `wait(guard)` | `Condvar::wait` (may wake spuriously -- loop, e.g. `g = cv.wait(std::move(g));`) |
| `wait_while(guard, pred)` | `Condvar::wait_while` |
| `wait_timeout(guard, duration)` | `Condvar::wait_timeout` -> `{guard, timed_out}` |
| `wait_timeout_while(guard, duration, pred)` | `Condvar::wait_timeout_while` -> `{guard, timed_out}` |
| `notify_one(guard)` / `notify_all(guard)` | `notify_one()` / `notify_all()`, but the live guard is required |

Differences from Rust: `notify_*` require the live guard, because notifying must
happen with the mutex held (some backends, e.g. the FreeBSD kernel, panic
otherwise); no lock poisoning (so no `LockResult`); timeouts are
`reloco::duration`, and the timeout variants return a
`wait_timeout_result<Guard>` struct rather than a tuple. Only
`guarded_mutex<T, mutex>` is supported (the underlying `condition_variable`
works only with `mutex`), and one `condvar` must not be used with several
different mutexes at the same time.

## `spin_lock`

`include/reloco/spin_lock.hpp`

A busy-wait lock that never parks/blocks and never makes a syscall,
matching the ecosystem `spin` crate's `spin::Mutex` (Rust's own
`std::sync` has no spinlock -- this is deliberately not modeled on
anything in `std`). `mutex`/`guarded_mutex<T>` above ultimately block a
contended thread by parking it with the OS scheduler; that is the right
default virtually everywhere, but is unusable in a few specific contexts:

- Interrupt/exception handlers, and other contexts with no "current
  thread" to park.
- Before a kernel's scheduler/threading subsystem is initialized at all
  (early boot), or in a panic/fault handler that must not depend on one
  existing.
- SMP kernels protecting a data structure shared with an interrupt
  handler on another core, where the holder is never itself descheduled
  while holding the lock, so the wait is always provably short.

`spin_lock` is pure `std::atomic<bool>` + [`hint::spin_loop()`](#hintspin_loop)
with zero OS dependency, so it works unchanged in a freestanding/bare-
kernel build. It provides the same minimal `lock()`/`unlock()`/
`try_lock()` shape as `reloco::mutex`, so it slots directly into
`guarded_mutex<T, MutexT>` as a drop-in `MutexT`:

```cpp
reloco::guarded_mutex<int, reloco::spin_lock> counter;
auto guard = counter.lock(); // never parks; spins instead.
```

`is_locked()` returns a best-effort, inherently racy snapshot of whether
the lock is currently held -- matching the `spin` crate's own
`Mutex::is_locked()` -- useful only for diagnostics/assertions, never for
making a synchronization decision. `spin_lock` is never fair (no
queueing/ticketing) and never adaptive (always spins, never falls back to
parking), matching the `spin` crate's own simplifications; use
`mutex`/`guarded_mutex<T>` instead whenever one of the specific contexts
above does not apply. A kernel/RTOS that already ships its own spinlock
(most do, often tied into its own interrupt-masking/preemption-disabling
conventions) should keep using that one instead -- this is only for a
consumer that does not have one yet.

**`RELOCO_SPIN_LOCK_BACKEND_CUSTOM`**: even though the built-in
`std::atomic<bool>` implementation needs nothing OS-specific to work
correctly, a kernel target usually still wants its own native spinlock
instead -- one wired into that kernel's own interrupt-masking/preemption-
disabling/lock-order-verification conventions (e.g. FreeBSD's
`mtx_lock_spin`/`MTX_SPIN`, which disables interrupts on the current CPU
and integrates with `WITNESS`; Linux's `raw_spinlock_t`, which disables
preemption and is a distinct type from a regular `spinlock_t` on `-rt`
kernels) that a freestanding `std::atomic` cannot replicate and must not
silently omit. Define `RELOCO_SPIN_LOCK_BACKEND_CUSTOM` to suppress this
header's own `spin_lock` definition entirely; `spin_lock.hpp` then
`#include`s a fixed path, `detail/porting/spin_lock.hpp`, in its place --
see [Porting custom backends (`detail/porting/`)](#porting-custom-backends-detailporting)
below for the full mechanism:

```cpp
// reloco_user_config.hpp
#define RELOCO_SPIN_LOCK_BACKEND_CUSTOM

// include/reloco/detail/porting/spin_lock.hpp (this exact path/name),
// wrapping FreeBSD kernel's own MTX_SPIN mutex (sys/mutex.h).
namespace reloco {
class spin_lock {
public:
  spin_lock() noexcept { mtx_init(&mtx_, "reloco::spin_lock", nullptr, MTX_SPIN); }
  ~spin_lock() noexcept { mtx_destroy(&mtx_); }
  spin_lock(const spin_lock &) = delete;
  spin_lock &operator=(const spin_lock &) = delete;

  void lock() & noexcept { mtx_lock_spin(&mtx_); }
  void unlock() & noexcept { mtx_unlock_spin(&mtx_); }
  [[nodiscard]] bool try_lock() & noexcept { return mtx_trylock_spin(&mtx_) != 0; }
  [[nodiscard]] bool is_locked() const noexcept { return mtx_owned(&mtx_) != 0; }

private:
  mutable struct mtx mtx_{};
};
} // namespace reloco
```

A Linux kernel module would do the same wrapping `raw_spin_lock`/
`raw_spin_unlock`/`raw_spin_trylock` (`<linux/spinlock.h>`) instead. The
replacement must keep the same `lock()`/`unlock()`/`try_lock()` surface
used by `guarded_mutex<T, MutexT>`, but is free to add its own
construction requirements.

### Porting custom backends (`detail/porting/`)

`include/reloco/detail/porting/`

`RELOCO_MUTEX_BACKEND_CUSTOM`/`RELOCO_THREAD_BACKEND_CUSTOM`/
`RELOCO_SPIN_LOCK_BACKEND_CUSTOM`/`RELOCO_TLS_MODEL_OS`/
`RELOCO_FUTEX_BACKEND_CUSTOM` all suppress their header's own built-in
implementation and, in its exact place, `#include` a fixed path under
this directory (`detail/porting/mutex.hpp`, `thread.hpp`, `spin_lock.hpp`,
`tls_provider.hpp`, `futex.hpp` respectively) instead of relying on the
application/kernel to have "included its replacement somewhere before
first use" -- an include-*order* dependency that grows fragile the more
reloco headers reference the same primitive transitively. With a fixed
include path, whichever reloco header reaches (say) `reloco::mutex` first
triggers that one `#include` at that one spot, with the exact same
result, regardless of anything else -- order never matters.

None of those fixed-path files ship in this repository; only their
`*.template.hpp` counterparts do (`mutex.template.hpp`,
`thread.template.hpp`, `spin_lock.template.hpp`,
`tls_provider.template.hpp`, `futex.template.hpp`) -- unused,
documentation-only scaffolds, each loosely sketching what a FreeBSD
**kernel** port might look like (not exact or complete, and none is
compiled or exercised by this repository's own build/test suite). Copy
the relevant scaffold to its non-`.template` name in this same directory,
fill it in, and define the matching macro yourself -- or, more
conveniently, set the `JPLCZ_RELOCO_PORTING_HEADERS` CMake variable (see
`CMakeLists.txt`) to a directory containing your finished header(s)
before configuring reloco (top-level, or via
`add_subdirectory`/`FetchContent`): the build copies whichever of them
exist there into `detail/porting/` (staged in the build tree, then
installed alongside reloco's own headers -- never replacing any of
reloco's own headers, only adding files under `detail/porting/`) and
bakes the matching macro into a generated
`detail/porting/reloco_generated_config.hpp` file placed alongside them,
picked up automatically by `reloco_config.hpp` -- so every consumer
picks up the replacement with no further per-consumer configuration,
including one that never links `jplcz_reloco` as an actual CMake target
(a hand-copied `include/` directory, or a downstream
`find_package(jplcz_reloco)` consumer using a different build system
than the one that produced the install tree). See
`detail/porting/README.md` for the full table of macros/paths/scaffolds.

## `rw_lock<T, SharedMutexT>`

`include/reloco/rw_lock.hpp`

A reader-writer lock that owns the value it protects, matching Rust's
`std::sync::RwLock<T>` -- `rw_lock<T>` is to `shared_mutex` exactly what
`guarded_mutex<T>` is to `mutex`: the `T` lives inside the `rw_lock<T>`
itself, reachable only through one of two RAII guards.

```cpp
reloco::rw_lock<int> value(0);
{
  auto g = value.write(); // blocks until the exclusive lock is acquired
  *g += 1;
} // lock released automatically here

auto g = value.read(); // blocks until a shared lock is acquired
use(*g);

auto try_g = value.try_write(); // result<write_guard>, fails with error::busy if held
if (try_g)
  **try_g += 1;
```

`read()`/`write()` block until acquired and return a `read_guard`/
`write_guard` respectively (the checked tier: cannot fail). `try_read()`/
`try_write()` are the fallible tier, returning `result<read_guard>`/
`result<write_guard>` and failing with `error::busy` if the lock is
already held in a conflicting mode -- matching Rust's own
`RwLock::try_read()`/`RwLock::try_write() -> Result<RwLock*Guard<T>,
TryLockError<...>>`. Any number of `read_guard`s may be held concurrently
across any number of threads, so long as no `write_guard` is held at the
same time; `unsafe_get_mut()` bypasses locking entirely for callers that
already hold an exclusive `rw_lock&`, matching Rust's `RwLock::get_mut()`
-- C++ has no borrow checker to enforce that exclusivity, hence the
`unsafe_` name/annotation. Both
guards are move-only and release their half of the lock automatically on
destruction, matching Rust's `RwLockReadGuard<'a, T>`/
`RwLockWriteGuard<'a, T>`.

The lock backend is a template parameter (`SharedMutexT = shared_mutex` by
default); any type providing `lock()`/`unlock()`/`try_lock()`/
`lock_shared()`/`unlock_shared()`/`try_lock_shared()` with the same shape
as `reloco::shared_mutex` works.

Unlike `guarded_mutex<T>` (which only requires `is_send_v<T>`, since
`Mutex<T>` only ever grants one thread at a time access), `rw_lock<T>`
`static_assert`s both `is_send_v<T>` **and** `is_sync_v<T>`: `read()` may
hand out any number of concurrent shared `const T &` references across
threads at once, so `T` itself must tolerate concurrent access -- matching
Rust's own `unsafe impl<T: ?Sized + Send + Sync> Sync for RwLock<T>`
bound.

## `is_trivially_relocatable<T>`

`include/reloco/relocatable.hpp`

Customization-point trait marking a type whose object representation can be
relocated by copying its bytes to a new address and abandoning the old one,
without running a move constructor or destructor at either address. See
[Trivial relocation](relocatable.md) for the full explanation and the
built-in specializations (`unique_ptr<T>`, `basic_string<CharT, TraitsT>`,
`checked_value<T>`/`checked_value<T *>`).

`include/reloco/relocatable_std.hpp` is a separate, opt-in header adding
specializations for `std::pair<T1, T2>`, `std::tuple<Ts...>`,
`std::optional<T>`, and `std::variant<Ts...>`, each forwarding to the
relocatability of their contained type(s) -- see
[Trivial relocation](relocatable.md#standard-library-wrapper-types-relocatable_stdhpp).

## `is_send<T>` / `is_sync<T>`

`include/reloco/send_sync.hpp`

Customization-point traits matching Rust's `Send`/`Sync` auto traits:
`is_send<T>` asks whether it is sound to transfer ownership of a `T` to
another thread, `is_sync<T>` whether it is sound to share a `T` across
threads through a `const T &`. Both default to `true`; reloco specializes
both to `false` (unconditionally) for `rc<T>`/`weak_rc<T>` (non-atomic
refcount), specializes `is_sync` to `false` (`is_send` forwarding to `T`)
for `cell<T>`/`ref_cell<T>` (unsynchronized interior mutability), and
specializes both to `is_send<T> && is_sync<T>` for `shared_ptr<T>`/
`weak_ptr<T>` (atomic refcount, but the shared `T` still needs to tolerate
concurrent access). `guarded_mutex<T, MutexT>` (see `guarded_mutex.hpp`)
`static_assert`s `is_send_v<T>`, matching Rust's `Mutex<T: Send>` bound.
`rw_lock<T, SharedMutexT>` (see `rw_lock.hpp`) `static_assert`s both
`is_send_v<T>` **and** `is_sync_v<T>`, matching Rust's
`RwLock<T: Send + Sync>` bound -- `read()` may hand out concurrently-held
shared references from multiple threads at once, so `T` itself must
tolerate concurrent access, unlike `Mutex<T>`/`guarded_mutex<T>` which only
ever grants one thread at a time access. See
[Thread-transfer/-sharing safety](send-sync.md) for the full rationale and
table.

## `duration`

`include/reloco/duration.hpp`

An integer-only, non-negative time span matching Rust's
`std::time::Duration`: a `(secs: std::uint64_t, subsec_nanos:
std::uint32_t)` pair, built and read via `from_secs`/`from_millis`/
`from_micros`/`from_nanos` factories and `as_secs`/`subsec_nanos`/
`subsec_micros`/`subsec_millis`/`as_millis`/`as_micros`/`as_nanos`
accessors, plus the usual comparison operators and `operator+`.
Deliberately *not* `std::chrono::duration<Rep, Period>`-based: some
`<chrono>` implementations compute a cross-`Period` conversion through a
floating-point intermediate when the ratio between the two periods isn't
exact, which is unusable in a kernel/freestanding build with no FPU (or
with FPU use disabled), and `<chrono>` itself may not exist at all on such
a target. `reloco::duration` only needs `<cstdint>` and every conversion
is plain integer arithmetic.

`duration_cast<T>(d)` converts a `duration` to a platform/target time type
`T` via the `duration_converter<T>` customization point (same shape as
`allocator_traits<Tag>`/`is_send<T>`/`alignment_of<T>`): the primary
template has no generic definition, so a new `T` requires its own
`duration_converter<T>` specialization exposing `static T convert(duration)
noexcept`. Built in: `struct timespec` (guarded on `<time.h>`'s
availability) and `struct timeval` (guarded on `<sys/time.h>`'s
availability, truncating any sub-microsecond remainder). A kernel target
can add its own specialization for a fixed-point type like FreeBSD's
`sbintime_t` in its own header, exactly like the
`RELOCO_MUTEX_BACKEND_CUSTOM`/`RELOCO_DEFAULT_ALLOCATOR_CUSTOM`
extensibility pattern. `mutex.hpp`'s `condition_variable::wait_for` uses
`duration`/`duration_cast<struct timespec>` for its timeout parameter and
deadline computation, rather than `<chrono>`.

### `duration` arithmetic

Time arithmetic must not silently wrap: a timeout that overflows into a tiny
value fires immediately. Every operation therefore comes in two flavours.
`checked_add`/`checked_sub`/`checked_mul(u32)` return `result<duration>` and
fail with `error::integer_overflow`; `saturating_add`/`saturating_sub`/
`saturating_mul(u32)` clamp to `duration::max()` (the longest representable
span) or to zero instead. `abs_diff(other)` is the distance between two
durations whichever is larger, and `operator+` saturates, like the others.
Everything is integer-only; the `saturating_*` forms and `operator+` work in
`constexpr` code, the `checked_*` forms only from C++20 (because `result`
has a non-trivial destructor). `from_mins`/`from_hours` trap on overflow, as
Rust's panic.

## `instant`

`include/reloco/instant.hpp`

An opaque, monotonically non-decreasing point in time matching Rust's
`std::time::Instant`, built on `duration` rather than
`std::chrono::time_point<Clock>` for the same integer-only, `<chrono>`-free
rationale `duration` itself documents. Like Rust's `Instant`, a value
returned by `instant::now()` carries no defined epoch or meaning by
itself -- only the *difference* between two `instant` values matters:
`duration_since(earlier)`/`saturating_duration_since(earlier)` (an alias,
saturates to zero if `earlier` is actually later), `checked_duration_since
(earlier) -> result<duration>` (fails with `error::invalid_argument`
instead of saturating), `elapsed()` (`now().duration_since(*this)`), and
`operator-` between two `instant`s (`-> duration`, equivalent to
`duration_since`). `checked_add`/`checked_sub(duration) -> result<instant>`
(`error::integer_overflow` past the latest instant, `error::invalid_argument`
before the epoch), `saturating_add`/`saturating_sub(duration)`,
`abs_diff(instant)` (the gap between two instants, whichever is later) and
`operator+`/`operator-(duration)` (saturating) round out arithmetic;
full comparison operators are provided since `instant` values are always
ordered even though their absolute value isn't meaningful.

`instant::now()`'s actual clock reading is a customization point, keyed by
an empty tag type (same shape as `allocator_traits<Tag>`): the primary
`instant_clock_traits<Tag>` template has no generic definition, so a new
`Tag` requires its own specialization exposing `static duration now()
noexcept`. `RELOCO_INSTANT_CLOCK_TAG` selects which tag `instant::now()`
calls through to, defaulting to the built-in `posix_clock_tag` (backed by
`clock_gettime(3)` against `CLOCK_MONOTONIC` when available, else
`CLOCK_REALTIME` -- `RELOCO_MUTEX_NO_MONOTONIC_CLOCK` opts out the same way
it does for `mutex.hpp`'s own condition-variable deadlines) when `<time.h>`
is detected as available. When no clock source is configured,
`instant::now()`/`elapsed()` are simply not declared -- every other
`instant` member still works on values obtained some other way. A
freestanding/kernel target defines its own tag + specialization for
whatever clock it has (e.g. FreeBSD kernel `sbinuptime()`), matching the
`RELOCO_MUTEX_BACKEND_CUSTOM`/`RELOCO_TLS_MODEL_OS` extensibility pattern;
see `instant.hpp`'s own file-level doc comment for a worked example.

`instant`'s internal subtraction (used by `duration_since`/`checked_sub`/
etc.) is built on `int_ops.hpp`'s `checked_sub<std::uint32_t>` to detect
the one place it can actually borrow (the sub-second remainder) instead of
hand-rolled overflow checks.

## `tls_provider<T, Tag>`

`include/reloco/tls_provider.hpp`

A tag-differentiated thread-local storage provider: `tls_provider<T,
Tag>` gives every thread its own independent instance of `T`, with the
storage slot uniquely identified by both `T` and a caller-supplied unique
tag type (`tls_provider<int, struct foo_tag>` and `tls_provider<int,
struct bar_tag>` are two independent per-thread slots). Selected backend
is `RELOCO_TLS_MODEL` (same customization shape as
`RELOCO_MUTEX_BACKEND_*`/`RELOCO_THREAD_BACKEND_*`):

- `RELOCO_TLS_MODEL_THREAD_LOCAL` (default): backed by C++11
  `thread_local`. Portable to any hosted C++17 target; never actually
  fails.
- `RELOCO_TLS_MODEL_PTHREAD`: backed by `pthread_key_create`/
  `pthread_getspecific`/`pthread_setspecific`, for POSIX targets that want
  to avoid compiler `thread_local` support. Picks the cheapest
  representation per `T`: a raw pointer or small trivial value is stored
  directly in the key's `void *` slot (no heap allocation); anything else
  is heap-allocated through the `allocator_ref` passed to `get()`/`set()`
  (not `new`), alongside that same `allocator_ref`, so the
  `pthread_key_create` destructor that runs on thread exit can deallocate
  it correctly through the right allocator regardless of which allocator
  any particular call used.
- `RELOCO_TLS_MODEL_OS`: `#include`s a fixed path,
  `detail/porting/tls_provider.hpp`, in place of a built-in definition
  (see [Porting custom backends (`detail/porting/`)](#porting-custom-backends-detailporting)
  below); a kernel/RTOS port supplies one generic `tls_provider<T, Tag>`
  against its own per-task storage, the same escape hatch
  `RELOCO_MUTEX_BACKEND_CUSTOM`/`RELOCO_THREAD_BACKEND_CUSTOM` provide.
- `RELOCO_TLS_MODEL_SINGLE`: one global static instance (not actually
  per-thread), for single-threaded builds that still want to link against
  code written against the `tls_provider<T, Tag>` interface.

```cpp
struct my_tag {};
using my_slot = reloco::tls_provider<reloco::string, my_tag>;

auto value = my_slot::get(); // result<string &>
if (value)
  *value = "hello";
```

`get()`/`set(T, allocator_ref = default_allocator())` are both fallible
(`result<...>`): every model can fail if the one-time backend
initialization itself fails (e.g. `RELOCO_TLS_MODEL_PTHREAD`'s
`pthread_key_create`, reported as `error::resource_exhausted`), and
`RELOCO_TLS_MODEL_PTHREAD`'s heap-allocated specialization can
additionally fail with whatever `error` the allocator reports.
`get()` returns `result<T &>` wherever the model has
genuine addressable per-thread storage to reference (`THREAD_LOCAL`,
`SINGLE`, `OS`, and `PTHREAD`'s heap-allocated specialization), the same
`result<T &>` used elsewhere to fallibly return a reference. `PTHREAD`'s raw-pointer/
small-trivial specializations have no such addressable storage (the value
lives only as a bit pattern inside the key itself), so their `get()`
returns `result<T>` by value instead.

## `keyed_intrusive_registry<T, OwnerKey, Tag, Lock, Hash, KeyEqual>`

`include/reloco/keyed_intrusive_registry.hpp`

A locked, self-allocating "one `T` per `OwnerKey`" registry, built directly
on `intrusive_hash_table` -- the hash-table-per-owner-key building block a
`RELOCO_TLS_MODEL_OS` kernel/RTOS port can use for `tls_provider<T, Tag>`
(its own `detail/porting/tls_provider.hpp` scaffold explicitly calls out
"a real port should ... use a proper hash table" in place of its
illustrative linked-list scan). Unlike `intrusive_hash_table` itself,
`keyed_intrusive_registry` *owns* its nodes: `get_or_create(owner_key)`
allocates a node through an `allocator_ref` and links it in; `erase()`
unlinks and deallocates it. Each node stores the exact `allocator_ref` it
was allocated with, so `erase()` never needs (and can't accidentally be
passed a mismatched) allocator parameter.

```cpp
struct thread_id_tag {};
reloco::intrusive_hash_hook<...> // (embedded via node internally)
reloco::keyed_intrusive_registry<my_value, std::uintptr_t, thread_id_tag>
    registry(bucket_span);

auto* slot = registry.get_or_create(current_thread_key, default_allocator());
if (slot)
  slot->touch();
```

Bucket growth is manual (the caller owns the bucket array's lifetime and
decides when/whether to `rehash()` into a larger one, mirroring
`intrusive_hash_table`'s own caller-sized-buckets design), but sizing that
decision is not left to guesswork: `suggest_bucket_count_for_insert(n)`/
`suggest_bucket_count_for_remove(n)` (inherited from the underlying
`intrusive_hash_table`) project the bucket count needed after `n` more
inserts/removes, bounded by a caller-supplied `[min_buckets, max_buckets]`
range and an `elements_per_bucket` load-factor target, using one of the
`bucket_growth.hpp` curves.

Locking is a template parameter (`Lock = null_mutex` by default, so a
single-threaded/uncontended caller pays nothing); like `pool_allocator`,
every method that must allocate follows an "unlock, allocate, relock"
discipline -- the lock is never held across a potentially slow/blocking
allocator call, and a double-checked lookup after reacquiring it handles
the case where another thread raced in and created the same key's node in
the meantime. A per-thread `OwnerKey` is usually reached from an ordinary
preemptible context, so `reloco::mutex` (blocking) is fine there; a
per-CPU `OwnerKey`, in a real kernel, is read/written with preemption
disabled specifically to prevent the caller migrating CPUs mid-access, so
`Lock` there must be `reloco::spin_lock` (never blocks/sleeps), never
`reloco::mutex` -- and a caller whose fast path runs with preemption
disabled must re-enable it before any `get_or_create`/`set` call that
might actually allocate, retrying the (preemption-disabled) fast path
afterwards. Because it embeds a non-copyable, non-movable `Lock`
directly, `keyed_intrusive_registry` itself is non-copyable/non-movable,
and its constructor is a plain `RELOCO_ASSERT`-guarded constructor rather
than a fallible `try_create()` factory (a fallible factory would need to
move-construct the result into a `result<T>`, which a non-movable `Lock`
member forbids) -- the same convention `pool_allocator_context` already
uses for the same reason.

## `tls_slot_vector<Lock, Growth>` / `tls_slot_index<T, Tag>` / `tls_local_slots<Lock, Growth, Tag>`

`include/reloco/tls_slot_vector.hpp`

The classic pthread-key design, as an alternative to
`keyed_intrusive_registry.hpp` for the same "back a `RELOCO_TLS_MODEL_OS`
kernel/RTOS `tls_provider<T, Tag>` port" use case, trading a hash lookup
per `get()`/`set()` for `O(1)` slot indexing:

- `detail::tls_slot_table` is a small, fixed-capacity (`RELOCO_TLS_MAX_SLOTS`,
  default 256), allocation-free global registry of destroy-thunks, one per
  distinct `(T, Tag)` pair ever used; its live count is an atomic
  "generation" counter that every per-context vector compares itself
  against to detect newly registered slots.
- `tls_slot_index<T, Tag>` lazily claims a slot index for `(T, Tag)` the
  first time it is needed, via `once_lock` (not a function-local `static`,
  which needs guard-variable support many bare-metal C++ runtimes lack)
  registering `T`'s destructor as the destroy-thunk for that slot.
- `tls_slot_vector<Lock, Growth>` is a per-context (typically per-thread)
  growable `void **` array: `with<T, Tag>(f)`/`with_or_create<T, Tag>(initial, f)`/
  `set<T, Tag>()`/`erase<T, Tag>()` index straight into it by
  `tls_slot_index<T, Tag>`'s slot number, growing (via a `bucket_growth.hpp`
  curve, `Growth = doubling_then_ratio` by default) to catch up to the
  *global* generation whenever it falls behind -- so one grow leaves room
  for other `(T, Tag)` pairs already registered by other threads, not just
  the one slot currently being requested. `clear()` runs every populated
  slot's destroy-thunk and resets the vector to empty, for explicit reuse.
  `with` and `with_or_create` lend the value to `f(T &)` while the lock is
  held; `f` must not touch the same slot (asserted), and may use other slots
  only under a `null_mutex`. `try_find`/`get_or_create` return a reference and
  need exclusive access; `*_unguarded` are their unsafe shared forms.
  `Lock` defaults to `null_mutex` (only the owning context ever touches its
  own vector); if some other context reaches the *same* instance
  concurrently, pass `reloco::mutex` for an ordinary preemptible caller
  or, for a per-CPU vector reached with preemption disabled, `reloco::
  spin_lock` instead (never `reloco::mutex` there -- blocking while
  preemption is disabled is illegal on most kernels; see
  `keyed_intrusive_registry.hpp`'s own "Locking" section for the same
  distinction). `with_or_create`/`set` already keep the allocator call
  itself outside `Lock` (the same "unlock, allocate, relock" discipline),
  but a preemption-disabled caller must still re-enable preemption itself
  before any call that might allocate, retrying a preemption-disabled-only
  `with` afterwards -- or sidestep the whole concern with
  `reserve(min_capacity)`: a per-CPU vector's final capacity (the CPU
  count) is typically known before any AP starts, so reserving it once,
  single-threaded, during that boot window means no AP-side call ever
  needs to grow (or allocate) again.
- `tls_local_state_traits<Tag>` is a deliberately minimal trait --
  `void *get()` / `void set(void *)`, never failing, no backend-model
  selection -- through which a kernel/RTOS port supplies "how do I find
  *this* context's `tls_slot_vector *`" (a `Tag = void` specialization
  backed by a hosted `thread_local void*` is provided out of the box,
  but only when `RELOCO_KERNEL` is not defined -- a kernel/bare-metal
  build must always supply its own, for whatever `Tag` it uses). It
  is intentionally *not* `tls_provider<tls_slot_vector*, Tag>`: that
  type's shape differs across backends for pointer `T` (a bare
  `result<T*>` under `RELOCO_TLS_MODEL_PTHREAD` vs.
  `result<T &>` elsewhere), which would complicate this
  otherwise backend-agnostic vector-indexing code for no benefit.
- `tls_local_slots<Lock, Growth, Tag>` ties the three pieces together into
  a static-only convenience API (`with/with_or_create/set/erase`,
  each finding-or-lazily-creating the current context's `tls_slot_vector`
  through `tls_local_state_traits<Tag>` first) plus an explicit
  `clear_current()`.

```cpp
struct my_tag {};
using my_slots = reloco::tls_local_slots<>; // Tag = void, hosted thread_local

auto count = my_slots::with_or_create<int, my_tag>(0, [](int &n) noexcept { return ++n; });
if (count)
  use(*count);
```

Dead-context cleanup is the caller's responsibility: nothing here hooks
thread-exit automatically (some bare-metal/RTOS targets have no such
hook, or a differently-shaped one) -- a caller that owns a "thread is
exiting" notification must call `tls_local_slots<...>::clear_current()`
(or `tls_slot_vector::clear()` directly, if managing the vector itself)
before the context's `tls_local_state_traits<Tag>` storage goes away or is
reused for another context.

## `thread` / `thread::spawn` / `join_handle<R>` / `thread_builder`

`include/reloco/thread.hpp`

An OS thread primitive with the same backend-selection shape as
`mutex.hpp`: `RELOCO_THREAD_BACKEND_PTHREAD` (wraps `<pthread.h>`
directly) or `RELOCO_THREAD_BACKEND_STD` (wraps `<thread>`), auto-selected
via `RELOCO_HAS_INCLUDE(<pthread.h>)`, or `RELOCO_THREAD_BACKEND_CUSTOM` to
suppress both -- `thread.hpp` then `#include`s a fixed path,
`detail/porting/thread.hpp` (see
[Porting custom backends (`detail/porting/`)](#porting-custom-backends-detailporting)
below), for an application/kernel supplying its own
`thread`/`thread_id`/`this_thread::get_id()`/`this_thread::yield()`
matching the same public surface (an RTOS task API, a freestanding target,
...).

`thread::try_spawn(function<void()> &&, allocator_ref)` is the raw,
fallible primitive (`result<thread>`, failing with
`error::resource_exhausted` if the OS refuses to create a new thread).
Move-only; the destructor/move-assignment `RELOCO_ASSERT`s if still
joinable, matching `std::thread`'s "must join or detach first" contract
as an assertion trap instead of an unconditional `std::terminate`.

```cpp
auto handle = reloco::spawn([]() noexcept -> int {
  return 42;
});
if (handle) {
  int result = std::move(*handle).join(); // blocks, returns 42
}
```

`spawn(F &&, allocator_ref = default_allocator())` is the Rust-facing
layer matching `std::thread::spawn`/`JoinHandle<T>`, built generically on
top of `thread` + `function<void()>` (see `function.hpp`) so it needs no
backend-specific code of its own. It `static_assert`s that `F` (and
everything it captures) is `is_send_v`, and that `F`'s return type is too
(see [`is_send<T>` / `is_sync<T>`](#is_sendtis_synct) above) --
matching Rust's `F: Send + 'static, F::Output: Send` bound (reloco has no
lifetime tracking to enforce the `'static` half). Unlike Rust (where
dropping a `JoinHandle` silently detaches the thread), `join_handle<R>`'s
destructor blocks and joins if still joinable, matching C++20
`std::jthread`'s safer default; call `detach()` explicitly to opt in to
Rust's original behavior.

`thread_builder` matches Rust's `std::thread::Builder`, letting a caller
request a thread name and/or stack size before spawning:

```cpp
auto handle = reloco::thread_builder()
                  .name("worker")
                  .stack_size(1 << 20)
                  .spawn([] { ... });
```

Every setter is `&&`-qualified and returns `*this` by value, so calls
chain directly off a temporary -- there is no way to hold a half-built
`thread_builder` in a variable and reuse it for more than one `spawn()`,
matching `std::thread::Builder::spawn`'s own consuming-`self` contract.
`name()` truncates to `inline_string<15>`'s 15-character capacity if
longer (matching Linux's own 16-byte-including-NUL `TASK_COMM_LEN`
limit); an oversized name is reported as `error::capacity_exceeded` from
`spawn()` itself rather than silently truncated. `stack_size()` is
honored by the `PTHREAD` backend (via `pthread_attr_setstacksize`); the
`STD` backend has no portable equivalent and reports
`error::unsupported_operation` from `spawn()` instead of silently
ignoring the request. Naming a thread is always best-effort: some
platforms/backends apply it via `pthread_setname_np`/
`pthread_set_name_np` from inside the spawned thread itself, others
silently do nothing.

Unlike `spawn`/`join_handle<R>`, `thread_builder` is *not*
backend-generic: naming a thread and sizing its stack are OS/libc-specific
facilities with no portable equivalent, so `thread_builder` is only
defined for the built-in `PTHREAD`/`STD` backends and does not exist at
all under `RELOCO_THREAD_BACKEND_CUSTOM`. This is deliberate: a
kernel/RTOS providing its own thread/task backend already has its own
native way to name a task and choose its stack size at creation time
(often mandatory, unlike POSIX's optional attributes), so there is no one
shared shape to standardize here -- a custom backend that wants this
ergonomic layer defines its own `thread_builder`-shaped type against its
own task-creation API, exactly like it already does for `thread`/
`thread_id` itself.

## `channel<T>` / `sender<T>` / `receiver<T>`

`include/reloco/channel.hpp`

A multi-producer, single-consumer channel matching Rust's
`std::sync::mpsc::channel`. `channel<T>(allocator_ref =
default_allocator())` returns a `result<std::pair<sender<T>, receiver<T>>>`
sharing one heap-allocated, intrusively-linked-list queue guarded by one
`mutex` + `condition_variable` (see `mutex.hpp`), kept alive by an
atomically-refcounted `shared_ptr` (not `rc<T>`, which is deliberately
`!Send`/`!Sync` -- see `send_sync.hpp`).

```cpp
auto ends = reloco::channel<int>();
if (ends) {
  auto &[tx, rx] = *ends;
  tx.try_send(42);              // result<void>
  auto value = rx.recv();       // blocks; result<int>
}
```

`sender<T>` is `Clone`-like via an ordinary copy constructor (matching
`rc<T>`/`shared_ptr<T>`'s own copy-is-clone convention, see above) -- each
clone increments a shared count and may call `try_send` from any thread,
independently. `try_send(T)` never blocks the sender: it fails with the
allocator's own error if the node allocation fails, or
`error::invalid_state` if the receiver has already been dropped (matching
Rust's `SendError<T>`, minus recovering the un-sent value -- reloco's
single `error` enum carries no payload).

`receiver<T>` is move-only: exactly one consumer is ever meant to call
`recv()`/`try_recv()`/`recv_timeout()`. `recv()` blocks until a value is
sent or every `sender<T>` clone has been dropped, failing with
`error::container_empty` in the latter case (matching Rust's
`RecvError`). `recv_timeout(duration)` is `recv()`'s bounded counterpart:
additionally fails with `error::timed_out` if the duration elapses first,
matching Rust's `mpsc::Receiver::recv_timeout` and its
`RecvTimeoutError::Timeout`/`RecvTimeoutError::Disconnected` cases.
`try_recv()` never blocks: it fails with `error::try_again` if the queue
is momentarily empty but at least one sender remains (matching
`TryRecvError::Empty`), or `error::container_empty` if it is empty and
every sender has already been dropped (matching
`TryRecvError::Disconnected`).

`T` must be `std::is_nothrow_move_constructible_v`, like every other
reloco container element requirement. `is_send<sender<T>>`/
`is_send<receiver<T>>` forward to `is_send<T>`; `is_sync<sender<T>>` is
`is_send<T>` too (every access is fully mutex-guarded, matching current
Rust where `mpsc::Sender<T>: Sync` when `T: Send`); `is_sync<receiver<T>>`
is always `false`, deliberately matching Rust's single-consumer API
contract rather than the implementation's own (looser) actual guarantee.

`receiver<T>` also supports range-`for` iteration, matching Rust's `impl
Iterator for Receiver<T>` and `Receiver::try_iter()`. `begin()`/`end()`
drive an input iterator via blocking `recv()` calls, stopping once every
`sender<T>` clone has been dropped:

```cpp
for (int value : rx) // recv() under the hood; ends when every sender drops
  use(value);
```

`try_iter()` returns a small view whose `begin()`/`end()` drive the same
iterator shape via non-blocking `try_recv()` instead, draining only what
is already queued without ever blocking for a value that may never
arrive:

```cpp
for (int value : rx.try_iter()) // try_recv() under the hood; never blocks
  use(value);
```

### `sync_channel<T>` / `sync_sender<T>`

`sync_channel<T>(capacity, allocator_ref = default_allocator())` returns a
`result<std::pair<sync_sender<T>, receiver<T>>>`, matching Rust's
`std::sync::mpsc::sync_channel`: a bounded counterpart of `channel<T>`
that reuses the exact same `receiver<T>` (`recv()`/`recv_timeout()`/
`try_recv()`/iteration all behave identically), sharing the same
`channel_shared<T>` internals plus a `not_full` condition variable and a
`queue_len`/`capacity` pair.

```cpp
auto ends = reloco::sync_channel<int>(2); // capacity: at most 2 queued values
if (ends) {
  auto &[tx, rx] = *ends;
  tx.send(1);                    // succeeds immediately (room available)
  tx.send(2);                    // succeeds immediately (now full)
  auto blocked = reloco::spawn([tx]() mutable noexcept { tx.send(3); }); // blocks until rx.recv() below
  auto value = rx.recv();        // drains a slot, unblocking the send() above
}
```

`sync_sender<T>` is `Clone`-like exactly like `sender<T>`; every clone
shares the same `capacity`.

- `send(T)` -> `result<void>`: blocks while the queue already holds
  `capacity` values, until room frees up (matching
  `SyncSender::send`); fails with `error::invalid_state` if the receiver
  has been dropped (before or while blocked).
- `try_send(T)` -> `result<void>`: never blocks; fails with
  `error::capacity_exceeded` if the queue is currently full (matching
  `TrySendError::Full`), or `error::invalid_state` if the receiver has
  been dropped (`TrySendError::Disconnected`).

A `capacity` of `0` is a *rendezvous* channel, matching
`sync_channel(0)`: `send()` blocks not merely until there is queue room,
but until the value it just handed over has actually been consumed by
the receiver -- so a successful `send()` return means the value has
provably already been received, not merely buffered. `try_send()` on a
rendezvous channel only ever succeeds when a `recv()`/`recv_timeout()`
call is already blocked waiting to receive it (tracked via an internal
waiting-receiver counter); otherwise it fails with
`error::capacity_exceeded`, exactly like any other momentarily-full
bounded channel.

`is_send<sync_sender<T>>`/`is_sync<sync_sender<T>>` match `sender<T>`'s
own specializations exactly, for the same reasons.

## `thread_handle` / `this_thread::current/park/park_timeout/sleep_for`

`include/reloco/park.hpp`

Rust's `std::thread::park`/`park_timeout`/`sleep`/`Thread`/
`thread::current()`. Every OS thread lazily owns exactly one *parker* --
a one-slot wake token backed by a `futex_word` (see `futex.hpp`) --
created on first use and cached for the thread's lifetime in a
`tls_provider<shared_ptr<...>, ...>` (`RELOCO_TLS_MODEL`-selected, see
`tls_provider.hpp`) slot.

```cpp
auto handle = reloco::this_thread::current(); // cloneable Send + Sync

auto worker = reloco::spawn([]() noexcept {
  reloco::this_thread::park(); // blocks until unparked
});
handle.unpark(); // wakes park() above, or makes its very next call return immediately
```

`thread_handle` (matching Rust's `std::thread::Thread`) is a cheap,
cloneable, `Send + Sync` reference to a specific thread's parker:
`this_thread::current()` (from any thread) captures a clone, and
`unpark()` called through it wakes the thread it was obtained from, even
after that thread has since exited (the underlying `shared_ptr` keeps the
parker itself alive regardless). Tokens do not accumulate -- calling
`unpark()` any number of times before the thread next parks is equivalent
to calling it once, matching Rust's own semantics exactly.

`this_thread::park()`/`park_timeout(duration)` block the calling thread
until its token becomes available (consuming it), returning immediately
(still consuming the token) if one is already available. Unlike Rust's
`park_timeout`/`park_deadline` (which return nothing -- the caller must
re-check its own condition after either call returns), `park_timeout`
here returns `bool`: `true` if a token was consumed, `false` if the
timeout elapsed first, matching `futex_wait_timeout`'s/
`condition_variable::wait_for`'s own boolean/`result<bool>` outcome shape
elsewhere in reloco. Still safe to ignore, exactly like Rust's
spurious-wakeup-tolerant contract.

`this_thread::sleep_for(duration)` is unrelated to parking: it blocks the
calling thread for (at least) the given duration unconditionally, waiting
on a throwaway, never-woken `futex_word` (see `futex.hpp`) private to the
call -- re-deriving the remaining time from a fixed deadline
(`instant::now() + timeout`) after every spurious wakeup -- so it never
consumes or is affected by the calling thread's own park token, and stays
available under every `futex.hpp` backend.

## `once_lock<T>`

`include/reloco/once_lock.hpp`

A cell that can be written at most once and read many times after that,
matching Rust's `std::sync::OnceLock<T>`. Unlike `fallible_singleton<T>`/
`atomic_fallible_singleton<T>` (`fallible_singleton.hpp`),
which each provide exactly one static, process-wide instance per `T`,
`once_lock<T>` is an ordinary value type -- usable as a struct field, a
local, or a container element -- so a program can have as many
independently-initialized cells as it needs.

```cpp
reloco::once_lock<reloco::string> config_path;

// From any thread, any number of times:
auto entry = config_path.get_or_try_init([]() -> reloco::result<reloco::string> {
  return load_config_path(); // returns result<string>
});
if (entry)
  use_path(entry.value());
```

- `try_set(T)` -> `result<void>`: fails with `error::already_exists` if
  the cell is already initialized (matching Rust's `OnceLock::set`, minus
  recovering the rejected value -- reloco's single `error` enum carries no
  payload).
- `get_or_try_init(F)` -> `result<const T &>`, where `F` is invocable as
  `result<T>()`: returns the existing value if already initialized,
  otherwise blocks concurrent callers while exactly one of them runs `F`
  and stores its result. If `F` fails, the cell reverts to empty so a
  later call (from any thread) may retry, matching Rust's
  `OnceLock::get_or_try_init`.
- `get_or_init(F)` -> `T &`, where `F` is invocable as `T()` (not
  `result<T>()`) and assumed to never fail: infallible convenience
  wrapper around `get_or_try_init`, matching Rust's stable
  `OnceLock::get_or_init`.
- `try_get()`/`try_get_mut()` -> `result<const T &>`/
  `result<T &>`: `error::not_initialized` if not yet
  initialized, never blocking. `try_get_mut` takes the cell exclusively, as
  Rust's `get_mut(&mut self)` does.
- `take()` -> `result<T>`: resets the cell to empty and returns the
  previous value, failing with `error::not_initialized` if the cell was
  already empty (matching Rust's `OnceLock::take(&mut self)`, which
  returns `Option<T>` -- reloco represents "nothing to take" via the
  file's own error case instead, consistent with every other fallible
  reloco operation). Like Rust's `&mut self` requirement, the caller must
  ensure no other thread concurrently reads/writes the cell.

Internally, a `futex_word` state (see `futex.hpp`) gives `get()`/
`get_mut()`, and the fast path of `try_set`/`get_or_try_init`/
`get_or_init`, a lock-free acquire-load once initialized; the slow path
claims the `empty` -> `initializing` transition via a single
`compare_exchange` and blocks on (or wakes via `futex_wake_all`) the same
state word -- no lock is ever held. `T` must be
`std::is_nothrow_move_constructible_v`, like
every other reloco container element requirement. `once_lock<T>` is
neither copyable nor movable.

`is_send<once_lock<T>>` forwards to `is_send<T>`. `is_sync<once_lock<T>>`
requires both `is_send<T>` and `is_sync<T>`, matching Rust's `unsafe impl
<T: Send + Sync> Sync for OnceLock<T>`: unlike `guarded_mutex<T>`
(`Mutex<T>`, only ever reached through an exclusive lock), a `const
once_lock<T> &` hands out a bare `const T *` once ready, so concurrent
readers need `T` itself to tolerate concurrent shared access.

## `once`

`include/reloco/once.hpp`

Runs a closure exactly once across any number of racing callers, blocking
every other caller until it completes, matching Rust's
`std::sync::Once`. Complements `once_lock<T>` rather than replacing it:
`once` carries no value at all -- it is purely a "has this run yet" gate
around a side-effecting closure, matching Rust's own split between `Once`
(side effects only) and `OnceLock<T>`/`LazyLock<T>` (a value).

```cpp
reloco::once init_logging;

// From any thread, any number of times:
init_logging.call_once([] { setup_logging(); });
```

- `call_once(F)`, where `F` is invocable as `void()`: runs `F` exactly
  once and is assumed to never fail, matching Rust's
  `Once::call_once`. Every caller -- including the one actually running
  `F` -- returns only once `F` has completed.
- `try_call_once(F)`, where `F` is invocable as `result<void>()`: same as
  `call_once`, but if `F` fails, `once` reverts to not-yet-run so a later
  call (from any thread) may retry. This is a reloco-specific extension:
  Rust's `Once` has no failure-recovery equivalent of its own, since
  `call_once`'s `F` cannot fail (only panic, which poisons the `Once`
  permanently) -- reloco has no panic/unwind mechanism, so there is no
  `call_once_force`/`OnceState` poisoning-recovery API to port.
- `is_completed()` -> `bool`: `true` once `F` has run to completion,
  matching Rust's `Once::is_completed()`. Never blocks.
- `unsafe_reset()`: unconditionally resets this `once` to not-yet-run, so
  the next `call_once`/`try_call_once` runs its closure again. **Unsafe**:
  only sound with no other thread concurrently calling
  `call_once`/`try_call_once`/`is_completed` on the same instance. Not
  part of Rust's `Once` (no reset at all), but matches
  `parking_lot::Once::reset(&mut self)`'s exclusive-access contract;
  useful for re-running one-time initialization after `fork()` in a
  freestanding/kernel context, or resetting a `once` in a test fixture.

Built directly on a single `futex_word` state (`not_started`/`running`/
`completed`, see `futex.hpp`) rather than a `mutex` + `condition_variable`
pair, with no heap allocation and no dependency on `mutex.hpp` at all --
`once` (and anything built on it) stays usable in a freestanding or
bare-kernel environment that provides its own `RELOCO_FUTEX_BACKEND_CUSTOM`
but has no OS-backed mutex/thread available at all. `once` is neither
copyable nor movable.

## `lazy_lock<T, F>`

`include/reloco/lazy_lock.hpp`

A value lazily initialized, at most once, from a closure captured at
construction time, matching Rust's stable `std::sync::LazyLock<T, F>`
(née `once_cell::sync::Lazy<T, F>`). Built directly on `once_lock<T>`:
`lazy_lock<T, F>` is exactly a `once_lock<T>` paired with the closure `F`
that knows how to fill it.

```cpp
reloco::lazy_lock config([]() -> reloco::string { return load_config(); });
use(*config); // first dereference anywhere runs the closure exactly once
```

Unlike `once_lock<T>::get_or_init(F)`, which takes the initializer at
every call site, `lazy_lock<T, F>` captures `F` once, at construction --
every `operator*`/`operator->`/`get()` call afterward takes no arguments,
the right shape for a lazily-initialized `static`/global or struct field.
A deduction guide lets a local `lazy_lock` be declared directly from a
closure (as above); a `static`/global or struct field, which must name a
concrete type, uses `function.hpp`'s `function<T()>` as `F` explicitly.

- `operator*()`/`operator->()`/`get()` -> `const T &`/`const T *`/`const
  T *`: run the captured closure first if this is the first call (from
  any thread; concurrent callers block until it completes), matching
  Rust's `LazyLock`'s `Deref`.

`F` must be invocable as `T()`, and is stored for the lifetime of the
`lazy_lock` (unlike Rust's `LazyLock`, which drops its closure in place
once it has run) -- reloco keeps `F` and `T` in separate members instead,
trading a few extra bytes for a substantially simpler implementation.
`is_send<lazy_lock<T, F>>` requires both `is_send<T>` and `is_send<F>`;
`is_sync<lazy_lock<T, F>>` additionally requires `is_sync<T>`, matching
Rust's `unsafe impl<T, F: Send> Sync for LazyLock<T, F> where OnceLock<T>:
Sync`.

## `hint::spin_loop()`

`include/reloco/hint.hpp`

A hardware hint that the calling thread is in a busy-wait spin loop,
matching Rust's `std::hint::spin_loop()`. Emits the target architecture's
dedicated spin-wait instruction where one exists (x86/x86-64 `pause`,
AArch64/AArch32 `yield`, POWER `or 27,27,27`, RISC-V `Zihintpause` --
emitted as the raw `0x0100000F` opcode rather than the `pause` mnemonic, so
it compiles on older toolchains and safely executes as a harmless `fence`
on silicon that predates the extension --, MIPS32r2+ `pause`, SPARC V9 `rd
%ccr, %g0`), which lets a hyperthreaded/SMT sibling core run without
actually yielding the CPU back to the scheduler; falls back to a plain
inline-asm compiler fence on an architecture with no such instruction
(including LoongArch, s390x, and WebAssembly, which are explicitly routed
to this fallback) or on an unrecognized/legacy target. No OS dependency at
all -- usable in a freestanding/bare-kernel build. A hand-rolled spinlock
(or any other busy-wait loop) should call this once per spin iteration,
exactly like Rust's own spinlock crates call `std::hint::spin_loop()`.

## `wait_group`

`include/reloco/wait_group.hpp`

Waits for an unknown-in-advance number of cloned handles to all be
dropped, matching crossbeam-utils's `WaitGroup` (Rust ecosystem, not
`std`) -- unlike `barrier`, which needs the exact participant count up
front.

```cpp
auto wg_result = reloco::wait_group::try_create();
reloco::wait_group wg = std::move(*wg_result);

for (auto &task : tasks) {
  reloco::wait_group clone = wg; // one outstanding unit per task
  reloco::spawn([clone = std::move(clone), &task]() mutable {
    task.run();
    // clone's destructor here signals this task's completion
  });
}

std::move(wg).wait(); // blocks until every clone above has been dropped
```

- `wait_group::try_create(allocator_ref)` -> `result<wait_group>`:
  allocates a fresh `wait_group` with one outstanding handle (this one).
- Copy constructor/assignment: clones the handle, one more outstanding
  unit of work, matching `Clone`.
- `wait() &&` -> `void`: consumes this handle (dropping its own
  outstanding unit, like every other clone's destructor) and blocks until
  every other clone has also been dropped, matching Rust's
  `WaitGroup::wait(self)`. Call via `std::move(wg).wait()`.

Built on a `shared_ptr<detail::wait_group_state>` (an atomic refcount
plus a `futex_word`) -- copying increments the shared count, dropping one
decrements it and wakes any blocked `wait()` once it reaches zero. No
mutex/condition_variable involved. `wait_group` carries no user data of
its own, so it is unconditionally `Send`/`Sync`.

## `scope` / `thread_scope` / `scoped_join_handle<R>`

`include/reloco/scope.hpp`

Matches Rust's `std::thread::scope`: runs a closure that may spawn
threads borrowing references to the caller's own stack frame, guaranteed
to have all finished running before `scope()` itself returns. `thread.hpp`'s
`spawn(F, allocator_ref)` requires `F: Send + 'static` (documented, not
statically enforced -- reloco has no lifetime tracking, so nothing stops
a captured reference from actually outliving the spawned thread if the
caller gets it wrong); `scope()` closes that gap the same way Rust does.

```cpp
int local = 0;
auto result = reloco::scope([&](reloco::thread_scope &s) {
  auto handle = s.spawn([&local]() noexcept { local = 42; });
  if (handle)
    std::move(*handle).join();
});
// result: result<void>; local == 42 here, guaranteed.
```

- `reloco::scope(body, allocator_ref)` -> `result<R>`, where `R` is
  `body`'s own return type (invoked as `body(thread_scope &)`): fails
  only if allocating the internal shared completion-tracking state
  fails; `body` is otherwise invoked unconditionally and its result is
  forwarded as-is.
- `thread_scope::spawn(F, allocator_ref)` -> `result<scoped_join_handle<R>>`,
  where `R = std::invoke_result_t<F &>`, matching Rust's `Scope::spawn`.
  `F` (and everything it captures) must be `is_send_v` (see
  `send_sync.hpp`), same as `reloco::spawn` -- but, unlike
  `reloco::spawn`, `F` may capture a reference to any value that outlives
  the enclosing `scope()` call, since every thread spawned through a
  `thread_scope` is guaranteed to have finished before `scope()` returns.
- `scoped_join_handle<R>::join() &&` blocks until the thread finishes and
  returns its result (consuming `*this`), matching Rust's
  `ScopedJoinHandle::join()`. A handle the caller never explicitly joins
  is still safely joined on its own destruction, exactly like
  `join_handle<R>` (see `thread.hpp`).

Internally, `scope()` allocates one shared, atomically-refcounted
completion counter (a `futex_word`, see `futex.hpp`) that
every `thread_scope::spawn()` call increments before handing its closure
to `reloco::spawn()`, and decrements (waking up `~thread_scope()`, which
blocks until it reaches zero, via `futex_wake_all`) right after the
closure returns, still running on the spawned thread. This matches Rust's
own `std::thread::scope` implementation, which also does not literally
join every spawned thread to know when it is safe to return, just waits
for this kind of completion signal -- the OS-level join
`scoped_join_handle<R>` performs is a separate, purely
resource-reclamation concern from this borrow-safety guarantee.

`is_send<scoped_join_handle<R>>` forwards to `is_send<R>`;
`is_sync<scoped_join_handle<R>>` is always `true`, both matching
`join_handle<R>`'s own specializations.

## `alignment_of<T>`

`include/reloco/alignment.hpp`

Customization-point trait controlling the allocation/storage alignment
`vector<T>`, `array<T, N>`, and `inline_vector<T, Capacity>` request for `T`,
independent of `alignof(T)`. Defaults to `alignof(T)`; specialize it (once,
per element type, like `is_trivially_relocatable<T>`) to request SIMD-width
over-alignment (e.g. 32 bytes for AVX) without redeclaring `T` itself with
`alignas(...)`. `effective_alignment_v<T>` is `std::max(alignof(T),
alignment_of_v<T>)` -- the value containers actually use -- and never lets a
specialization weaken alignment below `alignof(T)`. See
[Over-alignment](alignment.md).

## `scope_guard<Callable>` / `RELOCO_DEFER(fn)`

`include/reloco/scope_guard.hpp`

A zero-allocation RAII scope-exit guard matching Rust's `scopeguard` crate
(and Go's `defer`): stores a callable inline and invokes it exactly once,
when the guard is destroyed, unless `cancel()` was called first.

```cpp
{
  reloco::scope_guard guard([] { std::puts("cleanup"); }); // CTAD deduces Callable
  // ... "cleanup" runs here, at scope exit ...
}
```

`cancel()` disarms the guard (its callable no longer runs on destruction);
moving a `scope_guard` transfers responsibility for running the callable to
the destination and disarms the moved-from guard. Because a temporary
`reloco::scope_guard(...)` not bound to a variable would run its callable
*immediately* (at the end of the full expression) rather than at the
enclosing scope's exit, `RELOCO_DEFER(fn)` is the safe way to use it as a
statement: it expands to a uniquely-named local `scope_guard` variable (via
`__LINE__`-based name mangling), so `RELOCO_DEFER([] { ... });` always
defers to the actual end of the enclosing scope.

```cpp
void handle_request(connection &conn) {
  RELOCO_DEFER([&] { conn.close(); });
  // ... early returns below still close() exactly once ...
}
```

## `tx_guard<T, RollbackFn>` / `shadow_tx<T>` / `checkpoint_guard<T>`

`include/reloco/commit.hpp`

Three zero-allocation RAII transaction primitives for deterministic,
hard-real-time-safe state mutation, each committing an in-progress change
exactly once or automatically undoing it if the scope is left first
(exception-free, so "left early" means an early `return`, not unwinding).

- **`tx_guard<T, RollbackFn>`** owns an arbitrary payload `T` plus a
  rollback closure. `get()` grants access to the payload while the
  transaction is open; `commit()` disarms the rollback and returns the
  payload by value; `rollback()` runs the rollback closure immediately
  instead of waiting for destruction. If neither is called, the
  destructor invokes the rollback closure on the still-owned payload.
  Move-only (copying a linear/affine transaction handle makes no sense);
  CTAD deduces both template parameters.

  ```cpp
  reloco::tx_guard tx{allocate_buffer(), [](Buffer *b) { free_buffer(b); }};
  fill_buffer(tx.get());
  if (hardware_fail())
    return; // buffer is freed automatically here
  Buffer *final_buf = std::move(tx).commit(); // rollback disarmed, buffer handed back
  ```

- **`shadow_tx<T>`** (`T` must be trivially copyable) snapshots a *live*
  target into a local stack copy on construction; `get()` mutates only the
  shadow, leaving the live target completely untouched until `commit()`
  performs a single write-back assignment. If `commit()` is never called,
  the shadow is simply discarded -- the live target was never touched.

  ```cpp
  reloco::shadow_tx tx(global_config);
  tx.get().baud_rate = 115200;
  if (!validate(tx.get()))
    return; // global_config is left untouched
  std::move(tx).commit(); // global_config is now updated
  ```

- **`checkpoint_guard<T>`** (`T` must be trivially copyable) is the
  opposite strategy: it mutates the *live* target directly, but caches a
  backup snapshot on construction, and restores that backup automatically
  on destruction unless `commit()` was called first -- suited to hardware
  registers or other state that must be observed live while a change is
  tentative.

  ```cpp
  reloco::checkpoint_guard tx(UART1_CONFIG_REG);
  UART1_CONFIG_REG |= ENABLE_DMA;
  if (dma_timeout())
    return; // UART1_CONFIG_REG is automatically restored
  std::move(tx).commit(); // change becomes permanent
  ```

## `epoch_trackable` / `epoch_handle<T>` / `epoch_guard<T>`

`include/reloco/epoch.hpp`

An O(1), 8-byte "weak pointer" equivalent purpose-built for statically
allocated/RTOS memory pools that recycle fixed slots via placement-new,
where a full `shared_ptr`/`weak_ptr` refcount is unaffordable. It detects
*staleness* (the slot having been recycled since a handle was taken) --
it does **not** provide mutual exclusion; see the header's own extensive
doc comment for the required external-locking/IRQ-block/thread-confinement
patterns needed alongside it in a concurrent environment.

`epoch_trackable` is a 4-byte mixin (an `std::atomic<epoch_t>`, `epoch_t =
uint32_t`) that user RTOS objects inherit from; it is neither copyable nor
movable, since the generation is tied to the object's physical address.
`bump_epoch()` (called by the pool when recycling a slot) atomically
increments the generation, skipping `0` (reserved as "invalid"):

```cpp
struct RtosTask : reloco::epoch_trackable {
  explicit RtosTask(int id) : reloco::epoch_trackable(1), id(id) {}
  int id;
};

RtosTask task(42);
reloco::epoch_handle<RtosTask> handle(task); // snapshots address + generation
task.bump_epoch();                           // pool recycles the slot

auto guard = handle.lock();     // epoch_guard<RtosTask>
if (guard.is_alive())           // false: generation no longer matches
  guard.get().id;               // never reached
```

`epoch_handle<T>::lock()` returns an `epoch_guard<T>` (Rust:
`Weak::upgrade`), a `[[nodiscard]]` guard that is empty when the object was
recycled. Check `is_alive()` before `get()`/`operator->()`, which
`RELOCO_ASSERT` on an empty guard. `epoch_handle<T>::is_empty()` checks only
whether the handle itself was ever bound to an object, independent of
whether that object has since been recycled.

## `uninit<T>`

`include/reloco/uninit.hpp`

Storage of `alignas(T) sizeof(T)` bytes that may or may not hold a `T`
(Rust: `MaybeUninit<T>`). The slot does not track its state: every
accessor is marked `RELOCO_UNSAFE`, since manual placement-new/explicit-destructor
lifetime management is exactly the kind of code that reloco-tidy's
`reloco-unsafe` rule makes visible, with a reason, at the call site.

```cpp
reloco::uninit<TelemetryPacket> pkt; // empty
RELOCO_UNSAFE("pkt is written once, read, then destroyed") {
  pkt.write(0x01, 100);              // constructs in place
  transmit(pkt.get());
  pkt.destroy();                     // empty again
}
```

`write(args...)` constructs `T` in place from `args...` (the slot must be
empty) and returns a reference to it. `assume_init()` is for memory filled
by something other than a C++ constructor (e.g. DMA/a memory-mapped
peripheral): it performs no construction and returns a `T *` via
`std::launder`. `get()`/`get_mut()` give read/write access to a filled
slot; `extract()` move-constructs the value out and destroys the original
in one step (Rust: `assume_init_read` plus the drop). `destroy()` runs
`~T()` (Rust: `assume_init_drop`). `uninit<T>` cannot be copied or moved,
since a byte copy would not know whether it holds a value -- use
`write`/`extract` to transfer a value between slots.

## `guarded_seqlock<T, MutexT = mutex>`

`include/reloco/seqlock.hpp`

Fuses `guarded_mutex<T, MutexT>`-style hardware exclusion for writers with
a lock-free, sequence-counter-verified snapshot read path for readers,
matching the Linux kernel's `seqlock(9)`. `T` must be trivially copyable
(the read path is a `std::memcpy` snapshot) and `is_send<T>` (safe to hand
across the thread boundary between writer and readers).

- **Writers** call `write_lock()` (blocks until the underlying `MutexT` is
  acquired) or `try_write_lock()` (the fallible tier, `result<write_guard>`
  failing with `error::busy`); either returns a `RELOCO_SCOPED_CAPABILITY`
  `write_guard` that bumps the sequence counter to *odd* on acquisition
  (signaling "a write is in progress" to readers) and back to *even* plus
  releases the mutex on destruction.

  ```cpp
  reloco::guarded_seqlock<Telemetry> shared;
  {
    auto g = shared.write_lock();
    g->altitude = 1200; // exclusive access, same as guarded_mutex
  } // sequence becomes even again; mutex released
  ```

- **Readers** never touch the mutex at all. `read()` spins internally: it
  constructs a `read_tx` (a `snapshot_`-carrying value), which `memcpy`s
  the payload only if the sequence was even at the start; `verify()`
  re-checks that the sequence is still even and unchanged after the copy,
  and `extract()` returns the snapshot, which is only trustworthy once
  `verify()` has returned `true`. `read()` loops calling `hint::spin_loop()` between attempts
  until a torn-free snapshot is obtained -- there is no reader-side
  blocking or syscall at all.

  ```cpp
  Telemetry snapshot = shared.read(); // never blocks on the writer's mutex
  ```

Clang's thread-safety analysis (`RELOCO_CAPABILITY("mutex")`/
`RELOCO_GUARDED_BY(this)`) is applied to the payload as if only writers
ever touch it; the reader path is explicitly
`RELOCO_NO_THREAD_SAFETY_ANALYSIS`-annotated where it deliberately bypasses
the mutex, since that bypass is exactly what makes readers lock-free.

## `isolated_node_tx<Container, T>` / `extract_if_iterator<Container, Pred>`

`include/reloco/intrusive_iteration.hpp`

A consuming RAII handle for safely detaching a node from one
intrusive container (for example a `boost::intrusive::list`, where a node
is embedded directly in its owning object rather than heap-allocated
separately) and explicitly relinking it into another container or
disposing of it -- without ever leaving the node in a state reachable from
two containers, or leaking it if the caller forgets to route it anywhere.

`isolated_node_tx`'s consuming methods are `&&`-qualified
(`std::move(tx).release_to(...)`), and its destructor `RELOCO_ASSERT`s if the transaction was dropped without being
consumed, so an un-routed extracted node is a hard, immediate failure
rather than a silent leak or dangling intrusive-hook state. Exactly one of
two consuming methods must be called:

- `relink_to(container, inserter)` hands the node to `inserter(container,
  node)` (a caller-supplied closure choosing *how* to insert -- `push_back`,
  a sorted insert, etc.) and asserts the destination is not the same
  container instance the node was extracted from.
- `release_to(disposer)` hands the raw node pointer to `disposer(node)`,
  the sink for returning it to an RTOS memory pool/slab allocator instead
  of another container.

Before either is called, `get()`/`get_mut()` grant checked read/write access to the isolated node -- safe because it is, by
construction, no longer linked into any container's traversal structure.

`extract_if_iterator<Container, Pred>` is an `iterator_adaptor` (see
`iterator.hpp`) whose `item_type` is `isolated_node_tx<Container,
Container::value_type>`: it walks `Container` once, and for every element
where `Pred` returns `true`, erases it from the container and yields an
`isolated_node_tx` wrapping it, ready to be routed via `relink_to`/
`release_to` in a `.for_each([&](auto tx) { std::move(tx).release_to(...); })`
(or any other terminal operation; the closure takes each transaction by value,
as Rust's `for_each` does).
`Container` only needs `begin()`/`end()` plus an `erase(iterator)` that
returns an iterator to the following element (matching `std::list::erase`/
`boost::intrusive::list::erase`) -- the traversal cursor advances directly
off of that return value, so nothing here ever needs `iterator_to` or a
lookahead increment. `reloco::intrusive_hash_table` (see above) implements
exactly this surface, so it is usable with `extract_if()` the same way
`boost::intrusive::list` is.

```cpp
reloco::extract_if(active_queue, [](Task &t) { return t.is_blocked || t.tick(); })
    .for_each([&](auto tx) {
      if (tx.get_mut().is_blocked)
        std::move(tx).relink_to(blocked_queue, [](TaskList &dest, Task &t) { dest.push_back(t); });
      else
        std::move(tx).release_to([](Task *t) { /* return to memory pool */ });
    });
```

See [`demos/intrusive_iteration_demo.cpp`](../demos/intrusive_iteration_demo.cpp)
for a complete RTOS-scheduler-style walkthrough built on
`boost::intrusive::list`.

## `fault_injector<Tag, Args...>` / `RELOCO_FAULT_POINT` / `RELOCO_FAULT_POINT_ARGS`

`include/reloco/fault_injection.hpp`

A header-based, C++-only fault injection framework for deterministically
reproducing concurrency races and other "impossible timing" bugs in
single-threaded tests, instead of relying on flaky, genuinely concurrent
repro attempts. See [Fault injection](fault-injection.md) for the full
guide; summary below.

Production code marks one location as an injectable fault point with a
caller-defined tag type identifying it (an ordinary otherwise-unused type,
matching every other reloco `Tag` template parameter's convention, e.g.
`tls_provider<T, Tag>`):

```cpp
struct commit_race_point {};

void producer_commit(std::uint64_t &write_idx, std::uint64_t count) {
  std::uint64_t w = write_idx;
  RELOCO_FAULT_POINT_ARGS(commit_race_point, w); // hook may mutate `w` right here
  write_idx = w + count;
}
```

A test arms that fault point by constructing a `fault_injector<Tag,
Args...>` -- a caller-owned, non-copyable, non-movable scoped control
block (ordinarily a plain stack local) wrapping a hook closure -- for as
long as it should intercept that fault point on the calling thread:

```cpp
TEST(Commit, SurvivesConcurrentIndexMutation) {
  auto hook = [](std::uint64_t &w) { w = 0xDEADBEEF; }; // named local: must outlive `fi`
  reloco::fault_injector<commit_race_point, std::uint64_t> fi(hook);
  // ... call producer_commit() and assert on the resulting (mis)behavior ...
}
```

Two convenience macros shrink the common case to one line each:
`RELOCO_FAULT_TAG(name)` expands to `struct name {};`, and
`RELOCO_FAULT_INJECTOR(var, Tag, ...)` declares a named hook local
(`var##_hook`) followed by `var`, a `fault_injector<Tag, Args...>` armed
with it, deducing `Args...` from the hook's own call signature -- so the
example above can instead be written as `RELOCO_FAULT_INJECTOR(fi,
commit_race_point, [](std::uint64_t &w) { w = 0xDEADBEEF; });`, which also
structurally rules out passing a dangling inline temporary (the macro
always names the hook local first). This deduction only supports a hook
whose call operator is not itself a template (so not a generic lambda);
construct the `fault_injector` directly, naming `Args...`, in that case.

By default -- whenever `RELOCO_ENABLE_FAULT_INJECTION` is not defined
before the first inclusion of this header -- `RELOCO_FAULT_POINT`/
`RELOCO_FAULT_POINT_ARGS` expand to nothing and `fault_armed<Tag,
Args...>()` always returns `false`: the entire mechanism compiles out at
zero cost in a normal build, with no `#ifdef` needed at any fault-point
call site.

The framework itself never allocates. Its own bookkeeping storage picks
one of two designs, chosen automatically (unless the consumer defines
`RELOCO_FAULT_INJECTION_UNLIMITED_TLS` itself, to `0` or `1`) based on
`RELOCO_TLS_MODEL`:

- Under `RELOCO_TLS_MODEL_PTHREAD`/`RELOCO_TLS_MODEL_OS` (where distinct
  TLS slots are a scarce, backend-limited resource -- e.g.
  `pthread_key_create()`'s `PTHREAD_KEYS_MAX`), it spends exactly **one**
  thread-local, pointer-sized slot for the entire program, shared by every
  `Tag`, backed by `tls_provider<void *, detail::fault_root_tag>`'s
  zero-allocation raw-pointer specialization. That slot holds the head of
  an intrusive, per-thread stack of *every* currently active
  `fault_injector`, across every `Tag`; each records its own `Tag`/
  `Args...` signature as one `reloco::type_id` per type (see [`type_id` /
  `type_id_of<T>()`](#type_id--type_id_oft)) so a fault point can find the
  right one by walking the stack and comparing signatures -- `O(number of
  currently active fault_injectors on this thread)`, trading a small
  linear scan for a constant, program-wide TLS budget. Because the stack
  is shared, *all* `fault_injector`s on a thread -- not just same-`Tag`
  ones -- must be destroyed in strict reverse-construction order.
- Under `RELOCO_TLS_MODEL_THREAD_LOCAL`/`RELOCO_TLS_MODEL_SINGLE` (where a
  TLS slot is just an ordinary `thread_local`/`static` variable, so slots
  are effectively unlimited) it instead spends one such slot **per
  `Tag`**, backed by `tls_provider<void *, Tag>`, each holding its own
  private per-`Tag` stack -- `O(1)` lookup, and only same-`Tag` nesting
  order is constrained.

Either way, the framework never owns the `fault_injector` object its
slot(s) point to, only the caller does. Constructing a `fault_injector`
links it onto its stack; destroying it unlinks itself and restores
whichever `fault_injector` (if any) was active before it, in strict LIFO
order -- so nesting composes exactly like nested `scope_guard`s, and a
`fault_injector` must never be copied, moved, or used as a temporary
(its own address is load-bearing).

Arming is thread-local by construction: a `fault_injector` armed on one
thread has no effect on a fault point reached on another thread. To
inject into a specific worker thread (e.g. one spawned via
`reloco::spawn`), arm the `fault_injector` from inside that thread's own
closure -- this is precisely what makes reproduction deterministic
instead of racing against genuine concurrency.

Under the default shared-stack design (`RELOCO_TLS_MODEL_PTHREAD`/`_OS`),
a mismatched `Args...` for the same `Tag` is safely detected at runtime by
the `type_id` signature check (the fault point simply won't find a
match); under the per-`Tag`-slot design
(`RELOCO_FAULT_INJECTION_UNLIMITED_TLS`), no such check is performed, so
`Tag` must be used with exactly one `Args...` signature throughout the
program. Either way, pick a distinct, single-purpose `Tag` per fault
point -- matching every other reloco `Tag` template parameter's
convention -- and this is never ambiguous in practice.

Under `RELOCO_SHARED`, the shared-stack design is mandatory and its two
non-template root-slot accessors are `RELOCO_API`, defined out of line in
`fault_injection.ipp`: one stack per thread for the whole program, owned
by the `RELOCO_SHARED_BUILD` library. See [Fault
injection](fault-injection.md#shared-library-builds-reloco_shared).

## `fault_injection_patterns.hpp`

`include/reloco/fault_injection_patterns.hpp`

Convenience macros for `fault_injection.hpp`'s most common and more
advanced fault-arming patterns, kept in their own header so
`fault_injection.hpp` itself stays minimal. Built entirely on top of its
public/`detail` API (`RELOCO_FAULT_INJECTOR`, `fault_hook_signature`,
`make_fault_injector`) -- nothing here needs any special access to
`fault_injection.hpp`'s internals.

- `RELOCO_FAULT_MUTATE(var, Tag, Type, ...)` / `RELOCO_FAULT_SET(var, Tag,
  Type, value)` -- mutate (arbitrary body) or unconditionally overwrite a
  single exposed value every time the fault point fires.
- `RELOCO_FAULT_TOGGLE(var, Tag, Type)` / `RELOCO_FAULT_INCREMENT(var,
  Tag, Type, delta)` -- `RELOCO_FAULT_MUTATE` sugar for the two other
  most common bodies: flip a `bool`-like value, or nudge a counter/index
  by a fixed amount.
- `RELOCO_FAULT_SPY(var, Tag, counter)` -- count how many times a fault
  point is reached, without touching any of its arguments.
- `RELOCO_FAULT_FIRE_N(var, Tag, count, ...)` / `RELOCO_FAULT_FIRE_ONCE(
  var, Tag, ...)` -- only actually fire the hook the first @p count
  times (once, for `FIRE_ONCE`); every later hit is a silent no-op.
- `RELOCO_FAULT_SKIP_N(var, Tag, skip, ...)` -- the mirror image of
  `FIRE_N`: silently skip the first @p skip hits, then fire on every hit
  after that, for as long as the injector stays alive.
- `RELOCO_FAULT_NTH(var, Tag, n, ...)` -- fire exactly once, on the
  single, exact @p n'th (1-based) hit, and never before or after.
- `RELOCO_FAULT_EVERY_N(var, Tag, n, ...)` -- fire periodically, once
  every @p n hits, for simulating an intermittent rather than one-shot
  fault.
- `RELOCO_FAULT_WHEN(var, Tag, pred, ...)` -- only fire when a
  caller-supplied predicate (receiving the fault point's own arguments,
  by reference) returns `true`.

```cpp
RELOCO_FAULT_TAG(commit_race_point);
TEST(Commit, SurvivesConcurrentIndexMutation) {
  RELOCO_FAULT_SET(fi, commit_race_point, std::uint64_t, 0xDEADBEEF);
  // ... call producer_commit() and assert on the resulting (mis)behavior ...
}
```

Every macro respects `fault_injection.hpp`'s own `RELOCO_ENABLE_FAULT_
INJECTION` opt-in: with it undefined, the `fault_injector` each ultimately
constructs is the same true no-op it always is. See [Fault
injection](fault-injection.md) for the full guide.

## Lifetime and safety annotation macros

`include/reloco/lifetime.hpp`, `include/reloco/rvalue_safety.hpp`

Compiler-feature-detected macros used throughout the library:
`RELOCO_LIFETIMEBOUND` (Clang `[[clang::lifetimebound]]`),
`RELOCO_OWNER`/`RELOCO_POINTER` (GSL owner/pointer annotations for static
analyzers), `RELOCO_UNSAFE("reason")` (Rust's `unsafe`, on a block or a
function, checked by [reloco-tidy](reloco-tidy.md)), and `RELOCO_BLOCK_RVALUE_ACCESS(Type)` (deletes a container's
rvalue accessors so a borrow can never outlive a temporary). See
[Lifetime safety](lifetime-safety.md).

`include/reloco/detail/compat.hpp` also provides function attributes that
turn off one sanitizer's instrumentation in a single function:
`RELOCO_NO_SANITIZE_ADDRESS` (ASan, HWASan, KASAN, KHWASAN),
`RELOCO_NO_SANITIZE_THREAD`, `RELOCO_NO_SANITIZE_MEMORY` (Clang) and
`RELOCO_NO_SANITIZE_UNDEFINED`. They are for code that must read memory a
sanitizer would flag, such as unused stack when measuring a high-water mark,
or damaged memory in a crash handler. Each expands to nothing where the
compiler lacks the attribute.

## `reloco_config.hpp`

`include/reloco/reloco_config.hpp`

The library-wide user-override mechanism: provide `reloco_user_config.hpp`
through `JPLCZ_RELOCO_PORTING_HEADERS`, which stages it at
`detail/porting/reloco_user_config.hpp`. Its presence automatically overrides
compile-time defaults (e.g. `RELOCO_DEFAULT_ALLOCATOR_CUSTOM`,
assertion-handling behavior) before any other reloco header is processed.
See the header's own documentation for the exact mechanism and its
constraints (why it cannot itself include headers like `allocator.hpp`).
