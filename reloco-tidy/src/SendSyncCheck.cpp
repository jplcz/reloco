// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "SendSyncCheck.h"

#include "clang/AST/StmtCXX.h"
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
    if (const auto *ce = llvm::dyn_cast<CXXConstructExpr>(e);
        ce && ce->getNumArgs() >= 1 && !ce->getConstructor()->isCopyOrMoveConstructor()) {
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

// `coroutine_handle<P>` converted to `coroutine_handle<>` still names the same coroutine: the handle converted, or null.
const Expr *convertedHandle(const Expr *e) {
  const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(e);
  if (!mc || !llvm::isa_and_nonnull<CXXConversionDecl>(mc->getMethodDecl()))
    return nullptr;
  auto handle = [](const CXXRecordDecl *rd) {
    return rd && rd->isInStdNamespace() && rd->getIdentifier() && rd->getName() == "coroutine_handle";
  };
  return handle(mc->getMethodDecl()->getParent()) && handle(mc->getType()->getAsCXXRecordDecl())
             ? mc->getImplicitObjectArgument()
             : nullptr;
}

// The parameter the argument passes on, through std::forward or std::move: `std::forward<F>(f)` is `f`.
const ParmVarDecl *forwardedParam(const Expr *e) {
  e = e->IgnoreImplicit()->IgnoreParens();
  if (const Expr *h = convertedHandle(e))
    e = h->IgnoreImplicit()->IgnoreParens();
  if (const auto *ce = llvm::dyn_cast<CXXConstructExpr>(e);
      ce && ce->getNumArgs() == 1 && ce->getConstructor()->isCopyOrMoveConstructor())
    e = ce->getArg(0)->IgnoreImplicit()->IgnoreParens(); // a copy of the parameter
  if (const auto *c = llvm::dyn_cast<CallExpr>(e); c && c->getNumArgs() == 1)
    if (const FunctionDecl *fd = c->getDirectCallee();
        fd && fd->isInStdNamespace() && fd->getIdentifier() && (fd->getName() == "forward" || fd->getName() == "move"))
      e = c->getArg(0)->IgnoreParenImpCasts();
  if (const auto *dr = llvm::dyn_cast<DeclRefExpr>(e))
    return llvm::dyn_cast<ParmVarDecl>(dr->getDecl());
  return nullptr;
}

// The parameter carries the same requirement in its own function, so every caller was checked for it (Rust: a
// bound `F: Send` on the caller discharges the callee's).
bool requiredOfCaller(const ParmVarDecl *p, Facts::Requires what) {
  const auto *fd = p ? llvm::dyn_cast<FunctionDecl>(p->getDeclContext()) : nullptr;
  return fd && Facts::paramRequires(fd, p->getFunctionScopeIndex(), what);
}

} // namespace

void SendSyncCheck::registerMatchers(MatchFinder *finder) {
  finder->addMatcher(callExpr(callee(functionDecl())).bind("call"), this);
  finder->addMatcher(cxxConstructExpr().bind("ctor"), this);
  finder->addMatcher(functionDecl(isDefinition()).bind("fn"), this);
}

void SendSyncCheck::check(const MatchFinder::MatchResult &result) {
  const SourceManager &sm = *result.SourceManager;
  if (const auto *fn = result.Nodes.getNodeAs<FunctionDecl>("fn")) {
    if (!fn->isDependentContext() && !fn->isInvalidDecl() && llvm::isa_and_nonnull<CoroutineBodyStmt>(fn->getBody()))
      coroutine(fn, *result.Context);
    return;
  }
  if (const auto *c = result.Nodes.getNodeAs<CallExpr>("call")) {
    const FunctionDecl *fd = c->getDirectCallee();
    if (!fd)
      return;
    // The await_suspend call a co_await makes hands over the coroutine itself: the coroutine check (rule T4)
    // judges that suspension, from what the coroutine holds across it.
    if (const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(c);
        mc && fd->getIdentifier() && fd->getName() == "await_suspend" &&
        llvm::isa<OpaqueValueExpr>(mc->getImplicitObjectArgument()->IgnoreImplicit()))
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
  staysArgument(fd, param, arg, sm);
  const bool needSend = Facts::paramRequires(fd, param, Facts::Requires::send);
  const bool needSync = Facts::paramRequires(fd, param, Facts::Requires::sync);
  if (!needSend && !needSync)
    return;
  const SourceLocation loc = arg->getBeginLoc();
  if (loc.isInvalid() || sm.isInSystemHeader(sm.getExpansionLoc(loc)))
    return;
  const Expr *src = source(arg);
  const QualType t = src->getType();
  const ParmVarDecl *passedOn = forwardedParam(arg);
  for (SendSync::Trait k : {SendSync::send, SendSync::sync}) {
    if ((k == SendSync::send && !needSend) || (k == SendSync::sync && !needSync))
      continue;
    if (requiredOfCaller(passedOn, k == SendSync::send ? Facts::Requires::send : Facts::Requires::sync))
      continue;
    std::string why;
    if (k == SendSync::send ? valueSend(arg, t, &why) : traits_.holds(k, t, &why))
      continue;
    if (!reported_.insert(sm.getExpansionLoc(loc).getRawEncoding()).second)
      return;
    const CXXRecordDecl *rd = t->getAsCXXRecordDecl();
    if (rd && rd->isInStdNamespace() && rd->getIdentifier() && rd->getName() == "coroutine_handle")
      why += "; an awaiter that sends its coroutine to another thread marks its handle parameter "
             "RELOCO_REQUIRE_SEND, so the coroutine is checked where it suspends";
    const bool closure = rd && rd->isLambda();
    // A type trait's result (`std::remove_reference<T &>::type`, what `std::move` returns) is shown as what it names.
    QualType shown = t.getUnqualifiedType();
    for (int i = 0; i < 8; ++i) {
      const auto *td = shown->getAs<TypedefType>();
      if (!td || !td->getDecl()->getIdentifier() || td->getDecl()->getName() != "type")
        break;
      shown = td->desugar().getUnqualifiedType();
    }
    PrintingPolicy policy{LangOptions()};
    policy.SuppressTagKeyword = true;
    const std::string subject = closure ? std::string("the closure") : "'" + shown.getAsString(policy) + "'";
    diag(loc, k == SendSync::send ? "%0 is not Send, so it cannot move to another thread: %1"
                                  : "%0 is not Sync, so it cannot be shared with another thread: %1")
        << subject << why;
    return;
  }
}

} // namespace reloco::tidy
