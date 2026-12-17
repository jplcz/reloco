// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Static strings: a pointer type marked [[clang::annotate_type("reloco_static_str")]] (RELOCO_STATIC_STR) points at
// storage that lives for the whole program, Rust's &'static str. Such a pointer carries no borrow; in exchange,
// reloco-static-string proves every value that enters one is static.
#pragma once

#include "Unsafe.h"

#include "clang-tidy/ClangTidyCheck.h"

namespace reloco::tidy {

// The type, or the type a typedef of it names, carries the static-string mark.
bool isStaticString(clang::QualType t);

// The value has static storage: a string literal, __func__, a null pointer, the address of a static object, or
// a value of a static-string type.
bool isStaticValue(const clang::Expr *e, int depth = 0);

class StaticStringCheck : public clang::tidy::ClangTidyCheck {
public:
  using ClangTidyCheck::ClangTidyCheck;
  void registerPPCallbacks(const clang::SourceManager &sm, clang::Preprocessor *pp,
                           clang::Preprocessor *moduleExpanderPP) override;
  void registerMatchers(clang::ast_matchers::MatchFinder *finder) override;
  void check(const clang::ast_matchers::MatchFinder::MatchResult &result) override;
  bool isLanguageVersionSupported(const clang::LangOptions &lo) const override { return lo.CPlusPlus; }

private:
  void require(const clang::Expr *value, clang::QualType into, const clang::SourceManager &sm, bool marked = false);

  std::shared_ptr<UnsafeRegions> regions_ = std::make_shared<UnsafeRegions>();
};

} // namespace reloco::tidy
