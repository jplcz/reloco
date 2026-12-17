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
// instantiation needs it, and wrong when none does.
#pragma once

#include "Facts.h"

#include "clang-tidy/ClangTidyCheck.h"

#include "llvm/ADT/MapVector.h"

namespace reloco::tidy {

class AnnotationCheck : public clang::tidy::ClangTidyCheck {
public:
  using ClangTidyCheck::ClangTidyCheck;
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
  };
  struct FunctionHints {
    llvm::SmallVector<Hint, 4> bound;   // lifetimebound on parameter i
    llvm::SmallVector<Hint, 4> capture; // lifetime_capture_by(this) on parameter i
    Hint boundThis;                     // lifetimebound on the implicit object
  };
  struct ClassHints {
    Hint owner;   // [[gsl::Owner]]
    Hint pointer; // [[gsl::Pointer]]
  };

  void function(const clang::FunctionDecl *fd);
  void record(const clang::CXXRecordDecl *rd);

  Facts facts_;
  llvm::MapVector<const clang::FunctionDecl *, FunctionHints> functions_;
  llvm::MapVector<const clang::CXXRecordDecl *, ClassHints> classes_;
};

} // namespace reloco::tidy
