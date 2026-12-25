// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Static strings: a pointer type marked [[clang::annotate_type("reloco_static_str")]] (RELOCO_STATIC_STR) points at
// storage that lives for the whole program, Rust's &'static str. Such a pointer carries no borrow; in exchange,
// reloco-static-string proves every value that enters one is static.
#pragma once

#include "StaticValue.h"
#include "Unsafe.h"

#include "clang-tidy/ClangTidyCheck.h"

namespace reloco::tidy {

class StaticStringCheck : public clang::tidy::ClangTidyCheck {
public:
  using ClangTidyCheck::ClangTidyCheck;
  void registerMatchers(clang::ast_matchers::MatchFinder *finder) override;
  void check(const clang::ast_matchers::MatchFinder::MatchResult &result) override;
  bool isLanguageVersionSupported(const clang::LangOptions &lo) const override { return lo.CPlusPlus; }

private:
  void require(const clang::Expr *value, clang::QualType into, const clang::SourceManager &sm, bool marked = false);

  std::shared_ptr<UnsafeRegions> regions_ = std::make_shared<UnsafeRegions>();
};

} // namespace reloco::tidy
