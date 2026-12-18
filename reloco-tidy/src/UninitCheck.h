// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// reloco-uninit: a local is initialized before it is used, on every path (Rust's E0381). A local whose declaration
// leaves it indeterminate must be assigned as a whole first. Reading it before then is an error everywhere, unsafe
// code included; handing it out (its address, a mutable reference, a member write) is allowed only in unsafe code,
// which vouches that the memory gets initialized, as with Rust's MaybeUninit.
//
// A constructor initializes every member and base it builds (Rust sets every field in the struct expression): one
// whose default initialization would leave it indeterminate needs a default member initializer, a written
// initializer, or an assignment as a whole at the start of the body, before anything else touches the object.
// A member marked RELOCO_UNSAFE is raw storage its class initializes by other means (MaybeUninit), and union
// members are left to unsafe code (reading one is unsafe).
#pragma once

#include "Unsafe.h"

#include "clang-tidy/ClangTidyCheck.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"

#include <memory>

namespace reloco::tidy {

class UninitCheck : public clang::tidy::ClangTidyCheck {
public:
  using ClangTidyCheck::ClangTidyCheck;
  void registerMatchers(clang::ast_matchers::MatchFinder *finder) override;
  void check(const clang::ast_matchers::MatchFinder::MatchResult &result) override;
  bool isLanguageVersionSupported(const clang::LangOptions &lo) const override { return lo.CPlusPlus; }

private:
  void checkConstructor(const clang::CXXConstructorDecl *ctor, clang::ASTContext &ctx);
  void checkConstructionDispatch(const clang::CXXMethodDecl *special);
  // The type's default initialization leaves some of it indeterminate. Memoized per class.
  bool indeterminate(clang::QualType t);
  llvm::DenseMap<const clang::RecordDecl *, bool> records_;
  std::shared_ptr<UnsafeRegions> regions_ = std::make_shared<UnsafeRegions>();
  llvm::DenseSet<unsigned> reported_; // template instantiations repeat their pattern's reports
};

} // namespace reloco::tidy
