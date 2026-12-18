// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// reloco-send-sync (rule T1): what a thread boundary takes is Send, and what it shares is Sync, as Rust's
// spawn<F: Send> and Sync bounds require. A boundary is a parameter marked RELOCO_REQUIRE_SEND or
// RELOCO_REQUIRE_SYNC, and the arguments of std::thread's and std::jthread's constructors and of std::async. A
// type-erased callable built from a closure at the call is checked as that closure. Unsafe code is checked too:
// as in Rust, a type that is Send although its members are not says so in a declared (unsafe) impl. Coroutines
// (rule T4): what a coroutine holds across a suspension that may resume it on another thread must be Send.
#pragma once

#include "Facts.h"
#include "SendSync.h"

#include "clang-tidy/ClangTidyCheck.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallVector.h"

#include <optional>
#include <string>

namespace reloco::tidy {

class SendSyncCheck : public clang::tidy::ClangTidyCheck {
public:
  using ClangTidyCheck::ClangTidyCheck;
  void registerMatchers(clang::ast_matchers::MatchFinder *finder) override;
  void check(const clang::ast_matchers::MatchFinder::MatchResult &result) override;
  bool isLanguageVersionSupported(const clang::LangOptions &lo) const override { return lo.CPlusPlus; }

private:
  void argument(const clang::FunctionDecl *fd, unsigned param, const clang::Expr *arg, const clang::SourceManager &sm);

  // Coroutines (rule T4, SendSyncCoroutine.cpp). A coroutine changes thread at a suspension whose awaiter sends
  // its handle to another thread (the handle parameter of await_suspend requires Send) or that awaits a task whose
  // coroutine may itself finish on another thread. What is alive across such a suspension must be Send.
  struct Origins {
    llvm::SmallVector<const clang::FunctionDecl *, 2> fns; // the functions whose calls made the tasks
    // Task parameters that declare where their task finishes (true: it may finish on another thread).
    llvm::SmallVector<std::pair<const clang::ParmVarDecl *, bool>, 1> params;
    bool unknown = false; // a task whose making is not visible here
    bool any() const { return !fns.empty() || !params.empty() || unknown; }
  };
  struct Crossing {
    bool crosses = false;
    std::string reason;
    const clang::FunctionDecl *undeclared = nullptr; // a task's coroutine neither visible nor declared
  };
  void coroutine(const clang::FunctionDecl *fd, clang::ASTContext &ctx);
  Origins origins(const clang::Expr *e, int depth = 0);
  Crossing crossing(const clang::CoroutineSuspendExpr *e);
  std::optional<bool> derivedMigrates(const clang::FunctionDecl *fd);
  bool migrates(const clang::FunctionDecl *fd);
  bool taskSend(const Origins &o, std::string *why);
  bool valueSend(const clang::Expr *e, clang::QualType t, std::string *why);
  void staysArgument(const clang::FunctionDecl *fd, unsigned param, const clang::Expr *arg,
                     const clang::SourceManager &sm);
  void heldAcross(const clang::FunctionDecl *fn, const clang::CoroutineSuspendExpr *e, const Crossing &c,
                  clang::ASTContext &ctx);

  Facts facts_;
  SendSync traits_{facts_};
  llvm::DenseSet<unsigned> reported_;
  llvm::DenseSet<std::pair<unsigned, const void *>> heldReported_;
  llvm::DenseMap<const clang::FunctionDecl *, bool> migrates_;
  llvm::DenseSet<const clang::FunctionDecl *> migratesBusy_;
};

} // namespace reloco::tidy
