// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// reloco-facts: the facts files named by the `reloco.FactFiles` option fit the translation unit (FactDb::validate).
// Problems are reported at their place in the facts file.
//
// With RELOCO_TIDY_VALIDATE_STD_FACTS set, the built-in std.rfacts is checked as well (the plugin's own tests).
// With RELOCO_TIDY_TRACE_FACTS set, it also reports, at each call and each variable of a class type in the main
// file, which entry applies there: the golden tests of the resolver (spec/facts/resolve) read that.
#pragma once

#include "clang-tidy/ClangTidyCheck.h"

#include "llvm/ADT/StringMap.h"

namespace reloco::tidy {

class FactsCheck : public clang::tidy::ClangTidyCheck {
public:
  FactsCheck(llvm::StringRef name, clang::tidy::ClangTidyContext *context);
  void registerMatchers(clang::ast_matchers::MatchFinder *finder) override;
  void check(const clang::ast_matchers::MatchFinder::MatchResult &result) override;
  void storeOptions(clang::tidy::ClangTidyOptions::OptionMap &opts) override;

private:
  clang::SourceLocation at(clang::SourceManager &sm, llvm::StringRef path, unsigned line, unsigned column);
  clang::tidy::ClangTidyContext *context_;
  std::string files_;
  bool trace_ = false;
  bool validateStd_ = false;
  const clang::SourceManager *sm_ = nullptr;
  llvm::StringMap<clang::FileID> buffers_; // each facts file, as a buffer of the current SourceManager
};

} // namespace reloco::tidy
