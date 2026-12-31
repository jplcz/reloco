// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// reloco-surprise, rule P9: a length or a place that is wrong for one kind of input that nobody asked about. A message
// that is shorter than its header, a search that found nothing, a member that was never set, a mask without a bit.
#include "SurpriseCheck.h"
#include "SurpriseTypes.h"

#include "clang/AST/ParentMapContext.h"
#include "clang/AST/RecursiveASTVisitor.h"

#include "llvm/ADT/SmallVector.h"

#include <optional>

using namespace clang;

namespace reloco::tidy {
namespace {

const FunctionDecl *functionOf(const Stmt *s, ASTContext &ctx) {
  for (DynTypedNodeList p = ctx.getParents(*s); !p.empty(); p = ctx.getParents(p[0]))
    if (const auto *fn = p[0].get<FunctionDecl>())
      return fn;
  return nullptr;
}

const VarDecl *variableOf(const Expr *e) {
  const auto *d = llvm::dyn_cast<DeclRefExpr>(e->IgnoreParenCasts());
  return d ? llvm::dyn_cast<VarDecl>(d->getDecl()) : nullptr;
}

std::optional<llvm::APSInt> constant(const Expr *e, const ASTContext &ctx) {
  Expr::EvalResult r;
  if (e->isValueDependent() || !e->getType()->isIntegerType() || !e->EvaluateAsInt(r, ctx))
    return std::nullopt;
  return r.Val.getInt();
}

// What an expression is made of: the variables and members in it.
struct Parts : RecursiveASTVisitor<Parts> {
  llvm::SmallVector<const ValueDecl *, 4> all;
  bool own = false; // a member of this object: what holds for it may be known elsewhere
  bool TraverseUnaryExprOrTypeTraitExpr(UnaryExprOrTypeTraitExpr *) { return true; }
  bool VisitDeclRefExpr(DeclRefExpr *d) {
    if (llvm::isa<VarDecl>(d->getDecl()))
      all.push_back(d->getDecl());
    return true;
  }
  bool VisitMemberExpr(MemberExpr *m) {
    if (llvm::isa<FieldDecl>(m->getMemberDecl()))
      all.push_back(m->getMemberDecl());
    return true;
  }
  bool VisitCXXThisExpr(CXXThisExpr *) {
    own = true;
    return true;
  }
};

// Whether something before @p at compares @p d, other than with a constant above @p limit: `if (len > 1500) return;`
// says nothing about a length that is too small.
bool comparedLow(const ValueDecl *d, ValueRange::Int limit, const Expr *at, ASTContext &ctx) {
  if (!comparedBefore(d, at, ctx))
    return false;
  const FunctionDecl *fn = functionOf(at, ctx);
  struct V : RecursiveASTVisitor<V> {
    ASTContext &ctx;
    const ValueDecl *d;
    ValueRange::Int limit;
    SourceLocation at;
    bool found = false;
    V(ASTContext &c, const ValueDecl *v, ValueRange::Int l, SourceLocation s) : ctx(c), d(v), limit(l), at(s) {}
    bool VisitBinaryOperator(BinaryOperator *b) {
      if (!b->isComparisonOp() || !ctx.getSourceManager().isBeforeInTranslationUnit(b->getOperatorLoc(), at) ||
          !mentions(b, d))
        return true;
      const bool left = variableOf(b->getLHS()) == d;
      const std::optional<llvm::APSInt> k =
          left || variableOf(b->getRHS()) == d ? constant(left ? b->getRHS() : b->getLHS(), ctx) : std::nullopt;
      found |= !k || !b->isRelationalOp() || ValueRange::Int(k->getExtValue()) <= limit;
      return !found;
    }
    bool VisitCallExpr(CallExpr *c) {
      if (ctx.getSourceManager().isBeforeInTranslationUnit(c->getExprLoc(), at) && c->getDirectCallee() &&
          c->getDirectCallee()->getDeclName().isIdentifier() &&
          (c->getDirectCallee()->getName() == "empty" || comparesInTest(c)))
        found |= mentions(c, d);
      return !found;
    }
  } v(ctx, d, limit, at->getExprLoc());
  v.TraverseStmt(fn->getBody());
  return v.found;
}

bool named(const CallExpr *c, llvm::ArrayRef<llvm::StringRef> names) {
  const FunctionDecl *fd = c ? c->getDirectCallee() : nullptr;
  return fd && fd->getDeclName().isIdentifier() && llvm::is_contained(names, fd->getName());
}

} // namespace

const Expr *bytesTaken(const CallExpr *c) {
  const FunctionDecl *fd = c->getDirectCallee();
  if (!fd || !fd->isExternC() || c->getNumArgs() != 3 ||
      !named(c, {"memcpy", "memmove", "memset", "memcmp", "memchr", "__builtin_memcpy", "__builtin_memmove"}))
    return nullptr;
  return c->getArg(2);
}

// What a call or an element takes for a length or a place.
void SurpriseCheck::lengths(const Expr *e, ASTContext &ctx) {
  const auto place = [&](const Expr *index, bool checked) {
    if (index->isTypeDependent() || !index->getType()->isIntegerType())
      return;
    if (!checked)
      wrapped(index, true, ctx);
    searchedFor(index, ctx);
    unsetMember(index, ctx);
  };
  if (e->isTypeDependent()) // before a template is filled in, a span may look like an array
    return;
  if (const auto *a = llvm::dyn_cast<ArraySubscriptExpr>(e)) {
    place(a->getIdx(), false);
  } else if (const auto *o = llvm::dyn_cast<CXXOperatorCallExpr>(e)) {
    const auto *m = llvm::dyn_cast_or_null<CXXMethodDecl>(o->getDirectCallee());
    if (o->getOperator() == OO_Subscript && o->getNumArgs() == 2 && m && m->getNumParams() == 1 &&
        m->getParamDecl(0)->getType()->isIntegerType() && m->getParent()->getIdentifier() &&
        !m->getParent()->getName().contains_insensitive("map"))
      place(o->getArg(1), true);
  } else if (const auto *c = llvm::dyn_cast<CXXMemberCallExpr>(e)) {
    if (named(c, {"unchecked_at"}) && c->getNumArgs() == 1)
      place(c->getArg(0), false);
  } else if (const auto *c = llvm::dyn_cast<CallExpr>(e)) {
    if (const Expr *n = bytesTaken(c))
      wrapped(n, false, ctx);
  }
}

// `memcpy(to, from + 12, len - 12)`: a message that is shorter than its header has a length near the greatest one. Only
// where nothing checks it at run time: a span ends the program there, and knows its own length.
void SurpriseCheck::wrapped(const Expr *length, bool index, ASTContext &ctx) {
  const Expr *e = length;
  bool unsign = false;
  for (unsigned i = 0; i < 8; ++i) {
    if (e->isTypeDependent() || e->isValueDependent())
      return;
    unsign |= e->getType()->isUnsignedIntegerType();
    if (const auto *p = llvm::dyn_cast<ParenExpr>(e)) {
      e = p->getSubExpr();
    } else if (const auto *c = llvm::dyn_cast<CastExpr>(e)) {
      if (c->getCastKind() == CK_LValueToRValue && !variableOf(c))
        break;
      e = c->getSubExpr();
    } else if (const VarDecl *v = variableOf(e)) {
      const FunctionDecl *fn = functionOf(e, ctx);
      if (!v->isLocalVarDecl() || llvm::isa<ParmVarDecl>(v) || !v->hasInit() || v->isStaticLocal() || !fn ||
          !fn->getBody() || !changes(ctx).of(fn->getBody(), v).empty() || comparedBefore(v, e, ctx))
        return;
      e = v->getInit();
    } else {
      break;
    }
  }
  const auto *b = llvm::dyn_cast<BinaryOperator>(e);
  if (!b || b->getOpcode() != BO_Sub || !unsign || !b->getLHS()->getType()->isIntegerType() ||
      !b->getRHS()->getType()->isIntegerType())
    return;
  Ranges ranges(ctx, changes(ctx), b);
  const std::optional<ValueRange> l = ranges.of(b->getLHS());
  const std::optional<ValueRange> r = ranges.of(b->getRHS());
  if (!l || !r || l->lo >= r->hi || ranges.neverRuns() || (b->getType()->isUnsignedIntegerType() && ranges.stays(b)))
    return;
  Parts parts;
  parts.TraverseStmt(const_cast<BinaryOperator *>(b));
  if (parts.own || parts.all.empty() ||
      llvm::any_of(parts.all, [&](const ValueDecl *d) { return comparedLow(d, r->hi, b, ctx); }))
    return;
  if (once(b->getOperatorLoc()))
    diag(b->getOperatorLoc(), "nothing shows that the first number is not the smaller one, and then this is a very "
                              "large %select{length|index}0: compare them first")
        << index;
}

// `for (; i < n; ++i) if (a[i] == x) break;`, and then `a[i]`: there is none if the loop has run to its end.
void SurpriseCheck::searchedFor(const Expr *index, ASTContext &ctx) {
  const VarDecl *v = variableOf(index);
  const FunctionDecl *fn = v ? functionOf(index, ctx) : nullptr;
  if (!fn || !fn->getBody() || !v->isLocalVarDeclOrParm())
    return;
  struct V : RecursiveASTVisitor<V> {
    const SourceManager &sm;
    const VarDecl *v;
    SourceLocation at;
    const Stmt *loop = nullptr;
    V(const SourceManager &s, const VarDecl *d, SourceLocation l) : sm(s), v(d), at(l) {}
    bool TraverseLambdaExpr(LambdaExpr *) { return true; }
    void see(const Stmt *s, const Expr *cond, const Stmt *body) {
      const auto *c = cond ? llvm::dyn_cast<BinaryOperator>(cond->IgnoreParenImpCasts()) : nullptr;
      if (!c || (c->getOpcode() != BO_LT && c->getOpcode() != BO_NE) || variableOf(c->getLHS()) != v ||
          !sm.isBeforeInTranslationUnit(s->getEndLoc(), at))
        return;
      struct Leaves : RecursiveASTVisitor<Leaves> {
        bool found = false;
        bool TraverseForStmt(ForStmt *) { return true; }
        bool TraverseWhileStmt(WhileStmt *) { return true; }
        bool TraverseDoStmt(DoStmt *) { return true; }
        bool TraverseSwitchStmt(SwitchStmt *) { return true; }
        bool TraverseCXXForRangeStmt(CXXForRangeStmt *) { return true; }
        bool VisitBreakStmt(BreakStmt *) { return !(found = true); }
      } leaves;
      leaves.TraverseStmt(const_cast<Stmt *>(body));
      if (leaves.found)
        loop = s;
    }
    bool VisitForStmt(ForStmt *f) { return see(f, f->getCond(), f->getBody()), true; }
    bool VisitWhileStmt(WhileStmt *w) { return see(w, w->getCond(), w->getBody()), true; }
  } search(ctx.getSourceManager(), v, index->getExprLoc());
  search.TraverseStmt(fn->getBody());
  if (!search.loop)
    return;
  const SourceManager &sm = ctx.getSourceManager();
  const auto between = [&](SourceLocation l) {
    return sm.isBeforeInTranslationUnit(search.loop->getEndLoc(), l) &&
           sm.isBeforeInTranslationUnit(l, index->getExprLoc());
  };
  for (const Expr *c : changes(ctx).of(fn->getBody(), v))
    if (between(c->getExprLoc()))
      return;
  struct Asked : RecursiveASTVisitor<Asked> {
    llvm::function_ref<bool(SourceLocation)> between;
    const VarDecl *v;
    bool found = false;
    Asked(llvm::function_ref<bool(SourceLocation)> b, const VarDecl *d) : between(b), v(d) {}
    bool VisitBinaryOperator(BinaryOperator *b) {
      found |= b->isComparisonOp() && between(b->getOperatorLoc()) && mentions(b, v);
      return !found;
    }
    bool VisitCallExpr(CallExpr *c) {
      found |= between(c->getExprLoc()) && c->getType()->isBooleanType() && mentions(c, v);
      return !found;
    }
  } asked(between, v);
  asked.TraverseStmt(fn->getBody());
  if (!asked.found && once(index->getExprLoc()))
    diag(index->getExprLoc(), "if the loop before found nothing, %0 is behind the last element: compare it first") << v;
}

// `int part = -1;` in a class, and `parts[d.part]` where nobody asks whether it was set.
void SurpriseCheck::unsetMember(const Expr *index, ASTContext &ctx) {
  const auto *m = llvm::dyn_cast<MemberExpr>(index->IgnoreParenCasts());
  const auto *f = m ? llvm::dyn_cast<FieldDecl>(m->getMemberDecl()) : nullptr;
  const Expr *init = f && f->hasInClassInitializer() ? f->getInClassInitializer() : nullptr;
  const std::optional<llvm::APSInt> k = init ? constant(init, ctx) : std::nullopt;
  const FunctionDecl *fn = k ? functionOf(index, ctx) : nullptr;
  if (!fn || !fn->getBody() || llvm::isa<CXXThisExpr>(m->getBase()->IgnoreParenImpCasts()) ||
      !(k->isSigned() ? k->isNegative() : k->isAllOnes()))
    return;
  for (const Expr *c : changes(ctx).of(fn->getBody(), f))
    if (ctx.getSourceManager().isBeforeInTranslationUnit(c->getExprLoc(), index->getExprLoc()))
      return;
  if (!comparedBefore(f, index, ctx) && once(index->getExprLoc()))
    diag(index->getExprLoc(), "%0 is %1 until it is set, and nothing here asks whether it was: compare it first, or "
                              "make it an optional")
        << f << llvm::toString(*k, 10);
}

// `1U << countr_zero(mask)` of a mask without a bit: a shift by all bits, or by -1.
void SurpriseCheck::shiftedBy(const BinaryOperator *b, ASTContext &ctx) {
  if (!b->isShiftOp() || b->isTypeDependent() || b->isValueDependent() || !b->getLHS()->getType()->isIntegerType())
    return;
  const Expr *by = b->getRHS()->IgnoreParenCasts();
  if (const VarDecl *v = variableOf(by)) {
    const FunctionDecl *fn = functionOf(b, ctx);
    if (!v->isLocalVarDecl() || llvm::isa<ParmVarDecl>(v) || !v->hasInit() || !fn || !fn->getBody() ||
        !changes(ctx).of(fn->getBody(), v).empty() || comparedBefore(v, b, ctx))
      return;
    by = v->getInit()->IgnoreParenCasts();
  }
  bool less = false;
  if (const auto *s = llvm::dyn_cast<BinaryOperator>(by); s && s->getOpcode() == BO_Sub) {
    const std::optional<llvm::APSInt> k = constant(s->getRHS(), ctx);
    if (!k || *k != 1)
      return;
    less = true;
    by = s->getLHS()->IgnoreParenCasts();
  }
  const auto *c = llvm::dyn_cast<CallExpr>(by);
  if (less ? !named(c, {"bit_width", "__builtin_ffs", "__builtin_ffsl", "__builtin_ffsll", "ffs", "ffsl", "ffsll"})
           : !named(c, {"countr_zero", "countl_zero"}))
    return;
  if (c->getNumArgs() != 1 || (!less && ctx.getTypeSize(c->getArg(0)->getType()) < ctx.getTypeSize(b->getType())))
    return;
  const Expr *mask = c->getArg(0);
  const std::optional<ValueRange> r = Ranges(ctx, changes(ctx), b).of(mask);
  const std::optional<ValueRange> before = Ranges(ctx, changes(ctx), mask).of(mask);
  if (!r || !before || r->lo > 0 || r->hi < 0 || before->lo > 0 || before->hi < 0)
    return;
  Parts parts;
  parts.TraverseStmt(const_cast<Expr *>(mask));
  if (llvm::any_of(parts.all, [&](const ValueDecl *d) { return comparedBefore(d, b, ctx); }))
    return;
  if (once(b->getOperatorLoc()))
    diag(b->getOperatorLoc(), "if no bit is set, this shifts by %select{all bits|-1}0, which is undefined: treat 0 "
                              "apart")
        << less;
}

} // namespace reloco::tidy
