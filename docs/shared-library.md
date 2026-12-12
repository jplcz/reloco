<!--
SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>

SPDX-License-Identifier: BSD-2-Clause
-->

# Shared-library deployments and code size

`jplcz_reloco` is header-only: every translation unit (and, critically,
every shared object) that `#include`s a reloco header and names a given
class-template instantiation (`reloco::vector<MyType>`,
`reloco::optional<int>`, `reloco::flat_map<K, V>`, reloco's own
`basic_string<char>`, ...) gets its own copy of every member function of
that instantiation it actually uses. For a single executable or a single
`.so`, the linker already deduplicates that down to one copy of each. In a
**multi-`.so` deployment** -- one main application plus several
independently-built plugin/feature `.so`'s that each `#include` reloco and
use the same concrete types -- that deduplication only happens *within*
one `.so`'s link step, never *across* separate `-shared` invocations, so
every shared object pays for its own copy of the same code.

This guide covers `RELOCO_SHARED`/`RELOCO_SHARED_BUILD` and
`RELOCO_TYPE_INSTANCE(Type)`, the mechanism reloco provides to fix that. It
is entirely opt-in: a plain header-only build (the default) is completely
unaffected.

## How reloco's situation differs from `jplcz_microfmt`'s

`jplcz_microfmt` splits its own mechanism into two parts: one
(`MICROFMT_SHARED`/`MICROFMT_SHARED_BUILD` alone) for microfmt's own
*concrete* built-in formatters (`formatter<std::error_code>`,
`format_hexdump`, ...), and a second (`MICROFMT_FORMATTER_INSTANCE`) for
formatters that are themselves templated over an application-supplied
type, since microfmt cannot pre-migrate those ahead of time.

reloco mirrors both parts, in the same order below:

- **Part 1 -- reloco's own non-template concrete backends**
  (`RELOCO_API`/`RELOCO_SHARED_PROVIDE_DEFINITIONS`, see below): the mutex
  backends (`mutex.hpp`), the heap/stack allocator backends
  (`heap_allocator.hpp`/`stack_allocator.hpp`), the default allocator hook
  (`default_allocator.hpp`), and the `std::error_code` bridge
  (`error_std.hpp`, opt-in -- see below) are ordinary, non-template
  classes/functions, migrated the same way microfmt migrates its own
  built-in formatters.
- **Part 2 -- `RELOCO_TYPE_INSTANCE`**: everything else in reloco is a
  template over an application-supplied type (or over `CharT` for
  `reloco::string`/`reloco::sso_string`/`reloco::string_view`), which
  reloco cannot pre-migrate ahead of time -- generalized from
  microfmt's "formatters" to *any* reloco class template your application
  instantiates. `RELOCO_TYPE_INSTANCE` is deliberately close to
  `MICROFMT_FORMATTER_INSTANCE` in shape, because the same duplication
  problem, and the same opt-in fix, applies.

## Part 1: `RELOCO_API` and reloco's own concrete backends

`<reloco/detail/compat.hpp>`'s `RELOCO_API` macro mirrors microfmt's
`MICROFMT_API` exactly, and gates every non-trivial member function
definition of reloco's built-in, non-template concrete backends:

| Translation unit defines...          | `RELOCO_API` expands to                               | `RELOCO_SHARED_PROVIDE_DEFINITIONS` |
|----------------------------------------|--------------------------------------------------------|---------------------------------------|
| neither (plain header-only build)      | `inline`                                                | `1` (bodies compiled inline, as usual) |
| `RELOCO_SHARED_BUILD` (the build TU)    | export attribute (`__declspec(dllexport)`/visibility)  | `1` (bodies compiled once, exported)  |
| `RELOCO_SHARED` only (a consumer)       | import attribute (`__declspec(dllimport)`) or nothing  | `0` (bodies not compiled -- declaration only) |

Each migrated header keeps its class/function *declarations* unconditional
(so the public API and its documentation are identical in every mode), and
guards its out-of-line bodies (kept in a sibling `.ipp` file, `#include`d
from inside the header itself) behind
`#if RELOCO_SHARED_PROVIDE_DEFINITIONS`. Only genuinely non-trivial bodies
(real syscalls, loops, branches) are migrated this way; trivial one-line
getters and `constexpr` trivial constructors are left `inline` in every
mode, exactly like microfmt's own `bitfield.hpp`/`bitfield.ipp` precedent.

The migrated headers are: `mutex.hpp` (`mutex`/`recursive_mutex`/
`shared_mutex`/`condition_variable`/`error_checking_mutex`, for whichever
backend -- `RELOCO_MUTEX_BACKEND_PTHREAD` or `RELOCO_MUTEX_BACKEND_STD` --
is active), `heap_allocator.hpp`/`stack_allocator.hpp`
(`allocator_traits<heap_allocator_tag>`/`allocator_traits<stack_allocator_tag>`),
`default_allocator.hpp` (`reloco_global_alloc::default_allocator()`),
`fault_injection.hpp` (the shared-stack root-slot accessors, only when
`RELOCO_ENABLE_FAULT_INJECTION` is defined -- see
[fault injection](fault-injection.md#shared-library-builds-reloco_shared)), and
`error_std.hpp` (`detail::error_category_impl` and the
`std::error_code`/`std::error_condition` bridge functions).

As with Part 2, this is entirely transparent to ordinary header-only
consumers: none of it does anything unless `RELOCO_SHARED` is defined.

### `reloco_compile.hpp`'s Part 1 coverage, and why `error_std.hpp` is excluded

`<reloco/reloco_compile.hpp>` (see the next section for its Part 2
coverage) also `#include`s `mutex.hpp`, `heap_allocator.hpp`,
`stack_allocator.hpp`, `default_allocator.hpp`, and `fault_injection.hpp`
(which emits nothing unless `RELOCO_ENABLE_FAULT_INJECTION` is defined), so
simply including the umbrella from your `RELOCO_SHARED_BUILD` translation
unit is enough to get all of them migrated for free.

**`error_std.hpp` is deliberately not included**, even though it is
`RELOCO_API`-guarded the same way: its `message()` returns a `std::string`
(a heap allocation), and this umbrella must never pull in std-allocating
or throwing machinery by default. If your application uses the
`std::error_code` bridge, `#include <reloco/error_std.hpp>` explicitly
alongside `reloco_compile.hpp` in your `RELOCO_SHARED_BUILD` translation
unit:

```cpp
// reloco_shared_lib.cpp
#define RELOCO_SHARED
#define RELOCO_SHARED_BUILD
#include <reloco/reloco_compile.hpp>
#include <reloco/error_std.hpp>   // opt-in: std::error_code bridge
#include "myapp_type_instances.hpp"
```

## Part 2: `RELOCO_TYPE_INSTANCE(Type)`

`<reloco/reloco_extern.hpp>`'s `RELOCO_TYPE_INSTANCE(Type)` macro is a
thin, opt-in wrapper around ordinary C++ explicit template instantiation.
It expands differently depending on which of
`RELOCO_SHARED`/`RELOCO_SHARED_BUILD` are defined in the translation unit
that uses it:

| Translation unit defines...            | Expands to                                              |
|-----------------------------------------|----------------------------------------------------------|
| neither (plain header-only build)       | nothing (a no-op)                                        |
| `RELOCO_SHARED` only (a consumer)       | `extern template class` **declaration** for that `Type`  |
| `RELOCO_SHARED_BUILD` (the build TU)    | explicit instantiation **definition** for that `Type`     |

This is exactly the same macro invocation in both places -- what changes
is only which macros are defined in that particular `.cpp` file, so you
write the list of types **once**, in one shared header, and include it
from both sides.

### Step-by-step

1. **Pick your shared "instance list" header.** This is application code,
   not reloco code -- create e.g. `myapp_type_instances.hpp`:

   ```cpp
   // myapp_type_instances.hpp
   #pragma once
   #include <reloco/reloco_extern.hpp>
   #include <reloco/vector.hpp>
   #include <reloco/optional.hpp>
   #include <reloco/flat_map.hpp>
   #include "my_types.hpp"

   // List every concrete class-template instantiation your application
   // actually uses and wants deduplicated across shared objects. Types
   // with commas (e.g. reloco::flat_map<int, int>) work fine -- the macro
   // is variadic.
   RELOCO_TYPE_INSTANCE(reloco::vector<MyType>);
   RELOCO_TYPE_INSTANCE(reloco::optional<int>);
   RELOCO_TYPE_INSTANCE(reloco::flat_map<int, MyType>);
   ```

2. **Include it from your `RELOCO_SHARED_BUILD` translation unit**
   (typically alongside `reloco_compile.hpp`, see below):

   ```cpp
   // reloco_shared_lib.cpp
   #define RELOCO_SHARED
   #define RELOCO_SHARED_BUILD
   #include <reloco/reloco_compile.hpp>
   #include "myapp_type_instances.hpp"
   ```

   This is what actually generates every listed `Type`'s member function
   bodies, exported once from `libreloco_shared.so`.

3. **Include the same header from every consumer translation unit** that
   uses one of those types:

   ```cpp
   // my_plugin.cpp
   #define RELOCO_SHARED
   #include <reloco/vector.hpp>
   #include "myapp_type_instances.hpp"

   void process(reloco::vector<MyType> &items) { /* ... */ }
   ```

   The `extern template class` declaration suppresses this translation
   unit's own local instantiation of `reloco::vector<MyType>` and binds
   the call to `libreloco_shared.so`'s copy instead.

4. **Link every consumer against the shared library** built in step 2.

CMake sketch, using the `jplcz_reloco::reloco-shared`/`jplcz_reloco::
reloco-shared-export` INTERFACE targets reloco's own `CMakeLists.txt`
provides (they only forward the `RELOCO_SHARED`/`RELOCO_SHARED_BUILD`
compile definitions above -- reloco is header-only and does not build or
export an actual shared object for you; `reloco_shared` below is *your*
`SHARED` library target, built from your own `RELOCO_SHARED_BUILD`
translation unit):

```cmake
add_library(reloco_shared SHARED reloco_shared_lib.cpp)
target_link_libraries(reloco_shared PUBLIC jplcz_reloco::reloco-shared-export)

add_library(my_plugin SHARED my_plugin.cpp)
target_link_libraries(my_plugin PRIVATE reloco_shared jplcz_reloco::reloco-shared)
```

### `reloco_compile.hpp`'s Part 2 coverage: reloco's own char-based string aliases

`<reloco/reloco_compile.hpp>` is a small umbrella for the
`RELOCO_SHARED_BUILD` translation unit that pre-declares
`RELOCO_TYPE_INSTANCE` for the three reloco-owned types nearly every
consumer ends up using regardless of its own application types:
`basic_string<char>`, `basic_sso_string<char>`, and
`basic_string_view<char>` (i.e. the underlying templates behind the
`reloco::string`/`reloco::sso_string`/`reloco::string_view` aliases).
Include it instead of hand-writing those three yourself:

```cpp
// reloco_shared_lib.cpp
#define RELOCO_SHARED
#define RELOCO_SHARED_BUILD
#include <reloco/reloco_compile.hpp>       // string / sso_string / string_view (char)
#include "myapp_type_instances.hpp"        // your own types
```

Ordinary consumer translation units do not need to include it (it errors
out if included without `RELOCO_SHARED_BUILD` defined, precisely to avoid
an ordinary consumer needlessly pulling in `string.hpp`/`sso_string.hpp`/
`string_view.hpp`); they only need `RELOCO_SHARED` and whichever
`reloco/*.hpp` headers they actually use, exactly as in a normal
header-only build.

**`wchar_t` is deliberately excluded.** `reloco::wstring`/
`reloco::wsso_string`/`reloco::wstring_view` (the `basic_string<wchar_t>`/
`basic_sso_string<wchar_t>`/`basic_string_view<wchar_t>` aliases) are far
less commonly used than their `char` counterparts, and unconditionally
instantiating them in every `RELOCO_SHARED` build would grow the shared
library for applications that never touch wide strings at all. If your
application does use them, add your own instance:

```cpp
RELOCO_TYPE_INSTANCE(reloco::basic_string<wchar_t>);
```

to your own instance-list header, exactly as for any other type
`reloco_compile.hpp` does not already cover.

### A typedef/alias caveat

`RELOCO_TYPE_INSTANCE(Type)` requires `Type` to name the class template
specialization itself, not a typedef-name over it: `template class`/
`extern template class` are rejected by the standard when applied to a
typedef-name. This is why `reloco_compile.hpp` instantiates
`reloco::basic_string<char>`, not `reloco::string` -- if you name one of
reloco's own aliased types yourself, use the underlying template the same
way. Application-defined class templates you name directly
(`reloco::vector<MyType>`, `reloco::optional<MyType>`, ...) are unaffected;
this only matters when the *outermost* name is itself a typedef/alias
rather than the template-id.

### Member function templates are not covered

Explicit instantiation of a class template does not instantiate member
function *templates* -- e.g. a `vector<T>::try_emplace_back<Args...>()`
call with a distinct `Args...` pack still gets its own per-translation-unit
copy regardless of `RELOCO_TYPE_INSTANCE`. This is an ordinary,
unavoidable consequence of C++'s explicit instantiation rules, not a
reloco limitation, and matches what `extern template` can and cannot do
for any C++ class template.

### Keeping the two sides in sync

Because the instance list is application-authored (not generated), a
mismatch is possible if you edit it carelessly -- e.g. a type used
somewhere but never listed, or listed in the build TU but a consumer
including a different, out-of-date copy of the header. Both failure modes
surface as an ordinary linker "undefined reference" error at link time,
not a silent miscompile or runtime bug -- exactly the same failure mode as
forgetting to link against the library at all. Using one single, shared
header for both sides (as shown above) is the simplest way to avoid this:
there is only one list to keep correct.

## Part 3: one thread-local or per-CPU slot across shared objects

Parts 1 and 2 give *functions* and *class instantiations* one owner. A
`tls_provider<T, Tag>` or `per_cpu_provider<T, Tag>` slot needs the same
for its *state*: it lives in class-template statics, so under
`-fvisibility=hidden` every shared object that touches it gets its own
copy (and, under `RELOCO_TLS_MODEL_PTHREAD`, its own `pthread_key_t`). A
value set in one module is then invisible in another. Exporting the
template does not help when `Tag` is hidden.

`RELOCO_TLS_DECLARE(T, Tag)`/`RELOCO_TLS_DEFINE(T, Tag)` (tls_provider.hpp)
and `RELOCO_PER_CPU_DECLARE(T, Tag)`/`RELOCO_PER_CPU_DEFINE(T, Tag)`
(per_cpu_provider.hpp) give a slot one owning module. They work in any
build, not only under `RELOCO_SHARED`, so a library that is otherwise
header-only can still own its slots:

```cpp
// mylib/slots.hpp: every module that uses the slot, and its owner.
#include <reloco/tls_provider.hpp>
namespace mylib { struct request_ctx; struct request_ctx_tag {}; }
RELOCO_TLS_DECLARE(mylib::request_ctx *, mylib::request_ctx_tag);

// mylib/slots.cpp: exactly one translation unit of the owning module.
#include "mylib/slots.hpp"
RELOCO_TLS_DEFINE(mylib::request_ctx *, mylib::request_ctx_tag);
```

- The declaration is an `extern template` with default visibility of
  every class template that holds the slot's state; the definition is the
  explicit instantiation. A module that sees the declaration but is not
  linked against the owner fails to link rather than silently getting its
  own slot.
- Put the declaration right after `Tag`, in its header, so no translation
  unit uses the slot without seeing it. Even a call in an inline function
  body above the declaration is a use. If the declaration comes too late,
  GCC only warns "type attributes ignored after type is already defined"
  and the owner's definition stays hidden; treat that warning as an error.
  Both macros go at global scope (or inside `namespace reloco`) and take a
  trailing `;` at the call site. The
  definition `static_assert`s that the declaration came first.
- Only the declaration carries the visibility attribute. GCC rejects one on
  an explicit instantiation that follows a declaration, and the definition
  inherits it anyway (see `detail/slot_instance.hpp`).
- The built-in providers reach their state only through an out-of-line
  `slot()` member, so non-owning modules call the owner's code and never
  inline a direct access. GCC miscompiles an inlined access to an
  `extern template` `thread_local` as a call through a null TLS-init
  reference.
- A `RELOCO_TLS_MODEL_OS`/`RELOCO_PER_CPU_MODEL_OS` port may define
  `RELOCO_TLS_MODEL_OS_DECLARE`/`_DEFINE` or
  `RELOCO_PER_CPU_MODEL_OS_DECLARE`/`_DEFINE` to replace the expansion
  entirely, for example to emit a kernel control block, a linker-section
  marker or a `SYSINIT` per slot.
- Windows: use the `_API` forms (`RELOCO_TLS_DECLARE_API(api, T, Tag)`,
  `RELOCO_PER_CPU_DECLARE_API`, `RELOCO_SINGLETON_DECLARE_API`, ... and
  their `_DEFINE_API` counterparts), passing your library's
  `dllexport`/`dllimport` switch as `api`. They export only each slot's
  out-of-line accessor. On ELF they ignore `api`, so portable code can use
  them everywhere; the plain forms stay no-ops on Windows. Verified with
  MinGW-w64 GCC under Wine; MSVC and clang-cl are not verified.

The same pairs cover `fallible_singleton<T>`/`atomic_fallible_singleton<T>`
(`RELOCO_SINGLETON_DECLARE`, `RELOCO_ATOMIC_SINGLETON_DECLARE`) and
`tls_slot_index<T, Tag>` (`RELOCO_TLS_SLOT_INDEX_DECLARE`). reloco's own
process-wide state needs no macro. The masking and tamper cookies, the
`tls_slot_vector` slot table and its hosted thread pointer, and park.hpp's
per-thread parker all sit behind `RELOCO_API` functions in `.ipp` files, so
under `RELOCO_SHARED` the `reloco_compile.hpp` translation unit owns them.
Unlike symbol merging, that holds on Windows, with `-Bsymbolic`, and for
plugins loaded with `dlopen(RTLD_LOCAL)`. In a header-only build shared by
several shared objects, the same classes still fall back to `RELOCO_EXPORT`
merging under `RELOCO_ENABLE_EXPORT` (ELF only). A `RELOCO_SHARED` module that parks or
unparks therefore needs the `RELOCO_SHARED_BUILD` translation unit linked
in, just as it already does for `thread::try_spawn`.

## Configuration must match: the link-time check

Some configuration macros change object layout without changing any mangled
name. A consumer built with one value and the reloco shared library built with
another would link and then corrupt memory. With `RELOCO_ENABLE_ABI_CHECK`
set to 1 under `RELOCO_SHARED` (`detail/abi_check.hpp`), each of them is
turned into a link error instead:

| Setting | Marker the library exports |
|---|---|
| `RELOCO_SSO_STRING_CAPACITY` | `reloco_abi_sso_string_capacity_<N>` |
| `RELOCO_TLS_MAX_SLOTS` | `reloco_abi_tls_max_slots_<N>` |
| mutex backend | `reloco_abi_mutex_backend_{pthread,std,custom}` |
| thread backend | `reloco_abi_thread_backend_{pthread,std,custom}` |
| `RELOCO_ENABLE_FAULT_INJECTION` | `reloco_abi_fault_injection` |
| `RELOCO_TYPE_ID_BY_NAME` | `reloco_abi_type_id_by_name_{0,1}` |

The `RELOCO_SHARED_BUILD` translation unit defines the marker for its own
configuration. Each consumer translation unit that includes the matching
header references the marker for its configuration. A mismatch fails at link
time (`undefined reference to reloco_abi_sso_string_capacity_23`) or, for a
plugin, at load time (`undefined symbol: ...`), naming the setting that
differs. Set the same values everywhere, typically as `PUBLIC` compile
definitions on the target that builds reloco.

The check is off by default. Its markers are exported symbols, so they become
part of the shared library's interface: a library built with the check cannot
serve consumers built without it, and the other way round, which breaks
distributions that build packages separately. Turn it on in
`reloco_user_config.hpp` (or with `-D`) for the library and every consumer
alike when you control the whole build.

The TLS and per-CPU models and the futex backend may differ between modules,
so they have no marker. Header-only builds compile reloco into every module,
so they have no markers either.

## Unloading modules

reloco never unregisters a thread-exit destructor. A `RELOCO_TLS_MODEL_PTHREAD`
slot's key is never deleted, and a `tls_slot_index`/`tls_local_slots` slot's
destroy function stays in the process-wide slot table. Both are code in the
module that registered them. Unloading that module (`dlclose`,
`FreeLibrary`) while any thread may still exit would make that thread call
into unmapped memory.

Keeping such a module loaded is the caller's responsibility. On ELF systems,
link it with `-Wl,-z,nodelete` or load it with `RTLD_NODELETE`. On Windows,
pin it with `GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN, ...)` or never
call `FreeLibrary` on it. Modules that use only `RELOCO_TLS_MODEL_THREAD_LOCAL`
slots and none of the slot-table facilities unload normally, because the C++
runtime handles `thread_local` destructors.

## Testing a shared build

`tests/shared_objects/` builds the layout this page describes out of real
shared libraries: a core library that is the `RELOCO_SHARED_BUILD`
translation unit and owns a set of `*_DECLARE_API` slots and singletons, two
plugin libraries, and a test program. All four are compiled with
`-fvisibility=hidden -fvisibility-inlines-hidden`. Each test writes state
through one module and reads it through another: TLS and per-CPU slots,
both singletons, a `tls_slot_index` and the slot table, a masked pointer,
park/unpark, and a fault point armed in the program and fired in a plugin.
CMake adds it once per TLS model (`jplcz_reloco_shared_objects_*_tests`).

`scripts/check-windows-dlls.sh` cross-compiles the same tests with
MinGW-w64 into DLLs and runs them under Wine.

## `type_id` across modules

`type_id` identity is the address of `type_id_tag<T>::tag`. On ELF,
`RELOCO_EXPORT` (forced on under `RELOCO_SHARED`) lets the dynamic linker
merge that symbol into one per process, for any `T` with default visibility
or a `RELOCO_TYPE_ID_NAME` registration. Some boundaries never merge it:
every Windows DLL, `-Bsymbolic` links, and plugins `dlopen`ed with
`RTLD_LOCAL`. For those, `RELOCO_TYPE_ID_BY_NAME` makes a registered name
part of the identity, so two modules' copies of a registered `T` compare
equal, hash equally and order consistently. Qualified and pointer forms of a
registered type (`const T`, `T &`, `T &&`, `T *`, and chains such as
`const T *&`) derive their identity from it: the registered name plus the
exact qualifier chain, so `T &` matches `T &` in another module but never
`const T &` or `T`. A fault point whose arguments are references to a
registered class therefore matches across DLLs too. It is always on for
Windows and opt-in elsewhere (`reloco_user_config.hpp`). Register every type whose
`type_id` crosses such a boundary, such as fault-point `Tag`s and
`any`-stored types, under a process-wide unique name.

## See also

- [`reloco/detail/compat.hpp`](../include/reloco/detail/compat.hpp) --
  `RELOCO_API`/`RELOCO_API_CONSTEXPR`/`RELOCO_SHARED_PROVIDE_DEFINITIONS`'s
  definitions (Part 1).
- [`reloco/reloco_extern.hpp`](../include/reloco/reloco_extern.hpp) --
  `RELOCO_TYPE_INSTANCE`'s full doc comment and implementation (Part 2).
- [`reloco/reloco_compile.hpp`](../include/reloco/reloco_compile.hpp) --
  the umbrella header covering both reloco's own concrete backends (Part
  1) and its char-based string aliases (Part 2).
- [`reloco/reloco_config.hpp`](../include/reloco/reloco_config.hpp) --
  `RELOCO_SHARED`/`RELOCO_SHARED_BUILD`'s customization-point summary.
- [`CMakeLists.txt`](../CMakeLists.txt) -- the `jplcz_reloco::
  reloco-shared`/`jplcz_reloco::reloco-shared-export` INTERFACE targets
  (`RELOCO_SHARED`/`RELOCO_SHARED_BUILD` forwarders, respectively) used in
  the CMake sketch above.
- [`jplcz_microfmt`'s shared-library guide](https://github.com/jplcz/microfmt/blob/main/docs/shared-library.md)
  -- the sibling mechanism this one mirrors, including
  `tools/codesize/testbed/` measurements of the underlying cross-`.so`
  duplication problem.
