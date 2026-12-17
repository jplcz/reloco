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

bool isStaticString(QualType t) {
  for (int guard = 0; !t.isNull() && guard < 32; ++guard) {
    const Type *ty = t.getTypePtr();
    if (const auto *at = llvm::dyn_cast<AttributedType>(ty))
      if (const auto *a = llvm::dyn_cast_or_null<AnnotateTypeAttr>(at->getAttr());
          a && a->getAnnotation() == "reloco_static_str")
        return true;
    const QualType next = ty->getLocallyUnqualifiedSingleStepDesugaredType();
    if (next.getTypePtr() == ty)
      return false;
    t = next;
  }
  return false;
}

namespace {
// An element of an array whose element type is a static string: `notes_[i]`.
bool staticElement(const Expr *e) {
  const auto *as = llvm::dyn_cast<ArraySubscriptExpr>(e->IgnoreParens());
  if (!as)
    return false;
  const Expr *base = as->getBase()->IgnoreParens();
  if (const auto *ic = llvm::dyn_cast<ImplicitCastExpr>(base); ic && ic->getCastKind() == CK_ArrayToPointerDecay)
    base = ic->getSubExpr()->IgnoreParens();
  const auto *at = base->getType()->getAsArrayTypeUnsafe();
  return at && isStaticString(at->getElementType());
}

// The object with static storage duration an array or object expression names.
bool staticObject(const Expr *x, int depth) {
  x = x->IgnoreParenImpCasts();
  if (llvm::isa<StringLiteral, PredefinedExpr>(x))
    return true;
  if (const auto *co = llvm::dyn_cast<AbstractConditionalOperator>(x))
    return depth < 16 && staticObject(co->getTrueExpr(), depth + 1) && staticObject(co->getFalseExpr(), depth + 1);
  const auto *dre = llvm::dyn_cast<DeclRefExpr>(x);
  const auto *vd = dre ? llvm::dyn_cast<VarDecl>(dre->getDecl()) : nullptr;
  return vd && vd->hasGlobalStorage() && !vd->getType()->isReferenceType();
}

// Functions whose results the language or library guarantee to be static.
bool staticResult(const FunctionDecl *fd) {
  const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd);
  return md && md->getParent()->isInStdNamespace() && md->getParent()->getIdentifier() &&
         md->getParent()->getName() == "type_info" && md->getIdentifier() && md->getName() == "name";
}
} // namespace

bool isStaticValue(const Expr *e, int depth) {
  if (!e || depth > 16)
    return false;
  e = e->IgnoreParens();
  if (isStaticString(e->getType()) || staticElement(e))
    return true;
  if (llvm::isa<StringLiteral>(e) || llvm::isa<PredefinedExpr>(e) || llvm::isa<CXXNullPtrLiteralExpr>(e) ||
      llvm::isa<GNUNullExpr>(e))
    return true;
  if (const auto *il = llvm::dyn_cast<IntegerLiteral>(e))
    return il->getValue() == 0;
  if (const auto *da = llvm::dyn_cast<CXXDefaultArgExpr>(e))
    return isStaticValue(da->getExpr(), depth + 1);
  if (const auto *di = llvm::dyn_cast<CXXDefaultInitExpr>(e))
    return isStaticValue(di->getExpr(), depth + 1);
  if (const auto *co = llvm::dyn_cast<AbstractConditionalOperator>(e))
    return isStaticValue(co->getTrueExpr(), depth + 1) && isStaticValue(co->getFalseExpr(), depth + 1);
  if (const auto *call = llvm::dyn_cast<CallExpr>(e))
    if (const FunctionDecl *fd = call->getDirectCallee())
      return isStaticString(fd->getReturnType()) || staticResult(fd);
  if (const auto *u = llvm::dyn_cast<UnaryOperator>(e); u && u->getOpcode() == UO_AddrOf)
    return staticObject(u->getSubExpr(), depth);
  if (const auto *ce = llvm::dyn_cast<CastExpr>(e)) {
    switch (ce->getCastKind()) {
    case CK_ArrayToPointerDecay:
      return staticObject(ce->getSubExpr(), depth);
    case CK_LValueToRValue: {
      if (isStaticString(ce->getSubExpr()->getType()) || staticElement(ce->getSubExpr()))
        return true;
      // A constant pointer whose initialiser is static: `constexpr const char *name = "x";`.
      const auto *dre = llvm::dyn_cast<DeclRefExpr>(ce->getSubExpr()->IgnoreParens());
      const auto *vd = dre ? llvm::dyn_cast<VarDecl>(dre->getDecl()) : nullptr;
      return vd && vd->getType().isConstQualified() && vd->getInit() && isStaticValue(vd->getInit(), depth + 1);
    }
    case CK_NoOp:
    case CK_BitCast:
    case CK_NullToPointer:
      return isStaticValue(ce->getSubExpr(), depth + 1);
    default:
      return false;
    }
  }
  return false;
}

void StaticStringCheck::registerPPCallbacks(const SourceManager &sm, Preprocessor *pp, Preprocessor *) {
  pp->addPPCallbacks(UnsafeRegions::callbacks(sm, regions_));
}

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

void StaticStringCheck::require(const Expr *value, QualType into, const SourceManager &sm) {
  if (!value || !isStaticString(into) || isStaticValue(value))
    return;
  const SourceLocation at = value->getBeginLoc();
  if (at.isInvalid() || sm.isInSystemHeader(sm.getExpansionLoc(at)) || regions_->contains(sm, at))
    return;
  diag(at, "a static string (RELOCO_STATIC_STR) needs static storage: pass a string literal, __func__, or "
           "another static string");
}

void StaticStringCheck::check(const MatchFinder::MatchResult &result) {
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
      require(as->getRHS(), as->getLHS()->getType(), sm);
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
    for (unsigned i = 0; i < args.size() && i < fd->getNumParams(); ++i)
      require(args[i], fd->getParamDecl(i)->getType(), sm);
  } else if (const auto *ce = n.getNodeAs<CXXConstructExpr>("construct")) {
    const CXXConstructorDecl *ctor = ce->getConstructor();
    if (trusted(enclosing(ce)))
      return;
    for (unsigned i = 0; i < ce->getNumArgs() && i < ctor->getNumParams(); ++i)
      require(ce->getArg(i), ctor->getParamDecl(i)->getType(), sm);
  }
}

} // namespace reloco::tidy
