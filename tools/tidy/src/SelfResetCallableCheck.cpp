// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// reloco-self-reset-callable: a lambda stored in an owning callable wrapper (reloco::function,
// reloco::inplace_function, std::function, ...) that resets, reassigns or moves that same wrapper. The wrapper runs
// the callable in its own storage, so doing that from inside the call destroys (or moves away) the callable and its
// captures while the call is still running:
//
//   cb = [&cb, s = name] { cb = nullptr; use(s); };   // s is already destroyed when use() reads it

#include "Checks.h"

#include "clang/AST/RecursiveASTVisitor.h"

#include <set>

namespace reloco::tidy {

namespace {

const char *const default_wrappers =
    "::reloco::function;::reloco::inplace_function;::std::function;::std::move_only_function;"
    "::std::copyable_function";

const Expr *strip(const Expr *e) { return e ? e->IgnoreParenImpCasts() : nullptr; }

// The wrapper the lambda is stored into: a variable, or a member of `this`.
struct target {
  const VarDecl *var = nullptr;
  const FieldDecl *field = nullptr;
  [[nodiscard]] explicit operator bool() const { return var != nullptr || field != nullptr; }
  [[nodiscard]] const NamedDecl *decl() const {
    return var != nullptr ? static_cast<const NamedDecl *>(var) : static_cast<const NamedDecl *>(field);
  }
};

target targetOf(const Expr *e) {
  e = strip(e);
  if (const auto *dre = llvm::dyn_cast_or_null<DeclRefExpr>(e))
    return {llvm::dyn_cast<VarDecl>(dre->getDecl()), nullptr};
  if (const auto *me = llvm::dyn_cast_or_null<MemberExpr>(e))
    if (llvm::isa<CXXThisExpr>(strip(me->getBase())))
      return {nullptr, llvm::dyn_cast<FieldDecl>(me->getMemberDecl())};
  return {};
}

// Finds, in a lambda body, the places that reset, reassign or move the wrapper the lambda is stored in. Also follows
// init-captures that alias it: `[&self = cb]`, `[self = &cb]` (then `*self` and `self->`).
class mutation_finder : public RecursiveASTVisitor<mutation_finder> {
public:
  mutation_finder(target t, const LambdaExpr *lambda) : target_(t) {
    for (const LambdaCapture &c : lambda->captures()) {
      if (!c.capturesVariable())
        continue;
      const auto *v = llvm::dyn_cast<VarDecl>(c.getCapturedVar());
      if (v == nullptr || !v->isInitCapture() || v->getInit() == nullptr)
        continue;
      const Expr *init = strip(v->getInit());
      if (v->getType()->isReferenceType() && isTarget(init)) {
        refAliases_.insert(v);
      } else if (const auto *uo = llvm::dyn_cast<UnaryOperator>(init);
                 uo != nullptr && uo->getOpcode() == UO_AddrOf && isTarget(uo->getSubExpr())) {
        ptrAliases_.insert(v);
      }
    }
  }

  [[nodiscard]] const std::vector<const Expr *> &found() const { return found_; }

  bool VisitCXXOperatorCallExpr(CXXOperatorCallExpr *oc) {
    // `cb = nullptr`, `cb = other`, `*self = ...`, compound assignments: every assignment-like operator.
    if (oc->isAssignmentOp() && oc->getNumArgs() > 0 && isTarget(oc->getArg(0)))
      found_.push_back(oc);
    return true;
  }

  bool VisitCXXMemberCallExpr(CXXMemberCallExpr *mc) {
    const CXXMethodDecl *md = mc->getMethodDecl();
    if (md == nullptr || md->isConst() || !md->getIdentifier())
      return true;
    static const std::set<llvm::StringRef> mutating = {"reset", "swap", "assign", "clear", "release", "emplace"};
    if (mutating.count(md->getName()) == 0)
      return true;
    const Expr *obj = mc->getImplicitObjectArgument();
    const auto *callee = llvm::dyn_cast<MemberExpr>(mc->getCallee());
    if (isTarget(obj) || (callee != nullptr && callee->isArrow() && isPtrAlias(obj)))
      found_.push_back(mc);
    return true;
  }

  bool VisitCallExpr(CallExpr *call) {
    if (llvm::isa<CXXOperatorCallExpr>(call) || llvm::isa<CXXMemberCallExpr>(call))
      return true;
    const FunctionDecl *fd = call->getDirectCallee();
    if (fd == nullptr || !fd->getIdentifier())
      return true;
    // Moving the callable out from under the call, or swapping/exchanging it away.
    static const std::set<llvm::StringRef> moving = {"move", "forward", "exchange", "swap", "destroy_at"};
    if (moving.count(fd->getName()) == 0)
      return true;
    for (const Expr *arg : call->arguments())
      if (isTarget(arg)) {
        found_.push_back(call);
        break;
      }
    return true;
  }

private:
  [[nodiscard]] bool isPtrAlias(const Expr *e) const {
    const auto *dre = llvm::dyn_cast_or_null<DeclRefExpr>(strip(e));
    return dre != nullptr && ptrAliases_.count(dre->getDecl()) != 0;
  }

  [[nodiscard]] bool isTarget(const Expr *e) const {
    e = strip(e);
    if (e == nullptr)
      return false;
    if (const auto *dre = llvm::dyn_cast<DeclRefExpr>(e))
      return (target_.var != nullptr && dre->getDecl() == target_.var) || refAliases_.count(dre->getDecl()) != 0;
    if (const auto *me = llvm::dyn_cast<MemberExpr>(e))
      return target_.field != nullptr && me->getMemberDecl() == target_.field && llvm::isa<CXXThisExpr>(strip(me->getBase()));
    if (const auto *uo = llvm::dyn_cast<UnaryOperator>(e))
      return uo->getOpcode() == UO_Deref && isPtrAlias(uo->getSubExpr());
    return false;
  }

  target target_;
  std::set<const Decl *> refAliases_;
  std::set<const Decl *> ptrAliases_;
  std::vector<const Expr *> found_;
};

} // namespace

SelfResetCallableCheck::SelfResetCallableCheck(llvm::StringRef name, ClangTidyContext *ctx)
    : RelocoCheck(name, ctx), wrappersOpt_(Options.get("Wrappers", default_wrappers).str()) {
  llvm::SmallVector<llvm::StringRef, 8> parts;
  llvm::StringRef(wrappersOpt_).split(parts, ';', -1, false);
  for (const llvm::StringRef p : parts)
    wrappers_.push_back(p.trim().str());
}

void SelfResetCallableCheck::storeOptions(clang::tidy::ClangTidyOptions::OptionMap &opts) {
  RelocoCheck::storeOptions(opts);
  Options.store(opts, "Wrappers", wrappersOpt_);
}

// Templates are matched in their instantiations too, where the wrapper and lambda types are concrete; a report is made
// once per source location.
void SelfResetCallableCheck::registerMatchers(MatchFinder *finder) {
  std::vector<llvm::StringRef> names(wrappers_.begin(), wrappers_.end());
  const internal::Matcher<QualType> wrapperType =
      qualType(hasUnqualifiedDesugaredType(recordType(hasDeclaration(cxxRecordDecl(hasAnyName(names))))));
  const auto lambda = lambdaExpr().bind("lambda");
  const auto holdsLambda = expr(anyOf(ignoringImplicit(lambda), hasDescendant(lambda)));
  // cb = [..] { .. };   cb_ = [..] { .. };
  finder->addMatcher(cxxOperatorCallExpr(hasOverloadedOperatorName("="),
                                         hasArgument(0, expr(hasType(wrapperType)).bind("lhs")), hasArgument(1, holdsLambda))
                         .bind("store"),
                     this);
  // function<void()> cb = [&cb] { .. };
  finder->addMatcher(varDecl(hasType(wrapperType), hasInitializer(holdsLambda)).bind("var"),
                     this);
  // ctor() : cb_([this] { .. }) {}
  finder->addMatcher(cxxConstructorDecl(
                                        forEachConstructorInitializer(cxxCtorInitializer(
                                            forField(fieldDecl(hasType(wrapperType)).bind("field")), withInitializer(holdsLambda)))),
                     this);
}

void SelfResetCallableCheck::check(const MatchFinder::MatchResult &result) {
  const auto *lambda = result.Nodes.getNodeAs<LambdaExpr>("lambda");
  if (lambda == nullptr || lambda->getBody() == nullptr)
    return;
  target t;
  SourceLocation storedAt;
  if (const auto *lhs = result.Nodes.getNodeAs<Expr>("lhs")) {
    t = targetOf(lhs);
    storedAt = lhs->getBeginLoc();
  } else if (const auto *var = result.Nodes.getNodeAs<VarDecl>("var")) {
    t.var = var;
    storedAt = var->getLocation();
  } else if (const auto *field = result.Nodes.getNodeAs<FieldDecl>("field")) {
    t.field = field;
    storedAt = lambda->getBeginLoc();
  }
  if (!t || exempt(*result.SourceManager, lambda->getBeginLoc()))
    return;

  mutation_finder finder(t, lambda);
  finder.TraverseStmt(lambda->getBody());
  for (const Expr *m : finder.found()) {
    if (!reported_.insert(m->getBeginLoc().getRawEncoding()).second ||
        exempt(*result.SourceManager, m->getBeginLoc()))
      continue;
    diag(m->getBeginLoc(), "the callable stored in %0 resets, reassigns or moves %0 while it runs: the wrapper "
                           "destroys the running callable and its captures before the call returns")
        << t.decl();
    diag(storedAt, "the callable is stored in %0 here", DiagnosticIDs::Note) << t.decl();
    howToFix(m->getBeginLoc(), "let the caller clear the wrapper after the call returns (return a 'done' flag), or "
                               "move the callable out before calling it: 'auto run = std::move(cb); run();'");
  }
}

} // namespace reloco::tidy
