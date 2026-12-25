<!--
SPDX-FileCopyrightText: 2026 Jarosław Pelczar

SPDX-License-Identifier: BSD-2-Clause
-->

# reloco-tidy facts files (design)

## Why

Third-party code can rarely be changed: it is vendored, generated, owned by someone else, or simply too large to
annotate and keep annotated. Yet reloco-tidy needs facts about it to check the code that calls it: which classes own
what they hold, what a result borrows, what a call keeps, which functions are safe to call, what may cross threads.

Rust answers the same problem without touching foreign code. A foreign function becomes callable from safe code
through a **trusted declaration**: since edition 2024, `unsafe extern "C" { safe fn f(...); unsafe fn g(...); }`. The
block is `unsafe` because each signature in it is an assertion that the compiler cannot check, and each item says
whether calling it is safe.

A facts file is that idea for C++. It declares third-party entities with Rust-shaped signatures. reloco-tidy resolves
each entry to the real clang declaration and answers its queries from the entry. The built-in standard library model
(today `StdModel.cpp` and the std lists in other checks) is written in the same language and shipped as `std.rfacts`.

## Decisions

- **Syntax:** Rust-like declarations, modelled on Rust 2024 `unsafe extern` blocks, with Rust's lifetime elision.
  They are read by a hand-written parser in the plugin.
- **Trust:** entries are trusted. Where a body is visible and contradicts an entry, the contradiction is reported, so
  a facts file cannot silently go stale.
- **std:** the standard library model moves into `std.rfacts` from the start. Only rules about structure, which no
  declaration can state, stay in C++ (listed under "What stays in C++").

## Precedence

For any query about a declaration, the first source that answers wins:

1. Annotations in the source (`RELOCO_LIFETIMEBOUND`, `RELOCO_OWNER`, `RELOCO_UNSAFE`, ...).
2. Facts files the project lists.
3. `std.rfacts`, shipped with the plugin.
4. Facts derived from the body, when one is visible.
5. The default: nothing is borrowed or kept, and a function that trusts a raw pointer is unsafe to call.

A project file may refine `std.rfacts` (an entry for the same declaration replaces the shipped one), but it may only
make a fact stricter: it may not declare safe what `std.rfacts` declares unsafe, which the `reloco-facts` check
reports. Doing that needs a source annotation in code reloco-tidy checks, where a reviewer sees it.

## Loading

```yaml
# .clang-tidy
CheckOptions:
  reloco.FactFiles: 'facts/zlib.rfacts;facts/tinyxml2.rfacts'
```

Paths are relative to the `.clang-tidy` file nearest the checked file. `std.rfacts` is always loaded first.

The `reloco-facts` check reports every problem at its line and column in the facts file:
- a file that does not parse, or that cannot be read (reported at the `use` naming it);
- an entry that does not fit the translation unit (see "Validation").

A broken facts file is therefore never silently ignored.

## Language

### Files and blocks

```rust
// comments as in Rust
use "common.rfacts";                         // another facts file, relative to this one

unsafe extern "C" { /* items */ }               // C declarations (the global namespace, C linkage)
unsafe extern "C++" namespace zlib::detail { /* items */ }
unsafe extern "C++" { /* items */ }             // C++ declarations in the global namespace
unsafe extern "C" in "zlib.h" { /* items */ }   // ...declared by this header
```

`in "header"` names the header that declares a block's entries. When a translation unit includes it, every entry of
the block must name a declaration there, so a renamed or removed declaration is reported rather than silently
dropped. A block without a header is checked only where its namespace or class exists. Names are matched without
inline namespaces, so `std::vector` is found under libstdc++'s `std::__cxx11` and libc++'s `std::__1`.

Every block is `unsafe extern`, as in Rust 2024: nothing in it is checked against an implementation, only against
the declarations it names.

### Items

| Item | Declares |
|---|---|
| `type name: kind, traits;` | a C struct or an opaque handle |
| `class name<P...>: kind, traits { members }` | a C++ class or class template |
| `impl<'a, P...> name<P...> { members }` | members of a class declared elsewhere (in another file or block) |
| `safe fn ...;` / `unsafe("why") fn ...;` | a function, free or member |
| `kind name<P...> { rules }` | a reusable set of member rules (see "Kinds") |
| `kind name: kinds;` | a kind made of others, with no rules of its own (`kind owning: owner, access;`) |
| `set name = { a, b, c };` | a named set of member names, for kinds and selectors |

### Class kinds

The kind says what an object of the class is, in Rust's terms:

| Kind | Rust | Meaning |
|---|---|---|
| `owner<T...>` | `Vec<T>`, `Box<T>`, `Option<T>` | owns values of `T`; carries what they borrow |
| `owner<T..., alloc = A>` | `Vec<T, A>` | as above; also borrows what allocator `A` borrows (a `pmr` resource) |
| `owner<Box<T>>` | `Box<T>` | owns one `T` through a pointer (`unique_ptr`) |
| `shared<T>` | `Rc<T>` / `Arc<T>` | co-owner: a copy is another owner, not a borrow |
| `view<'a>` | `&'a T` | borrows shared what it is built from, never writes it |
| `writer<'a>` | `&'a mut T` | borrows what it is built from and writes through it, exclusive |
| `erased` | `Box<dyn Any>` | may hold anything; carries a borrow unless built from `'static` |
| `guard<'a>` | `MutexGuard<'a, T>` | a Drop guard: views through it borrow the guard |
| `pinned` | `Pin<&mut T>` node | an immovable node that unlinks itself; pointers to it keep no borrow |
| `plain` | `i32`, `[u8; 4]` | holds no borrow (the default for a C struct without pointers) |

Traits follow the kind:
- `Send`, `!Send`, `Sync`, `!Sync`. A negated trait may say why, which the diagnostic repeats:
  `!Send("a lock guard must release its lock on the thread that took it")`.
- `sync_primitive`: changes through shared access, atomically or under its own lock (a mutex, an atomic).
- `stays_on_thread`.
- `drop_uses`: its destructor uses what it borrows, as for `basic_osyncstream`.
- `inline_values`: an owner that holds its values inline and owns no memory of its own (`Option<T>`, `(A, B)`: the
  standard `optional`, `pair`, `tuple`, `variant`, `expected`). It owns what its values own.

A class entry may describe some specializations only, as a partial specialization does: a parameter written as a
reference pattern matches a template argument that is a reference (`&T` to const, `&mut T` to non-const). The entry
applies to what its patterns match, before the plain entry of the same class:

```rust
class optional: owning, inline_values, unchecked_deref, resettable;  // Option<T>
class optional<&T>: resettable, viewing, unchecked_deref;           // Option<&'a T>
class optional<&mut T>: resettable, viewing_mut, unchecked_deref;   // Option<&'a mut T>: a copy reborrows
```

### Signatures

A member or function signature is written in Rust and maps onto the C++ declaration parameter by parameter.

| In the facts file | Means | Must be in C++ |
|---|---|---|
| `&self` / `&mut self` / `self` | receiver: shared / exclusive / consumed | any; `self` means the call ends the object |
| `x: T` | a value, copied in, carrying what `T` borrows | by value or `const T&` |
| `x: &T` / `x: &mut T` | borrowed for the call: shared / exclusive | `const T&` or `const T*` / `T&` or `T*` |
| `x: &'static T` | kept for the whole program (in a static, by a thread): callers pass only what lives that long | a reference or pointer |
| `x: Option<&T>` | as `&T`, may be null | a pointer |
| `x: &CStr` | a NUL-terminated string, read | `const char*` |
| `x: &[T; n]` / `x: &mut [T; n]` | `n` elements, where `n` is another parameter | a pointer, next to an integer named `n` |
| `x: Owned<T>` | ownership passes to the callee (it frees `x`) | a pointer or a handle |
| `x: Out<T>` | written before it is read: the call initializes it | `T&` or `T*` |
| `x: *const T` / `x: *mut T` | raw: the function is unsafe to call | a pointer |
| `x: _` | whatever the body says (derived) | any |
| `-> T` | an owned result | |
| `-> &T`, `-> &'a T`, `-> Option<&T>` | a result that borrows, by elision or from `'a` | a reference or pointer |
| `-> &'static T` | a result that borrows nothing | |
| `-> Owned<T, free = f>` | an owned handle, released by `f` | a pointer or handle |
| `-> Self` / `-> &mut Self` | the object itself (`os << x` returns `os`) | |

**Lifetimes** follow Rust's elision rules. One borrowed input means the result borrows it; with `&self` or
`&mut self` the result borrows the object. Explicit lifetimes name other sources: `fn pick<'a>(a: &'a T, b: &T) -> &'a T`.
`'_` is the elided lifetime written out, as in Rust: `fn lock(&mut self) -> guard<'_>` borrows the object. A
member's result relates to its object by the same rules: elided or `&'b T` with `&'b self` borrows the object,
`&'a T` with the class's `'a` carries what the object borrows, `&'static T` borrows nothing.

**Stores** use the lifetime of `Self`, as in Rust:

```rust
unsafe extern "C++" {
  impl<'a> parser<'a> {
    safe fn reset(&mut self, input: &'a str);   // the parser keeps input: RELOCO_LIFETIME_CAPTURE_BY_THIS
  }
  safe fn attach<'a>(list: &mut list<'a>, node: &'a node);   // list keeps node: capture by another parameter
}
```

**Nesting** (borrow depth, `RELOCO_LT_INNER`) uses Rust's nested references:
`fn get(&self) -> &'a T` where `Self = holder<'a>` returns the inner borrow, not one of `self`.

**Modifiers** after the signature:

| Modifier | Meaning | Today's equivalent |
|---|---|---|
| `reinitializes` | gives a moved-from object a value again | `[[clang::reinitializes]]` |
| `might_sleep` / `atomic_only` | atomic-context facts | `RELOCO_MIGHT_SLEEP`, `RELOCO_ATOMIC_ONLY` |
| `accepts(literal, null)` | a raw pointer parameter is safe to pass a literal or null | `safePointerArgument` |

### Choosing declarations

An entry names a declaration by its qualified name, relative to the block's namespace. When several declarations have
that name, the entry applies to all of them unless it says which:

```rust
unsafe extern "C" {
  safe fn crc32(crc: u32, buf: &[u8; len], len: u32) -> u32;        // every overload with three parameters
}
unsafe extern "C++" namespace std {
  impl<C, T, A> basic_string<C, T, A> {
    safe fn "find(const char*, size_t)"(&self, s: &[C; n], n: usize) -> usize;   // this overload only
  }
  impl<T, A> vector<T, A> {
    unsafe("an element access without a bounds check") fn "operator[]"(&self, i: usize) -> &T;
  }
}
```

- A pattern in quotes picks overloads by C++ parameter types, as printed by clang, with `_` matching any one type and
  `..` any rest. A trailing `const` picks only the const overload: `"first_child() const"`. A pattern without it
  matches const overloads too, so a const overload's entry comes first (the first entry that fits applies).
- An entry for a class template applies to every specialization, through the template's pattern; a partial
  specialization can have its own entry.
- A class entry need not list the template's parameters when no kind argument names them (`class vector: owning;`).
  It then applies whatever the parameters are, which matters where standard libraries differ. Listed parameters
  must match the template's.
- An entry that matches no declaration in a translation unit that includes its header is an error. So is one whose
  Rust parameter does not fit the C++ one, per the table above. A renamed upstream function therefore fails the run
  instead of losing its facts.

### Kinds: rules for many members at once

The std model states rules for whole families of classes ("an owner's non-const members change it, except its
accessors"), not for each member. A `kind` is that set of rules, written once and applied to many classes. It
plays the part of a Rust trait with default methods.

```rust
set accessors = { begin, end, rbegin, rend, cbegin, cend, crbegin, crend, data, c_str, at, front, back, top,
                  str, view, rdbuf, find, lower_bound, upper_bound, equal_range, contains, count, get,
                  "operator*", "operator->", value, error, get_deleter, base, keys, values };

kind sequence<T> : owner<T> {
  fn (const) (&self) -> borrows self;                 // every const member
  fn (non_const) (&mut self) -> borrows self;         // every other member changes the owner...
  fn accessors (&self) -> borrows self;               // ...but these hand out access without changing it
  unsafe("an element access without a bounds check") fn "operator[]" (&self, _: usize) -> &T;
  unsafe("an element access of what may be empty") fn { front, back, pop_back, pop_front };
  fn { clear, assign } reinitializes;
  param (element) carries;                            // T, a deduced type, a same-family container: copied in
  param (position, count) borrows nothing;            // an iterator position or a size
  fn { emplace, emplace_back, emplace_front } (&mut self, args: ..) builds T(args);
}

unsafe extern "C++" namespace std {
  class vector<T, A>: sequence<T>, owner<T, alloc = A>;
  class deque<T, A>: sequence<T>, owner<T, alloc = A>;
}
```

A member selector is a name, a quoted name, a `set`, or a predicate in parentheses. Rules apply in order: the
member's own entries, then the rules of its class's kinds (outer kinds first, each kind's rules in order), then
blanket rules. Each fact is taken from the first rule that states it: the receiver, the parameters, the result, the
safety. Modifiers add up instead: one rule's `reinitializes` holds whichever rule states the rest.
So `unsafe("an unchecked element access") fn front(&self, ..);` in one kind and `fn accessors(&self, ..);`
in another both apply to `vector::front`: an entry states only what it writes, as a Rust impl's method overrides a
trait's default and keeps the rest. A rule matches only members its parameter list fits (`..` for any rest). A rule without a parameter list
matches whatever the parameters are and states nothing of them: `fn (returns(ref, ptr)) -> borrows self;` states only
the result, so it stays last in its kind, after the rules for named members.

Predicates:

| Predicate | Matches |
|---|---|
| `const`, `non_const`, `static`, `ctor`, `dtor`, `operator` | members by what they are |
| `member` | member functions other than constructors and destructors |
| `takes(ptr)`, `takes(iterator)` | members with a raw (not function) pointer parameter, or a standard iterator one |
| `returns(ref)`, `returns(ptr)`, `returns(value)`, `returns(class)`, `returns(owner)`, `returns(element)` | members by result shape: a class by value, a class of an owning kind (owner, shared, erased), one of the class's type arguments by value; any of those listed |
| `element`, `position`, `count`, `allocator`, `same_family`, `forwarding` | parameters by what they take |
| `named(result, dest, d_first, out)` | parameters by the name the library gives them, in any of its redeclarations |

### Blanket rules

Some std facts match classes by structure rather than by name, as Rust's blanket impls do:

```rust
unsafe extern "C++" namespace std {
  impl<I> I where I has type iterator_category {
    fn { "operator*", "operator->", "operator[]" } (&self) -> borrows *self;   // what it points into
    unsafe("an unchecked iterator step or dereference")
    fn { "operator*", "operator->", "operator++", "operator--", "operator+", "operator-", "operator+=",
         "operator-=", "operator[]" };
  }
}
```

`borrows *self` means what the object borrows (the container), not the object itself. A `where` clause may test
`has type`, `has member` and `derives from` (members a base declares count). The block's namespace limits the rule
to classes declared directly in it, inline namespaces included: not to classes of a nested namespace, nor to classes
nested in classes.

### Trait impls over type patterns

Where a trait depends on a class's template arguments, a trait impl states it as Rust's impls for references and
boxes do:

```rust
unsafe extern "C++" namespace std {
  impl<T> Send for span<const T> where T: Sync;   // &[T]
  impl<T> Send for span<T> where T: Send;         // &mut [T]
  impl<T> !Send("it owns a polymorphic '{T}', whose dynamic type is unknown") for unique_ptr<T> where T: polymorphic;
}
```

- The pattern's arguments are the leading template arguments, in order: a generic parameter of the impl, `const T`
  (matching only a const-qualified argument, T then the type without the const), or `_` (any argument, a non-type
  one too). Template arguments past the pattern are not looked at.
- A `where` clause is `T: Bound + ...`: a trait (`Send`, `Sync`, `sync_primitive`, ...), or `polymorphic` (a class
  with virtual functions that is not final).
- A negated impl may say why, naming the bound types as `{T}`.
- The impls of a class are tried in order, a project's files before `std.rfacts`. The first that applies decides: a
  positive impl applies when its pattern matches, and the trait then holds exactly when its bounds do; a negated one
  applies when its pattern and its bounds match, and the trait then does not hold. Where none applies, the trait
  comes from the class's kind, as without impls (a view is `&T`, an owner what its arguments are). Rust's impls do not
  overlap; here the order replaces the coherence rules, so a more specific pattern (`span<const T>`) goes first.

### Free functions and algorithms

```rust
unsafe extern "C++" namespace std {
  safe fn { addressof, ref, cref, as_const }(x: &_) -> borrows x;   // the result is the argument itself
  safe fn { min, max, clamp }(args: ..) -> borrows args;            // ...one of the arguments themselves
  safe fn { make_unique, make_shared, make_optional, make_pair, make_tuple }<T>(args: ..) -> T;   // copies
  safe fn { copy, copy_if, copy_n, "move(_, _, ..)", transform, merge, /* ... */ }
      <O>(.., out: named(result, dest, d_first, out)) -> O;         // returns the output iterator, advanced
}
```

How a result relates to the arguments:
- `-> borrows x`: the result is argument `x` itself. With a rest (`args: ..`) it may be any of them.
- A value result (`-> T`): it carries what the named arguments carry, but is none of them. A bare `..` carries
  nothing into the result.
- `named(...)`: picks the parameter the library names so, in any of its redeclarations. When no declaration names
  its parameters, every argument is taken as possibly that one.

### C

```rust
unsafe extern "C" {
  type FILE: owner, !Sync;
  safe fn fopen(path: &CStr, mode: &CStr) -> Option<Owned<FILE, free = fclose>>;
  safe fn fclose(f: Owned<FILE>) -> c_int;
  unsafe("trusts a pointer and a length") fn memcpy(dst: *mut u8, src: *const u8, n: usize) -> *mut u8;
  unsafe("returns memory only free gives back") fn malloc(n: usize) -> *mut u8;
  safe fn free(p: Owned<u8>);
  type pthread_mutex_t: sync_primitive, Send, Sync;
}
```

## Bounded pointers

`buf: &[u8; len]` is what turns raw C APIs into safe ones. A call is safe when reloco-tidy can see that the pointer
and the count come from one bounded object:

- `s.data(), s.size()` of one span, array, string or vector (std's or reloco's), or `s.size_bytes()` for bytes;
- a subspan of one (`s.subspan(o, n).data(), n`, `s.first(n).data(), n`);
- a C array with `std::size(a)` or a constant no greater than its length, or `&x` with `sizeof x` (or a smaller
  constant) for bytes.

The elements the argument points to must be the parameter's size: a `vector<int>` counted by its `size()` is not
that many bytes. Any other call is unsafe, with what the arguments fail to show. This is Rust's
`slice::from_raw_parts` contract, checked at each call site instead of written once in a wrapper.

The other pointer forms of a `safe fn` entry are checked the same way, each argument against its parameter
(`spec/library/F2_bounded_calls.cpp`):

| Form | The argument shows it with |
|---|---|
| `&CStr` | a string literal, `__func__`, a std string's `c_str()` or `data()`, a static-string value |
| `Option<&CStr>` | the same, or null |
| `&T`, `&mut T` | `&x` of an object the code names, `std::addressof(x)`, `this`, or a handle |
| `Option<&T>` | the same, or null, or a handle that may be null |
| `Out<T>` | `&x` (or `x` for a reference): the uninit check counts `x` as initialized by the call |
| `Owned<T>` | a handle, which the call takes: a later use or release is a use after move (reloco-borrow) |
| `*const T`, `*mut T` | anything: the entry states that any pointer will do (Rust: a `safe fn` over a raw pointer) |

A handle is a local pointer initialized from a call whose entry returns `Owned<T>` (never null) or
`Option<Owned<T>>`, never assigned again nor having its address taken. One that may be null counts where the code
tested it: inside `if (h)`, after `h &&`, in `h ? ... :`, or after `if (!h) return;` in the same block. A function
with no `safe fn` entry is checked as without facts (a C function taking a raw pointer is unsafe to call).

## Validation

The `reloco-facts` check compares each entry with the translation unit and reports, at the entry:

- a name that resolves to nothing: a class, C type, member or function missing from a header the block names;
- no overload that fits: none with the entry's parameter count, or with the types an overload pattern names
  (`"find(const char*, size_t)"`; types may be written with or without their scope);
- a class whose template parameter count differs from the entry's (lifetimes are not template parameters);
- a signature that does not fit the C++ declaration:
  - `self` on a function with no object, or no `self` on a member function;
  - `&T` for something that is neither a reference nor a pointer; a class the facts make a view or a writer counts as a
    reference when passed by value (`reference_wrapper<T>`, as `&'a T` is `Copy`);
  - `&[T; n]` for something that is not a pointer, with a count that is no integer parameter;
  - `&CStr` for something that is not `const char *`;
  - `*const T` for a pointer to non-const, or `*mut T` for a pointer to const;
  - a value type for a reference or a pointer, or a primitive (`u32`, `f32`, ...) of the wrong kind;
  - `Option<&T>` for something that is not a pointer, and `Out<T>` for something that is not a non-const reference or
    pointer;
  - a result `borrows x` where `x` is no parameter;
- an unknown kind, trait, predicate or `where` clause, and an undeclared lifetime;
- an entry describing code reloco-tidy checks. That is the main file, or a header its header filter selects. Such
  code keeps its facts in annotations.

Mutability of references is the entry's to state, as with any assertion:
- `&T` for a non-const pointer says the function never writes through it, and only a visible body can contradict
  that;
- `&mut T` for a const one is stricter than needed, which is allowed.

## Contradictions

Where a body is visible, reloco-tidy also derives facts from it, as today, and compares them with the entry. The
derivation sets that entry aside (its own statements are what is checked) and keeps every other entry. Reported by
the `reloco-facts` check, `reloco-facts check` and `update`, at the entry, naming the body's location:

- an entry says a result borrows nothing (`'static`, owned) but the body returns a borrow of an argument or the object;
- an entry says a parameter is not kept but the body stores it in the object, a static, or another parameter;
- an entry says `&self`, but the body writes the object through something other than a `sync_primitive` or interior
  mutability;
- an entry says a parameter is `&T`, but the body writes through it;
- an entry lends a pointer (`&T`, `&mut T`, `Option<&T>`, `Out<T>`) that the body frees, closes or hands to a
  release: its callers would keep it after the call (`Owned<T>`);
- an entry says `Option<&T>`, but the body dereferences the pointer and never tests it for null;
- an entry says `Out<T>`, but the body's first use reads what the pointer points to (`*io = *io + 1` reads first:
  the right side runs before the store).

The last three are what the call-site checks rely on: a call shown safe against a form must reach a body that takes
what the form lets it pass.

A stricter entry is not reported: one may declare more borrowing than the body does, as Rust allows a signature to be
less general than its body.

Without an entry, what a visible body of unchecked code (a system header) does binds its callers, as no hint can be
written there: a parameter it keeps in a static, directly or through a callee, takes only what lives as long as the
program. A raw pointer kept there counts, as it keeps a borrow that must not dangle. Checked code is held to its
declaration instead (`RELOCO_REQUIRE_STATIC`, which reloco-annotation asks for).

## The `reloco-facts` tool

Writing a facts file by hand for a large library is the main cost of this design. `reloco-facts` writes the first
draft and keeps it in step with the library afterwards, as bindgen does for Rust.

It is a separate executable built next to the plugin, from the same sources (parser, resolver, `Facts`). It is not a
clang-tidy option, because it has to see many translation units and write one file, while clang-tidy checks one
translation unit at a time and only reports diagnostics. It reads `compile_commands.json`, as clang-tidy does.

### Commands

```sh
# A first draft for everything zlib.h declares, as the project's own sources reach it.
reloco-facts dump -p build --header 'third_party/zlib/zlib.h' -o facts/zlib.rfacts src/*.cpp

# The same, selecting by namespace instead of by header.
reloco-facts dump -p build --namespace tinyxml2 -o facts/tinyxml2.rfacts src/*.cpp

# After a library upgrade: add what is new, flag what is gone, keep every reviewed entry as written.
reloco-facts update -p build facts/zlib.rfacts src/*.cpp

# Without writing anything: stale entries, entries that no longer fit, and contradictions with visible bodies.
reloco-facts check -p build facts/zlib.rfacts src/*.cpp
```

`--all` dumps every declaration in the selected headers, including ones the given sources never reach. `check`
reports what the plugin's `reloco-facts` check reports for each source, each problem once; `--header-filter` says
which headers are checked code, as clang-tidy's option does.

The tests run every drafted file through `check`, and the draft with every suggestion taken: both must fit the
library they were drafted from.

### What a draft contains

Each entry in the draft is exactly as strict as reloco-tidy's defaults would be with no facts file. A draft that
nobody has reviewed therefore changes nothing: no call becomes safe and no borrow disappears until a person edits
an entry.

- A function that trusts a raw pointer, or takes C variadic arguments, is written `unsafe("review: ...")`, naming
  the pointer parameters; any other is `safe`. Types are the declared ones (`*const c_char`, `&mut element`), and
  `_` where no DSL type says it (a function pointer, an rvalue reference, a template specialization).
- A member's receiver is what reloco-tidy derives without an entry: `&self` for a const member, `&mut self` for any
  other, `self` for an rvalue-qualified one.
- A name with overloads (implicit constructors count) is written as an overload pattern, const overloads first.
- A class's entry has no kind: a kind is a trusted fact, and would change what reloco-tidy does. The kind its
  fields imply is a suggestion:
  - owner, when it owns its storage (a `std::unique_ptr` or a container field, or a user-provided destructor);
  - `sync_primitive`, when it holds a mutex or an atomic;
  - writer or view, when it holds a pointer or a reference (to const for view).
- A comment above each entry gives the declaration's location (`// zlib.h:1234`).
- Without `--all`, the draft has what the sources reach: the functions they call, the members they use, the
  classes they name, and the types those functions take and return.

Where a body is visible, the entry states what it does, so that the draft passes `check` as written:

- A parameter a member keeps in its object gets the class's lifetime: the class becomes `class C<'a>`, the parameter
  `&'a T`, and a result that carries only what the object borrows `&'a T`.
- A parameter a free function keeps (in a static, or in another parameter) is `&'static T`, stricter than it may
  need, for the review to relax.
- A result that borrows some of the reference parameters, but not all that elision would name, names them by a
  lifetime of its own: `fn first<'r>(a: &'r c_int, b: &c_int) -> &'r c_int`; with the object too, `&'r self`.


### Suggestions

A pattern that usually means a safe signature is written as a suggestion: a comment under the entry. It is never
applied on its own, because only a person can know what the library documents.

```rust
unsafe extern "C" {
  // zlib.h:1652
  unsafe("review: trusts buf") fn crc32(crc: u32, buf: *const u8, len: u32) -> u32;
  // suggest: safe fn crc32(crc: u32, buf: &[u8; len], len: u32) -> u32;
}
```

| Pattern | Suggestion |
|---|---|
| a pointer followed by an integer named `len`, `size`, `n`, `count` or `*_len`; or the only pointer to plain data with such an integer elsewhere | `&[T; n]` / `&mut [T; n]` |
| `const char *` with no length | `&CStr` |
| `T *create(...)` / `T *open(...)` paired with `void destroy(T *)` / `close(T *)` / `free(T *)` | `-> Option<Owned<T, free = destroy>>`, `x: Owned<T>` |
| a `T *` of such a pair passed to any other function | `&mut T` / `&T`: the handle is borrowed |
| a non-const `T *` the body frees, closes or hands to a release (whatever the function is named) | `x: Owned<T>`, and a creation function returning `T *` pairs with it |
| a non-const `T &` or `T *` (`T **` included) that the body only assigns whole (`out = v`, `*out = v`), never reads, tests or passes on | `Out<T>` |
| a pointer whose first use in the body is a null test, and whose other uses only dereference it (`*p`, `p->x`) | `Option<&T>` / `Option<&mut T>` |
| a member returning a pointer, every `return` of which is `&field` of its own object | `-> &T` (`-> &mut T` from `&mut self`) |
| a member that stores a parameter in a field | `impl<'a> C<'a> { fn f(&mut self, x: &'a T); }` |

### Updating after an upgrade

`update` matches the existing entries to declarations again:

- An entry that still matches and fits is kept exactly as written, comments included.
- A new declaration is added as a draft entry, marked `// new in this update`.
- An entry whose declaration is gone, or no longer fits, is kept and commented out with the reason, so that the person
  reviewing the change decides what became of it.
- A reviewed entry that now contradicts a visible body is reported, as `check` reports it, and is not changed.

The selection is the file's own blocks: a declaration is new when it is in a block's header and namespace (from
its `in` clause; a block without one takes no new entries), the sources use it (every one with `--all`), and no
entry describes it. A declaration whose entry is commented out in the same update is new too, so its draft entry
stands next to the old one for the review. New members of a class whose entry has a body go into that body; a class
entry without a body takes none, as its kind describes its members. The file is rewritten in place, or written to
`-o OUT`, and a summary says how many entries were kept, commented out and added. Problems outside any entry (a
kind, a set) are printed, not changed. A second `update` with nothing new changes nothing.

## What stays in C++

Only what no declaration can state:

- reading facts files, resolving entries to declarations, and the type-fit checks;
- the borrow and move machinery itself;
- the C++ meaning of a C++ type: what a pointer, a reference, an array or a lambda is.

Every name list in the plugin today moves into `std.rfacts`:

| Today | Becomes |
|---|---|
| `kindOfName` | `class ...: kind` entries |
| `accessor` | `set accessors` and the kinds that use it |
| `stdIteratorAccess`, `stdIterator` | the blanket iterator rule |
| `elementsBorrow`, `takesElement` | `owner<T, alloc = A>`, `param (element)` |
| `stdMemberResult`, `stdWritesObject`, `stdWritesParam`, `stdStoresParam` | kind rules; results by shape (`fn (returns(ref, ptr)) -> borrows self;`) |
| `emplaceKeepsArgument` | `builds T(args)` |
| `stdParamFlows` | free function entries, `named(...)` selectors |
| `stdReleasesParam`, `cReleasesParam` | `Owned<T>` parameters |
| `reinitializes` (std names) | `reinitializes` modifiers |
| `cAllocator`, `rawMemoryFunction`, `foreignPointerFunction` | C entries; raw pointers default to unsafe |
| `stdUnchecked`, `stdElementClass`, `stdNullableClass`, `stdPointerTrustingClass` | `unsafe(...)` members, `accepts(...)` |
| `stdPrimitive`, `cPrimitive`, `cPrimitiveType` | `sync_primitive` traits |
| `stdValueWrapper` | `owner<T...>` value wrappers (`pair`, `tuple`, `optional`, `variant`, `expected`) |
| the `span`/`reference_wrapper` mutable views and the polymorphic `unique_ptr` (Send/Sync) | trait impls over type patterns |

## Implementation

1. **Parser and resolver.** (Done.)
   - A lexer and recursive-descent parser produce an entry tree with source positions (`src/FactsDsl.*`).
   - A resolver matches entries to declarations lazily, on the first query for a declaration, keyed by its canonical
     declaration (`src/FactDb.*`). An entry of the class itself wins, then a rule of one of its kinds, then a blanket
     rule.
   - The `reloco-facts` check validates the files against each translation unit.
   - Golden tests are in `spec/facts`: canonical forms, syntax errors, and the resolver's matches and reports against
     a stand-in library.
2. **One query layer.** (Done: the class kinds, owner accessors, view reassignments, writer setters,
   `drop_uses`, the free functions' results, the releases (`Owned<T>`), the iterator blanket rule and the
   unchecked operations of the unsafe check, the Send/Sync and synchronization-primitive lists, the `reinitializes`
   members, the inline value wrappers, the in-place builders (`builds T(args)`), the results that are the object
   (`-> &mut Self`) or what it carries (`-> borrows *self`), the containers' allocator parameters (`alloc = A`) and
   what they own through a pointer (`owner<Box<T>, D>`), the in-place builders among the free functions
   (`make_unique<T>(args) builds T(args)`), the C allocator and raw memory functions, the Send/Sync impls over
   template arguments and the member results by shape are in `facts/std.rfacts`, built into the plugin. What stays
   in C++ is the C++ meaning of types and operators: `operator new` and `delete`, iterators' operators.)
   - `Facts`, `UnsafeCheck`, `SendSync`, `AtomicContextCheck` and `UninitCheck` ask a single `FactDb` before
     deriving.
   - The `std*` functions and name lists go.
   - `std.rfacts` is written from today's tables. The whole spec suite (core, library, rustc) has to pass unchanged
     before anything else lands: that is the proof the move lost nothing.
3. **`reloco-facts dump` and `check`.**
   - These come before third-party facts, so that the first real facts files (for structo's and microlinker's
     vendored code, and the C library) start from drafts rather than by hand.
   - `dump` writes the conservative draft, without suggestions at first.
   - `check` reports stale entries, entries that no longer fit, and contradictions with visible bodies.
   - Its tests are golden files: a mock library, the draft expected from it, and the `check` report expected for a
     hand-edited copy.
4. **Third-party facts.** (Done.)
   - Project facts files (`spec/facts/project`: found through `.clang-tidy`), refinement of std entries (stricter
     only, `spec/facts/resolve/relax_std`), and the contradiction reports in reloco-tidy itself.
   - `spec/library/F1_third_party.cpp` against a mock third-party header (a system header) with
     `F1_third_party.rfacts` next to it: good and bad cases for each kind, receiver, result form, stored parameter,
     unsafe member and function, `reinitializes`, `!Send`, `sync_primitive` and a refined std member, run under
     ASan.
5. **Bounded pointers, `Owned<T>`, `Out<T>`.** (Done.)
   - `src/BoundedCalls.cpp` checks each pointer argument of a call to a `safe fn` entry against its form; the
     unsafe check reports what fails to show it. The borrow check moves a handle into its release; the uninit check
     counts an `Out<T>` argument as initialized.
   - `spec/library/F2_bounded_calls.cpp` against a mock C library (`F2_clib.h`, a system header with bodies) and
     `F2_bounded_calls.rfacts`: good and bad cases for each form, run under ASan.
6. **`reloco-facts` suggestions and `update`.** (Done.)
   - The suggestions in the table above, each tested by taking it and checking that it fits
     (`spec/facts/dump`); `update` keeps reviewed entries, comments out stale ones and drafts new ones
     (`spec/facts/update`).
   - Body-derived `Owned<T>` (a pointer the body releases) and the contradictions with the pointer forms the call
     sites are checked against (`spec/facts/resolve/contradict`).

## Settled questions

- **Owned template arguments are listed in the kind.** `owner<K, V>` for `std::map`, `owner<Box<T>, D>` for
  `std::unique_ptr`. Each listed argument is owned and carries what it borrows; `Box<T>` means owned through a
  pointer. Arguments that are not listed (comparators, traits, hashers) carry nothing, so a new template argument is
  never owned silently.
- **Facts files describe only code reloco-tidy does not check.** Checked code keeps its facts in source
  annotations, where the analyzer derives and verifies them. An entry that resolves to a declaration in checked code
  is an error.
