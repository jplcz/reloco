// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "SendSyncCheck.h"

#include "clang/ASTMatchers/ASTMatchFinder.h"

using namespace clang;
using namespace clang::ast_matchers;

namespace reloco::tidy {
namespace {

// The value the argument is: temporaries and casts looked through, and a type-erased callable (or any class)
// converted from a closure at the call is the closure, as Rust's Box<dyn FnOnce() + Send> is built from one.
const Expr *source(const Expr *e) {
  for (;;) {
    e = e->IgnoreParenImpCasts();
    if (const auto *m = llvm::dyn_cast<MaterializeTemporaryExpr>(e)) {
      e = m->getSubExpr();
      continue;
    }
    if (const auto *b = llvm::dyn_cast<CXXBindTemporaryExpr>(e)) {
      e = b->getSubExpr();
      continue;
    }
    if (const auto *fc = llvm::dyn_cast<CXXFunctionalCastExpr>(e)) {
      e = fc->getSubExpr();
      continue;
    }
    if (const auto *ce = llvm::dyn_cast<CXXConstructExpr>(e); ce && ce->getNumArgs() >= 1 &&
                                                               !ce->getConstructor()->isCopyOrMoveConstructor()) {
      const Expr *inner = ce->getArg(0)->IgnoreParenImpCasts();
      if (const auto *m = llvm::dyn_cast<MaterializeTemporaryExpr>(inner))
        inner = m->getSubExpr()->IgnoreParenImpCasts();
      if (llvm::isa<LambdaExpr>(inner)) {
        e = inner;
        continue;
      }
    }
    return e;
  }
}

} // namespace

void SendSyncCheck::registerMatchers(MatchFinder *finder) {
  finder->addMatcher(callExpr(callee(functionDecl())).bind("call"), this);
  finder->addMatcher(cxxConstructExpr().bind("ctor"), this);
}

void SendSyncCheck::check(const MatchFinder::MatchResult &result) {
  const SourceManager &sm = *result.SourceManager;
  if (const auto *c = result.Nodes.getNodeAs<CallExpr>("call")) {
    const FunctionDecl *fd = c->getDirectCallee();
    if (!fd)
      return;
    const unsigned skip = llvm::isa<CXXOperatorCallExpr>(c) && llvm::isa<CXXMethodDecl>(fd) ? 1 : 0;
    for (unsigned i = skip; i < c->getNumArgs(); ++i)
      argument(fd, i - skip, c->getArg(i), sm);
    return;
  }
  if (const auto *ce = result.Nodes.getNodeAs<CXXConstructExpr>("ctor"))
    for (unsigned i = 0; i < ce->getNumArgs(); ++i)
      argument(ce->getConstructor(), i, ce->getArg(i), sm);
}

void SendSyncCheck::argument(const FunctionDecl *fd, unsigned param, const Expr *arg, const SourceManager &sm) {
  if (param >= fd->getNumParams() || llvm::isa<CXXDefaultArgExpr>(arg))
    return;
  const bool needSend = Facts::paramRequires(fd, param, Facts::Requires::send);
  const bool needSync = Facts::paramRequires(fd, param, Facts::Requires::sync);
  if (!needSend && !needSync)
    return;
  const SourceLocation loc = arg->getBeginLoc();
  if (loc.isInvalid() || sm.isInSystemHeader(sm.getExpansionLoc(loc)))
    return;
  const Expr *src = source(arg);
  const QualType t = src->getType();
  for (SendSync::Trait k : {SendSync::send, SendSync::sync}) {
    if ((k == SendSync::send && !needSend) || (k == SendSync::sync && !needSync))
      continue;
    std::string why;
    if (traits_.holds(k, t, &why))
      continue;
    if (!reported_.insert(sm.getExpansionLoc(loc).getRawEncoding()).second)
      return;
    const bool closure = t->getAsCXXRecordDecl() && t->getAsCXXRecordDecl()->isLambda();
    const std::string subject =
        closure ? std::string("the closure") : "'" + t.getUnqualifiedType().getAsString() + "'";
    diag(loc, k == SendSync::send
                  ? "%0 is not Send, so it cannot move to another thread: %1"
                  : "%0 is not Sync, so it cannot be shared with another thread: %1")
        << subject << why;
    return;
  }
}

} // namespace reloco::tidy
