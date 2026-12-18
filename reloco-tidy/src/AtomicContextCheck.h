// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// reloco-atomic-context (rule T3): no sleeping in atomic context, and no atomic-only call outside it, as the Linux
// kernel's might_sleep() checks at run time and Rust for Linux's klint checks statically.
//
//  * A RELOCO_MIGHT_SLEEP function, or one that calls such a function through bodies the analysis can see, must not
//    be called while atomic context may be held.
//  * A RELOCO_ATOMIC_ONLY function (per-CPU data) must only be called while atomic context is held.
//  * Atomic context is held by a live RELOCO_ATOMIC_SCOPE object (to the end of its block, where its destructor
//    runs), a guard specialised over a RELOCO_ATOMIC_LOCK, between RELOCO_ENTER_ATOMIC and RELOCO_LEAVE_ATOMIC calls,
//    in a function taking a RELOCO_ATOMIC_TOKEN, in a RELOCO_ATOMIC_ONLY / RELOCO_ATOMIC_ENTRY function, and in a
//    lambda passed for a RELOCO_ATOMIC_CALLBACK parameter.
//
// A forward dataflow over the CFG tracks the least and greatest atomic depth on the paths reaching each point:
// "may sleep" is reported when the greatest is positive, "needs atomic context" when the least is zero. Nothing
// exempts a call (unsafe code switches no check off); a single report is silenced with NOLINT and a reason.
#pragma once

#include "clang-tidy/ClangTidyCheck.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"

#include <string>

namespace reloco::tidy {

class AtomicContextCheck : public clang::tidy::ClangTidyCheck {
public:
  using ClangTidyCheck::ClangTidyCheck;
  void registerMatchers(clang::ast_matchers::MatchFinder *finder) override;
  void check(const clang::ast_matchers::MatchFinder::MatchResult &result) override;
  bool isLanguageVersionSupported(const clang::LangOptions &lo) const override { return lo.CPlusPlus; }

private:
  class Analysis;
  // Why a function may sleep ("mutex::lock", "helper -> mutex::lock"); empty when it does not.
  llvm::DenseMap<const clang::FunctionDecl *, std::string> sleepMemo_;
  llvm::DenseSet<const clang::FunctionDecl *> sleepBusy_;
  llvm::DenseSet<unsigned> reported_;
};

} // namespace reloco::tidy
