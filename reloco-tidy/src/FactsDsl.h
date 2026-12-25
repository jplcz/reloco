// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Facts files (docs/reloco-tidy-facts.md): trusted, Rust-shaped declarations of code reloco-tidy does not check,
// modelled on Rust 2024's `unsafe extern` blocks. This header is the syntax only: the tree a file parses to, the
// parser, and a printer that writes the tree back in canonical form. Resolving entries to clang declarations is
// done elsewhere. It depends on LLVM Support only, so the plugin and the reloco-facts tool share it.

#pragma once

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/raw_ostream.h"

#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace reloco::tidy::facts {

// A place in a facts file, from 1.
struct Pos {
  unsigned line = 0;
  unsigned column = 0;
};

// A name as written: an identifier or a path (`a::b`), or a quoted C++ name or overload pattern (`"operator*"`,
// `"find(const char*, size_t)"`).
struct Name {
  std::string text;
  bool quoted = false;
  Pos pos;
};

struct Type;
using TypePtr = std::unique_ptr<Type>;

// A generic argument: a lifetime (`'a`), a type (`T`, `Box<T>`), or a named one (`alloc = A`, `free = fclose`).
struct TypeArg {
  std::string lifetime; // without the quote; set for a lifetime argument
  std::string key;      // set for a named argument
  TypePtr type;         // set for a type or a named argument
};

// A type as a facts file writes it.
struct Type {
  enum class Kind {
    path,  // `u8`, `CStr`, `Owned<T, free = f>`, `owner<T>`, `named(result, dest)` (with call arguments)
    ref,   // `&'a mut T`
    ptr,   // `*const T`, `*mut T`
    slice, // `[T; n]`, under a reference: n elements, n another parameter or a number
    infer, // `_`: whatever reloco-tidy derives
    rest,  // `..`: any further arguments
  } kind = Kind::path;
  Pos pos;
  std::string path;                      // path: the name, `a::b` joined
  std::vector<TypeArg> args;             // path: `<...>`
  std::optional<std::vector<Name>> call; // path: `(...)` after it, as in `named(result, dest)`
  std::string lifetime;                  // ref: without the quote
  bool mut = false;                      // ref, ptr
  bool constant = false;                 // path, in a type pattern: `span<const T>` matches a const argument
  TypePtr inner;                         // ref, ptr, slice
  std::string count;                     // slice
};

// A bound in a class, type or kind header: a kind (`owner<T>`, `view<'a>`) or a trait (`Send`, `!Sync`).
struct Bound {
  bool negated = false;
  TypePtr type;
  std::string reason; // `!Send("a lock guard is released where it was taken")`: why the trait does not hold
};

// A predicate in a member or parameter selector: `const`, `returns(ref)`, `named(result, dest)`.
struct Predicate {
  std::string name;
  std::vector<Name> args;
  bool hasArgs = false;
  Pos pos;
};

// Which members or declarations an entry is about.
struct Selector {
  enum class Kind {
    name,       // `crc32`, `"operator[]"`, or a set's name (told apart when resolving)
    names,      // `{ begin, end }`
    predicates, // `(const)`, `(element, position)`
  } kind = Kind::name;
  std::vector<Name> names;
  std::vector<Predicate> predicates;
  Pos pos;
};

// A function parameter.
struct Param {
  enum class Kind {
    self,       // `self`: consumed
    selfRef,    // `&self`, `&'a self`
    selfMutRef, // `&mut self`
    named,      // `x: T`, `_: T`
    rest,       // `..`: any further parameters
  } kind = Kind::named;
  std::string lifetime; // selfRef, selfMutRef
  std::string name;     // named
  TypePtr type;         // named
  Pos pos;
};

// What a result is, when it is not written as a type: `borrows self`, `borrows *self`, `borrows x`.
struct Borrows {
  enum class Kind { self, selfsBorrows, param } kind = Kind::self;
  std::string param;
};

// A modifier after a signature, or an effect of a parameter rule: `reinitializes`, `might_sleep`,
// `accepts(literal, null)`, `builds T(args)`, `carries`, `borrows nothing`.
struct Modifier {
  std::string name;       // the words before any argument list, joined by spaces (`borrows nothing`)
  std::vector<Name> args; // `(...)`, strings quoted
  bool hasArgs = false;
  TypePtr type; // `builds T(args)`: T
  Pos pos;
};

// A function or a member rule.
struct Fn {
  enum class Safety { unstated, safe, unsafe } safety = Safety::unstated;
  std::string reason; // unsafe("reason")
  Selector selector;
  std::vector<std::string> generics; // `'a` (with the quote) or `T`
  std::optional<std::vector<Param>> params;
  TypePtr result;
  std::optional<Borrows> borrows; // a result written `borrows ...`
  std::vector<Modifier> modifiers;
  Pos pos;
};

// `param (element) carries;`
struct ParamRule {
  Selector selector;
  std::vector<Modifier> effects;
  Pos pos;
};

using Member = std::variant<Fn, ParamRule>;

// `class name<P...>: bounds { members }` or `type name: bounds;`
struct Class {
  bool cType = false; // written `type` (a C struct or an opaque handle)
  Name name;
  std::vector<std::string> generics;
  // By generic: the specialization it matches (`class optional<&T>`: a template argument `const T &`), or null for a
  // plain parameter. An entry with a pattern applies to the specializations it matches, before the plain entry.
  std::vector<TypePtr> pattern;
  std::vector<Bound> bounds;
  std::optional<std::vector<Member>> members;
  Pos pos;
};

// `impl<P...> target where preds { members }`
// `impl<I> I where ... { members }` (a blanket rule), `impl cls { members }`, or a trait impl over a type pattern:
// `impl<T> Send for span<T> where T: Send;`, `impl<T> !Send("why") for unique_ptr<T> where T: polymorphic;`.
struct Impl {
  std::vector<std::string> generics;
  std::optional<Bound> trait; // a trait impl: the trait, negated or not; it has no members
  TypePtr target;
  std::vector<std::vector<std::string>> where; // each clause as its words: `I has type iterator_category`, `T : Send`
  std::vector<Member> members;
  Pos pos;
};

// `kind name<P...>: bounds { members }`, or `kind name: bounds;` (made of other kinds only)
struct Kind {
  std::string name;
  std::vector<std::string> generics;
  std::vector<Bound> bounds;
  std::vector<Member> members;
  Pos pos;
};

// `set name = { a, b };`
struct Set {
  std::string name;
  std::vector<Name> names;
  Pos pos;
};

using Item = std::variant<Class, Impl, Fn, Kind, Set>;

// `unsafe extern "C++" namespace a::b in "lib/header.h" { items }`
struct Block {
  std::string abi;    // "C" or "C++"
  std::string ns;     // `a::b`, empty for the global namespace
  std::string header; // `in "zlib.h"`: the header that declares the block's entries, empty when not named
  std::vector<Item> items;
  Pos pos;
};

// `use "file";`
struct Use {
  std::string path;
  Pos pos;
};

using TopItem = std::variant<Use, Block, Kind, Set>;

struct File {
  std::vector<TopItem> items;
};

struct Error {
  Pos pos;
  std::string message;
};

// Parses a whole facts file. On a syntax error, the first one is returned and no tree.
std::variant<File, Error> parse(llvm::StringRef text);

// Writes the tree in canonical form: one item per line, members indented, single spaces. Parsing the output gives
// the same tree, and printing that gives the same text.
void print(const File &file, llvm::raw_ostream &os);

} // namespace reloco::tidy::facts
