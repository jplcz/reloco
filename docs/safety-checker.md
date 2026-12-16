<!--
SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>

SPDX-License-Identifier: BSD-2-Clause
-->

# reloco-tidy: the safety checker

`reloco-tidy` is a clang-tidy plugin (`tools/tidy`) that enforces reloco's safe-coding
rules on the AST, so derived projects (`structo`, `microfmt`, your own firmware) get the
same guarantees reloco's own headers are written to. It complements, and does not replace,
Clang's `-Wlifetime-safety*`, `-Wdangling-gsl` and `-Wunsafe-buffer-usage`.

## Motivation

The author got fed up with how trivially easy it is to write undefined behavior or otherwise
unsafe code in C and C++: dangling views, uninitialized locals, raw pointers and C arrays that
lose their bounds, silent copies, aliasing mutation. None of it needs a warning to compile. The
checker turns those habits into diagnostics, and every opt-out into a visible, greppable marker
(`NOLINT`, `RELOCO_BEGIN_UNSAFE_CODE`, `RELOCO_BORROW_EXEMPT`) that a reviewer can question.

<img src="trollface.png" alt="Trollface" width="128">

Tests, examples, demos, benchmarks, build trees and third-party code are exempt by default;
library headers and implementations must pass.

## Building and running

```bash
# The newest /usr/lib/llvm-N with clang-tidy headers is chosen automatically (30 down to 19).
# Override with -DRELOCO_TIDY_LLVM_VERSION=24 or -DRELOCO_TIDY_LLVM_ROOT=/path/to/llvm.
cmake -S tools/tidy -B build-tidy -G Ninja -DCMAKE_BUILD_TYPE=Release
ninja -C build-tidy

# The plugin must match the major version of the clang-tidy executable that loads it.
clang-tidy-24 --load=build-tidy/libreloco-tidy.so --checks='-*,reloco-*' \
    -p build src/foo.cpp
```

**Supported LLVM versions.** Verified (plugin builds and every fixture passes): 20, 21, 22, 24.
LLVM 19 builds and passes all fixtures except `reloco-ns-pointer` and `reloco-static-string`:
those read `annotate_type` payloads from types, which the LLVM 19 API does not expose, so on 19
they treat every type as unannotated (and `reloco-no-raw-pointer` may report extra findings for
`RELOCO_STATIC_STR`-style types). Use 20 or newer for full coverage. LLVM 18 and older are not supported.

Fixture tests: `ctest` target `reloco_tidy_fixtures`, or directly
`python3 tools/tidy/test/run_tests.py --clang-tidy <exe> --plugin <so> --include include`.
Fixtures use `// expect: <check>` on the offending line.
A fixture with a file of the same name in `tools/tidy/test/fixed/` also has its fix-its applied to a
scratch copy and compared with that golden. Add `--bless` to create the golden for a fixture whose
fix-its change the file (review the diff before keeping it).

## Using the checker in your IDE

Every IDE below ends up running the same `clang-tidy` with the same plugin, so first make
that work from a terminal, then point the IDE at it. Two prerequisites for all of them:

1. A `compile_commands.json` (`cmake -DCMAKE_EXPORT_COMPILE_COMMANDS=ON`, or Meson/Bear).
2. A project-root `.clang-tidy` that enables the checks. IDEs read it automatically, so the
   per-IDE settings stay minimal. Plugins are not loadable from `.clang-tidy`; the `--load`
   flag has to come from the IDE or wrapper (shown below).

```yaml
# .clang-tidy (project root)
# Enable only reloco's checks; add your own groups after them.
Checks: '-*,reloco-*'
# Make findings errors in CI; leave empty to keep them warnings in the editor.
WarningsAsErrors: ''
# Only report diagnostics from your own headers, not system/3rd-party ones.
HeaderFilterRegex: '^(?!.*(/_deps/|/third_party/)).*'
CheckOptions:
  # Opt-in mode for derived projects: check only RELOCO_BEGIN/END_SAFE_CODE regions.
  # SafeCodeMode is a per-check option; repeat it for every reloco check you enable
  # (or use 'all', the default, to check everything outside the exempt paths).
  - key: reloco-no-raw-pointer.SafeCodeMode
    value: opt-in
  - key: reloco-borrow-check.SafeCodeMode
    value: opt-in
```

Because the plugin cannot be loaded from `.clang-tidy`, the simplest portable approach is a
wrapper script that every IDE can call in place of `clang-tidy`.
This repository ships one as `tools/clang-tidy-reloco`. It loads `build-tidy/libreloco-tidy.so`;
override with the `RELOCO_TIDY_PLUGIN` and `CLANG_TIDY` environment variables (the plugin and the
executable must have the same LLVM major version). Copy it into your project if you build the
plugin elsewhere. Use its path in the settings below.

### VS Code

Use the *clangd* extension (preferred, live as you type) or the *C/C++* extension.

- **clangd**: clangd links its own clang-tidy and cannot load external plugins, so use it for
  the editor's compiler diagnostics and run reloco-tidy as a task (below) with problem
  matching. Set `"clangd.arguments": ["--clang-tidy=false"]` to avoid duplicate noise.
- **C/C++ extension**: set `"C_Cpp.codeAnalysis.clangTidy.enabled": true`,
  `"C_Cpp.codeAnalysis.clangTidy.path": "${workspaceFolder}/tools/clang-tidy-reloco"` and
  `"C_Cpp.codeAnalysis.runAutomatically": true`. Findings appear in the Problems panel,
  and fix-its show up as quick fixes (lightbulb).

Task with problem matcher, so findings are clickable (`.vscode/tasks.json`):

```jsonc
{
  "version": "2.0.0",
  "tasks": [
    {
      // Runs reloco-tidy on the file open in the editor.
      "label": "reloco-tidy: current file",
      "type": "shell",
      "command": "${workspaceFolder}/tools/clang-tidy-reloco",
      // -p: directory containing compile_commands.json.
      "args": ["-p", "${workspaceFolder}/build", "${file}"],
      "problemMatcher": {
        "owner": "reloco-tidy",
        "fileLocation": "absolute",
        "pattern": {
          "regexp": "^(.*):(\\d+):(\\d+):\\s+(warning|error|note):\\s+(.*)$",
          "file": 1, "line": 2, "column": 3, "severity": 4, "message": 5
        }
      }
    },
    {
      // Applies the automatic fix-its (see "Fix-its" above); review the diff afterwards.
      "label": "reloco-tidy: fix current file",
      "type": "shell",
      "command": "${workspaceFolder}/tools/clang-tidy-reloco",
      "args": ["-fix", "-p", "${workspaceFolder}/build", "${file}"]
    }
  ]
}
```

### CLion

CLion runs clang-tidy itself, so use its external-tool path for the plugin:

1. *Settings | Editor | Inspections | C/C++ | General | Clang-Tidy*: enable it and choose
   *Use .clang-tidy files*. CLion shows the built-in checks live.
2. *Settings | Tools | External Tools | +*: Program `$ProjectFileDir$/tools/clang-tidy-reloco`,
   Arguments `-p $ProjectFileDir$/build $FilePath$`, Working directory `$ProjectFileDir$`.
   Output filters (*Advanced Options | Output Filters*):
   `$FILE_PATH$:$LINE$:$COLUMN$: .*`. Assign a keyboard shortcut under *Keymap*.
3. Optional: *Settings | Build, Execution, Deployment | CMake*, profile option
   `-DCMAKE_CXX_CLANG_TIDY=/path/tools/clang-tidy-reloco` makes every build run the checker,
   with findings shown in the Build tool window.

### Other editors

| Editor | How |
|---|---|
| Visual Studio | Use the clang-tidy wrapper through *Project | Properties | Code Analysis | Clang-Tidy* (`ClangTidyToolPath`), or the CMake `CMAKE_CXX_CLANG_TIDY` route. |
| Qt Creator | *Analyze | Clang-Tidy and Clazy | Diagnostics Configuration*; set the executable to the wrapper. |
| Neovim / Emacs | Use `nvim-lint` / `flycheck` with the wrapper as the command and `-p build %file`; `clang-tidy` output is already in the standard `file:line:col:` format. |
| Any CI | `run-clang-tidy -clang-tidy-binary tools/clang-tidy-reloco -p build` (parallel across files). |
| Any build system | `-DCMAKE_CXX_CLANG_TIDY=/path/tools/clang-tidy-reloco` runs it on every compiled file. |

### Troubleshooting

- *"unable to load plugin" / undefined symbols*: plugin and `clang-tidy` major versions differ.
- *Nothing is reported*: the file lives under an exempt path (`tests/`, `build/`, ...), or
  `SafeCodeMode: opt-in` is set and the code is outside `RELOCO_BEGIN/END_SAFE_CODE`.
- *Missing includes in the IDE*: regenerate `compile_commands.json`; headers need `-I` flags.
- *Slow*: use `run-clang-tidy -j$(nproc)` and restrict to changed files in CI.

## Rules

Each check has one line here; a linked name has a section below with examples and the exact rule.
**Opt-in** checks only act on code that carries their annotation.

### Lifetimes and borrows

| Check | Rule |
|---|---|
| [`reloco-borrow-check`](#reloco-borrow-check) | A place may not be changed while something borrows it, and a mutable borrow excludes every other use (Rust's aliasing XOR mutability, inside one function). |
| [`reloco-aliased-arguments`](#reloco-aliased-arguments) | One call may not receive overlapping places when one of them is bound mutably: `f(x, x)`, `x.m(x.field)`. |
| [`reloco-escaping-local`](#reloco-escaping-local) | A pointer, view, by-reference lambda or container allocating from a local may not be stored through a parameter or returned. |
| [`reloco-lending-iterator`](#reloco-lending-iterator) | An item `next()` hands out may not borrow storage the iterator owns, because the next call overwrites or destroys it (Rust's `Iterator`). |
| [`reloco-lifetime-annotations`](#reloco-lifetime-annotations) | Accessors and constructors that hand out or store a borrow say so with `RELOCO_LIFETIMEBOUND` or `RELOCO_LIFETIME_CAPTURE_BY_THIS`. |
| [`reloco-lifetime-names`](#reloco-lifetime-names) | **Opt-in.** Rust-style named lifetimes (`RELOCO_LT`) say exactly which arguments a result borrows. |
| [`reloco-ref-qualified-member`](#reloco-ref-qualified-member) | Members returning an alias of the object are `&`-qualified, so they cannot be called on a temporary. |
| `reloco-pointer-annotation` | Classes holding borrowed storage are `RELOCO_POINTER` and owners are `RELOCO_OWNER`, so Clang's lifetime analysis tracks them. |
| [`reloco-iterator-invalidation`](#reloco-iterator-invalidation) | The container of a range-for is not modified inside the loop. |
| [`reloco-member-order`](#reloco-member-order) | No member is initialised from a later member; no copyable class points into itself. |
| [`reloco-static-string`](#reloco_static_str) | **Opt-in.** A `RELOCO_STATIC_STR` pointer only ever holds literals or static storage. |

### Ownership and moves

| Check | Rule |
|---|---|
| [`reloco-use-after-move`](#reloco-use-after-move) | A moved-from object is not used again until it is reassigned or reinitialised. |
| [`reloco-double-owner`](#reloco-double-owner) | An owning pointer may not adopt a pointer another owner still owns (double free). |
| [`reloco-self-reset-callable`](#reloco-self-reset-callable) | A lambda stored in a callable wrapper may not reset or reassign that wrapper while it runs (use after free). |
| [`reloco-implicit-copy`](#reloco-implicit-copy) | Classes are move-only unless `RELOCO_COPYABLE`; every copy is spelled out. |
| [`reloco-move-const`](#reloco-move-const) | No `std::move` of a const object: it silently copies. |
| [`reloco-leak`](#reloco-leak) | **Opt-in.** A `RELOCO_MUST_CONSUME` object is consumed on every path. |
| `reloco-rule-of-five` | Declaring one of destructor, copy/move constructor, copy/move assignment means declaring all five (`= default`/`= delete`). A lone defaulted destructor is allowed. |
| [`reloco-slicing`](#reloco-slicing) | A polymorphic class is not copied from a derived object. |

### Pointers, bounds and unsafe code

| Check | Rule |
|---|---|
| `reloco-no-raw-pointer` | Raw pointers only inside `RELOCO_POINTER`/`RELOCO_OWNER` types, the unsafe tier, vtables, function pointers and `extern "C"`; elsewhere use `value_ptr`, `value_ref` or `span`. |
| `reloco-no-c-array` | No C array variables or members; use `reloco::array`, `inline_vector` or a span. Arrays decay and lose their bounds. |
| [`reloco-checked-operator`](#reloco-checked-operator) | `operator[]`, unary `*` and `->` bounds- or null-check (`RELOCO_CHECKED`). |
| [`reloco-signed-index`](#reloco-signed-index) | An index of signed type must be provably non-negative. |
| [`reloco-ns-pointer`](#reloco_ns-poison-pointers) | **Opt-in.** Pointers into a foreign address space (`RELOCO_NS(tag)`) are never dereferenced. |
| `reloco-unsafe-call-scope` | `unsafe_*` and `[[unsafe_buffer_usage]]` functions are only called from the unsafe tier or an unsafe region (Rust's `unsafe` blocks). |
| [`reloco-banned-construct`](#reloco-banned-construct) | No exceptions, `new`/`delete`, `const_cast`/`reinterpret_cast`/`dynamic_cast`, C casts or C string/memory functions. |
| `reloco-banned-low-level` | No `goto`, `setjmp`/`longjmp`, `union` or `volatile` (suppress MMIO with `NOLINT` and a reason). |

### Initialisation

| Check | Rule |
|---|---|
| [`reloco-uninit-local`](#reloco-uninit-local) | Every local is initialised where it is declared. |
| `reloco-member-init` | Every field has a default member initialiser (self-initialising class types excepted). |
| [`reloco-out-param`](#reloco_out) | A `RELOCO_OUT` parameter is written on every returning path, and not read before. |
| [`reloco-early-static`](#reloco_early_static) | **Opt-in.** A `RELOCO_EARLY_STATIC` object is usable before the C++ runtime starts. |
| [`reloco-virtual-call-in-ctor`](#reloco-virtual-call-in-ctor) | No virtual call on `this` from a constructor or destructor. |

### Types and conversions

| Check | Rule |
|---|---|
| `reloco-implicit-conversion` | No implicit narrowing, sign-changing or lossy float conversion; constants that fit are fine (Rust has no implicit `as`). |
| `reloco-explicit-conversion` | Single-argument constructors and conversion operators are `explicit` (`initializer_list` constructors excepted). |
| [`reloco-narrowing-flow`](#reloco-narrowing-flow) | An explicit integer cast must be provably lossless. |
| [`reloco-implicit-bool`](#reloco-implicit-bool) | Pointers, integers and floats are compared explicitly, not used as conditions. |
| [`reloco-safe-math`](#reloco-safe-math) | **Opt-in.** Raw integer arithmetic is rejected inside `RELOCO_SAFE_MATH` code. |
| [`reloco-banned-std-type`](#reloco-banned-std-type) | `std::` facilities that reloco replaces are not used. |

### Errors and results

| Check | Rule |
|---|---|
| `reloco-noexcept` | Every function and lambda is `noexcept` (a conditional `noexcept(expr)` counts). Failure is a `result<T>`, never an exception. |
| `reloco-must-use-result` | Functions returning `expected`/`result`/`error`/`status`/`optional` are `[[nodiscard]]` (or the type is): Rust's `#[must_use]`. |
| `reloco-unused-result` | A discarded result of those types is an error; cast to `void` with a reason. |
| [`reloco-enum-switch`](#reloco-enum-switch) | A `switch` over an enum lists every enumerator, even when it has a `default`. |

### Concurrency

| Check | Rule |
|---|---|
| `reloco-atomic-context` | No sleeping inside an atomic scope, and no `RELOCO_ATOMIC_ONLY` call outside one. See [atomic-context.md](atomic-context.md). |
| `reloco-lock-balance` | Every lock is released on all paths, with no double lock or unlock. See [lock-discipline.md](lock-discipline.md) and [lock-annotations.md](lock-annotations.md). |
| `reloco-lock-alias` | No pointers to locks and no `&lock` (references are fine), so lock tracking stays sound. See [lock-discipline.md](lock-discipline.md). |
| [`reloco-lock-guard`](#reloco-lock-guard) | In a class that owns a mutex, every other mutable member names its lock. |
| [`reloco-send-sync`](#reloco-send-sync) | What crosses a thread boundary is Send or Sync (Rust's traits). |
| `reloco-mutable-global` | No mutable namespace-scope, static-member or function-static variables, except atomics, mutexes and locks (Rust's `static mut`). |
| [`reloco-mutable-member`](#reloco-mutable-member) | A `mutable` member is an atomic, a lock, a cell, or guarded by a lock. |

### Clarity

| Check | Rule |
|---|---|
| `reloco-const-local` | A local that is never changed is `const` (pointers, references and arrays excluded), like `let`. |
| `reloco-no-shadow` | A local does not shadow a local or parameter of an enclosing scope. |
| [`reloco-lambda-default-capture`](#reloco-lambda-default-capture) | Lambdas list their captures; no `[=]` or `[&]`. |
| [`reloco-virtual-default-argument`](#reloco-virtual-default-argument) | A virtual function has no default arguments. |

## Checks in detail

In the same order as the index above.

### `reloco-borrow-check`

Rust's borrow rules inside one function, flow-sensitive like Rust's non-lexical lifetimes.

```cpp
void run(std::vector<int> &v, item &x) noexcept {
  int &r = v[0];            // r borrows v
  v.push_back(1);           // flagged: v changes while r borrows it (the push may reallocate)
  use(r);
  const int &a = x.first;
  x.second = 2;             // fine: a different field
  use(a);
}
```

#### Borrows

- A *borrow* is a local reference, pointer or `RELOCO_POINTER` view initialised from a *place*, which is a variable
  plus a field path: `auto &r = x.first;`, `span s = buf;`, `r = x.cfirst();`. A `RELOCO_LIFETIMEBOUND` call result
  borrows from the bound argument.
- A borrow is live from its initialiser to its last use. Inside a loop, a borrow declared outside the loop lives to
  the loop's end. Assigning a whole new value to a non-reference variable (`it = list.erase(it);`, `lk = std::move(other);`)
  in the block that declares it ends the old value's borrows; for a reference, `r = x` writes through it instead.
- A *shared* borrow (a const target) excludes changing the place: assignment, `++`/`--`, a non-const method call, a
  non-const reference argument, or a move (`&&` argument).
- A *mutable* borrow excludes every use of an overlapping place.
- A non-const accessor that has a const twin (`begin()`, `operator[]`, `data()`, `find()`, `operator*`) counts as
  what is done with its result: `buf[0]` compared is a read, `std::move(*owner)` or `owner->push_back(x)` a change.
  `std::move(x)` likewise counts as what is done with it: moving it into a value changes `x`.
- Comparing with a position (`it != v.end()`, `it != tree.begin()`) is not a use of the container.
- Through a returned pointer or view (`arena.context()->release()`, `*it = x`), what is done to what it designates counts.
- Handing the borrowing position itself to a call on its owner, as its last use, ends the borrow there:
  `next = tree.erase(it);`, `a.splice(pos, b);`. Handing over an element (`v.push_back(*it)`) does not.
- A view borrows mutably when it can write: `T *` and `span<T>` do, `const T *` and `span<const T>` borrow shared. A
  view whose `data()` returns only pointers to const (`string_view`, though it is templated on `char`) borrows shared.
- A range-for borrows its range for the whole body, mutably if the loop variable is a non-const reference.
- Disjoint fields do not overlap.

#### Lifetime elision

As in Rust, an unannotated free function with exactly one reference, pointer or view parameter that returns a
reference, pointer or view is taken to return a borrow of that parameter:

```cpp
template <typename T> T &same(T &v) { return v; }
int &r = same(b).a;
reset(b);                   // flagged
use(r);
```

- Any `RELOCO_LT`, `RELOCO_LT_RETURN` or `RELOCO_LIFETIMEBOUND` on the function replaces the rule.
- With two or more such parameters nothing is assumed; annotate the one the result comes from.
- A result that borrows nothing (a global, a static) needs `RELOCO_LT_RETURN(static)`.
- A raw pointer parameter is a link, as elsewhere, so elision does not pick it: `T *leftmost(T *node)` walks to
  another linked object.

#### `this`

Inside a method, `this` is a root like any local, through `this->a_` and implicit members alike:

```cpp
const int &r = a_;
a_ = 5;                     // flagged
use(r);
int &f = first();
push(3);                    // flagged: a non-const method changes every member
use(f);
```

A bare `auto *self = this;` is a view of the whole object and is not tracked as a borrow. A lambda's `[this]` capture
is not a use of the whole object; what its body does through `this` is.

#### Temporaries

A local reference, pointer or view that borrows a temporary which is not lifetime-extended dangles once its
declaration ends, and any later use is reported:

```cpp
const int *p = first_of(item{});                  use(*p);   // flagged
const char *s = std::string(n, 'x').c_str();      use(s);    // flagged
string_view sv = std::string("x");                use(sv);   // flagged
const int &r = item{}.get();                      use(r);    // flagged
const item &ok = item{};                          use(ok);   // fine: extended
```

The borrow is followed like any other: annotated or elided arguments, the receiver of a member call, a view built from
a container. A temporary bound directly to a reference (`const T &r = T{};`, or one of its members) is extended and
fine. Before C++23, a range-for over part of a temporary (`for (int v : make().items())`) is reported too.

#### Derived borrows

A variable initialised from another borrowing variable keeps everything that variable borrows alive for as long as it
is used itself. `int *q = p;` (a copy), `auto it = view.begin();` and `int &r = *view;` borrow the storage that
`p` or `view` borrows, not only `p` or `view`. Taking the address of a handle (`&h`) is not derived. The derived borrow
is mutable only when both the original borrow and the new variable's type are mutable.

#### Pointers and pointees

A *pointee* is a different object from the pointer that stores it. `*p`, `p->m()`, `view->m()`, `*view`, and a view
built from a pointer value (`string_view(argv_[0])`) borrow what the pointer points at. A pointee only conflicts with a
pointee of the same pointer, so rewriting `argv_` does not invalidate a view of its strings.

Through a pointer local this works both ways, so the same code conflicts as it would on the object itself:

```cpp
int &r = p->a;              // borrows *p
p->a = 2;                   // flagged
use(r);
```

Only one step is followed: `p->next->v` is a linked object.

A bare `T *`, `reloco::value_ptr<T>` or wrapper of a borrow returned by a method that is not `RELOCO_LIFETIMEBOUND` (and not from the
standard library) does not borrow its receiver: intrusive-list `pop_front()`, a tree node's `parent()`, lookup tables
handing out linked nodes. `link->f()` through a `value_ptr` names the pointee, as through a raw pointer.
`RELOCO_LIFETIMEBOUND` and standard-library calls (`vector::data()`) keep borrowing. Views, references and iterators
always borrow.

#### Values, iterators and owners

- A pointer returned by value whose type is the class's own element type is a copy of a stored value
  (`atomic<T *>::load()`), not a pointer into the object.
- `*it` on an iterator (a class with a nested `iterator_category`) is the element, so moving the iterator on
  (`it = list.erase(it)`) leaves a reference to the element alone.
- Through an overloaded `operator->`, fields are separate places: `lock(shared_->guard)` and `++shared_->count` do
  not conflict, while `shared_.reset()` does.
- **Wrappers of borrows** borrow like what they wrap, as Rust's `Option<&T>` does: `std::reference_wrapper`, and a class
  template over a reference, `reference_wrapper` or view (`result<reference_wrapper<T>>`, `optional<T &>`,
  `vector<string_view>`). A raw pointer argument (`vector<node *>`) is a link, not a borrow. So
  `auto got = map.try_get(k); T &r = got->get(); map.try_insert(...); use(r);` is reported. A wrapper built from an
  existing view copies it, and borrows what that view borrows; of the other constructor arguments it borrows only those
  passed to a `RELOCO_LIFETIMEBOUND` parameter (an I/O operation's reactor), not an allocator or a policy.
  A method returning a wrapper follows the link convention below: it borrows the object only when it is
  `RELOCO_LIFETIMEBOUND` (or from the standard library), so intrusive lookups hand out linked nodes.

#### Handles and reference members

**Labelled handles.** A class with a `RELOCO_LT(name)` field is treated as a view. Constructing one borrows every
argument bound to a `RELOCO_LT(name)` constructor parameter, and the handle holds exactly the access it was built
with:

```cpp
holder h(&x);               // h borrows x mutably (x is not const)
holder h2 = h;              // a copy inherits the borrows
int *p = h.get();           // get() is RELOCO_LT_RETURN(a), a carried by a field: p borrows x, not h
h.reset(&y);                // fine while p is live
```

**Reference members.** A class with a reference member borrows, like a Rust struct with a reference field. A
constructor argument is borrowed when the constructor binds it to a reference member, either in its member initialisers
(`holder(const std::string &x) : s(x) {}`) or through a `RELOCO_LIFETIMEBOUND` parameter:

```cpp
holder h(std::string("x")); use(h.s);   // flagged: the temporary is gone
holder g(text); text = "y"; use(g.s);   // flagged: text changes while g borrows it
```

#### Captured borrows

`holder.f(held)`, where `f`'s parameter is `RELOCO_LIFETIME_CAPTURE_BY_THIS` and both are locals, makes `holder`
borrow `held` from then on. The holder may be reached through a member (`h.list`), a local reference or pointer to it,
or a helper returning its argument. reloco's intrusive containers mark the node they link this way (`push_front`,
`push_back`, `insert_after`, `insert_before`, `try_insert`), so a node that goes out of scope while still linked is
reported at the next use of the container:

```cpp
reloco::c_list<node, &node::link> l;
{
  node n(1);
  l.push_front(n);
}
use(l.front());             // flagged: n is gone
```

Storing a pointer or view into a field of a local is a capture too, as a Rust struct with a reference field borrows:
`b.p = &x;` or `b.s = span(v);` makes `b` borrow `x` or `v`, and a later use of `b` or `b.p` (not `b.other`) after
they are gone is reported. It is reported when `held` is destroyed first and `holder` has a non-trivial destructor
(declared later in the same scope, or in a nested scope), or when `holder` is used after `held`'s scope ends. A loop
that declares `held` inside and `holder` outside reaches every use of `holder` in it again after `held` is gone.

#### Lambdas

A lambda (or a `std::function`/`reloco::function` built from one) stored in a local runs where it is used, not where
it is written. Each later use of the variable, a call or handing it to a function that may call it, does what the
body does to the objects it captures by reference, and a borrow the body uses stays live up to that use:

```cpp
auto grow = [&] { v.push_back(1); };
int &r = v[0];
grow();                     // flagged
use(r);
```

Unlike Rust, the lambda does not hold its captures borrowed between calls: reading `v` between two calls of `grow` is
fine, because no call is running then. Captures by copy are the lambda's own objects. `f = [&s] { ... };` makes the
local `f` borrow `s` like a captured borrow: calling `f` after `s`'s scope ends is reported. Destroying `f` is not,
since a lambda does not run on destruction.

#### Templates

Templates are analysed per instantiation, where types are concrete; a template used with several types reports once.
`RELOCO_BORROW_EXEMPT` on the template covers its instantiations. The same holds for `reloco-escaping-local`,
`reloco-aliased-arguments` and `reloco-use-after-move`.

#### Allocator handles

`allocator_ref` is `RELOCO_KEPT`: whoever receives one keeps it. A local built with one (`vector<int> v(arena.ref())`,
`auto l = list::try_allocate(heap.ref())`) borrows the allocator up to the end of its scope, since its destructor
frees through the handle; so does a holder given one (`keep.emplace(arena.ref())`). A call whose result cannot hold a
handle (a `bool`, a test assertion) only uses it.

```cpp
reloco::arena_allocator arena{reloco::arena_allocator_context(1024)};
reloco::vector<int> v(arena.ref());
arena.context()->release();  // flagged: v still allocates through the arena (and frees through it when destroyed)
```

What a handle was made from is followed through `std::move`, local handle variables, temporaries
(`make(alloc).value()`) and `RELOCO_LIFETIMEBOUND` parameters: `keep.emplace(make_vec(arena))` borrows `arena` when
`make_vec(arena_allocator &a RELOCO_LIFETIMEBOUND)` says its result does. Across functions and members:

- [`reloco-escaping-local`](#reloco-escaping-local) reports a container that allocates from a local arena and is
  returned or stored in the caller's or the object's storage, and a returned container allocating from a reference
  parameter or a member that the signature does not mark `RELOCO_LIFETIMEBOUND` (callers could not see the borrow).
- [`reloco-member-order`](#reloco-member-order) reports a member that allocates from an allocator member declared
  after it (destroyed first), in an initialiser or in any member function (`v_.emplace(heap_.ref())`), and one that
  allocates from a sibling while the class is still copyable or movable (the copy keeps the old allocator).

The allocator wrappers (`allocator<Tag>`, `malloc_allocator`, `pool_allocator`, `bucket_allocator`,
`deferred_allocator`) are interior-mutable, like an allocator behind Rust's `Allocator` trait: handing out more
handles and allocating through them is fine. Reaching the context mutably (`context()`, to reset or release it) is
`RELOCO_EXCLUSIVE`.

#### Interior mutability

A class marked `RELOCO_INTERIOR_MUTABLE` changes through any reference to it, like a Rust type whose methods take
`&self` (a reactor, an event loop). Calling its non-const methods, or passing it by non-const reference, is a use and
not a change, and a borrow of it is always shared. So I/O operations can hold the reactor while it runs:

```cpp
io::read_some_operation<reactor> rd(r);   // rd borrows r
io::async_read_some(rd, fd, buf, on_read);
r.poll();                                 // fine: the reactor changes through any reference by design
```

Assigning to it, moving from it and destroying it are still changes, and so is calling a member marked
`RELOCO_EXCLUSIVE` (Rust's `&mut self` on such a type: `once_cell::take()`, `get_mut()`) or a `&&`-qualified one
(`into_inner() &&`). reloco's reactor and strand, mutexes and lock types (`mutex`, `guarded_mutex`, `rw_lock`,
`spin_lock`), `condvar`, `once_cell`/`once_lock`/`lazy_lock`, `barrier`, `latch`, `semaphore`, `event` and
`cancellation_source` carry it: a lock guard or token may coexist with further `lock()`/`cancel()` calls.

#### Exits, exemptions and limits

- A conflicting access is not reported when it is followed, in the same block, by `return`/`co_return` (whose value
  does not read through the borrow), or by `break`/`continue` leaving the loop the borrow lives in. Statements between
  the access and the exit must not mention the borrow: `queue_.insert_before(existing, e); ++size_; return;`.
- Reading an element through a non-const `operator[]` or `->` counts as a change. Read through a `const` handle or the
  borrowing span instead (`b[13]`, not `(*sec)[13]`), or make the local `const`.
- Exempt a function with `RELOCO_BORROW_EXEMPT` (put the reason in a comment above it), or a line with `NOLINT`. The
  usual reason is that method calls are field-insensitive: a non-const call changes every member.

Limits: no inter-procedural reasoning, and no aliasing through containers or the heap. Use Clang's `-Wlifetime-safety`
for use-after-return and use-after-scope. It is a bug finder, not a proof.

### `reloco-aliased-arguments`

```cpp
void mut_const(int &dst, const int &src) noexcept;  // dst is written, src is read

void bad() noexcept {
  int x = 0;
  mut_const(x, x);          // flagged: dst and src are the same object, so writing dst changes src
}
void ok(int (&v)[2]) noexcept {
  int n = 1;
  mut_const(v[0], n);       // fine: different objects (copy the value out first when it aliases)
}
struct buf { int a = 0; void copy_from(const buf &o) & noexcept; };
void receiver() noexcept {
  buf b;
  b.copy_from(b);           // flagged: the mutable 'this' and 'o' are the same object
}
```

Arguments are compared as places (a local plus a field path, as in `reloco-borrow-check`). A pair is
flagged when the places overlap and at least one is bound mutably: a non-const lvalue reference
parameter, a non-const pointer parameter given `&place`, or the implicit object of a non-const
method. A member reached through an overloaded `operator->` belongs to the object it points at, so
`opt.emplace(opt->field)` overlaps `opt` (an `optional` destroys its value before reading the argument;
`emplace(*opt)`, `insert(opt.value())` and `replace(*opt)` are flagged the same way). By-value and
rvalue-reference parameters are copies or moves and never conflict, so `v.set(v.get())` is fine. Array subscripts and arbitrary pointers are skipped because overlap cannot be
decided. `RELOCO_BORROW_EXEMPT`, unsafe regions and `NOLINT` suppress it.

### `reloco-escaping-local`

```cpp
struct sink { int *p = nullptr; };

void bad(int **out, sink &s) noexcept {
  int x = 0;
  int buf[4] = {};
  *out = &x;     // flagged: 'out' is caller storage, and x dies when this function returns
  s.p = buf;     // flagged: an array decays to a pointer into the local
}
void ok(int **out, int *in) noexcept {
  static int shared = 0;
  *out = &shared;  // fine: static storage outlives the call
  *out = in;       // fine: 'in' already points at caller-owned memory
}
```

A container allocating from a local arena must not leave the function either, nor may a factory return one that
allocates from its parameter without saying so:

```cpp
reloco::vector<int> bad() noexcept {
  reloco::arena_allocator arena{reloco::arena_allocator_context(1024)};
  reloco::vector<int> v(arena.ref());
  return v;  // flagged: v frees through 'arena', which dies here
}
reloco::vector<int> make(reloco::arena_allocator &a) noexcept {
  return reloco::vector<int>(a.ref());  // flagged: mark 'a' RELOCO_LIFETIMEBOUND (or take an allocator_ref)
}
```

A lambda capturing a local by reference must not outlive the function either: returning it (directly, or as a
`std::function`) or storing it through a pointer or non-const reference parameter, or into a member of `this`
(`on_done_ = [&n] { ... };`), is reported at the capture. Capturing by copy, capturing a reference parameter (whose
referent belongs to the caller) or `this` is fine.

Flagged: a store whose target is reached through a pointer parameter (`*p`, `p->f`, `p[i]`) or a
non-const reference parameter, whose type is a pointer or `RELOCO_POINTER` view, and whose value is
`&local`, a local array, a view built from a local, or a `RELOCO_LIFETIMEBOUND` call on a local.
Locals that are themselves pointers, references or views are skipped because they may point at
caller memory. Stores into globals, members of `this` and return values are left to Clang's
`-Wlifetime-safety`, which the CMake warning set enables when the compiler supports it
(`-Wlifetime-safety`). For code that destroys an object and then frees its storage, wrap the
function in `RELOCO_BEGIN_ALLOW_USE_AFTER_DESTROY` / `RELOCO_END_ALLOW_USE_AFTER_DESTROY`
(see `lifetime.hpp`) to silence its `-Wlifetime-safety-invalidation` false positive.


### `reloco-lending-iterator`

Rust's `Iterator::next(&mut self) -> Option<Item>` cannot return an item that borrows the iterator, because the
item outlives the call and the next call may change what it borrows. The check holds `next()`, `next_impl()`,
`next_back()` and `next_back_impl()` returning an `optional` of a borrow to the same rule:

```cpp
struct line_reader {
  std::string buf_;
  optional<string_view> next() noexcept {
    buf_ = read_line();
    return string_view(buf_);  // flagged: the next call reallocates buf_
  }
};

template <typename Outer> struct owning_flatten {
  optional<typename Outer::value_type> current_;  // the inner range, held by value
  typename Outer::value_type::iterator it_;       // set to current_->begin()
  optional<std::reference_wrapper<T>> next_impl() noexcept {
    ...
    return std::ref(*it_++);  // flagged: 'current_' through 'it_'; the next refill destroys it
  }
};
```

Owned storage is a member held by value, or what a member pointer or iterator points to when the class sets it to
point into one (`it_ = current_->begin();`, `cur_(slots_)`). Items that refer to what the iterator only refers to are
fine: a container it holds by pointer, a range behind a `reference_wrapper`, or a view a function returns.
A lambda's result borrows the lambda only through what it captures by copy.

Templates are checked as instantiated, so an adaptor is checked for the item types it is used with. To fix a report,
hand out the element by value (move it out of the buffer or range the iterator holds), or refer to storage that
outlives the iterator. An iterator whose items are only valid until the next step should not be named `next()`.
### `reloco-lifetime-annotations`

Tells Clang, and `reloco-borrow-check`, what a function's result or a stored member borrows.

```cpp
struct buffer {
  const char *data() const & RELOCO_LIFETIMEBOUND;                         // accessor returning an alias
};
struct reader {
  explicit reader(const buffer &b RELOCO_LIFETIMEBOUND) noexcept : buf_(&b) {}  // stores a borrow
  const buffer *buf_ = nullptr;
};
const item &pick(const item &a RELOCO_LIFETIMEBOUND, const item &b) noexcept;  // elision cannot choose
```

- **Accessors** that return an alias of the object need `RELOCO_LIFETIMEBOUND`. A fix-it is offered for this shape.
  A wrapper of a borrow counts as an alias: `result<std::reference_wrapper<T>>`, `optional<T &>`, or a class template
  over a view. A lookup that hands out a node the object only links to (an intrusive container) says so with `NOLINT`
  and that reason, or lives in a `RELOCO_POINTER` class.
- **Handle constructors** need `RELOCO_LIFETIMEBOUND` or `RELOCO_LIFETIME_CAPTURE_BY_THIS` on every pointer or
  reference parameter that reaches a pointer, reference or view member, by initialiser or by assignment in the body.
  A delegating constructor borrows only through the target's annotated parameters.
- **Members of a `RELOCO_POINTER` class** that store a parameter into `*this` follow the same rule
  (`void attach(widget &w RELOCO_LIFETIME_CAPTURE_BY_THIS)`), so `reloco-borrow-check` can hold callers to it.
- **Results elision does not cover:** when a result borrows one of several reference, pointer or view parameters, or
  any parameter of a member function (elision gives a method's result to the object), that parameter needs
  `RELOCO_LIFETIMEBOUND` or `RELOCO_LT`. A single such parameter of a free function needs nothing, because
  `reloco-borrow-check` applies elision at the call.

What is a borrow:

- A pointer parameter's value is.
- A scalar read from the pointee, a copy or move construction, and a by-value member are copies, not borrows.
- A reference to a `RELOCO_POINTER` type is copied as the view it is, unless its address is taken (`&p`).
- A raw pointer parameter returned as is, or a pointer read out of its pointee (`node->next`), is a link to another
  object.

Opting out:

- `RELOCO_COPIES` after a parameter name (`view(const config &cfg RELOCO_COPIES)`) says it is only read and copied,
  so callers may pass a temporary. `RELOCO_LIFETIMEBOUND` on such a parameter would be wrong: callers passing
  temporaries would fail with `-Wdangling`.
- A link that both sides clear on destruction keeps a `NOLINT` with that reason.
- A declaration without a body is always reported, since the check cannot see what it does.

### `reloco-lifetime-names`

Named lifetimes in the style of Rust's `'a`, written as attributes. Nothing is checked until a
function carries a label, so existing code is unaffected.

| Macro | Where | Meaning |
|---|---|---|
| `RELOCO_LT(a)` | after a parameter name | The object the parameter refers to lives for lifetime `a`. |
| `RELOCO_LT_RETURN(a)` | start of the declaration | The result borrows from everything tagged `a`. Stack several for several lifetimes. |
| `RELOCO_LT_THIS(a)` | start of a member declaration | The receiver (`*this`) lives for lifetime `a`. |
| `RELOCO_LT(a)` | after a field or variable name | The pointer, reference or view the field/variable holds refers to something living for lifetime `a`. Every value stored into it must carry `a`. |
| `RELOCO_LT(static)` | after a parameter, field or variable name | The argument, or every value stored into the field/variable, must have static duration (string literal, global or `static` object, function, or another `static` parameter). |
| `RELOCO_LT_RETURN(static)` | start of the declaration | The result has static duration. It borrows from no parameter. |

```cpp
// The result borrows x and y (lifetime 'a'); z is unrelated, so it may be mutated while the result lives.
RELOCO_LT_RETURN(a) const item &pick(const item &x RELOCO_LT(a), const item &y RELOCO_LT(a),
                                     const item &z) noexcept;

struct holder {
  item it;
  // The pointer refers to something living for 'a; the constructor parameter must carry 'a too.
  RELOCO_LT(a) const item *link = nullptr;
  holder(const item *l RELOCO_LT(a)) noexcept : link(l) {}  // fine: 'l' carries 'a
  // RELOCO_LT(static) const char *name = nullptr; would accept only literals, statics and static parameters.
  // The result borrows the receiver: 'h.set(1)' while the result is live is a borrow-check error.
  RELOCO_LT_THIS(a) RELOCO_LT_RETURN(a) const item &get() const & noexcept { return it; }
};

// 'name' is stored for the lifetime of the program, so only literals and statics may be passed.
void register_name(const char *name RELOCO_LT(static)) noexcept;
// The result is static: the body may return only literals, statics or RELOCO_LT(static) parameters.
RELOCO_LT_RETURN(static) const char *name_of(int k) noexcept;

void use(const char *param, const char *fwd RELOCO_LT(static)) noexcept {
  register_name("literal");  // fine
  register_name(fwd);        // fine: forwarded 'static parameter
  register_name(param);      // flagged: 'param' is not known to be 'static
  char local[4] = {};
  register_name(local);      // flagged: borrows a local
}
```

Rules:

- **Declarations** (reported once per function, annotations on all redeclarations are merged):
  `RELOCO_LT_RETURN` on a function that does not return a reference, pointer or view;
  `RELOCO_LT_RETURN(a)` where no parameter or `RELOCO_LT_THIS` carries `a`; `RELOCO_LT` on a parameter
  that is not a reference, pointer or view; `RELOCO_LT_THIS` on a non-member.
- **`return` statements** in a function with `RELOCO_LT_RETURN`: a value borrowed from a parameter (or `this`) that does not
  carry a returned lifetime is flagged. A `RELOCO_LT(static)` parameter is always acceptable. With
  `RELOCO_LT_RETURN(static)` the value must instead be static; a borrow of a local or of a parameter not tagged
  `static` is flagged.
- **Fields and variables**: `RELOCO_LT(a)` or `RELOCO_LT(static)` after a field or variable name (a field of a non-reference,
  non-pointer, non-view type is flagged). Every store into it is checked: constructor member initialisers,
  in-class initialisers, `field = value` and `operator=` in a body, and variable initialisers.
  `static` fields accept literals, `nullptr`, globals/statics and `RELOCO_LT(static)` parameters, and reject a local or a
  parameter not tagged `static`. A field tagged `a` accepts a parameter tagged `a` (or `static`) and rejects a local or a
  parameter that does not carry `a`. A method whose `return` hands out such a field satisfies
  `RELOCO_LT_RETURN` with the field's lifetime, and `RELOCO_LT_RETURN(a)` counts a field tagged `a` as carrying `a`.
- **Constructor coverage**: every user-written constructor (not copy/move, not delegating) of a class with a labelled
  field must initialise that field in its member initialiser list, or the field needs a default member initialiser.
  Otherwise it is reported as `constructor does not initialise the lifetime-labelled field 'p_'`. Where uninitialised
  storage is valid (pool slots, placement storage filled in later), opt out with `RELOCO_BORROW_EXEMPT` on the field,
  the class or the constructor (with a comment giving the reason), or `NOLINT(reloco-lifetime-names)`.
  ```cpp
  class RELOCO_BORROW_EXEMPT slot {  // class-wide opt-out: the pointer is set by emplace() before any read
  public:
    slot() noexcept {}                // not reported
  private:
    RELOCO_LT(a) int *p_;
  };
  ```
- **Calls and constructors**: an argument for a `RELOCO_LT(static)` parameter is flagged when it borrows a local (`&local`,
  a local array, a view of a local, a local passed by reference) or is a parameter not tagged `static`.
  Values of unknown origin (call results, pointers read from locals) are accepted.
- **Borrow tracking**: `reloco-borrow-check` treats a result as borrowing exactly the arguments whose lifetime
  is listed in `RELOCO_LT_RETURN` (all of them, not only the first), and the receiver only when `RELOCO_LT_THIS`
  shares a label. A `RELOCO_LT_RETURN(static)` result borrows nothing. `reloco-escaping-local` and `reloco-lifetime-annotations`
  honour the labels too, so a labelled accessor needs no extra `RELOCO_LIFETIMEBOUND` to satisfy them.
- **Scope of the analysis**: labels are matched by name within one function signature; there is no lifetime
  subtyping (`'a: 'b`), no labels on types, and a local that borrows a parameter and is then returned is
  not followed. A handle's borrows are tracked through its local variable (construction, copies, accessors that
  return a field's label) but not through members of other objects or containers, Clang does not see the labels, so keep `RELOCO_LIFETIMEBOUND` where Clang's `-Wdangling` should also fire.
- **Exempting**: `RELOCO_BORROW_EXEMPT`, unsafe regions and `NOLINT(reloco-lifetime-names)` suppress the body checks.
- **In reloco itself**: the classes that borrow more than one thing, or that are easy to misuse because they keep a raw
  reference, are labelled so the checker verifies their constructors: `cow` (`value` and `allocator` are separate
  lifetimes), `allocator_ref` (`context`), `stack_allocator_context` (`buffer`), `external_vector` (`storage`),
  `fault_injector` (`hook`) and the fault-injection hooks (`hook`, and `predicate` plus `hook` for `conditional_hook`).
  Single-pointer handles such as `value_ptr` and `value_ref` are left to Clang's `lifetimebound`, which already describes them fully.

### `reloco-ref-qualified-member`

```cpp
struct name {
  const char *c_str() const & RELOCO_LIFETIMEBOUND;  // fine: cannot be called on a temporary
  const char *bad() const RELOCO_LIFETIMEBOUND;      // flagged: make_name().bad() dangles
};
```

Non-static members that return an alias of the object must be `&` or `const &` qualified, or have an explicit `&&`
overload. Exempt: by-value handles and proxies (`RELOCO_POINTER`), `operator()`, unary `*` and `->`, and members with
any `&&` overload. The option `StrictNonConst: true` also requires `&` on non-const members that return no alias.

### `reloco-iterator-invalidation`

```cpp
for (const item &it : items)
  if (it.stale())
    items.erase(it);        // flagged: the loop's hidden iterator may dangle
for (const item &it : items)
  if (it.done()) {
    items.erase(it);
    break;                  // fine: the loop ends right after the change
  }
```

A change is a non-const member call (other than `at`, `front`, `back`, `begin`, `end`, `find`, `size` and similar),
an assignment, or passing the container to a mutable-reference parameter. Iterators bound to variables are covered by
`reloco-borrow-check`.

### `reloco-member-order`

```cpp
struct bad {
  guard g_;   // constructed first, destroyed last
  mutex mu_;  // constructed second: g_(mu_) uses an object that does not exist yet
  bad() noexcept : g_(mu_) {}  // flagged
};
struct good {
  mutex mu_;  // declare what is used before what uses it
  guard g_;
  good() noexcept : g_(mu_) {}
};
struct self_ref {
  char buf_[16] = {};
  char *cur_ = buf_;  // flagged: points into itself, but copy/move are still generated
};
struct self_ref_ok {
  char buf_[16] = {};
  char *cur_ = buf_;
  self_ref_ok() = default;
  self_ref_ok(const self_ref_ok &) = delete;             // copy and move deleted
  self_ref_ok &operator=(const self_ref_ok &) = delete;  // so cur_ can never dangle
};
```

Flagged: a constructor initialiser or default member initialiser that uses a member declared later;
taking only its address is fine unless the member has a non-trivial destructor (it would run after
the target is gone). Also flagged: a pointer, reference or `RELOCO_POINTER` member bound to another
member of the same object (`&m`, array decay, direct reference, `RELOCO_LIFETIMEBOUND` call) when
the class still has a generated or defaulted copy/move constructor. The same two rules apply to a member that keeps an
allocator handle of a sibling (`v_{heap_.ref()}`, or `v_.emplace(heap_.ref())` in any member function): declare the
allocator first, and delete the copy and move operations. `RELOCO_BORROW_EXEMPT`, unsafe regions and `NOLINT`
suppress it.

### `reloco-use-after-move`

```cpp
void run(std::unique_ptr<item> p, std::string s) noexcept {
  auto q = std::move(p);
  p->use();                 // flagged: p is moved from
  sink(std::move(s));
  s = "again";              // reassigned: valid again
  s.size();                 // fine
}
```

A local or parameter passed to `std::move` may not be read again on any path, loops included, until it is reassigned
(`x = ...`) or reinitialised by `clear`, `reset`, `assign`, `emplace`, `destroy`, `init` or `reinit`. A note points
at the move.

- **What is a move:** `std::move(x)`, `static_cast<T &&>(x)`, and `std::forward<T>(x)` with a non-reference `T`
  (`std::forward<T &>` is not a move). Trivially copyable types are exempt, since moving them copies.
- **Fields:** after `std::move(p.first)`, that field, its sub-fields and the whole `p` are moved-from, but
  `p.second` stays valid. `p.first = ...` or `p.first.clear()` revives the field; assigning `p` revives everything.
  Members of `this` work the same way (`std::move(name_)` then `name_.size()`); a bare `this` or `*this` is not a use.
- **Lambdas:** calling a lambda stored in a local, or passing it on, uses what it refers to:
  ```cpp
  auto read = [&] { return p->size(); };
  auto q = std::move(p);
  read();                   // flagged
  ```
- **Pointers and helpers:** a pointer local initialised with `&x` and never changed afterwards is `x`, and so is a
  helper whose whole body is `return arg;` for a reference parameter. A lambda capturing such a pointer, by value or by
  reference, reaches `x` too.
  ```cpp
  auto *pp = &p;
  auto q = std::move(*pp);  // moves p
  (*pp)->size();            // flagged
  auto r = std::move(same(s));
  s.size();                 // flagged
  ```

Rust rejects all of these at compile time ("borrow of moved value").

### `reloco-double-owner`

```cpp
void run(std::unique_ptr<item> a, std::shared_ptr<item> s) noexcept {
  std::unique_ptr<item> b(a.get());       // flagged: a and b both free the item
  b.reset(&*a);                           // flagged
  std::shared_ptr<item> t(s.get());       // flagged: a second, unrelated reference count
  std::unique_ptr<item> c(a.release());   // fine: ownership moves
  std::shared_ptr<item> u = s;            // fine: shares the count
}
```

Covers `std::unique_ptr`, `std::shared_ptr`, `reloco::unique_ptr`, `reloco::unique_polymorphic_ptr`,
`reloco::shared_ptr` and `reloco::try_adopt_shared`. The options `Owners` and `AdoptFunctions` (semicolon-separated
qualified names) extend the lists. Both owners would free the object: a double free, or a survivor left dangling.

### `reloco-self-reset-callable`

```cpp
reloco::inplace_function<void(), 32> cb;
cb = [&cb, name = std::string("job")]() noexcept {
  cb = nullptr;   // flagged: destroys this lambda, and `name` with it
  log(name);      // reads a destroyed capture
};
struct conn {
  reloco::function<void()> on_done_;
  void arm() noexcept { on_done_ = [this]() noexcept { on_done_.reset(); }; }  // flagged
};
```

The check follows the store into a local, a member of `this` (assignment or constructor initializer) and
an initialized variable, then looks in the lambda for assignments, `reset`/`swap`/`assign`/`clear`/
`release`/`emplace`, and `std::move`/`std::forward`/`std::exchange`/`swap` of that wrapper, also through
init-captures that alias it (`[&self = cb]`, `[self = &cb]`). Calling the wrapper again (recursion) is fine.
The `Wrappers` option (semicolon-separated qualified names) sets the wrapper templates. Fix by letting the
caller clear the wrapper after the call returns, or by moving the callable out before calling it
(`auto run = std::move(cb); run();`). Unsafe regions and `NOLINT` suppress it.

### `reloco-implicit-copy`

```cpp
void run(big b) noexcept {
  big y = b;               // flagged: implicit copy
  take(b);                 // flagged when take() takes big by value
  big z(b);                // fine: an explicit copy, like Rust's .clone()
}
```

Classes are move-only unless marked `RELOCO_COPYABLE` (Rust's `Copy`). Implicit copies are reported: `T y = x`,
by-value arguments, by-value range-for and copy assignment. Explicit copies (`T(x)`, `T y(x)`, `T y{x}`,
`static_cast<T>(x)`, member initialisers) are always allowed, and so are `RELOCO_POINTER` views.

### `reloco-move-const`

```cpp
void run() noexcept {
  const heavy c;
  heavy m;
  heavy a = std::move(c);  // flagged: const heavy&& binds to heavy(const heavy&), a copy
  heavy b = std::move(m);  // fine: a real move
  const int n = 3;
  int i = std::move(n);    // fine: trivially copyable, copying is what happens either way
}
```

Remove `const` from the source object, or drop the `std::move` and spell the copy. Unsafe regions and
`NOLINT` suppress it.

### `reloco-leak`

A local or by-value parameter of a `RELOCO_MUST_CONSUME` class must be consumed on every path that leaves the
function: by `std::move(x)`, `return x`, `&x` (it escapes) or a `RELOCO_CONSUMES` member. The report is at the exit,
with a note at the declaration. Linear resources such as transactions and tokens cannot be dropped silently. See the
example under [Annotations used by the flow checks](#annotations-used-by-the-flow-checks).

### `reloco-slicing`

```cpp
struct shape { virtual ~shape() = default; virtual int area() const noexcept; };
struct square : shape { int side = 2; int area() const noexcept override; };

int by_value(shape s) noexcept;       // taking a polymorphic type by value invites slicing
int by_ref(const shape &s) noexcept;  // fine

void run(square sq) noexcept {
  shape copy = sq;  // flagged: 'side' and the override are lost
  by_value(sq);     // flagged: the parameter is copy-constructed from a derived object
  by_ref(sq);       // fine
}
```

Only classes with virtual functions are checked, so plain inheritance of data (`plain_derived` to
`plain_base`) is left alone. Implicit special members of derived classes are ignored. Pass by reference
or smart pointer, or give the base a virtual `clone()`. Unsafe regions and `NOLINT` suppress it.

### `reloco-checked-operator`

`operator[]`, unary `operator*` and `operator->` must be `RELOCO_CHECKED` (they check bounds or null), on the operator
or on its class. Using such an operator on a type that is not `RELOCO_CHECKED` is reported, except from the unsafe
tier. These operators are where out-of-bounds reads and null dereferences hide.

### `reloco-signed-index`

```cpp
void read(span<const int> v, int i, std::size_t u) noexcept {
  use(v[i]);               // flagged: a negative i becomes a huge unsigned index
  use(v[i & 0x7]);         // fine: proven non-negative
  use(v[u]);               // fine
}
```

Applies to `[]`, `at()` and `try_at()`. The value-range analysis shared with `reloco-narrowing-flow` accepts
constants, masks and `unsigned` casts. Fix by using `std::size_t`, a range-for, or checking `i >= 0` first.

### `RELOCO_NS` poison pointers

```cpp
#include <reloco/lifetime.hpp>

// A pointer that came from user space: only a number here, never dereferenceable.
// 'user' is the address-space tag; pointers with different tags never mix.
using user_ptr = char *RELOCO_NS(user);

// The only way out: a translator validates the range and returns a real pointer
// (or copies the data). Inside it, dereferences and casts are allowed.
RELOCO_NS_TRANSLATOR char *translate(user_ptr p, unsigned long size) noexcept;

long sys_write(int fd, user_ptr buf, unsigned long n) noexcept {
  char *real = translate(buf, n);   // ok: translator
  // buf[0] = 0;                    // error: dereference of RELOCO_NS(user) pointer
  // takes_plain(buf);              // error: user pointer where a normal pointer is expected
  return real ? 0 : -1;
}
```

### `reloco-banned-construct`

`throw`/`try`/`catch`, `new`/`delete`, `const_cast`, `reinterpret_cast`, `dynamic_cast`, C-style casts, and the C
string, memory and stdlib functions (`memcpy`, `strlen`, `malloc`, ...). Each defeats a static guarantee; reloco has a
checked replacement for each.

### `reloco-uninit-local`

Locals are initialised at declaration. Classes with a non-trivial default constructor, static locals and range-for
loop variables are fine. Branch-dependent initialisation (`int x; if (c) x = 1; use(x);`, or passing a
maybe-uninitialised object by reference) is left to Clang's `-Wsometimes-uninitialized` (in `-Wall`) and
`-Wconditional-uninitialized`, which the CMake warning set enables.

### `RELOCO_OUT`

```cpp
// x is an out-parameter: the function must assign it on every path that returns.
bool parse(int *x RELOCO_OUT, bool ok) noexcept {
  if (!ok)
    return false;   // error: 'x' is not written on every path that returns
  *x = 42;          // for `int &x RELOCO_OUT` write `x = 42;`
  return true;
}
```

A write is an assignment to `*x`, `x[i]`, `x->m` (or the reference and its members), a non-const
member call on it, or passing it to a callee taking a non-const pointer/reference. One member
write counts as writing the whole object, and handing it to a callee counts as a write. Reading
before the first write, and `RELOCO_OUT` on a const or non-pointer parameter, are errors.
Paths ending in a `noreturn` call are ignored.

### `RELOCO_EARLY_STATIC`

```cpp
#include <reloco/lifetime.hpp>

// A device-state block the startup code touches before any constructor has run.
// RELOCO_EARLY_STATIC makes the checker enforce: constexpr constructors only, trivial destructor,
// and constant initialisation of every static object of this type.
struct RELOCO_EARLY_STATIC boot_state {
  unsigned stage;
  constexpr boot_state() noexcept : stage(0) {}  // constexpr: no code runs before main
};

// constinit: compile error if the initialiser is not a constant expression, so the
// object lands in .data and needs no dynamic initialiser (or atexit registration).
constinit boot_state g_boot;
```

### `reloco-virtual-call-in-ctor`

```cpp
struct base {
  base() noexcept { setup(); }             // flagged: never reaches derived::setup
  virtual ~base() noexcept { teardown(); } // flagged: derived is already destroyed here
  virtual void setup() noexcept {}
  virtual void teardown() noexcept {}
};
struct explicit_binding {
  explicit_binding() noexcept { explicit_binding::setup(); }  // fine: qualified, statically bound
  virtual void setup() noexcept {}
};
```

Fix by calling a non-virtual helper, qualifying the call, marking the class or method `final`, or moving
the work to an `init()` step run after construction. Unsafe regions and `NOLINT` suppress it.

### `reloco-narrowing-flow`

```cpp
void split(uint32_t v) noexcept {
  const auto lo = static_cast<uint8_t>(v);          // flagged: v is in [0, 4294967295]
  const auto ok = static_cast<uint8_t>(v & 0xFF);   // fine: proven in [0, 255]
}
```

Explicit integer casts (`static_cast`, functional, C-style) must be provably lossless. The value-range analysis knows
constants, `&` masks, `|` and `^` of non-negative values, `%`, `>>`, `<<` by a known amount, `/`, `+ - *` on known
ranges, `?:` and small types, and reports the range it computed. A same-width `char`-to-byte reinterpretation is
allowed, and so is storing a value proven to be in `[0, 255]` into `char` (UTF-8 units). It picks up where
`reloco-implicit-conversion` stops, at explicit casts.

### `reloco-implicit-bool`

```cpp
void run(int n, const int *p, bool b, flag_holder h) noexcept {
  if (n) {}          // flagged: fix-it appends '!= 0'
  if (p) {}          // flagged: fix-it appends '!= nullptr'
  bool none = !p;    // flagged: write 'p == nullptr' (no automatic fix for negations)
  if (n != 0) {}     // fine
  if (b) {}          // fine: already bool
  if (h) {}          // fine: explicit operator bool states the intent
}
```

Integer literals and macro expansions are skipped. Unsafe regions and `NOLINT` suppress it.

### `reloco-safe-math`

**Opt-in.** Inside a function or class marked `RELOCO_SAFE_MATH`, raw integer `+ - * / % << >>`, `++`, `--` and unary
`-` on non-constant operands are rejected; use `checked.hpp`, `saturating.hpp` or `wrapping.hpp`. Unmarked code is
never checked.

### `reloco-banned-std-type`

`std::` facilities with a reloco, microfmt or structo equivalent are banned: containers, `string`, `span`, `optional`,
`variant`, `function`, smart pointers, `source_location`, exception types and iostreams. The message names the
replacement. The decision is made on the AST, so aliases are caught too; it complements
`scripts/check-no-std-types.py`.

Deliberate interop uses the same markers as the script: `// std-interop-ok[: reason]` for a line,
`// std-interop-begin` / `// std-interop-end` for a block, `// std-interop-file` for a whole file.

### `reloco-enum-switch`

```cpp
switch (c) {
case color::red: return 1;
default: return 0;         // flagged: stands in for green and blue
}
```

A `switch` over an enum lists every enumerator, even when it has a `default`. A `default` that stands in for
enumerators, usually written to silence a compiler or static analyser, is reported, so a new enumerator breaks the
build. Once every enumerator is listed, `default` may stay as an extra arm for out-of-range values; use `NOLINT` where a
catch-all is intended. A `switch` over a non-enum integer or char must have a `default`. Pair it with
`-Wimplicit-fallthrough`.

### `reloco-lock-guard`

In a class that owns a mutex (a `RELOCO_CAPABILITY` member), every other mutable member is `RELOCO_GUARDED_BY(mutex)`,
`RELOCO_UNGUARDED`, const, a reference, atomic or a synchronisation primitive. When there is exactly one mutex, a fix-it
appends `RELOCO_GUARDED_BY(mu)`. With `-Wthread-safety` on, Clang then enforces access to guarded members. Example under
[Annotations used by the flow checks](#annotations-used-by-the-flow-checks).

### `reloco-send-sync`

Arguments to a `RELOCO_REQUIRE_SEND` parameter (thread and task spawn) must be Send; arguments to a
`RELOCO_REQUIRE_SYNC` parameter must be Sync.

- **Send** is structural: scalars and aggregates of Send members are Send, and owners (`RELOCO_OWNER`) are Send when
  their template arguments are. Raw pointers, references, views (`RELOCO_POINTER`), `RELOCO_NOT_SEND` types and lambdas
  that capture by reference or `this` are not. `RELOCO_SEND` overrides this after an audit.
- **Sync:** `RELOCO_SYNC` types, atomics, mutexes, all-const types, and owners of a mutex.

Example under [Annotations used by the flow checks](#annotations-used-by-the-flow-checks).

### `reloco-mutable-member`

```cpp
struct cache {
  mutable int hits_ = 0;               // flagged: a const method can silently change state
  mutable std::atomic<int> ok_{0};     // fine: atomics, locks, once_flags and cells are sanctioned
  mutable mutex mu_;                   // fine
  mutable int memo_ RELOCO_GUARDED_BY(mu_) = 0;  // fine: guarded by a lock
};
```

Flagged: any `mutable` field whose type is not an atomic, lock/mutex, `once_flag`, condition variable or
`cell`, and that has no `RELOCO_GUARDED_BY`. Type names are matched by substring, also for dependent
types. Use unsafe regions or `NOLINT` with a reason for the rare
logically-const caches (lazy init, `enable_shared_from_this` back-pointers).

### Annotations used by the flow checks

```cpp
#include <reloco/lifetime.hpp>

// reloco-leak: a transaction must be committed or handed over on every path.
// RELOCO_MUST_CONSUME marks the class; RELOCO_CONSUMES (first in the declaration) marks the
// member that releases it.
struct RELOCO_MUST_CONSUME txn { RELOCO_CONSUMES void commit() noexcept; };

// reloco-lock-guard: every mutable member next to a mutex names its lock (-Wthread-safety
// then rejects unlocked access). RELOCO_UNGUARDED documents a deliberate exception.
class counter {
  reloco::mutex mu_;
  int hits_ RELOCO_GUARDED_BY(mu_) = 0;
  int generation_ RELOCO_UNGUARDED = 0;  // written once before threads start
};

// reloco-send-sync: the parameter that crosses a thread boundary says so. The checker then
// verifies each argument at the call site; the lambda below captures by value, so it is Send.
template <typename F> void spawn(F fn RELOCO_REQUIRE_SEND) noexcept;
void start(int n) noexcept { spawn([n]() noexcept { (void)n; }); }
```

Reloco's own `reloco::spawn` and `thread_builder::spawn` carry `RELOCO_REQUIRE_SEND`, so
`reloco::spawn([&x] { ... })` and lambdas capturing raw pointers are reported with a fix note. `thread_scope::spawn`
is deliberately not annotated: scoped threads are joined before the borrowed data dies, so by-reference captures
are allowed there (Rust's `Scope::spawn` bound is `Send`, not `'static`).

### `reloco-lambda-default-capture`

```cpp
void run() noexcept {
  int a = 1, b = 2;
  auto bad = [&]() noexcept { return a + b; };       // flagged: names are implicit
  auto good = [a, &b]() noexcept { return a + b; };  // fine: each capture is visible
  auto moved = [v = std::move(a)]() noexcept { return v; };  // init-capture moves explicitly
}
```

There is no automatic fix because choosing copy or reference per variable is a design decision.
Unsafe regions and `NOLINT` suppress it.

### `reloco-virtual-default-argument`

```cpp
struct widget {
  virtual ~widget() = default;
  virtual int size(int scale = 1) const noexcept;  // flagged: an override's own default is ignored via widget&
  int size_default() const noexcept { return size(1); }  // fix: a non-virtual overload supplies the default
};
```

Unsafe regions and `NOLINT` suppress it.

## CMake integration and profiles

```cmake
# Build the plugin together with reloco and add `ninja jplcz_reloco_tidy`, which checks every public header.
# Requires libclang-N-dev / llvm-N-dev matching clang-tidy-N.
cmake -S . -B build -G Ninja -DJPLCZ_RELOCO_BUILD_TIDY=ON
ninja -C build jplcz_reloco_tidy
```

In your own project (after `add_subdirectory(<reloco>/tools/tidy)` or setting `RELOCO_TIDY_PLUGIN`):

```cmake
include(<reloco>/tools/tidy/RelocoTidy.cmake)

# Which profile to use: "strict" (all rules everywhere) or "library" (opt-in, for gradual adoption).
set(RELOCO_TIDY_PROFILE strict)

# Run the checker on every compile of my_target (CMake's CXX_CLANG_TIDY hook; slows the build).
reloco_tidy_attach(my_target)

# Or keep builds fast and add a separate `ninja my_lint` target covering the sources of these targets,
# plus extra files that no target compiles (EXTRA_ARGS are the compiler flags for those files).
reloco_tidy_add_target(my_lint TARGETS my_target FILES src/extra.cpp EXTRA_ARGS -std=c++20)
```

`tools/tidy/profiles/strict.clang-tidy` and `library.clang-tidy` are ready-made `.clang-tidy` files; the
helpers pass the chosen one with `--config-file`, and you can copy either to your repository root for
IDE use (see the IDE guide above).

## Calibration against reloco's own headers

The plugin is run over `tests/compile_all_headers.cpp` (all public headers, `-std=c++20`) to find false
positives and to decide what the library itself must fix:

```sh
clang-tidy-24 --load=build-tidy/libreloco-tidy.so --checks='-*,reloco-*' \
    --header-filter='include/reloco/.*' tests/compile_all_headers.cpp -- -std=c++20 -Iinclude
```

Results of the first pass (about 2300 findings, now about 755) and what they led to:

| Finding | Resolution |
|---|---|
| `reloco-member-init` fired on fields of instantiated class templates whose in-class initializer is instantiated lazily | The check skips template instantiations; the template pattern is checked instead. |
| `reloco-ref-qualified-member` fired on every non-const member (418 of 517) | Default narrowed to members that return an alias; `StrictNonConst: true` restores the strict rule. |
| `reloco-no-raw-pointer` fired on parameters of function pointer types and of captureless lambdas (vtable slots) | Those parameters are exempt; the function implementing the slot is still checked. |
| `reloco-no-raw-pointer` fired on ~55 `const char *` names/messages | Static-lifetime ones are annotated `RELOCO_STATIC_STR` (`type_id`, `call_location`, error category names, `expect(msg)`); `string_view`, `obfuscated_string` and `masked_byte_region` are unsafe-by-design regions. |
| `reloco-ref-qualified-member`: 180 findings, mostly missing `&` and missing deleted `const &&` overloads | Applied the check's own fix-its (`&` on members; a deleted `const &&` twin for `const &` accessors). The check now exempts by-value handles and proxies (`RELOCO_POINTER`, e.g. `masked_byte_region::reference`), call operators, unary `*`/`->` and accessors with any `&&` overload. 180 findings down to 0. |
| `reloco-checked-operator`: 80 library operators lacked `RELOCO_CHECKED` | They assert, delegate to an asserting accessor, or are non-null by construction, so they are now annotated; the iterator operators without a check gained an assertion. 207 findings down to 0. |
| `detail/` type-erased bases and the allocator and OS shims address raw memory by design | Wrapped in `RELOCO_BEGIN_UNSAFE_CODE` / `RELOCO_END_UNSAFE_CODE` with a comment saying why. |

| `reloco::unsafe` namespace | Treated as the unsafe tier by `reloco-banned-construct`. |
| `reloco-banned-construct` C-style cast in a template instantiation | Exempt: the compiler synthesises a cast for an enum-typed non-type template argument (`SubstNonTypeTemplateParmExpr`); there is no cast in the source. |
| `reloco-rule-of-five` with both copy operations deleted | Satisfied; move operations need not be spelled out. |
| `reloco-narrowing-flow` with `static_cast<unsigned>(-1)` | Exempt: an all-ones constant is not a narrowing. |
| `reloco-noexcept` on deduction guides | Exempt: guides cannot carry an exception specification. |
| `reloco-lifetime-annotations` with `RELOCO_CALLABLE_WHEN` after `RELOCO_LIFETIMEBOUND` | The check now walks every sugar layer, so the attribute is found. |

With these refinements, real fixes (annotations, `noexcept`, initialisers, `RELOCO_GUARDED_BY`,
`RELOCO_COPYABLE` on value types) and reasoned `NOLINT`s, `tests/compile_all_headers.cpp` reports
0 findings for every `reloco-*` check. Keep it at 0: new findings are either bugs or need a reasoned suppression.

## Fix-its and "how to fix" notes

Every diagnostic that has a well-known remedy carries a `note: how to fix: ...`
line showing the concrete replacement. Mechanical remedies are also offered as
automatic fix-its, applied with `clang-tidy -fix`:

```sh
# Apply all automatic fixes, then review the diff before building.
clang-tidy-24 --load=libreloco-tidy.so --checks='-*,reloco-*' -fix src/foo.cpp -- -std=c++20 -Iinclude
```

| Check | Automatic fix |
|-------|---------------|
| `reloco-explicit-conversion` | inserts `explicit ` |
| `reloco-must-use-result` | inserts `[[nodiscard]] ` |
| `reloco-ref-qualified-member` | inserts ` &` after the cv-qualifiers on **every** redeclaration (in-class and out-of-line definitions); the deleted `const &&` twin is added only to definitions, never to declaration-only members |
| `reloco-noexcept` | inserts ` noexcept` after cv/ref qualifiers |
| `reloco-const-local` | inserts `const ` (single-declarator statements only); see the skip list under *Instantiation and fix-it notes* |
| `reloco-uninit-local` | appends ` = {}` |
| `reloco-lifetime-annotations` | inserts ` RELOCO_LIFETIMEBOUND` after the qualifiers (after `noexcept(...)`); skipped when a trailing return type, `requires` or `try` follows. For a returned parameter, inserts it after the parameter name |
| `reloco-implicit-bool` | appends `!= 0` / `!= nullptr`; non-primary operands are parenthesised, so `if (flags & m)` becomes `if ((flags & m) != 0)` |
| `reloco-implicit-conversion` | wraps the expression in `static_cast<T>(...)` |
| `reloco-member-init` | appends `{}` to the field |

Fix-its are skipped inside macro expansions. Fixes such as ` = {}`, `const`
and `static_cast` change semantics, so review the diff rather than applying it
blindly. All other checks (borrow, copy, out-param, C arrays, banned
constructs, ...) only emit the note, because the right fix depends on the
design.

## Exemptions

Every check honours these; each use should say why it is sound.

| Mechanism | Scope |
|---|---|
| `// NOLINT(reloco-xxx): reason`, `NOLINTNEXTLINE`, `NOLINTBEGIN/END` | line / block (standard clang-tidy) |
| `RELOCO_BEGIN_UNSAFE_CODE` / `RELOCO_END_UNSAFE_CODE` | region, all reloco checks |
| `RELOCO_UNSAFE_BUFFER_USAGE` function or a function named `unsafe_*` | the unsafe tier (raw pointers, casts, arrays tolerated) |
| `#pragma clang unsafe_buffer_usage begin/end`, `RELOCO_BEGIN/END_UNSAFE_BUFFER_USAGE` | region, **borrow check only** |
| `RELOCO_BORROW_EXEMPT` on a function or class | borrow check, e.g. `swap`/`exchange` primitives |
| `RELOCO_CHECKED` / `RELOCO_SAFE_MATH` | not exemptions: they declare a type is checked / opt code into strict math |
| `ExemptPaths` option (`;`-separated substrings, `none` to disable) | default `/tests/;/test/;/examples/;/example/;/demos/;/benchmarks/;/_deps/;/third_party/;/build/;/build-` |

System headers are never reported.

## Opt-in mode for derived projects

By default (`SafeCodeMode: all`) the rules apply to all non-exempt code. Projects that include
3rd-party sources can switch to `SafeCodeMode: opt-in`, where only code between the safe-region
macros is checked:

```cpp
#include <reloco/lifetime.hpp>

RELOCO_BEGIN_SAFE_CODE   // checked from here ...
void ours(int *x RELOCO_OUT) noexcept { *x = 1; }
RELOCO_END_SAFE_CODE     // ... to here

RELOCO_BEGIN_UNSAFE_CODE // always exempt, also inside a safe region
RELOCO_END_UNSAFE_CODE
```

The macros expand to `_Pragma("region ...")`, which GCC, Clang and MSVC accept silently
(`-Wunknown-pragmas` clean), so they are safe in any compiler. Set the mode in `.clang-tidy`:
`CheckOptions: [{key: reloco-no-raw-pointer.SafeCodeMode, value: opt-in}]` (the same option exists on every check).

## Macro reference (`reloco/lifetime.hpp`)

`RELOCO_POINTER`, `RELOCO_OWNER`, `RELOCO_INTERIOR_MUTABLE`, `RELOCO_EXCLUSIVE`, `RELOCO_KEPT`, `RELOCO_LIFETIMEBOUND`, `RELOCO_LT`, `RELOCO_LT_RETURN`, `RELOCO_LT_THIS`, `RELOCO_COPIES`, `RELOCO_COPYABLE`, `RELOCO_OUT`,
`RELOCO_BORROW_EXEMPT`, `RELOCO_CHECKED`, `RELOCO_SAFE_MATH`,
`RELOCO_MUST_CONSUME`, `RELOCO_CONSUMES`, `RELOCO_UNGUARDED`, `RELOCO_SEND`, `RELOCO_NOT_SEND`, `RELOCO_SYNC`,
`RELOCO_REQUIRE_SEND`, `RELOCO_REQUIRE_SYNC`, `RELOCO_NS(tag)`, `RELOCO_NS_TRANSLATOR`, `RELOCO_EARLY_STATIC`, `RELOCO_UNSAFE_BUFFER_USAGE`, `RELOCO_BEGIN/END_SAFE_CODE`,
`RELOCO_BEGIN/END_UNSAFE_CODE`, `RELOCO_BEGIN/END_UNSAFE_BUFFER_USAGE`. All compile to nothing
where the compiler lacks the attribute. See also [lifetime safety](lifetime-safety.md).

### `RELOCO_STATIC_STR`

```cpp
// Declares that the returned string has static lifetime (only literals / static storage).
// The annotation goes after the '*'; it is empty on GCC/MSVC.
const char *RELOCO_STATIC_STR name() noexcept { return "widget"; }

// Parameter: callers may only pass literals or other RELOCO_STATIC_STR values.
void log_msg(const char *RELOCO_STATIC_STR msg) noexcept;

// Anything else must use reloco::string_view instead.
```

## Instantiation and fix-it notes

- `reloco-implicit-copy` skips copies of a type that equals or contains a template argument of the enclosing
  function/class specialization: the caller chose that type, not the template.
- `reloco-checked-operator` does not flag use-site `*it` / `it->` on iterator types (`iterator_category` member or a
  name ending in `iterator`); `operator[]` stays checked.
- `reloco-narrowing-flow` tracks `for (T i = C0; i < C1; ++i)` loops when the body never writes `i`.
- `reloco-explicit-conversion` fix-its insert `explicit` after any leading `[[attribute]]` list.
- `tests/compile_all_headers.cpp` covers nearly all public headers; calibration must report 0.
- `reloco-implicit-conversion` accepts `x & MASK` when MASK is a non-negative constant that fits the destination (the
  hex-nibble idiom `table[x & 0x0F]`). Its fix-it spells the canonical type, never a member typedef that the use
  site cannot name.
- `reloco-member-init` offers no fix-it for fields of nested records and ignores pre-C++20 bit-fields (they cannot
  have default member initializers).
- `reloco-implicit-bool` rewrites `!p` as `p == nullptr` (parenthesised unless the parent is `if`/`while`/`for`/
  `return`/a logical operator) and offers no fix-it for condition variables (`if (T *p = f())`).
- `reloco-lambda-default-capture` fix-its list the captures explicitly (`[&n, this]`, `[&, x]` drops the default). No
  fix-it is offered inside dependent contexts, where the captured set is not known.
- `reloco-pointer-annotation` skips classes named `formatter` (stateless specialisations).
- `reloco-aliased-arguments` ignores a const reference bound to a temporary: `v = v.substr(1)` copies the view by
  value, the temporary never overlaps the receiver.
- `reloco-borrow-check` treats copying a pointer or view out of another object (lvalue-to-rvalue, or a copy/move
  constructor) as a value copy, not a borrow: `int *old = head_;` does not borrow `head_`.
- `reloco-enum-switch` skips a switch whose case labels are value-dependent (member enums of class templates, where
  the pattern cannot list enumerators); the instantiation is not analysed.
- `reloco-aliased-arguments` compares pointees separately from the pointers storing them: `owner_->remove(*this)` and
  `a_->swap_with(*b_)` are different objects; `peer_->swap_with(*peer_)` is reported.
- `reloco-unused-result`/`reloco-must-use-result` skip glvalue calls (`a.at(i)` used as an lvalue) and lambda
  `operator()`; `reloco-use-after-move` treats `std::move` as a mutation only of the moved path and a `DeclStmt`
  re-initialisation as reviving the variable.
- `reloco-lifetime-annotations` on handle constructors only reports a pointer/reference parameter that flows into an
  aliasing member (pointer, reference or `RELOCO_POINTER`); parameters that are copied or only read are not borrows.
  `RELOCO_COPIES` after a parameter name declares an intentional copy and silences the report
  (`explicit cfg_view(const config &c RELOCO_COPIES)`). Annotating a copied parameter with `RELOCO_LIFETIMEBOUND`
  is wrong: it makes callers that pass temporaries fail with `-Wdangling`.
- `reloco-const-local` does not flag: variables written by inline-asm output operands; non-trivially-copyable locals
  that are `return`ed by name (const would turn the move into a copy); variables used as a range-for range (the
  analysis cannot see the non-const `begin()`/`end()` call).
- `reloco-uninit-local` skips range-for loop variables (initialised by the loop).
- `reloco-explicit-conversion` exempts `std::nullptr_t` converting constructors (`T(nullptr_t)` is the idiom for
  "empty").
- `reloco-lifetime-annotations` offers a fix-it only for the annotation-less accessor shape; constructors still need a
  manual choice between lifetimebound and capture annotations.
- `reloco-implicit-bool` parenthesises any operand that is not a DeclRef, Member, Call, Paren, ArraySubscript or unary
  operator, so the inserted comparison binds to the whole expression (`!(a & b)` becomes `(a & b) == 0`).
- `reloco-member-init` skips incomplete (flexible) array fields.
- `reloco-implicit-copy` is silenced by `RELOCO_COPYABLE`; value types that have a user destructor and so no move
  (`reloco::expected`, `array`, `sentinel`, `instant`) carry it.
