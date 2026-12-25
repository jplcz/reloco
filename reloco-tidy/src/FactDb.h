// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// The facts files a translation unit is checked with (docs/reloco-tidy-facts.md), resolved to its declarations.
//
// The files are named by the `reloco.FactFiles` check option, relative to the `.clang-tidy` nearest the main file.
// They are parsed once per process; entries are bound to declarations lazily, per translation unit, by qualified
// name (inline namespaces such as libstdc++'s `__cxx11` are not part of it). `validate` reports what in the files
// does not fit the translation unit: entries naming no declaration where their namespace or class exists, signatures
// that do not fit the C++ declaration, entries about the code being checked, unknown kinds, sets and lifetimes.

#pragma once

#include "FactsDsl.h"

#include "clang/AST/ASTContext.h"
#include "clang/AST/Decl.h"
#include "clang/AST/DeclCXX.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/StringMap.h"

#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace reloco::tidy {

// One loaded facts file.
struct FactFile {
  std::string path; // absolute
  std::string text;
  facts::File tree;
};

// A class entry, with where it was written.
struct ClassEntry {
  const facts::Class *entry = nullptr;
  const FactFile *file = nullptr;
  std::string name; // qualified
};

// A function entry that applies to a declaration, and where it comes from.
struct FnEntry {
  enum class From { declared, kind, blanket } from = From::declared;
  const facts::Fn *entry = nullptr;
  const FactFile *file = nullptr;
};

class FactDb {
public:
  // The database every check shares.
  static FactDb &get();

  // The value of `reloco.FactFiles` for the translation unit being checked (`a.rfacts;b.rfacts`). Called by each
  // check as it is created; the files are loaded on the first query of the translation unit. std.rfacts, built into
  // the plugin, is always loaded first; `validateStd` checks it against the translation unit too, which walks every
  // declaration of the standard headers and is for the plugin's own tests; left as it is when not given.
  void configure(llvm::StringRef option, std::optional<bool> validateStd = std::nullopt);

  // The kind a class's entry gives it, through the kinds it names (`sequence<T>: owner<T>`): one of owner, shared,
  // view, writer, erased, guard, pinned, plain; empty without an entry or a kind.
  llvm::StringRef kindOf(const clang::CXXRecordDecl *rd);
  // The trait impls over type patterns (`impl<T> Send for span<T> where T: Send;`) of a class template
  // specialization, project files before std.rfacts, each file's in order. The first impl whose pattern matches the
  // template arguments and that applies decides: a positive impl always applies, and the trait holds when its `where`
  // bounds do; a negative impl applies when its bounds hold, and the trait then does not (why: its reason, `{T}`
  // naming what T is). nullopt: no impl decides. `bound` answers a bound other than the built-in `polymorphic` (a
  // class with virtual functions that is not final); `explain` says whether it should say why it fails.
  using TraitBound = llvm::function_ref<bool(clang::QualType, llvm::StringRef bound, bool explain)>;
  using TypeNamer = llvm::function_ref<std::string(clang::QualType)>;
  std::optional<bool> implTrait(const clang::CXXRecordDecl *rd, llvm::StringRef trait, TraitBound bound, TypeNamer name,
                                std::string *why);
  // The overload pattern that names exactly this declaration's parameters, as the resolver matches it:
  // `find(const char*, size_t)`, `first_child() const`.
  static std::string patternText(const clang::FunctionDecl *fd, llvm::StringRef name);
  // The template parameter a class's entry names as its allocator (`owner<T, alloc = A>`), by position.
  std::optional<unsigned> allocatorParam(const clang::CXXRecordDecl *rd);
  // The type argument the class owns through a pointer (`owner<Box<T>, D>`: unique_ptr), if one is listed.
  std::optional<unsigned> boxedParam(const clang::CXXRecordDecl *rd);
  // What a class's entry, or a kind it names, says of a trait (`Send`, `sync_primitive`, ...): true for `Send`,
  // false for `!Send` (with its reason, when one is written), nullopt when it says nothing.
  std::optional<bool> traitOf(const clang::CXXRecordDecl *rd, llvm::StringRef trait, std::string *reason = nullptr);
  bool hasTrait(const clang::CXXRecordDecl *rd, llvm::StringRef trait);
  // The same for a type, C types included: by its typedef names (`pthread_mutex_t`) or its record.
  std::optional<bool> typeTrait(clang::QualType t, llvm::StringRef trait);
  // Whether an entry says the object keeps its C++ parameter `i`: one borrowed for a lifetime the function does not
  // declare, which is the object's (`impl<'a> parser<'a> { fn reset(&mut self, input: &'a str); }`).
  static bool keepsParam(const facts::Fn &f, unsigned i);
  // What a function's entry says flows from its C++ parameter `i` into the result: the argument itself (`-> borrows
  // x`), or what it carries (a value result, from each named parameter); nullopt without an entry saying either.
  std::optional<bool> resultFlows(const clang::FunctionDecl *fd, unsigned i, bool itself);
  // Whether the entry takes C++ parameter `i` as `Owned<T>`: the call frees it, or takes it over.
  bool releasesParam(const clang::FunctionDecl *fd, unsigned i);
  // Whether the entry takes C++ parameter `i` as `&T`: read for the call, never written through.
  bool sharedParam(const clang::FunctionDecl *fd, unsigned i);
  // The entry's parameter `i` is `&'static T` (or `&'static mut T`): what it refers to must live as long as the
  // program, as RELOCO_REQUIRE_STATIC says in C++.
  bool staticParam(const clang::FunctionDecl *fd, unsigned i);

  // What the facts files state about a class, or null.
  const ClassEntry *classOf(const clang::CXXRecordDecl *rd);
  // The rules that apply to a function, in order: its own entries (a later file's first), then the rules of its
  // class's kinds (outer kinds first), then blanket rules. Each question takes the first rule that answers it, so a
  // member's own entry may state its safety while a kind rule states its receiver.
  llvm::ArrayRef<FnEntry> rulesOf(const clang::FunctionDecl *fd);
  // The first rule that applies, or null (what the trace reports).
  const FnEntry *fnOf(const clang::FunctionDecl *fd);
  // The first rule that states the receiver (`&self`, `&mut self`, `self`).
  const FnEntry *receiverRule(const clang::FunctionDecl *fd);
  // The first rule that states the parameters.
  const FnEntry *paramsRule(const clang::FunctionDecl *fd);
  // The parameter of the entry stating fd's parameters that C++ parameter i corresponds to, or null.
  const facts::Param *paramOf(const clang::FunctionDecl *fd, unsigned i);
  // The entry's result is an owned handle: `-> Owned<T>` (never null) or `-> Option<Owned<T>>` (null until tested).
  // What a function's result is as a handle: `Owned<T>` (never null), `Option<Owned<T>>`, a borrow of a live object
  // the library lends (`&T`: never null), or one that may be null (`Option<&T>`). Only owned handles may be released.
  enum class Ownership { none, owned, maybeNull, borrowed, maybeBorrowed };
  Ownership resultOwnership(const clang::FunctionDecl *fd);
  // The first rule that states the result (`-> T`, `-> borrows x`).
  const FnEntry *resultRule(const clang::FunctionDecl *fd);
  // Whether a rule that applies has the modifier (`reinitializes`, `might_sleep`): modifiers add up.
  bool modified(const clang::FunctionDecl *fd, llvm::StringRef modifier);
  // The first rule that states safety (`safe fn`, `unsafe("why") fn`).
  const FnEntry *safetyRule(const clang::FunctionDecl *fd);

  // A problem in a facts file, at a place in it (or, without a line, in the option naming it).
  struct Problem {
    std::string path;
    facts::Pos pos;
    std::string message;
    bool contradiction = false; // the entry fits the declaration, but the body does what the entry says it does not
  };
  // Called for each entry and each declaration it fits, with the way to report what the body contradicts
  // (BodyFacts.h: `contradictions`).
  using Fitted = llvm::function_ref<void(const facts::Fn &, const clang::FunctionDecl *,
                                         llvm::function_ref<void(facts::Pos, const std::string &)>)>;
  // Checks the facts files against the translation unit (see the file comment). `checked` tells whether a file is
  // one reloco-tidy checks (the main file, and headers its header filter selects), whose code facts files may not
  // describe.
  void validate(clang::ASTContext &ctx, llvm::function_ref<bool(llvm::StringRef file)> checked,
                llvm::function_ref<void(const Problem &)> report, Fitted fitted = {});

  // A kind item, with its file.
  struct KindEntry {
    const facts::Kind *entry = nullptr;
    const FactFile *file = nullptr;
  };

  // The text of a loaded facts file, by its absolute path.
  std::optional<llvm::StringRef> textOf(llvm::StringRef path) const;

  // A standard iterator: a class from a system header with an `iterator_category`, its own or a base's.
  static bool systemIterator(clang::QualType t);

  // A declaration's qualified name as facts files write it: namespaces and classes joined by `::`, without inline
  // namespaces, anonymous namespaces' contents excluded (empty name).
  static std::string qualifiedName(const clang::NamedDecl *d);

private:
  FactDb();
  void bind(clang::ASTContext &ctx);
  const FactFile *load(const std::string &path, std::vector<Problem> &problems, int depth);
  void index();
  void indexTraitImpls();
  std::optional<bool> traitIn(const facts::Class &c, llvm::StringRef trait, std::string *reason);

  std::string option_;
  bool validateStd_ = false;
  const FactFile *std_ = nullptr; // the built-in std.rfacts
  std::optional<Problem> stdProblem_;
  std::string base_; // the directory relative paths start from, for the bound translation unit
  const clang::ASTContext *bound_ = nullptr;
  std::vector<Problem> loadProblems_;

  llvm::StringMap<std::unique_ptr<FactFile>> files_; // every file parsed, by absolute path
  std::vector<const FactFile *> active_;             // the files of the bound translation unit, `use`s included

  // The active files' entries by qualified name.
  llvm::StringMap<std::vector<ClassEntry>> classes_;
  struct FnIndexEntry {
    const facts::Fn *entry = nullptr;
    const FactFile *file = nullptr;
  };
  llvm::StringMap<std::vector<FnIndexEntry>> functions_; // free functions, and members by `class::member`
  llvm::StringMap<std::vector<FnIndexEntry>> wildcards_; // members of a class matched by set or predicate, by class
  llvm::StringMap<KindEntry> kinds_;
  llvm::StringMap<const facts::Set *> sets_;
  struct Blanket {
    const facts::Impl *entry = nullptr;
    const FactFile *file = nullptr;
    std::string ns;
  };
  std::vector<Blanket> blankets_;
  struct TraitImpl {
    const facts::Impl *entry = nullptr;
    const FactFile *file = nullptr;
  };
  llvm::StringMap<std::vector<TraitImpl>> traitImpls_; // by the qualified name of the class they are for

  // Per declaration, what applies (null: nothing); the entries themselves stay put in the deques.
  llvm::DenseMap<const clang::Decl *, const ClassEntry *> classCache_;
  llvm::DenseMap<const clang::Decl *, const std::vector<FnEntry> *> fnCache_;
  std::deque<ClassEntry> classStore_;
  std::deque<std::vector<FnEntry>> fnStore_;

  friend class FactMatcher;
};

} // namespace reloco::tidy
