// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// reloco-unsafe: operations only unsafe code may perform, because the analyzer cannot prove them sound and they
// are trivial to misuse. Raw allocation and release (`new`, `delete`, the `operator new`/`operator delete`
// functions, the C allocator) belong to owner types; safe code goes through them. Calling into the unsafe tier
// (unsafe_* functions) is unsafe too, as calling an `unsafe fn` is in Rust: the caller takes over its duties.
#pragma once

#include "Facts.h"
#include "SendSync.h"

#include "Unsafe.h"

#include "clang-tidy/ClangTidyCheck.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"

#include <deque>
#include <string>

namespace reloco::tidy {

class UnsafeCheck : public clang::tidy::ClangTidyCheck {
public:
  using ClangTidyCheck::ClangTidyCheck;
  void registerMatchers(clang::ast_matchers::MatchFinder *finder) override;
  void check(const clang::ast_matchers::MatchFinder::MatchResult &result) override;
  bool isLanguageVersionSupported(const clang::LangOptions &lo) const override { return lo.CPlusPlus; }

private:
  std::shared_ptr<UnsafeRegions> regions_ = std::make_shared<UnsafeRegions>();
  // Dereferences are also checked in template instantiations (where a dependent operand turns out to be a raw
  // pointer); each written location is reported once.
  llvm::DenseSet<std::pair<unsigned, unsigned>> reported_;
  std::deque<std::string> reasons_; // reasons built for a report (a bounded call's), which `what` refers to
  llvm::DenseSet<unsigned> wrapped_; // bodies of unsafe functions a fix wraps already (one per template, too)
  void reportInUnsafeFn(clang::SourceLocation loc, llvm::StringRef what, const UnsafeFn &uf,
                        const clang::SourceManager &sm);
  // A type whose value outside code may not set freely (Rust's unsafe fields): a raw object pointer, an array of
  // them, or a class with a public field of such a type. Memoized per class.
  bool unsafeFieldType(clang::QualType t);
  llvm::DenseMap<const clang::RecordDecl *, bool> unsafeRecords_;
  // A `const` global is a Rust `static`: its type must be Sync (a `cell` inside is not).
  Facts facts_;
  SendSync traits_{facts_};
};

} // namespace reloco::tidy
