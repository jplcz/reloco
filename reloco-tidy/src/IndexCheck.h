// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// reloco-index (rule C20): indexes that are very likely a mistake. Safe code checks every index when it runs, so there
// is nothing to prove; in unsafe code nothing does, and the reason given there covers an index without any check. What
// is reported is code whose own checks are wrong:
//
//  * in unsafe code, a signed index that is checked against an upper limit but never against 0;
//  * in unsafe code, an index whose own limit (a mask, a remainder, a comparison with a constant) goes past the end of
//    an array of known size;
//  * anywhere, a product computed in 32 bits and then widened to 64 without a word (Rust has no such conversion),
//    unless the values it can have are seen to fit: a size or an index that has wrapped before it was widened;
//  * anywhere, a sum or product that is a size (of an allocation, in a check against a limit, handed to first(),
//    subspan(), reserve() and the like), unless it is shown not to wrap. What a class computes from its own fields
//    alone is reported only with the option reloco-index.Strict;
//  * anywhere, a value in volatile memory or an atomic that is compared, and then read again to be used;
//  * anywhere, a written cast to a type that the code's own limit for the value does not fit.
#pragma once

#include "Ranges.h"
#include "Unsafe.h"

#include "clang-tidy/ClangTidyCheck.h"

#include "llvm/ADT/DenseSet.h"

#include <memory>

namespace reloco::tidy {

class IndexCheck : public clang::tidy::ClangTidyCheck {
public:
  IndexCheck(llvm::StringRef name, clang::tidy::ClangTidyContext *context)
      : ClangTidyCheck(name, context), strict_(Options.get("Strict", false)) {}
  void storeOptions(clang::tidy::ClangTidyOptions::OptionMap &options) override {
    Options.store(options, "Strict", strict_);
  }
  void registerMatchers(clang::ast_matchers::MatchFinder *finder) override;
  void check(const clang::ast_matchers::MatchFinder::MatchResult &result) override;
  bool isLanguageVersionSupported(const clang::LangOptions &lo) const override { return lo.CPlusPlus; }

private:
  void index(const clang::Expr *use, const clang::Expr *index, std::optional<std::uint64_t> size,
             clang::ASTContext &ctx, bool nothingChecks);
  void widened(const clang::ImplicitCastExpr *cast, clang::ASTContext &ctx);

  void sizeArgument(const clang::CallExpr *call, clang::ASTContext &ctx);
  void outOfRange(const clang::CallExpr *call, clang::ASTContext &ctx);
  void roundedUp(const clang::BinaryOperator *b, clang::ASTContext &ctx);
  void sizeCompared(const clang::BinaryOperator *b, clang::ASTContext &ctx);
  void computed(const clang::Expr *size, clang::ASTContext &ctx);
  void readAgain(const clang::Expr *read, clang::ASTContext &ctx);
  void cut(const clang::ExplicitCastExpr *cast, clang::ASTContext &ctx);

  std::shared_ptr<UnsafeRegions> regions_ = std::make_shared<UnsafeRegions>();
  std::unique_ptr<Changes> changes_;
  llvm::DenseSet<unsigned> reported_;
  bool strict_;
};

} // namespace reloco::tidy
