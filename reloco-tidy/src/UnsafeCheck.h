// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// reloco-unsafe: operations only unsafe code may perform, because the analyzer cannot prove them sound and they
// are trivial to misuse. Raw allocation and release (`new`, `delete`, the `operator new`/`operator delete`
// functions, the C allocator) belong to owner types; safe code goes through them. Calling into the unsafe tier
// (unsafe_* functions) is unsafe too, as calling an `unsafe fn` is in Rust: the caller takes over its duties.
#pragma once

#include "Unsafe.h"

#include "clang-tidy/ClangTidyCheck.h"

namespace reloco::tidy {

class UnsafeCheck : public clang::tidy::ClangTidyCheck {
public:
  using ClangTidyCheck::ClangTidyCheck;
  void registerPPCallbacks(const clang::SourceManager &sm, clang::Preprocessor *pp,
                           clang::Preprocessor *moduleExpanderPP) override;
  void registerMatchers(clang::ast_matchers::MatchFinder *finder) override;
  void check(const clang::ast_matchers::MatchFinder::MatchResult &result) override;
  bool isLanguageVersionSupported(const clang::LangOptions &lo) const override { return lo.CPlusPlus; }

private:
  std::shared_ptr<UnsafeRegions> regions_ = std::make_shared<UnsafeRegions>();
};

} // namespace reloco::tidy
