// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

#include "Facts.h"
#include "Unsafe.h"

#include "clang-tidy/ClangTidyCheck.h"

namespace reloco::tidy {

class BorrowCheck : public clang::tidy::ClangTidyCheck {
public:
  using ClangTidyCheck::ClangTidyCheck;
  void registerPPCallbacks(const clang::SourceManager &sm, clang::Preprocessor *pp,
                           clang::Preprocessor *moduleExpanderPP) override;
  void registerMatchers(clang::ast_matchers::MatchFinder *finder) override;
  // Unsafe code is trusted: nothing in it is reported.
  bool unsafeAt(clang::SourceLocation loc) const { return sm_ && regions_->contains(*sm_, loc); }
  void check(const clang::ast_matchers::MatchFinder::MatchResult &result) override;
  bool isLanguageVersionSupported(const clang::LangOptions &lo) const override { return lo.CPlusPlus; }

private:
  Facts facts_;
  std::shared_ptr<UnsafeRegions> regions_ = std::make_shared<UnsafeRegions>();
  const clang::SourceManager *sm_ = nullptr;
};

} // namespace reloco::tidy
