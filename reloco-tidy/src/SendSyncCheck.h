// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// reloco-send-sync (rule T1): what a thread boundary takes is Send, and what it shares is Sync, as Rust's
// spawn<F: Send> and Sync bounds require. A boundary is a parameter marked RELOCO_REQUIRE_SEND or
// RELOCO_REQUIRE_SYNC, and the arguments of std::thread's and std::jthread's constructors and of std::async. A
// type-erased callable built from a closure at the call is checked as that closure. Unsafe code is checked too:
// as in Rust, a type that is Send although its members are not says so in a declared (unsafe) impl.
#pragma once

#include "Facts.h"
#include "SendSync.h"

#include "clang-tidy/ClangTidyCheck.h"

#include "llvm/ADT/DenseSet.h"

namespace reloco::tidy {

class SendSyncCheck : public clang::tidy::ClangTidyCheck {
public:
  using ClangTidyCheck::ClangTidyCheck;
  void registerMatchers(clang::ast_matchers::MatchFinder *finder) override;
  void check(const clang::ast_matchers::MatchFinder::MatchResult &result) override;
  bool isLanguageVersionSupported(const clang::LangOptions &lo) const override { return lo.CPlusPlus; }

private:
  void argument(const clang::FunctionDecl *fd, unsigned param, const clang::Expr *arg,
                const clang::SourceManager &sm);
  Facts facts_;
  SendSync traits_{facts_};
  llvm::DenseSet<unsigned> reported_;
};

} // namespace reloco::tidy
