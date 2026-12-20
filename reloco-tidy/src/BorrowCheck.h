// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

#include "Unsafe.h"

#include "Facts.h"
#include "Unsafe.h"

#include "clang-tidy/ClangTidyCheck.h"

#include <set>

namespace reloco::tidy {

class BorrowCheck : public clang::tidy::ClangTidyCheck {
public:
  using ClangTidyCheck::ClangTidyCheck;
  void registerMatchers(clang::ast_matchers::MatchFinder *finder) override;
  // Unsafe code is borrow-checked like any other, as in Rust: unsafe only permits the operations reloco-unsafe
  // reports. A deliberate exception is a NOLINT with its reason.
  void check(const clang::ast_matchers::MatchFinder::MatchResult &result) override;
  bool isLanguageVersionSupported(const clang::LangOptions &lo) const override { return lo.CPlusPlus; }

private:
  // Rule B9: one member keeping a borrow of another of the same object.
  void checkMembers(const clang::CXXRecordDecl *rd);
  void checkOwner(const clang::CXXRecordDecl *rd);
  void checkOwnerConversions(const clang::FunctionDecl *fn);
  bool borrowsMember(const clang::Expr *e, const clang::FieldDecl *y, int depth);
  Facts facts_;
  std::set<unsigned> memberReported_;

public:
  std::shared_ptr<UnsafeRegions> regions_ = std::make_shared<UnsafeRegions>();
  const clang::FunctionDecl *fn_ = nullptr; // the function being checked
};

} // namespace reloco::tidy
