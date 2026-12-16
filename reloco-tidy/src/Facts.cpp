// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "Facts.h"

#include "clang/AST/RecursiveASTVisitor.h"
#include "clang/AST/StmtCXX.h"

using namespace clang;

namespace reloco::tidy {

namespace {

constexpr int maxDepth = 6;

// The declaration a place expression is rooted at through `.` members: `v`, `v.inner.x`. Pointer dereferences and
// `->` stop the chain (the place is then something the root points to, not part of the root).
const ValueDecl *rootDecl(const Expr *e) {
  e = strip(e);
  while (const auto *me = llvm::dyn_cast<MemberExpr>(e)) {
    if (me->isArrow())
      return nullptr;
    e = strip(me->getBase());
  }
  if (const auto *dre = llvm::dyn_cast<DeclRefExpr>(e))
    return dre->getDecl();
  return nullptr;
}

bool nonConstLvalueRef(QualType t) {
  return t->isLValueReferenceType() && !t->getPointeeType().isConstQualified();
}

const Stmt *bodyOf(const FunctionDecl *fd) {
  const FunctionDecl *def = nullptr;
  return fd && fd->hasBody(def) ? def->getBody() : nullptr;
}

const FunctionDecl *definitionOf(const FunctionDecl *fd) {
  const FunctionDecl *def = nullptr;
  return fd && fd->hasBody(def) ? def : nullptr;
}

} // namespace

const Expr *strip(const Expr *e) {
  for (;;) {
    if (!e)
      return nullptr;
    const Expr *next = e->IgnoreParenImpCasts();
    if (const auto *mt = llvm::dyn_cast<MaterializeTemporaryExpr>(next))
      next = mt->getSubExpr();
    else if (const auto *bt = llvm::dyn_cast<CXXBindTemporaryExpr>(next))
      next = bt->getSubExpr();
    else if (const auto *ec = llvm::dyn_cast<ExprWithCleanups>(next))
      next = ec->getSubExpr();
    else if (const auto *fc = llvm::dyn_cast<CXXFunctionalCastExpr>(next);
             fc && (fc->getCastKind() == CK_NoOp || fc->getCastKind() == CK_ConstructorConversion))
      next = fc->getSubExpr();
    if (next == e)
      return e;
    e = next;
  }
}

bool rootedAtThis(const Expr *e) {
  e = strip(e);
  while (const auto *me = llvm::dyn_cast<MemberExpr>(e)) {
    const Expr *base = strip(me->getBase());
    if (llvm::isa<CXXThisExpr>(base))
      return true;
    if (me->isArrow())
      return false;
    e = base;
  }
  return false;
}

bool Facts::carrier(QualType t) {
  if (t.isNull())
    return false;
  t = t.getCanonicalType();
  if (t->isReferenceType())
    return true;
  if (t->isPointerType())
    return !t->getPointeeType()->isFunctionType();
  if (const auto *at = llvm::dyn_cast<ArrayType>(t.getTypePtr()))
    return carrier(at->getElementType());
  const CXXRecordDecl *rd = t->getAsCXXRecordDecl();
  if (!rd)
    return false;
  if (auto it = carrier_.find(t.getTypePtr()); it != carrier_.end())
    return it->second;
  carrier_[t.getTypePtr()] = false; // a recursive type holds what its other fields hold
  const CXXRecordDecl *def = rd->getDefinition();
  bool result = !def; // an incomplete type may hold anything
  if (def) {
    for (const FieldDecl *f : def->fields())
      if (carrier(f->getType())) {
        result = true;
        break;
      }
    if (!result)
      for (const CXXBaseSpecifier &b : def->bases())
        if (carrier(b.getType())) {
          result = true;
          break;
        }
  }
  carrier_[t.getTypePtr()] = result;
  return result;
}

bool Facts::ownedField(const FieldDecl *fd) {
  if (auto it = owned_.find(fd); it != owned_.end())
    return it->second;
  bool owned = false;
  const auto *rd = llvm::dyn_cast<CXXRecordDecl>(fd->getParent());
  struct V : RecursiveASTVisitor<V> {
    const FieldDecl *fd;
    bool found = false;
    bool VisitCXXDeleteExpr(CXXDeleteExpr *d) {
      if (const auto *me = llvm::dyn_cast<MemberExpr>(strip(d->getArgument())))
        found |= me->getMemberDecl() == fd && rootedAtThis(me);
      return !found;
    }
  };
  if (rd && rd->getDefinition())
    for (const CXXMethodDecl *m : rd->getDefinition()->methods()) {
      const Stmt *body = bodyOf(m);
      if (!body)
        continue;
      V v;
      v.fd = fd;
      v.TraverseStmt(const_cast<Stmt *>(body));
      if (v.found) {
        owned = true;
        break;
      }
    }
  owned_[fd] = owned;
  return owned;
}

bool Facts::writesObject(const CXXMethodDecl *md) {
  if (!md || md->isStatic())
    return false;
  if (llvm::isa<CXXDestructorDecl>(md))
    return true;
  if (md->isConst())
    return false; // `mutable` state aside, a const member cannot change the object
  const CXXMethodDecl *key = md->getCanonicalDecl();
  if (auto it = writes_.find(key); it != writes_.end())
    return it->second;
  const Stmt *body = bodyOf(md);
  if (!body || depth_ > maxDepth)
    return true;
  writes_[key] = false; // recursion through itself adds nothing
  ++depth_;
  const bool result = exprWritesObject(body, depth_);
  --depth_;
  writes_[key] = result;
  return result;
}

bool Facts::exprWritesObject(const Stmt *s, int) {
  struct V : RecursiveASTVisitor<V> {
    Facts *facts;
    bool found = false;
    static bool atThis(const Expr *e) {
      e = strip(e);
      return llvm::isa<CXXThisExpr>(e) || rootedAtThis(e);
    }
    bool TraverseLambdaExpr(LambdaExpr *) { return true; }
    bool VisitBinaryOperator(BinaryOperator *b) {
      found |= b->isAssignmentOp() && rootedAtThis(b->getLHS());
      return !found;
    }
    bool VisitUnaryOperator(UnaryOperator *u) {
      found |= u->isIncrementDecrementOp() && rootedAtThis(u->getSubExpr());
      return !found;
    }
    bool VisitCXXDeleteExpr(CXXDeleteExpr *d) {
      found |= rootedAtThis(d->getArgument());
      return !found;
    }
    bool VisitCXXMemberCallExpr(CXXMemberCallExpr *c) {
      const Expr *obj = c->getImplicitObjectArgument();
      if (obj && atThis(obj))
        found |= facts->writesObject(c->getMethodDecl());
      return !found ? args(c->getDirectCallee(), llvm::ArrayRef<const Expr *>(c->getArgs(), c->getNumArgs())) : false;
    }
    bool VisitCXXOperatorCallExpr(CXXOperatorCallExpr *c) {
      const auto *md = llvm::dyn_cast_or_null<CXXMethodDecl>(c->getDirectCallee());
      if (md && c->getNumArgs() > 0 && atThis(c->getArg(0)))
        found |= md->isCopyAssignmentOperator() || md->isMoveAssignmentOperator() || facts->writesObject(md);
      if (found)
        return false;
      if (md)
        return true;
      return args(c->getDirectCallee(), llvm::ArrayRef<const Expr *>(c->getArgs(), c->getNumArgs()));
    }
    bool VisitCallExpr(CallExpr *c) {
      if (llvm::isa<CXXMemberCallExpr>(c) || llvm::isa<CXXOperatorCallExpr>(c))
        return true;
      return args(c->getDirectCallee(), llvm::ArrayRef<const Expr *>(c->getArgs(), c->getNumArgs()));
    }
    bool VisitCXXConstructExpr(CXXConstructExpr *c) {
      return args(c->getConstructor(), llvm::ArrayRef<const Expr *>(c->getArgs(), c->getNumArgs()));
    }
    bool args(const FunctionDecl *fd, llvm::ArrayRef<const Expr *> range) {
      unsigned i = 0;
      for (const Expr *a : range) {
        const unsigned p = i++;
        if (!fd || p >= fd->getNumParams())
          continue;
        if (nonConstLvalueRef(fd->getParamDecl(p)->getType()) && rootedAtThis(a))
          found = true;
      }
      return !found;
    }
  } v;
  v.facts = this;
  v.TraverseStmt(const_cast<Stmt *>(s));
  return v.found;
}

bool Facts::writesParam(const FunctionDecl *fd, unsigned i) {
  if (!fd || i >= fd->getNumParams() || !nonConstLvalueRef(fd->getParamDecl(i)->getType()))
    return false;
  const FunctionDecl *def = definitionOf(fd);
  if (!def || depth_ > maxDepth)
    return true;
  ++depth_;
  const bool result = writesVia(def->getBody(), def->getParamDecl(i), depth_);
  --depth_;
  return result;
}

bool Facts::writesVia(const Stmt *body, const ValueDecl *root, int) {
  struct V : RecursiveASTVisitor<V> {
    Facts *facts;
    const ValueDecl *root;
    bool found = false;
    bool at(const Expr *e) const { return rootDecl(e) == root; }
    bool VisitBinaryOperator(BinaryOperator *b) {
      found |= b->isAssignmentOp() && at(b->getLHS());
      return !found;
    }
    bool VisitUnaryOperator(UnaryOperator *u) {
      found |= u->isIncrementDecrementOp() && at(u->getSubExpr());
      return !found;
    }
    bool VisitCXXMemberCallExpr(CXXMemberCallExpr *c) {
      if (const Expr *obj = c->getImplicitObjectArgument(); obj && at(obj))
        found |= facts->writesObject(c->getMethodDecl());
      return !found;
    }
    bool VisitCXXOperatorCallExpr(CXXOperatorCallExpr *c) {
      const auto *md = llvm::dyn_cast_or_null<CXXMethodDecl>(c->getDirectCallee());
      if (md && c->getNumArgs() > 0 && at(c->getArg(0)))
        found |= md->isCopyAssignmentOperator() || md->isMoveAssignmentOperator() || facts->writesObject(md);
      return !found;
    }
    bool VisitCallExpr(CallExpr *c) {
      if (llvm::isa<CXXOperatorCallExpr>(c) && llvm::isa_and_nonnull<CXXMethodDecl>(c->getDirectCallee()))
        return true;
      if (llvm::isa<CXXMemberCallExpr>(c))
        return true;
      const FunctionDecl *fd = c->getDirectCallee();
      for (unsigned i = 0; i < c->getNumArgs(); ++i)
        if (at(c->getArg(i)) && (!fd || facts->writesParam(fd, i)))
          found = true;
      return !found;
    }
  } v;
  v.facts = this;
  v.root = root;
  v.TraverseStmt(const_cast<Stmt *>(body));
  return v.found;
}

Facts::ResultFrom Facts::memberResult(const CXXMethodDecl *md) {
  const QualType ret = md->getReturnType();
  if (!carrier(ret))
    return ResultFrom::nothing;
  const CXXMethodDecl *key = md->getCanonicalDecl();
  if (auto it = result_.find(key); it != result_.end())
    return it->second;
  const Stmt *body = bodyOf(md);
  if (!body || depth_ > maxDepth)
    return ResultFrom::object; // Rust's elision: a member's result borrows its object
  result_[key] = ResultFrom::nothing;
  ++depth_;
  struct V : RecursiveASTVisitor<V> {
    Facts *facts;
    bool reference;
    ResultFrom result = ResultFrom::nothing;
    void raise(ResultFrom r) {
      if (r == ResultFrom::object || (r == ResultFrom::objectsBorrows && result == ResultFrom::nothing))
        result = r;
    }
    bool TraverseLambdaExpr(LambdaExpr *) { return true; }
    void classify(const Expr *e) {
      e = strip(e);
      if (!e)
        return;
      if (llvm::isa<CXXThisExpr>(e)) {
        raise(ResultFrom::object);
        return;
      }
      if (const auto *u = llvm::dyn_cast<UnaryOperator>(e)) {
        if (u->getOpcode() == UO_AddrOf && rootedAtThis(u->getSubExpr())) {
          raise(ResultFrom::object);
          return;
        }
        classify(u->getSubExpr());
        return;
      }
      if (const auto *me = llvm::dyn_cast<MemberExpr>(e); me && rootedAtThis(me)) {
        const auto *fd = llvm::dyn_cast<FieldDecl>(me->getMemberDecl());
        if (fd && fd->getType()->isPointerType())
          raise(facts->ownedField(fd) ? ResultFrom::object : ResultFrom::objectsBorrows);
        else if (reference || (fd && !facts->carrier(fd->getType())))
          raise(ResultFrom::object);
        else
          raise(ResultFrom::objectsBorrows);
        return;
      }
      if (const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(e)) {
        const Expr *obj = strip(mc->getImplicitObjectArgument());
        if (obj && (llvm::isa<CXXThisExpr>(obj) || rootedAtThis(obj)))
          raise(facts->memberResult(mc->getMethodDecl()));
        return;
      }
      if (const auto *as = llvm::dyn_cast<ArraySubscriptExpr>(e)) {
        classify(as->getBase());
        return;
      }
      if (const auto *bo = llvm::dyn_cast<BinaryOperator>(e)) {
        if (bo->isAdditiveOp()) {
          classify(bo->getLHS());
          classify(bo->getRHS());
        }
        return;
      }
      if (const auto *co = llvm::dyn_cast<ConditionalOperator>(e)) {
        classify(co->getTrueExpr());
        classify(co->getFalseExpr());
        return;
      }
      if (const auto *oc = llvm::dyn_cast<CXXOperatorCallExpr>(e); oc && oc->getNumArgs() > 0)
        if (const auto *om = llvm::dyn_cast_or_null<CXXMethodDecl>(oc->getDirectCallee())) {
          const Expr *obj = strip(oc->getArg(0));
          if (llvm::isa<CXXThisExpr>(obj) || rootedAtThis(obj))
            raise(facts->memberResult(om));
        }
    }
    bool VisitReturnStmt(ReturnStmt *r) {
      classify(r->getRetValue());
      return true;
    }
  } v;
  v.facts = this;
  v.reference = ret->isReferenceType();
  v.TraverseStmt(const_cast<Stmt *>(body));
  --depth_;
  result_[key] = v.result;
  return v.result;
}

bool Facts::mentionsParam(const Stmt *s, const ParmVarDecl *p) {
  struct V : RecursiveASTVisitor<V> {
    const ParmVarDecl *p;
    bool found = false;
    bool VisitDeclRefExpr(DeclRefExpr *e) {
      found |= e->getDecl() == p;
      return !found;
    }
  } v;
  v.p = p;
  v.TraverseStmt(const_cast<Stmt *>(s));
  return v.found;
}

bool Facts::paramFlows(const FunctionDecl *fd, unsigned i) {
  if (!fd || i >= fd->getNumParams() || !carrier(fd->getParamDecl(i)->getType()))
    return false;
  const FunctionDecl *def = definitionOf(fd);
  if (!def)
    return true; // nothing says otherwise
  const ParmVarDecl *p = def->getParamDecl(i);
  if (const auto *ctor = llvm::dyn_cast<CXXConstructorDecl>(def)) {
    for (const CXXCtorInitializer *init : ctor->inits())
      if (init->isWritten() && mentionsParam(init->getInit(), p))
        return true;
    return mentionsParam(def->getBody(), p);
  }
  if (!carrier(def->getReturnType()))
    return false;
  struct V : RecursiveASTVisitor<V> {
    Facts *facts;
    const ParmVarDecl *p;
    bool found = false;
    bool TraverseLambdaExpr(LambdaExpr *) { return true; }
    bool VisitReturnStmt(ReturnStmt *r) {
      found |= r->getRetValue() && facts->mentionsParam(r->getRetValue(), p);
      return !found;
    }
  } v;
  v.facts = this;
  v.p = p;
  v.TraverseStmt(def->getBody());
  return v.found;
}

bool Facts::lambdaWritesCapture(const LambdaExpr *le, const ValueDecl *captured) {
  return writesVia(le->getBody(), captured, 0);
}

} // namespace reloco::tidy
