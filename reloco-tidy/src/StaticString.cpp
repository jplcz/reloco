// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "StaticString.h"

#include "clang/AST/Attr.h"
#include "clang/AST/ExprCXX.h"
#include "clang/AST/StmtCXX.h"
#include "clang/ASTMatchers/ASTMatchFinder.h"
#include "clang/Lex/Preprocessor.h"

using namespace clang;
using namespace clang::ast_matchers;

namespace reloco::tidy {

void StaticStringCheck::registerMatchers(MatchFinder *finder) {
  // Every place a value enters a declaration of a static-string type.
  finder->addMatcher(varDecl(hasInitializer(expr().bind("value"))).bind("var"), this);
  finder->addMatcher(fieldDecl(hasInClassInitializer(expr().bind("value"))).bind("field"), this);
  finder->addMatcher(cxxCtorInitializer(isMemberInitializer()).bind("init"), this);
  finder->addMatcher(binaryOperator(hasOperatorName("=")).bind("assign"), this);
  finder->addMatcher(returnStmt(hasReturnValue(expr())).bind("return"), this);
  finder->addMatcher(callExpr().bind("call"), this);
  finder->addMatcher(cxxConstructExpr().bind("construct"), this);
}

void StaticStringCheck::require(const Expr *value, QualType into, const SourceManager &sm, bool marked) {
  // A template's own pattern is checked in its instantiations, where the types are known.
  if (!value || value->isInstantiationDependent() || !(marked || isStaticString(into)) || isStaticValue(value))
    return;
  const SourceLocation at = value->getBeginLoc();
  if (at.isInvalid() || sm.isInSystemHeader(sm.getExpansionLoc(at)) || regions_->contains(sm, at))
    return;
  diag(at, "a static string (RELOCO_STATIC_STR) needs static storage: pass a string literal, __func__, or "
           "another static string");
}

void StaticStringCheck::check(const MatchFinder::MatchResult &result) {
  regions_->collect(*result.Context);
  const SourceManager &sm = *result.SourceManager;
  const auto &n = result.Nodes;
  // Unsafe code vouches for its own values; a template is checked in its instantiations.
  auto trusted = [&](const DeclContext *dc) {
    for (; dc; dc = dc->getParent())
      if (const auto *d = llvm::dyn_cast<Decl>(dc); d && inUnsafeTier(d))
        return true;
    return false;
  };
  auto enclosing = [&](const Stmt *s) -> const DeclContext * {
    for (DynTypedNodeList parents = result.Context->getParents(*s); !parents.empty();
         parents = result.Context->getParents(parents[0])) {
      if (const auto *d = parents[0].get<Decl>())
        return llvm::dyn_cast<DeclContext>(d) ? llvm::cast<DeclContext>(d) : d->getDeclContext();
    }
    return nullptr;
  };
  if (const auto *vd = n.getNodeAs<VarDecl>("var")) {
    if (!llvm::isa<ParmVarDecl>(vd) && !trusted(vd->getDeclContext()))
      require(n.getNodeAs<Expr>("value"), vd->getType(), sm);
  } else if (const auto *fd = n.getNodeAs<FieldDecl>("field")) {
    if (!trusted(fd->getDeclContext()))
      require(n.getNodeAs<Expr>("value"), fd->getType(), sm);
  } else if (const auto *init = n.getNodeAs<CXXCtorInitializer>("init")) {
    if (const FieldDecl *f = init->getAnyMember(); f && !trusted(f->getDeclContext()) && init->isWritten())
      require(init->getInit(), f->getType(), sm);
  } else if (const auto *as = n.getNodeAs<BinaryOperator>("assign")) {
    if (!trusted(enclosing(as)))
      require(as->getRHS(), as->getLHS()->getType(), sm, staticElement(as->getLHS()));
  } else if (const auto *ret = n.getNodeAs<ReturnStmt>("return")) {
    const DeclContext *dc = enclosing(ret);
    const auto *fn = llvm::dyn_cast_or_null<FunctionDecl>(dc);
    if (fn && !trusted(fn))
      require(ret->getRetValue(), fn->getReturnType(), sm);
  } else if (const auto *call = n.getNodeAs<CallExpr>("call")) {
    const FunctionDecl *fd = call->getDirectCallee();
    if (!fd || trusted(enclosing(call)))
      return;
    llvm::ArrayRef<const Expr *> args(call->getArgs(), call->getNumArgs());
    if (llvm::isa<CXXOperatorCallExpr>(call) && llvm::isa<CXXMethodDecl>(fd))
      args = args.drop_front();
    const Expr *obj = callObject(call);
    for (unsigned i = 0; i < args.size() && i < fd->getNumParams(); ++i) {
      const QualType pt = fd->getParamDecl(i)->getType();
      // Into a container of static strings (`notes.push_back(p)`): the element must be static.
      require(args[i], pt, sm, obj && markedArgument(obj, pt));
    }
  } else if (const auto *ce = n.getNodeAs<CXXConstructExpr>("construct")) {
    const CXXConstructorDecl *ctor = ce->getConstructor();
    if (trusted(enclosing(ce)))
      return;
    for (unsigned i = 0; i < ce->getNumArgs() && i < ctor->getNumParams(); ++i)
      require(ce->getArg(i), ctor->getParamDecl(i)->getType(), sm);
  }
}

} // namespace reloco::tidy
