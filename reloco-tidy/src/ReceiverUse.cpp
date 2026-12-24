// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "ReceiverUse.h"
#include "Facts.h"

using namespace clang;

namespace reloco::tidy {

// A const overload of `md` with the same parameters (Rust's `Index` beside `IndexMut`, `Deref` beside `DerefMut`).

const CXXMethodDecl *ReceiverUse::constOverload(const CXXMethodDecl *md) const {
  if (md->isConst() || !md->getDeclName())
    return nullptr;
  for (const NamedDecl *d : md->getParent()->lookup(md->getDeclName())) {
    const auto *m = llvm::dyn_cast<CXXMethodDecl>(d->getUnderlyingDecl());
    if (const auto *ft = llvm::dyn_cast<FunctionTemplateDecl>(d))
      m = llvm::dyn_cast<CXXMethodDecl>(ft->getTemplatedDecl());
    if (!m || m == md || !m->isConst() || m->getNumParams() != md->getNumParams() || m->getRefQualifier() == RQ_RValue)
      continue;
    bool same = true;
    for (unsigned i = 0; i < m->getNumParams() && same; ++i)
      same = ctx_.hasSameType(m->getParamDecl(i)->getType(), md->getParamDecl(i)->getType());
    if (same)
      return m;
  }
  return nullptr;
}

// The type a by-value result ends up as, past conversions (`const span<const T> s = v.as_span();`).
QualType ReceiverUse::finalValueType(const Expr *e) {
  const Stmt *child = e;
  QualType t = e->getType();
  for (const Stmt *parent = pm_.getParent(child); parent; child = parent, parent = pm_.getParent(parent)) {
    if (llvm::isa<ParenExpr, MaterializeTemporaryExpr, CXXBindTemporaryExpr, ExprWithCleanups>(parent))
      continue;
    if (const auto *ic = llvm::dyn_cast<ImplicitCastExpr>(parent)) {
      t = ic->getType();
      continue;
    }
    if (const auto *ce = llvm::dyn_cast<CXXConstructExpr>(parent);
        ce && ce->getNumArgs() >= 1 && ce->getArg(0) == child) {
      t = ce->getType();
      continue;
    }
    if (const auto *ds = llvm::dyn_cast<DeclStmt>(parent))
      for (const Decl *d : ds->decls())
        if (const auto *vd = llvm::dyn_cast<VarDecl>(d))
          return vd->getType().getNonReferenceType();
    break;
  }
  return t;
}

// The range-for (`for (x : r)`) whose hidden `__begin`/`__end` variable `call` initializes, and whether it is the
// end sentinel.
const CXXForRangeStmt *ReceiverUse::rangeForOf(const Expr *call, bool &end) {
  const Stmt *child = call;
  const Stmt *parent = pm_.getParent(child);
  while (parent && (llvm::isa<ImplicitCastExpr, ExprWithCleanups, MaterializeTemporaryExpr, CXXBindTemporaryExpr,
                              CXXConstructExpr, ParenExpr>(parent))) {
    child = parent;
    parent = pm_.getParent(parent);
  }
  const auto *ds = llvm::dyn_cast_or_null<DeclStmt>(parent);
  const auto *rf = ds ? llvm::dyn_cast_or_null<CXXForRangeStmt>(pm_.getParent(ds)) : nullptr;
  if (!rf || (rf->getBeginStmt() != ds && rf->getEndStmt() != ds))
    return nullptr;
  end = rf->getEndStmt() == ds;
  return rf;
}

// A by-value result used only as an operand of a comparison (`it != v.end()`): a sentinel, never dereferenced.
bool ReceiverUse::onlyCompared(const Expr *call) {
  if (!call->isPRValue() || !call->getType()->isRecordType())
    return false;
  const Stmt *child = call;
  for (const Stmt *parent = pm_.getParent(child); parent; child = parent, parent = pm_.getParent(parent)) {
    if (llvm::isa<ImplicitCastExpr, MaterializeTemporaryExpr, CXXBindTemporaryExpr, ParenExpr, ExprWithCleanups>(
            parent))
      continue;
    if (const auto *ce = llvm::dyn_cast<CXXConstructExpr>(parent);
        ce && ce->getConstructor()->isCopyOrMoveConstructor())
      continue;
    if (const auto *oc = llvm::dyn_cast<CXXOperatorCallExpr>(parent))
      return oc->isComparisonOp();
    if (const auto *bo = llvm::dyn_cast<BinaryOperator>(parent))
      return bo->isComparisonOp();
    return llvm::isa<CXXRewrittenBinaryOperator>(parent);
  }
  return false;
}

// Whether a glvalue result is used where Rust would take `&mut` of it (IndexMut, DerefMut): written, lent to a
// non-const reference, a non-const member's object. Read, copied or lent shared, the shared overload serves.
bool ReceiverUse::usedMutably(const Expr *e) {
  const Stmt *child = e;
  for (const Stmt *parent = pm_.getParent(child); parent; child = parent, parent = pm_.getParent(parent)) {
    if (llvm::isa<ParenExpr>(parent))
      continue;
    if (const auto *ic = llvm::dyn_cast<ImplicitCastExpr>(parent)) {
      if (ic->getCastKind() == CK_LValueToRValue)
        return false;
      if (ic->getCastKind() == CK_NoOp || ic->getCastKind() == CK_DerivedToBase ||
          ic->getCastKind() == CK_UncheckedDerivedToBase)
        continue;
      return true;
    }
    if (const auto *me = llvm::dyn_cast<MemberExpr>(parent)) {
      if (me->getBase() != child || me->isArrow())
        return true;
      if (llvm::isa<FieldDecl>(me->getMemberDecl()))
        continue; // a field of the element: how that is used
      const auto *m = llvm::dyn_cast<CXXMethodDecl>(me->getMemberDecl());
      if (!m)
        return true;
      if (m->isConst())
        return false;
      // A method with a shared overload is itself picked by use (`v[i].first()` read is Index all the way down).
      if (const auto *mc = llvm::dyn_cast_or_null<CXXMemberCallExpr>(pm_.getParent(parent));
          mc && mc->getCallee()->IgnoreParens() == parent)
        return writes(m, mc);
      return true;
    }
    if (const auto *bo = llvm::dyn_cast<BinaryOperator>(parent))
      return bo->isAssignmentOp() && bo->getLHS() == child;
    if (const auto *uo = llvm::dyn_cast<UnaryOperator>(parent))
      return uo->isIncrementDecrementOp() || uo->getOpcode() == UO_AddrOf;
    if (const auto *ds = llvm::dyn_cast<DeclStmt>(parent)) {
      for (const Decl *d : ds->decls())
        if (const auto *vd = llvm::dyn_cast<VarDecl>(d);
            vd && vd->getInit() &&
            vd->getInit()->IgnoreParenImpCasts() == llvm::cast<Expr>(child)->IgnoreParenImpCasts())
          return vd->getType()->isLValueReferenceType() && !vd->getType()->getPointeeType().isConstQualified();
      return true;
    }
    if (const auto *ce = llvm::dyn_cast<CXXConstructExpr>(parent)) {
      // Copied or built into a new object: a mutable use only through a non-const reference parameter.
      const CXXConstructorDecl *ctor = ce->getConstructor();
      for (unsigned i = 0; i < ce->getNumArgs(); ++i)
        if (ce->getArg(i) == child) {
          if (i >= ctor->getNumParams())
            return true;
          const QualType pt = ctor->getParamDecl(i)->getType();
          return pt->isLValueReferenceType() && !pt->getPointeeType().isConstQualified();
        }
      return true;
    }
    if (const auto *call = llvm::dyn_cast<CallExpr>(parent)) {
      const FunctionDecl *fd = call->getDirectCallee();
      unsigned skip = llvm::isa<CXXOperatorCallExpr>(call) && llvm::isa_and_nonnull<CXXMethodDecl>(fd) ? 1 : 0;
      if (skip && call->getArg(0) == child) {
        const auto *m = llvm::cast<CXXMethodDecl>(fd);
        // An operator with a shared overload is itself picked by use (`v[i][j]` read is Index twice).
        return !m->isConst() && writes(m, call);
      }
      for (unsigned i = 0; fd && i < call->getNumArgs(); ++i)
        if (call->getArg(i) == child) {
          if (i < skip || i - skip >= fd->getNumParams())
            return true;
          const QualType pt = fd->getParamDecl(i - skip)->getType();
          return pt->isLValueReferenceType() && !pt->getPointeeType().isConstQualified();
        }
      return true;
    }
    if (llvm::isa<ReturnStmt>(parent)) {
      const QualType rt = fnReturn_;
      if (rt.isNull())
        return true;
      return rt->isLValueReferenceType() && !rt->getPointeeType().isConstQualified();
    }
    return true;
  }
  return true;
}

// Whether calling `md` on its object lends the object mutably (Rust's `&mut self`). Where the class has a shared
// overload too, Rust picks by use (`v[0]` read is Index, `v[0] = 1` is IndexMut; `for x in &v` and `&mut v`).
bool ReceiverUse::writes(const CXXMethodDecl *md, const Expr *callExpr) {
  if (!md || !facts_.writesObject(md))
    return false;
  bool end = false;
  const CXXForRangeStmt *rf = rangeForOf(callExpr, end);
  if ((rf && end) || onlyCompared(callExpr))
    return false; // an end sentinel is only compared with, never dereferenced (Rust's iterators have none)
  if (!(constOverload(md) != nullptr))
    return true;
  if (rf) {
    const QualType lt = rf->getLoopVariable()->getType();
    return lt->isLValueReferenceType() && !lt->getPointeeType().isConstQualified();
  }
  const QualType rt = md->getReturnType();
  if (!rt->isReferenceType()) {
    // A value (an iterator, a guard) carries the mutable borrow on, unless it ends up as what the shared overload
    // returns (`span<const T> s = v.as_span()` is Rust's `v.as_slice()`).
    const CXXMethodDecl *shared = constOverload(md);
    return !ctx_.hasSameUnqualifiedType(finalValueType(callExpr), shared->getReturnType());
  }
  return usedMutably(callExpr);
}

} // namespace reloco::tidy
