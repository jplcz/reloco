// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// reloco-annotation: the lifetime hints other tools read must say what the code does.
//
// Clang's own dangling checks (-Wdangling, -Wdangling-capture) see only the hints: [[clang::lifetimebound]],
// [[clang::lifetime_capture_by]], [[gsl::Owner]] and [[gsl::Pointer]]. reloco-tidy derives the same facts from the
// code, so it requires each hint where the code needs it and reports each one the code contradicts. It never
// takes a hint as a fact.
//
// A template is judged over all its instantiations in the translation unit: a hint is needed when any
// instantiation needs it, and wrong when none does. A function in unsafe code does what the analysis cannot follow
// (adopting a raw pointer), so its hints are its author's. Class hints follow from the class's shape, and owners are
// written in unsafe code, so they are checked there too.
#pragma once

#include <map>

#include "Facts.h"

#include "Unsafe.h"
#include "llvm/ADT/DenseSet.h"

#include "clang-tidy/ClangTidyCheck.h"

#include "llvm/ADT/MapVector.h"

namespace reloco::tidy {

class AnnotationCheck : public clang::tidy::ClangTidyCheck {
public:
  AnnotationCheck(llvm::StringRef name, clang::tidy::ClangTidyContext *context) : ClangTidyCheck(name, context) {
    facts_.honorHints = false; // what the code needs, apart from what is written
    proven_.honorHints = false;
    proven_.indirectFlows = false;
  }
  void registerMatchers(clang::ast_matchers::MatchFinder *finder) override;
  void check(const clang::ast_matchers::MatchFinder::MatchResult &result) override;
  void onEndOfTranslationUnit() override;
  bool isLanguageVersionSupported(const clang::LangOptions &lo) const override { return lo.CPlusPlus; }

private:
  // One hint: some instantiation needs it, some instantiation makes it true, it is written, anything was analysed.
  struct Hint {
    bool needed = false;
    bool justified = false;
    bool written = false;
    bool seen = false;
    // The result carries only what the argument's referents carry (Rust's `&'t [Op<'s>] -> E<'s>`): lifetimebound,
    // which binds the argument, would overstate it.
    bool inner = false;
    bool unseen = false; // its callers may see only a declaration: an inner flow must be named (RELOCO_LT_INNER)
    bool flows = false;  // the result refers to the argument or carries what it carries
  };
  struct FunctionHints {
    llvm::SmallVector<Hint, 4> bound;                           // lifetimebound on parameter i
    llvm::SmallVector<Hint, 4> capture;                         // lifetime_capture_by(this) on parameter i
    Hint boundThis;                                             // lifetimebound on the implicit object
    llvm::SmallVector<Hint, 4> releases;                        // RELOCO_FREES naming parameter i
    llvm::SmallVector<Hint, 4> statik;                          // RELOCO_REQUIRE_STATIC on parameter i
    std::map<std::pair<unsigned, unsigned>, Hint> captureParam; // lifetime_capture_by(j) on parameter i
    std::map<unsigned, Hint> thisInto; // lifetime_capture_by(j) after the parameter list (the object lent to j)
  };
  struct ClassHints {
    Hint owner;   // [[gsl::Owner]]
    Hint pointer; // [[gsl::Pointer]]
    bool carriesButOwns = false; // carries borrows, but owns memory too: an Owner whose source a lifetimebound names
    // RELOCO_SHARED_OWNER's shape: seen, has copies from shared owners, one of them retains, destructor releases.
    bool sharedSeen = false;
    bool sharedCopies = false;
    bool sharedRetains = false;
    bool sharedReleases = false;
    // RELOCO_PIN_LINK's shape: seen, cannot be copied or moved, has a destructor that does something (unlinks).
    bool pinSeen = false;
    bool pinMovable = false;
    bool pinUnlinks = false;
  };

  void function(const clang::FunctionDecl *fd, bool hints);
  void storeHints(const clang::FunctionDecl *fd, const clang::CXXMethodDecl *md, unsigned i, bool member, bool ctor,
                  FunctionHints &h);
  void releaseIndexes(const clang::FunctionDecl *fd);
  void namedLifetimes(const clang::FunctionDecl *fd, bool apart, bool hints);
  void record(const clang::CXXRecordDecl *rd);

  Facts facts_;
  Facts proven_; // facts_ without assumptions about indirect calls, with caches of its own
  Facts declared_; // with what calls declare: a borrow that a callee's unsafe code hides still justifies a hint
  llvm::DenseSet<const clang::Decl *> namedChecked_; // functions and classes whose named lifetimes were checked
  llvm::DenseSet<const clang::Attr *> badIndex_;     // RELOCO_FREES indexes past the parameters, reported once
  llvm::DenseSet<const clang::Decl *> unboundRefused_; // RELOCO_UNBOUND_RESULT on safe functions, reported once
  std::shared_ptr<UnsafeRegions> regions_ = std::make_shared<UnsafeRegions>();
  llvm::MapVector<const clang::FunctionDecl *, FunctionHints> functions_;
  llvm::MapVector<const clang::CXXRecordDecl *, ClassHints> classes_;
};

} // namespace reloco::tidy
