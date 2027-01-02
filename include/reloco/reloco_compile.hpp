// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file reloco_compile.hpp
 * @brief Umbrella header for the single translation unit that builds a
 * RELOCO_SHARED library (see reloco/reloco_extern.hpp for
 * RELOCO_SHARED/RELOCO_SHARED_BUILD/RELOCO_TYPE_INSTANCE, and reloco/
 * detail/compat.hpp for RELOCO_API/RELOCO_SHARED_PROVIDE_DEFINITIONS).
 *
 * Two independent things happen here:
 *
 * - Reloco's own char-based string aliases (`reloco::string`, `reloco::
 *   sso_string`, `reloco::string_view` -- see string.hpp/sso_string.hpp/
 *   string_view.hpp), which nearly every consumer of reloco ends up using
 *   regardless of which application types it also stores, get a
 *   `RELOCO_TYPE_INSTANCE` here as a convenience -- still entirely
 *   opt-in, since it only has any effect when RELOCO_SHARED/
 *   RELOCO_SHARED_BUILD are defined.
 * - Reloco's non-template concrete backends (`mutex`/`recursive_mutex`/
 *   `shared_mutex`/`condition_variable`/`error_checking_mutex` in
 *   mutex.hpp; `allocator_traits<heap_allocator_tag>` in
 *   heap_allocator.hpp; `allocator_traits<stack_allocator_tag>` in
 *   stack_allocator.hpp; `arena_allocator_context` in
 *   arena_allocator.hpp; `tlsf_allocator_context` in
 *   tlsf_allocator.hpp; `reloco_global_alloc::default_allocator()` in
 *   default_allocator.hpp) are `RELOCO_API`-guarded (see each header):
 *   simply including them here, with RELOCO_SHARED_BUILD defined, is what
 *   causes their (non-template, so RELOCO_TYPE_INSTANCE does not apply)
 *   definitions to be emitted into this translation unit/the resulting
 *   shared library, instead of duplicated inline into every consumer TU.
 * - Process-wide state that must be one object per program: the
 *   masking/tamper cookies (masked_byte_region.hpp, masked_pointer.hpp,
 *   tamper.hpp) and tls_slot_vector.hpp's slot table and hosted per-thread
 *   pointer, all behind `RELOCO_API` accessors.
 * - `thread` (thread.hpp) and park.hpp's `detail::current_thread_parker()`
 *   (park.ipp) are `RELOCO_API`-guarded the same way; the latter keeps the
 *   per-thread parker slot here, so every module parks and unparks through
 *   one parker per thread.
 * - The codecs' bodies (`base64.ipp`, `deflate.ipp`, `inflate.ipp`, `lz4.ipp`) are `RELOCO_API` functions too:
 * including base64.hpp, inflate.hpp and lz4.hpp here emits them once, into the library. So are the CBOR/JSON readers,
 * writers and `json` value (`cbor.ipp`, `json_stream.ipp`, `json.ipp`); their float conversions stay inline in the
 * headers, so `RELOCO_ENABLE_FLOAT` is chosen by each consumer, not by the library build.
 * - When `RELOCO_ENABLE_FAULT_INJECTION` is defined, fault_injection.hpp's
 *   shared-stack root accessors (`detail::fault_root_head()`/
 *   `detail::fault_root_set_head()`, see fault_injection.ipp) are emitted
 *   here the same way, so every module of the program shares the one
 *   per-thread fault-injector stack this library owns. Without
 *   `RELOCO_ENABLE_FAULT_INJECTION`, including fault_injection.hpp here
 *   emits nothing.
 *
 * The `wchar_t`-based string counterparts (`reloco::wstring`, `reloco::
 * wsso_string`, `reloco::wstring_view`) are deliberately **not** included
 * here: they are far less commonly used than the `char` aliases, and
 * always paying for their instantiation in every RELOCO_SHARED build would
 * needlessly grow the shared library for applications that never touch
 * them. An application that does use the wide aliases must add its own
 * `RELOCO_TYPE_INSTANCE(reloco::wstring)` (and/or `wsso_string`/
 * `wstring_view`) to its own instance-list header (see
 * reloco/reloco_extern.hpp), exactly as for any other application-supplied
 * type this header does not already cover.
 *
 * `error_std.hpp` (the `std::error_code`/`std::error_condition` bridge --
 * see error_std.ipp) is also deliberately **not** included here, even
 * though it is otherwise `RELOCO_API`-guarded like the headers above: its
 * `message()` allocates a `std::string`, and this umbrella must not pull
 * in std-allocating (or throwing) machinery by default. An application
 * that uses the `std::error_code` bridge must explicitly
 * `#include <reloco/error_std.hpp>` alongside this header in its
 * RELOCO_SHARED_BUILD translation unit.
 *
 * Everything else an application stores/passes through a reloco
 * container/wrapper (`reloco::vector<MyType>`, `reloco::optional<MyType>`,
 * `reloco::flat_map<K, V>`, ...) is the application's own responsibility to
 * list via RELOCO_TYPE_INSTANCE in its own header, included alongside this
 * one from both the RELOCO_SHARED_BUILD translation unit and every
 * ordinary RELOCO_SHARED consumer.
 *
 * Usage:
 *
 *   // reloco_shared_lib.cpp -- the one .cpp file, built `-shared`
 *   #define RELOCO_SHARED
 *   #define RELOCO_SHARED_BUILD
 *   #include <reloco/reloco_compile.hpp>
 *   #include "myapp_type_instances.hpp"  // your own RELOCO_TYPE_INSTANCE(...) list
 *
 * Requires RELOCO_SHARED_BUILD (and, transitively, RELOCO_SHARED) to
 * already be defined before this header is included -- including it in an
 * ordinary header-only or RELOCO_SHARED-consumer build is almost certainly
 * a mistake (it would needlessly drag in string.hpp/sso_string.hpp/
 * string_view.hpp and their `extern template` declarations even for a
 * consumer that never uses them), so it is rejected at compile time
 * instead.
 */

#if !defined(RELOCO_SHARED_BUILD)
#error                                                                                                                 \
    "reloco_compile.hpp is only meant for the translation unit that builds a RELOCO_SHARED library -- define RELOCO_SHARED and RELOCO_SHARED_BUILD before including it (see reloco/reloco_extern.hpp)"
#endif

#include "reloco_extern.hpp"

#include "span.hpp"
#include "string_view.hpp"

// char-based only -- see this file's doc comment for why the wchar_t
// aliases (wstring/wsso_string/wstring_view) are deliberately excluded.
//
// The underlying class template (basic_string<char>, not the string
// alias) must be named here: `template class`/`extern template class`
// (see RELOCO_TYPE_INSTANCE) is only valid for a genuine class template
// specialization, not a typedef-name -- see reloco/reloco_extern.hpp's
// doc comment for the same caveat applied to your own instance lists.
//
// Order matters here: basic_string_view<char> must be instantiated
// first. basic_string<char>/basic_sso_string<char> both convert to/compare
// against basic_string_view<char> internally, so explicitly instantiating
// either of them first implicitly instantiates basic_string_view<char> as
// a side effect -- and GCC/Clang then ignore the `visibility`/`dllexport`
// attribute on this macro's own later explicit instantiation of it,
// because the type was already (implicitly) instantiated/defined earlier
// in this translation unit ([-Wattributes] "type attributes ignored after
// type is already defined").
RELOCO_TYPE_INSTANCE(reloco::basic_string_view<char>);

// Only now include the string headers: their inline code instantiates basic_string_view<char>, which must not
// happen before the instantiation above.
#include "sso_string.hpp"
#include "string.hpp"

RELOCO_TYPE_INSTANCE(reloco::basic_string<char>);
RELOCO_TYPE_INSTANCE(reloco::basic_sso_string<char>);

// Non-template, RELOCO_API-guarded concrete backends -- merely including
// each header here (with RELOCO_SHARED_BUILD defined) causes its
// definitions to be emitted into this translation unit rather than
// duplicated inline into every consumer TU. error_std.hpp is deliberately
// NOT included here -- see this file's doc comment.
#include "arena_allocator.hpp"
#include "audio.hpp"
#include "base64.hpp"
#include "bpf.hpp"
#include "brotli.hpp"
#include "bytes.hpp"
#include "cbor.hpp"
#include "civil_time.hpp"
#include "cms.hpp"
#include "default_allocator.hpp"
#include "deflate.hpp"
#include "detail/document_tree.hpp"
#include "detail/rbtree_base.hpp"
#include "detail/tree_base.hpp"
#include "error.hpp"
#include "fault_injection.hpp"
#include "flac.hpp"
#include "heap_allocator.hpp"
#include "hpack.hpp"
#include "http.hpp"
#include "http2.hpp"
#include "inflate.hpp"
#include "io/child.hpp"
#include "io/file.hpp"
#include "io/file_watch.hpp"
#include "io/handle_wait.hpp"
#include "io/iocp_platform.hpp"
#include "io/posix.hpp"
#include "io/signals.hpp"
#include "io/uring_files.hpp"
#include "io/uring_platform.hpp"
#include "io/uring_stream.hpp"
#include "jpeg.hpp"
#include "json.hpp"
#include "json_pointer.hpp"
#include "json_stream.hpp"
#include "lz4.hpp"
#include "masked_byte_region.hpp"
#include "masked_pointer.hpp"
#include "msgpack.hpp"
#include "mutex.hpp"
#include "park.hpp"
#include "qpack.hpp"
#include "ring_buffer.hpp"
#include "stack_allocator.hpp"
#include "tamper.hpp"
#include "test.hpp"
#include "test_cases.hpp"
#include "test_fault_plan.hpp"
#include "test_faults.hpp"
#include "test_files.hpp"
#include "test_junit.hpp"
#include "test_main.hpp"
#include "test_negative.hpp"
#include "test_process.hpp"
#include "test_random.hpp"
#include "test_runner.hpp"
#include "thread.hpp"
#include "tls_slot_vector.hpp"
#include "tlsf_allocator.hpp"
#include "toml.hpp"
#include "url.hpp"
#include "wav.hpp"
#include "websocket.hpp"
#include "x509.hpp"
#include "xz.hpp"
#include "yaml.hpp"
#include "zstd.hpp"
#include "zstd_compress.hpp"
