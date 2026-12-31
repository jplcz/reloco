// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "Ranges.h"

#include "clang/AST/DeclCXX.h"
#include "clang/AST/ExprCXX.h"
#include "clang/AST/ParentMapContext.h"
#include "clang/AST/RecursiveASTVisitor.h"
#include "clang/AST/StmtCXX.h"
#include "clang/Basic/Builtins.h"
#include "clang/Basic/SourceManager.h"

#include <algorithm>
#include <limits>

using namespace clang;

namespace reloco::tidy {
namespace {

using Int = ValueRange::Int;
constexpr unsigned maxDepth = 8;

// The values of a 128-bit type are cut off at those of Int: enough to know what `v % 100` can be.
constexpr Int greatestInt = static_cast<Int>(~static_cast<unsigned __int128>(0) >> 1U);

Int toInt(const llvm::APSInt &v) { return v.isSigned() ? Int(v.getSExtValue()) : Int(v.getZExtValue()); }

std::optional<Int> constantOf(const Expr *e, const ASTContext &ctx) {
  if (e->isValueDependent() || e->isTypeDependent() || !e->getType()->isIntegralOrEnumerationType())
    return std::nullopt;
  Expr::EvalResult r;
  if (!e->EvaluateAsInt(r, ctx))
    return std::nullopt;
  llvm::APSInt v = r.Val.getInt();
  if (v.getBitWidth() > 64) {
    if (v.isSigned() ? !v.isSignedIntN(64) : !v.isIntN(64))
      return std::nullopt;
    v = v.trunc(64);
  }
  return toInt(v);
}

bool fits(const ValueRange &r, const ValueRange &type) { return r.lo >= type.lo && r.hi <= type.hi; }

const ValueDecl *rootOf(const Expr *e, const ASTContext &ctx) {
  e = withoutCasts(e, ctx);
  if (const auto *dr = llvm::dyn_cast<DeclRefExpr>(e))
    return dr->getDecl();
  if (const auto *m = llvm::dyn_cast<MemberExpr>(e))
    return m->getMemberDecl();
  return nullptr;
}

// Every variable and field an expression reads.
void rootsOf(const Stmt *s, llvm::SmallVectorImpl<const ValueDecl *> &out) {
  if (!s)
    return;
  if (const auto *dr = llvm::dyn_cast<DeclRefExpr>(s))
    out.push_back(dr->getDecl());
  else if (const auto *m = llvm::dyn_cast<MemberExpr>(s))
    out.push_back(m->getMemberDecl());
  for (const Stmt *c : s->children())
    rootsOf(c, out);
}

// The two expressions are the same one, written twice.
bool same(const Expr *a, const Expr *b, const ASTContext &ctx) {
  a = withoutCasts(a, ctx);
  b = withoutCasts(b, ctx);
  if (a == b)
    return true;
  if (a->getStmtClass() != b->getStmtClass())
    return false;
  if (const auto *x = llvm::dyn_cast<DeclRefExpr>(a))
    return x->getDecl()->getCanonicalDecl() == llvm::cast<DeclRefExpr>(b)->getDecl()->getCanonicalDecl();
  if (llvm::isa<CXXThisExpr>(a))
    return true;
  if (const auto *x = llvm::dyn_cast<MemberExpr>(a)) {
    const auto *y = llvm::cast<MemberExpr>(b);
    return x->getMemberDecl()->getCanonicalDecl() == y->getMemberDecl()->getCanonicalDecl() &&
           same(x->getBase(), y->getBase(), ctx);
  }
  if (const auto *x = llvm::dyn_cast<IntegerLiteral>(a))
    return llvm::APInt::isSameValue(x->getValue(), llvm::cast<IntegerLiteral>(b)->getValue());
  if (const auto *x = llvm::dyn_cast<BinaryOperator>(a)) {
    const auto *y = llvm::cast<BinaryOperator>(b);
    return x->getOpcode() == y->getOpcode() && !x->isAssignmentOp() && same(x->getLHS(), y->getLHS(), ctx) &&
           same(x->getRHS(), y->getRHS(), ctx);
  }
  if (const auto *x = llvm::dyn_cast<CXXOperatorCallExpr>(a)) { // `*n` of a const result or optional
    const auto *y = llvm::cast<CXXOperatorCallExpr>(b);
    return x->getOperator() == OO_Star && y->getOperator() == OO_Star && x->getNumArgs() == 1 && y->getNumArgs() == 1 &&
           x->getArg(0)->IgnoreParenImpCasts()->getType().isConstQualified() && same(x->getArg(0), y->getArg(0), ctx);
  }
  if (const auto *x = llvm::dyn_cast<CXXMemberCallExpr>(a)) {
    const auto *y = llvm::cast<CXXMemberCallExpr>(b);
    const CXXMethodDecl *m = x->getMethodDecl();
    return m && m == y->getMethodDecl() && m->isConst() && x->getNumArgs() == 0 &&
           same(x->getImplicitObjectArgument(), y->getImplicitObjectArgument(), ctx);
  }
  return false;
}

// Control never comes out at the end of the statement.
bool neverEnds(const Stmt *s) {
  if (!s)
    return false;
  if (llvm::isa<ReturnStmt, BreakStmt, ContinueStmt, GotoStmt, CXXThrowExpr, CoreturnStmt>(s))
    return true;
  if (const auto *c = llvm::dyn_cast<CompoundStmt>(s))
    return std::any_of(c->body_begin(), c->body_end(), [](const Stmt *x) { return neverEnds(x); });
  if (const auto *a = llvm::dyn_cast<AttributedStmt>(s))
    return neverEnds(a->getSubStmt());
  if (const auto *w = llvm::dyn_cast<ExprWithCleanups>(s))
    return neverEnds(w->getSubExpr());
  if (const auto *i = llvm::dyn_cast<IfStmt>(s))
    return neverEnds(i->getThen()) && neverEnds(i->getElse());
  if (const auto *call = llvm::dyn_cast<CallExpr>(s)) {
    const FunctionDecl *fd = call->getDirectCallee();
    return fd && (fd->isNoReturn() || fd->getBuiltinID() == Builtin::BI__builtin_trap ||
                  fd->getBuiltinID() == Builtin::BI__builtin_unreachable);
  }
  return false;
}

class Finder : public RecursiveASTVisitor<Finder> {
public:
  Finder(ASTContext &ctx, llvm::DenseMap<const ValueDecl *, std::vector<const Expr *>> &out) : ctx_(ctx), out_(out) {}
  bool shouldVisitTemplateInstantiations() const { return true; }
  bool VisitDeclRefExpr(DeclRefExpr *e) { return note(e, e->getDecl()); }
  bool VisitMemberExpr(MemberExpr *e) { return note(e, e->getMemberDecl()); }

private:
  bool note(const Expr *e, const ValueDecl *d) {
    if (!llvm::isa<VarDecl, FieldDecl>(d) || !d->getType().getNonReferenceType()->isIntegralOrEnumerationType() ||
        d->getType().getNonReferenceType().isConstQualified() || e->getType().isConstQualified())
      return true;
    const Stmt *child = e;
    for (DynTypedNodeList p = ctx_.getParents(*e); !p.empty(); p = ctx_.getParents(*child)) {
      const auto *s = p[0].get<Stmt>();
      if (!s)
        break;
      if (llvm::isa<ParenExpr>(s)) {
        child = s;
        continue;
      }
      if (llvm::isa<LambdaExpr, UnaryExprOrTypeTraitExpr>(s)) // a capture: what the closure does is seen in its body
        return true;
      if (const auto *c = llvm::dyn_cast<ImplicitCastExpr>(s);
          c && (c->getCastKind() == CK_LValueToRValue || c->getType().isConstQualified()))
        return true;
      break;
    }
    out_[d].push_back(e);
    return true;
  }
  ASTContext &ctx_;
  llvm::DenseMap<const ValueDecl *, std::vector<const Expr *>> &out_;
};

} // namespace

const Expr *withoutCasts(const Expr *e, const ASTContext &ctx) {
  for (;;) {
    e = e->IgnoreParenImpCasts();
    if (const auto *w = llvm::dyn_cast<ExprWithCleanups>(e)) {
      e = w->getSubExpr();
      continue;
    }
    if (const auto *n = llvm::dyn_cast<SubstNonTypeTemplateParmExpr>(e)) {
      e = n->getReplacement();
      continue;
    }
    const auto *c = llvm::dyn_cast<ExplicitCastExpr>(e);
    if (!c || c->isTypeDependent() || !c->getType()->isIntegralOrEnumerationType())
      return e;
    const Expr *sub = c->getSubExpr()->IgnoreParenImpCasts();
    if (const auto *il = llvm::dyn_cast<InitListExpr>(sub); il && il->getNumInits() == 1)
      sub = il->getInit(0)->IgnoreParenImpCasts();
    if (sub->isTypeDependent() || !sub->getType()->isIntegralOrEnumerationType() ||
        ctx.getTypeSize(c->getType()) < ctx.getTypeSize(sub->getType()))
      return e;
    e = sub;
  }
}

const std::vector<const Expr *> &Changes::of(const Stmt *body, const ValueDecl *d) {
  auto it = bodies_.find(body);
  if (it == bodies_.end()) {
    it = bodies_.try_emplace(body).first;
    if (body)
      Finder(ctx_, it->second).TraverseStmt(const_cast<Stmt *>(body));
  }
  static const std::vector<const Expr *> none;
  auto found = it->second.find(d);
  return found == it->second.end() ? none : found->second;
}

Ranges::Ranges(ASTContext &ctx, Changes &changes, const Expr *use, unsigned calls)
    : ctx_(ctx), changes_(changes), use_(use), calls_(calls) {
  collect(use);
}

// `if (c) return;`, or an assertion (`do { if (!(c)) trap(); } while (0)`), before the use in the same block.
void Ranges::addExit(const Stmt *s) {
  while (s) {
    if (const auto *a = llvm::dyn_cast<AttributedStmt>(s)) {
      s = a->getSubStmt();
    } else if (const auto *d = llvm::dyn_cast<DoStmt>(s)) {
      std::optional<Int> again = constantOf(d->getCond(), ctx_);
      if (!again || *again != 0)
        return;
      s = d->getBody();
    } else if (const auto *c = llvm::dyn_cast<CompoundStmt>(s)) {
      for (const Stmt *x : c->body())
        if (llvm::isa<IfStmt>(x))
          addExit(x);
      return;
    } else {
      break;
    }
  }
  const auto *i = llvm::dyn_cast_or_null<IfStmt>(s);
  if (!i || i->isConsteval() || !i->getCond())
    return;
  if (neverEnds(i->getThen()))
    facts_.push_back({i->getCond(), false, i->getEndLoc(), loops_.size()});
  else if (neverEnds(i->getElse()))
    facts_.push_back({i->getCond(), true, i->getCond()->getEndLoc(), loops_.size()});
}

void Ranges::collect(const Expr *use) {
  const Stmt *child = use;
  llvm::SmallVector<std::size_t, 2> closures; // of loops_: replaced by the outermost body, once it is known
  DynTypedNodeList parents = ctx_.getParents(*use);
  while (!parents.empty()) {
    const DynTypedNode p = parents[0];
    if (const auto *d = p.get<Decl>()) {
      if (const auto *fd = llvm::dyn_cast<FunctionDecl>(d)) {
        const auto *m = llvm::dyn_cast<CXXMethodDecl>(fd);
        if (!m || !m->getParent()->isLambda()) {
          body_ = fd->getBody();
          break;
        }
      }
      parents = ctx_.getParents(*d);
      continue;
    }
    const auto *s = p.get<Stmt>();
    if (!s) {
      if (const auto *tl = p.get<TypeLoc>())
        parents = ctx_.getParents(*tl);
      else
        break;
      continue;
    }
    if (const auto *i = llvm::dyn_cast<IfStmt>(s)) {
      if (i->getCond() && child == i->getThen())
        facts_.push_back({i->getCond(), true, i->getCond()->getEndLoc(), loops_.size()});
      else if (i->getCond() && child == i->getElse())
        facts_.push_back({i->getCond(), false, i->getThen()->getEndLoc(), loops_.size()});
    } else if (const auto *w = llvm::dyn_cast<WhileStmt>(s)) {
      if (child == w->getBody())
        facts_.push_back({w->getCond(), true, w->getCond()->getEndLoc(), loops_.size()});
      loops_.push_back(s);
    } else if (const auto *f = llvm::dyn_cast<ForStmt>(s)) {
      if (child == f->getBody() && f->getCond())
        facts_.push_back({f->getCond(), true, f->getBody()->getBeginLoc(), loops_.size()});
      if (child != f->getInit())
        loops_.push_back(s);
    } else if (llvm::isa<DoStmt, CXXForRangeStmt>(s)) {
      loops_.push_back(s);
    } else if (const auto *c = llvm::dyn_cast<ConditionalOperator>(s)) {
      if (child == c->getTrueExpr())
        facts_.push_back({c->getCond(), true, c->getCond()->getEndLoc(), loops_.size()});
      else if (child == c->getFalseExpr())
        facts_.push_back({c->getCond(), false, c->getTrueExpr()->getEndLoc(), loops_.size()});
    } else if (const auto *b = llvm::dyn_cast<BinaryOperator>(s); b && b->isLogicalOp()) {
      if (child == b->getRHS())
        facts_.push_back({b->getLHS(), b->getOpcode() == BO_LAnd, b->getLHS()->getEndLoc(), loops_.size()});
    } else if (const auto *block = llvm::dyn_cast<CompoundStmt>(s)) {
      for (const Stmt *x : block->body()) {
        if (x == child)
          break;
        addExit(x);
      }
    } else if (llvm::isa<LambdaExpr>(s)) {
      closures.push_back(loops_.size()); // it runs later: only what never changes is as it was
      loops_.push_back(s);
    }
    child = s;
    parents = ctx_.getParents(*s);
  }
  for (std::size_t n : closures)
    loops_[n] = body_;
}

bool Ranges::holds(const Fact &f, const Expr *e, bool stable) {
  const SourceManager &sm = ctx_.getSourceManager();
  llvm::SmallVector<const ValueDecl *, 4> roots;
  rootsOf(e, roots);
  const SourceLocation use = sm.getExpansionLoc(use_->getBeginLoc());
  const SourceLocation after = sm.getExpansionLoc(f.after);
  for (const ValueDecl *d : roots) {
    for (const Expr *c : changes_.of(body_, d)) {
      const SourceLocation at = sm.getExpansionLoc(c->getBeginLoc());
      if (stable || (sm.isBeforeInTranslationUnit(after, at) && sm.isBeforeInTranslationUnit(at, use)))
        return false;
      for (std::size_t n = 0; n < f.loops && n < loops_.size(); ++n) {
        const Stmt *loop = loops_[n];
        if (!loop)
          return false;
        const SourceLocation b = sm.getExpansionLoc(loop->getBeginLoc());
        const SourceLocation z = sm.getExpansionLoc(loop->getEndLoc());
        if (!sm.isBeforeInTranslationUnit(at, b) && !sm.isBeforeInTranslationUnit(z, at))
          return false;
      }
    }
  }
  return true;
}

bool findsPosition(const Expr *e, const ASTContext &ctx);

void Ranges::narrow(const Expr *cond, bool truth, const Expr *e, ValueRange &r, bool &above, unsigned depth) {
  cond = cond->IgnoreParenImpCasts();
  if (const auto *w = llvm::dyn_cast<ExprWithCleanups>(cond))
    cond = w->getSubExpr()->IgnoreParenImpCasts();
  if (const auto *u = llvm::dyn_cast<UnaryOperator>(cond); u && u->getOpcode() == UO_LNot)
    return narrow(u->getSubExpr(), !truth, e, r, above, depth);
  if (const auto *call = llvm::dyn_cast<CallExpr>(cond)) {
    if (const FunctionDecl *fd = call->getDirectCallee(); fd && fd->getBuiltinID() == Builtin::BI__builtin_expect)
      narrow(call->getArg(0), truth, e, r, above, depth);
    return;
  }
  const auto *b = llvm::dyn_cast<BinaryOperator>(cond);
  if (!b)
    return;
  if (b->getOpcode() == (truth ? BO_LAnd : BO_LOr)) {
    narrow(b->getLHS(), truth, e, r, above, depth);
    narrow(b->getRHS(), truth, e, r, above, depth);
    return;
  }
  if (!b->isComparisonOp() || b->getOpcode() == BO_Cmp || !b->getLHS()->getType()->isIntegralOrEnumerationType())
    return;
  BinaryOperatorKind op = truth ? b->getOpcode() : BinaryOperator::negateComparisonOp(b->getOpcode());
  const Expr *mine = b->getLHS();
  const Expr *other = b->getRHS();
  // `e >> 6 == 0` and `e / 64 == 0` bound e too: the 64 values it can have for each of the shifted one.
  Int each = 1;
  const auto scaled = [&](const Expr *x) {
    const auto *d = llvm::dyn_cast<BinaryOperator>(withoutCasts(x, ctx_));
    if (!d || (d->getOpcode() != BO_Shr && d->getOpcode() != BO_Div) || r.lo < 0 || !same(d->getLHS(), e, ctx_))
      return false;
    const std::optional<Int> by = constantOf(d->getRHS(), ctx_);
    if (!by || *by <= 0 || (d->getOpcode() == BO_Shr && *by >= 32) || *by > (Int(1) << 32))
      return false;
    each = d->getOpcode() == BO_Shr ? Int(1) << int(*by) : *by;
    return true;
  };
  if (!same(mine, e, ctx_) && !scaled(mine)) {
    if (!same(other, e, ctx_) && !scaled(other))
      return;
    std::swap(mine, other);
    op = BinaryOperator::reverseComparisonOp(op);
  }
  const std::optional<Int> k = constantOf(other, ctx_);
  std::optional<ValueRange> o;
  if (k)
    o = ValueRange{*k, *k, true};
  else if (depth < maxDepth)
    o = eval(other, depth + 1, false);
  if (!o || (each > 1 && (o->lo < 0 || o->hi > std::numeric_limits<std::uint64_t>::max() || op == BO_NE)))
    return;
  // The least value of e that belongs to the lower end of what it is compared with, and the greatest to the upper.
  const Int least = o->lo * each;
  const Int greatest = o->hi * each + (each - 1);
  // A signed value compared as an unsigned one: a negative one is huge, so an upper bound excludes it.
  const Expr *plainOne = withoutCasts(e, ctx_);
  const bool wraps = plainOne->getType()->isSignedIntegerOrEnumerationType() &&
                     mine->getType()->isUnsignedIntegerOrEnumerationType() && r.lo < 0;
  if (wraps) {
    if (op != BO_LT && op != BO_LE && op != BO_EQ)
      return;
    r.lo = 0;
  }
  switch (op) {
  case BO_LT:
  case BO_LE: {
    above = true;
    const Int most = op == BO_LT ? o->hi * each - 1 : greatest;
    if (most <= r.hi) {
      r.hi = most;
      r.stated = k.has_value();
    }
    break;
  }
  case BO_GT:
  case BO_GE:
    r.lo = std::max(r.lo, op == BO_GT ? o->lo * each + each : least);
    break;
  case BO_EQ:
    above = true;
    r.lo = std::max(r.lo, least);
    if (greatest <= r.hi) {
      r.hi = greatest;
      r.stated = k.has_value();
    }
    break;
  case BO_NE:
    if (k && *k == r.lo)
      ++r.lo;
    if (k && *k == r.hi) {
      --r.hi;
      if (r.hi == (Int(1) << 64) - 2 && findsPosition(e, ctx_)) // not npos: a position
        r.hi = (Int(1) << 63) - 1;
    }
    break;
  default:
    break;
  }
}

bool Ranges::stays(const BinaryOperator *b) {
  const std::optional<ValueRange> type = ofType(b->getType(), ctx_);
  const std::optional<ValueRange> l = of(b->getLHS());
  const std::optional<ValueRange> r = of(b->getRHS());
  if (!type || !l || !r)
    return true; // nothing is known: no integers, or a template
  const Expr *lhs = b->getLHS();
  const Expr *rhs = b->getRHS();
  Int lo = 0;
  Int hi = 0;
  switch (b->getOpcode()) {
  case BO_Add:
    lo = l->lo + r->lo;
    hi = l->hi + r->hi;
    break;
  case BO_Sub:
    lo = l->lo - r->hi;
    hi = l->hi - r->lo;
    break;
  case BO_Mul: {
    Int all[4];
    if (__builtin_mul_overflow(l->lo, r->lo, &all[0]) || __builtin_mul_overflow(l->lo, r->hi, &all[1]) ||
        __builtin_mul_overflow(l->hi, r->lo, &all[2]) || __builtin_mul_overflow(l->hi, r->hi, &all[3])) {
      lo = type->lo;
      hi = greatestInt; // more than any type holds: only a comparison can show it
      break;
    }
    lo = *std::min_element(all, all + 4);
    hi = *std::max_element(all, all + 4);
    break;
  }
  default:
    return true;
  }
  if (lo >= type->lo && hi <= type->hi)
    return true;
  // `a + b < a`, written to find out whether it wrapped.
  const auto itself = [&](const Expr *sum, const Expr *other) {
    const auto *s = llvm::dyn_cast<BinaryOperator>(withoutCasts(sum, ctx_));
    return s && s->getOpcode() == BO_Add && b->getOpcode() == BO_Add && same(s, b, ctx_) &&
           (same(other, lhs, ctx_) || same(other, rhs, ctx_));
  };
  if (type->lo == 0)
    for (DynTypedNodeList up = ctx_.getParents(*b); !up.empty(); up = ctx_.getParents(up[0])) {
      if (const auto *c = up[0].get<BinaryOperator>()) {
        if (c->isRelationalOp() && (itself(c->getLHS(), c->getRHS()) || itself(c->getRHS(), c->getLHS())))
          return true;
        break;
      }
      if (!up[0].get<ParenExpr>() && !up[0].get<ImplicitCastExpr>())
        break;
    }
  // The smaller and the larger side of each comparison that holds here.
  const auto shows = [&](const Expr *less, const Expr *more) {
    if (type->lo == 0 && itself(more, less))
      return true;
    if (b->getOpcode() == BO_Sub)
      return same(less, rhs, ctx_) && same(more, lhs, ctx_);
    const auto *m = llvm::dyn_cast<BinaryOperator>(withoutCasts(more, ctx_));
    if (b->getOpcode() == BO_Add)
      return m && m->getOpcode() == BO_Sub &&
             ((same(less, lhs, ctx_) && same(m->getRHS(), rhs, ctx_)) ||
              (same(less, rhs, ctx_) && same(m->getRHS(), lhs, ctx_)));
    return m && m->getOpcode() == BO_Div && // `n <= limit / size` for `n * size`
           ((same(less, lhs, ctx_) && same(m->getRHS(), rhs, ctx_)) ||
            (same(less, rhs, ctx_) && same(m->getRHS(), lhs, ctx_)));
  };
  const auto walk = [&](const auto &self, const Expr *c, bool truth) -> bool {
    c = c->IgnoreParenImpCasts();
    if (const auto *u = llvm::dyn_cast<UnaryOperator>(c); u && u->getOpcode() == UO_LNot)
      return self(self, u->getSubExpr(), !truth);
    // `!mul_overflows(a, b)`: reloco's own question for it.
    if (const auto *call = llvm::dyn_cast<CallExpr>(c);
        call && !truth && call->getNumArgs() == 2 && call->getDirectCallee() &&
        call->getDirectCallee()->getIdentifier() &&
        call->getDirectCallee()->getName() == (b->getOpcode() == BO_Mul ? "mul_overflows" : "add_overflows") &&
        b->getOpcode() != BO_Sub)
      return (same(call->getArg(0), lhs, ctx_) && same(call->getArg(1), rhs, ctx_)) ||
             (same(call->getArg(1), lhs, ctx_) && same(call->getArg(0), rhs, ctx_));
    if (const auto *call = llvm::dyn_cast<CallExpr>(c))
      return call->getDirectCallee() && call->getDirectCallee()->getBuiltinID() == Builtin::BI__builtin_expect &&
             self(self, call->getArg(0), truth);
    const auto *x = llvm::dyn_cast<BinaryOperator>(c);
    if (!x)
      return false;
    if (x->getOpcode() == (truth ? BO_LAnd : BO_LOr))
      return self(self, x->getLHS(), truth) || self(self, x->getRHS(), truth);
    if (!x->isComparisonOp() || x->getOpcode() == BO_Cmp)
      return false;
    const BinaryOperatorKind op = truth ? x->getOpcode() : BinaryOperator::negateComparisonOp(x->getOpcode());
    return (op == BO_LT || op == BO_LE || op == BO_EQ) ? shows(x->getLHS(), x->getRHS())
           : (op == BO_GT || op == BO_GE)              ? shows(x->getRHS(), x->getLHS())
                                                       : false;
  };
  for (const Fact &f : facts_)
    if (walk(walk, f.cond, f.truth) && holds(f, b, false))
      return true;
  // `at + std::min(n, size - at)`, `std::min(n, room / size) * size`
  if (b->getOpcode() == BO_Sub || type->lo != 0)
    return false;
  const BinaryOperatorKind back = b->getOpcode() == BO_Add ? BO_Sub : BO_Div;
  return atMost(lhs, back, rhs, 0) || atMost(rhs, back, lhs, 0);
}

// The value is at most `x op by`, for some x: it is that, or the smaller of that and something else.
bool Ranges::atMost(const Expr *e, BinaryOperatorKind op, const Expr *by, unsigned depth) {
  if (depth > 4)
    return false;
  e = withoutCasts(e, ctx_);
  if (const auto *b = llvm::dyn_cast<BinaryOperator>(e))
    return b->getOpcode() == op && same(b->getRHS(), by, ctx_);
  if (const auto *c = llvm::dyn_cast<ConditionalOperator>(e)) { // a < b ? a : b
    const auto *cond = llvm::dyn_cast<BinaryOperator>(c->getCond()->IgnoreParenImpCasts());
    if (!cond || !cond->isRelationalOp())
      return false;
    const bool less = cond->getOpcode() == BO_LT || cond->getOpcode() == BO_LE;
    const Expr *small = less ? cond->getLHS() : cond->getRHS();
    const Expr *large = less ? cond->getRHS() : cond->getLHS();
    return same(small, c->getTrueExpr(), ctx_) && same(large, c->getFalseExpr(), ctx_) &&
           (atMost(small, op, by, depth + 1) || atMost(large, op, by, depth + 1));
  }
  if (const auto *call = llvm::dyn_cast<CallExpr>(e))
    return call->getNumArgs() == 2 && call->getDirectCallee() && call->getDirectCallee()->getIdentifier() &&
           call->getDirectCallee()->getName() == "min" &&
           (atMost(call->getArg(0), op, by, depth + 1) || atMost(call->getArg(1), op, by, depth + 1));
  const auto *d = llvm::dyn_cast<DeclRefExpr>(e);
  const auto *vd = d ? llvm::dyn_cast<VarDecl>(d->getDecl()) : nullptr;
  if (!vd || !vd->isLocalVarDecl() || llvm::isa<ParmVarDecl>(vd) || !vd->getInit() ||
      vd->getType()->isReferenceType() || !changes_.of(body_, vd).empty())
    return false;
  // What it is measured against has to be as it was, too.
  llvm::SmallVector<const ValueDecl *, 4> roots;
  rootsOf(by, roots);
  for (const ValueDecl *r : roots)
    if (!changes_.of(body_, r).empty())
      return false;
  return atMost(vd->getInit(), op, by, depth + 1);
}

std::optional<ValueRange> Ranges::ofType(QualType t, const ASTContext &ctx) {
  t = t.getNonReferenceType().getCanonicalType();
  if (t->isDependentType() || !t->isIntegralOrEnumerationType())
    return std::nullopt;
  if (t->isBooleanType())
    return ValueRange{0, 1, false};
  const std::uint64_t bits = ctx.getTypeSize(t);
  if (bits > 128)
    return std::nullopt;
  if (bits > 64)
    return ValueRange{t->isSignedIntegerOrEnumerationType() ? -greatestInt - 1 : Int(0), greatestInt, false};
  const Int one = 1;
  if (t->isSignedIntegerOrEnumerationType())
    return ValueRange{-(one << (bits - 1)), (one << (bits - 1)) - 1, false};
  return ValueRange{0, (one << bits) - 1, false};
}

// What a function whose body is seen returns, whatever it is called with: `bytes_per_pixel(f)`, `padding(n)`, the
// value of a narrower field.
std::optional<ValueRange> Ranges::returned(const FunctionDecl *fd, unsigned depth) {
  const FunctionDecl *def = nullptr;
  if (calls_ >= 3 || depth + 1 >= maxDepth || !fd->hasBody(def) || def->isDependentContext())
    return std::nullopt;
  if (const auto *m = llvm::dyn_cast<CXXMethodDecl>(def); m && m->isVirtual())
    return std::nullopt;
  struct V : RecursiveASTVisitor<V> {
    llvm::SmallVector<const Expr *, 4> values;
    bool TraverseLambdaExpr(LambdaExpr *) { return true; }
    bool VisitReturnStmt(ReturnStmt *r) {
      values.push_back(r->getRetValue());
      return values.size() <= 16;
    }
  } v;
  v.TraverseStmt(def->getBody());
  if (v.values.empty() || v.values.size() > 16)
    return std::nullopt;
  std::optional<ValueRange> all;
  for (const Expr *x : v.values) {
    const std::optional<ValueRange> r =
        x ? Ranges(ctx_, changes_, x, calls_ + 1).eval(x, depth + 1, false) : std::nullopt;
    if (!r)
      return std::nullopt;
    all = all ? ValueRange{std::min(all->lo, r->lo), std::max(all->hi, r->hi), false} : ValueRange{r->lo, r->hi, false};
  }
  return all;
}

// `s.find(x)`: a position in something that is in memory, or npos, the greatest value.
bool findsPosition(const Expr *e, const ASTContext &ctx) {
  e = withoutCasts(e, ctx);
  if (const auto *d = llvm::dyn_cast<DeclRefExpr>(e))
    if (const auto *vd = llvm::dyn_cast<VarDecl>(d->getDecl()); vd && vd->getInit() && vd->isLocalVarDecl())
      e = withoutCasts(vd->getInit(), ctx);
  const auto *c = llvm::dyn_cast<CXXMemberCallExpr>(e);
  const CXXMethodDecl *m = c ? c->getMethodDecl() : nullptr;
  return m && m->getIdentifier() && (m->getName().starts_with("find") || m->getName().starts_with("rfind"));
}

// A 64-bit variable that starts small and only ever grows by small steps: no program runs long enough to wrap it.
bool Ranges::counts(const VarDecl *vd, const std::vector<const Expr *> &changes, unsigned depth) {
  const Int small = Int(1) << 32;
  const std::optional<ValueRange> type = ofType(vd->getType(), ctx_);
  if (!type || type->lo != 0 || type->hi < small * small - 1 || depth + 1 >= maxDepth)
    return false;
  const std::optional<ValueRange> first = eval(vd->getInit(), depth + 1, true);
  const Int half = (Int(1) << 62);
  if (!first || first->hi > half)
    return false;
  for (const Expr *c : changes) {
    const DynTypedNodeList up = ctx_.getParents(*c);
    if (up.empty())
      return false;
    if (const auto *u = up[0].get<UnaryOperator>(); u && u->isIncrementOp())
      continue;
    const auto *b = up[0].get<BinaryOperator>();
    if (!b || b->getOpcode() != BO_AddAssign || b->getLHS()->IgnoreParens() != c)
      return false;
    const std::optional<ValueRange> step = ofType(withoutCasts(b->getRHS(), ctx_)->getType(), ctx_);
    const std::optional<Int> k = constantOf(b->getRHS(), ctx_);
    if (!(k && *k >= 0 && *k < small) && !(step && step->lo == 0 && step->hi < small))
      return false;
  }
  return true;
}

// The values a variable gets from its initializer: one that never changes, or a loop's counter.
std::optional<ValueRange> Ranges::variable(const VarDecl *vd, unsigned depth) {
  std::optional<ValueRange> type = ofType(vd->getType(), ctx_);
  const Expr *init = vd->getInit();
  if (!type || !init || llvm::isa<ParmVarDecl>(vd) || vd->getType()->isReferenceType() || !vd->isLocalVarDecl())
    return type;
  const std::vector<const Expr *> &changes = changes_.of(body_, vd);
  if (changes.empty()) {
    std::optional<ValueRange> r = eval(init, depth + 1, true);
    return r && fits(*r, *type) ? r : type;
  }
  if (counts(vd, changes, depth)) {
    const std::optional<ValueRange> first = eval(init, depth + 1, true);
    return ValueRange{first ? std::max(first->lo, Int(0)) : Int(0), (Int(1) << 63) - 1, false};
  }
  if (changes.size() != 1)
    return type;
  // for (T i = init; ...; ++i): never less than it was at first; --i: never more.
  DynTypedNodeList up = ctx_.getParents(*vd);
  const auto *ds = up.empty() ? nullptr : up[0].get<DeclStmt>();
  if (!ds)
    return type;
  DynTypedNodeList up2 = ctx_.getParents(*ds);
  const auto *loop = up2.empty() ? nullptr : up2[0].get<ForStmt>();
  if (!loop || loop->getInit() != ds || !loop->getInc())
    return type;
  int way = 0;
  const Expr *inc = loop->getInc()->IgnoreParenImpCasts();
  if (const auto *u = llvm::dyn_cast<UnaryOperator>(inc);
      u && u->isIncrementDecrementOp() && u->getSubExpr()->IgnoreParens() == changes[0]) {
    way = u->isIncrementOp() ? 1 : -1;
  } else if (const auto *b = llvm::dyn_cast<BinaryOperator>(inc);
             b && (b->getOpcode() == BO_AddAssign || b->getOpcode() == BO_SubAssign) &&
             b->getLHS()->IgnoreParens() == changes[0]) {
    if (std::optional<Int> step = constantOf(b->getRHS(), ctx_); step && *step > 0)
      way = b->getOpcode() == BO_AddAssign ? 1 : -1;
  }
  std::optional<ValueRange> first = way == 0 ? std::nullopt : eval(init, depth + 1, true);
  if (!first || !fits(*first, *type))
    return type;
  if (way > 0)
    type->lo = first->lo;
  else if (type->lo < 0 || loop->getCond()) // an unsigned one that runs below 0 is caught by its condition, or never
    *type = {type->lo, first->hi, first->stated};
  return type;
}

std::optional<ValueRange> Ranges::binary(const BinaryOperator *b, unsigned depth, bool stable) {
  const std::optional<ValueRange> type = ofType(b->getType(), ctx_);
  if (!type || b->isAssignmentOp() || b->isComparisonOp() || b->isLogicalOp())
    return type;
  if (b->getOpcode() == BO_Comma)
    return eval(b->getRHS(), depth + 1, stable);
  const std::optional<ValueRange> l = eval(b->getLHS(), depth + 1, stable);
  const std::optional<ValueRange> r = eval(b->getRHS(), depth + 1, stable);
  if (!l || !r)
    return type;
  const bool constant = r->lo == r->hi && r->stated;
  ValueRange v;
  switch (b->getOpcode()) {
  case BO_Add:
    if (__builtin_add_overflow(l->lo, r->lo, &v.lo) || __builtin_add_overflow(l->hi, r->hi, &v.hi))
      return type;
    v.stated = l->stated && r->stated;
    break;
  case BO_Sub:
    if (__builtin_sub_overflow(l->lo, r->hi, &v.lo) || __builtin_sub_overflow(l->hi, r->lo, &v.hi))
      return type;
    v.stated = l->stated && constant;
    break;
  case BO_Mul: {
    Int all[4];
    if (__builtin_mul_overflow(l->lo, r->lo, &all[0]) || __builtin_mul_overflow(l->lo, r->hi, &all[1]) ||
        __builtin_mul_overflow(l->hi, r->lo, &all[2]) || __builtin_mul_overflow(l->hi, r->hi, &all[3]))
      return type;
    v = {*std::min_element(all, all + 4), *std::max_element(all, all + 4), l->stated && r->stated};
    break;
  }
  case BO_Div:
    if (r->lo <= 0)
      return l->lo >= 0 && r->lo >= 0 ? std::optional<ValueRange>({0, l->hi, false}) : type;
    v = {l->lo >= 0 ? l->lo / r->hi : l->lo / r->lo, l->hi >= 0 ? l->hi / r->lo : l->hi / r->hi, constant && l->stated};
    break;
  case BO_Rem: {
    if (r->hi <= 0)
      return type;
    const Int most = r->hi - 1;
    v.lo = l->lo >= 0 ? Int(0) : std::max(l->lo, -most);
    v.hi = l->hi <= 0 ? Int(0) : std::min(l->hi, most);
    v.stated = l->hi >= most ? constant : l->stated;
    break;
  }
  case BO_And:
    if (l->lo < 0 && r->lo < 0)
      return type;
    if (l->lo < 0 || r->lo < 0) {
      const ValueRange &mask = l->lo < 0 ? *r : *l;
      v = {0, mask.hi, mask.lo == mask.hi && mask.stated};
    } else {
      const ValueRange &less = l->hi <= r->hi ? *l : *r;
      const ValueRange &more = l->hi <= r->hi ? *r : *l;
      v = {0, less.hi, less.stated && (less.lo == less.hi || more.lo == more.hi)};
    }
    break;
  case BO_Or:
  case BO_Xor: {
    if (l->lo < 0 || r->lo < 0)
      return type;
    Int all = 1;
    if (std::max(l->hi, r->hi) > greatestInt / 2)
      return type;
    while (all <= l->hi || all <= r->hi)
      all <<= 1;
    v = {b->getOpcode() == BO_Or ? std::max(l->lo, r->lo) : Int(0), all - 1, false};
    break;
  }
  case BO_Shr:
    if (l->lo < 0 || r->lo < 0 || r->hi > 126)
      return l->lo < 0 ? type : std::optional<ValueRange>({0, l->hi, false});
    v = {l->lo >> int(r->hi), l->hi >> int(r->lo), constant && (l->stated || l->hi <= 255)};
    break;
  case BO_Shl:
    if (l->lo < 0 || r->lo < 0 || r->hi > 62 || l->hi > std::numeric_limits<std::uint64_t>::max())
      return type;
    v = {l->lo << int(r->lo), l->hi << int(r->hi), l->stated && r->stated};
    break;
  default:
    return type;
  }
  return fits(v, *type) ? v : *type;
}

std::optional<ValueRange> Ranges::plain(const Expr *e, unsigned depth, bool stable) {
  std::optional<ValueRange> type = ofType(e->getType(), ctx_);
  if (!type || depth >= maxDepth)
    return type;
  if (const auto *c = llvm::dyn_cast<CastExpr>(e)) {
    const Expr *sub = c->getSubExpr();
    if (const auto *il = llvm::dyn_cast<InitListExpr>(sub); il && il->getNumInits() == 1)
      sub = il->getInit(0);
    std::optional<ValueRange> r = eval(sub, depth, stable); // no deeper: casts pile up
    return r && fits(*r, *type) ? r : type;
  }
  if (const auto *b = llvm::dyn_cast<BinaryOperator>(e))
    return binary(b, depth, stable);
  if (const auto *c = llvm::dyn_cast<ConditionalOperator>(e)) {
    // Each side with what the condition says: `v > 0 ? size(v) : 0`.
    const auto side = [&](const Expr *x) {
      return calls_ < 4 && !stable ? Ranges(ctx_, changes_, x, calls_ + 1).eval(x, depth + 1, stable)
                                   : eval(x, depth + 1, stable);
    };
    std::optional<ValueRange> l = side(c->getTrueExpr());
    std::optional<ValueRange> r = side(c->getFalseExpr());
    if (!l || !r)
      return type;
    return ValueRange{std::min(l->lo, r->lo), std::max(l->hi, r->hi), l->hi >= r->hi ? l->stated : r->stated};
  }
  if (const auto *dr = llvm::dyn_cast<DeclRefExpr>(e)) {
    if (const auto *vd = llvm::dyn_cast<VarDecl>(dr->getDecl()))
      return variable(vd, depth);
    return type;
  }
  if (const auto *m = llvm::dyn_cast<MemberExpr>(e)) {
    if (const auto *fd = llvm::dyn_cast<FieldDecl>(m->getMemberDecl());
        fd && fd->isBitField() && !fd->getBitWidth()->isValueDependent() && type->lo == 0) {
      const std::optional<Int> bits = constantOf(fd->getBitWidth(), ctx_);
      if (bits && *bits < 64)
        type->hi = std::min(type->hi, (Int(1) << int(*bits)) - 1);
    }
    return type;
  }
  if (const auto *call = llvm::dyn_cast<CallExpr>(e)) {
    const FunctionDecl *fd = call->getDirectCallee();
    if (!fd || !fd->getIdentifier())
      return type;
    const llvm::StringRef name = fd->getName();
    if ((name == "min" || name == "max") && call->getNumArgs() == 2) {
      std::optional<ValueRange> l = eval(call->getArg(0), depth + 1, stable);
      std::optional<ValueRange> r = eval(call->getArg(1), depth + 1, stable);
      if (!l || !r)
        return type;
      if (name == "min")
        return ValueRange{std::min(l->lo, r->lo), std::min(l->hi, r->hi), l->hi <= r->hi ? l->stated : r->stated};
      return ValueRange{std::max(l->lo, r->lo), std::max(l->hi, r->hi), l->hi >= r->hi ? l->stated : r->stated};
    }
    // array<T, N>
    if (const auto *m = llvm::dyn_cast<CXXMethodDecl>(fd); m && call->getNumArgs() == 0 && name == "size")
      if (const auto *s = llvm::dyn_cast<ClassTemplateSpecializationDecl>(m->getParent());
          s && s->getName() == "array" && s->getTemplateArgs().size() == 2 &&
          s->getTemplateArgs()[1].getKind() == TemplateArgument::Integral) {
        const Int n = toInt(s->getTemplateArgs()[1].getAsIntegral());
        return ValueRange{n, n, true};
      }
    // What is in memory: no object is larger than half of the address space.
    if (const auto *m = llvm::dyn_cast<CXXMethodDecl>(fd);
        m && call->getNumArgs() == 0 && type->lo == 0 &&
        (name == "size" || name == "length" || name == "size_bytes" || name == "ssize")) {
      type->hi = std::min(type->hi, (Int(1) << (ctx_.getTypeSize(ctx_.getSizeType()) - 1)) - 1);
      return type;
    }
    if (name == "to_integer" && call->getNumArgs() == 1) {
      std::optional<ValueRange> r = eval(call->getArg(0), depth + 1, stable);
      return r && fits(*r, *type) ? r : type;
    }
    if (const std::optional<ValueRange> r = returned(fd, depth); r && fits(*r, *type))
      return r;
  }
  return type;
}

std::optional<ValueRange> Ranges::eval(const Expr *e, unsigned depth, bool stable) {
  e = e->IgnoreParens();
  if (const auto *w = llvm::dyn_cast<ExprWithCleanups>(e))
    e = w->getSubExpr()->IgnoreParens();
  if (const auto *m = llvm::dyn_cast<MaterializeTemporaryExpr>(e))
    e = m->getSubExpr()->IgnoreParens();
  if (e->isTypeDependent() || e->isValueDependent())
    return std::nullopt;
  if (std::optional<Int> k = constantOf(e, ctx_))
    return ValueRange{*k, *k, true};
  std::optional<ValueRange> r = plain(e, depth, stable);
  if (!r || depth >= maxDepth || llvm::isa<CastExpr>(e))
    return r;
  const ValueRange before = *r;
  // Twice: `n != 8` says something only once `n <= 8` is known.
  for (unsigned pass = 0; pass < 2; ++pass) {
    for (const Fact &f : facts_) {
      bool above = false;
      ValueRange next = *r;
      narrow(f.cond, f.truth, e, next, above, depth);
      if ((next.lo != r->lo || next.hi != r->hi || next.stated != r->stated) && holds(f, e, stable))
        *r = next;
    }
  }
  if (r->lo > r->hi) { // conditions that exclude each other
    never_ = true;
    return before;
  }
  onSteps(e, *r);
  return *r;
}

void Ranges::onSteps(const Expr *e, ValueRange &r) {
  const auto *d = llvm::dyn_cast<DeclRefExpr>(e);
  const auto *vd = d ? llvm::dyn_cast<VarDecl>(d->getDecl()) : nullptr;
  if (!vd || !vd->isLocalVarDecl() || llvm::isa<ParmVarDecl>(vd) || !vd->getInit())
    return;
  const std::vector<const Expr *> &changes = changes_.of(body_, vd);
  const DynTypedNodeList up = ctx_.getParents(*vd);
  const auto *ds = up.empty() ? nullptr : up[0].get<DeclStmt>();
  if (changes.size() != 1 || !ds)
    return;
  const DynTypedNodeList up2 = ctx_.getParents(*ds);
  const auto *loop = up2.empty() ? nullptr : up2[0].get<ForStmt>();
  const auto *inc = loop && loop->getInit() == ds && loop->getInc()
                        ? llvm::dyn_cast<BinaryOperator>(loop->getInc()->IgnoreParenImpCasts())
                        : nullptr;
  if (!inc || inc->getOpcode() != BO_AddAssign || inc->getLHS()->IgnoreParens() != changes[0])
    return;
  const std::optional<Int> first = constantOf(vd->getInit(), ctx_);
  const std::optional<Int> step = constantOf(inc->getRHS(), ctx_);
  if (first && step && *step > 1 && r.stated && r.hi >= *first)
    r.hi = *first + (r.hi - *first) / *step * *step;
}

bool Ranges::checkedAbove(const Expr *e) {
  std::optional<ValueRange> r = ofType(withoutCasts(e, ctx_)->getType(), ctx_);
  if (!r)
    return false;
  for (const Fact &f : facts_) {
    bool above = false;
    ValueRange next = *r;
    narrow(f.cond, f.truth, e, next, above, 1);
    if (above && holds(f, e, false))
      return true;
  }
  return false;
}

bool Ranges::changed(const Expr *e) {
  const ValueDecl *d = rootOf(e, ctx_);
  return !d || !changes_.of(body_, d).empty();
}

bool Ranges::neverComparedBelow(const Expr *e) {
  struct Search : RecursiveASTVisitor<Search> {
    const ASTContext &ctx;
    const Expr *e;
    bool found = false;
    Search(const ASTContext &c, const Expr *x) : ctx(c), e(x) {}
    bool VisitBinaryOperator(BinaryOperator *b) {
      if (!b->isComparisonOp())
        return true;
      const bool left = same(b->getLHS(), e, ctx);
      if (!left && !same(b->getRHS(), e, ctx))
        return true;
      const std::optional<Int> k = constantOf(left ? b->getRHS() : b->getLHS(), ctx);
      if (k && *k <= 1)
        found = true;
      return !found;
    }
  } search(ctx_, e);
  if (body_)
    search.TraverseStmt(const_cast<Stmt *>(body_));
  return !search.found;
}

bool mentions(const Stmt *s, const ValueDecl *d) {
  struct V : RecursiveASTVisitor<V> {
    const ValueDecl *d = nullptr;
    bool found = false;
    bool VisitDeclRefExpr(DeclRefExpr *r) { return see(r->getDecl()); }
    bool VisitMemberExpr(MemberExpr *m) { return see(m->getMemberDecl()); }
    bool see(const ValueDecl *x) {
      found |= x->getCanonicalDecl() == d->getCanonicalDecl();
      return !found;
    }
  } v;
  v.d = d;
  v.TraverseStmt(const_cast<Stmt *>(s));
  return v.found;
}

// Whether the function compares @p d somewhere before @p at, other than in @p itself.
// What ASSERT_GT(a, b) and its like become.
bool comparesInTest(const CallExpr *c) {
  const FunctionDecl *fd = c->getDirectCallee();
  if (!fd || !fd->getDeclName().isIdentifier() || c->getNumArgs() < 4)
    return false;
  const auto *m = llvm::dyn_cast<CXXMethodDecl>(fd);
  return fd->getName().starts_with("CmpHelper") ||
         (fd->getName() == "Compare" && m && m->getParent()->getIdentifier() &&
          m->getParent()->getName() == "EqHelper");
}

bool comparedBefore(const ValueDecl *d, const Expr *itself, ASTContext &ctx) {
  const FunctionDecl *fn = nullptr;
  for (DynTypedNodeList p = ctx.getParents(*itself); !p.empty() && !fn; p = ctx.getParents(p[0]))
    fn = p[0].get<FunctionDecl>();
  if (!fn || !fn->getBody())
    return true;
  struct V : RecursiveASTVisitor<V> {
    const ValueDecl *d = nullptr;
    const Expr *itself = nullptr;
    SourceLocation at;
    const SourceManager *sm = nullptr;
    bool found = false;
    bool VisitBinaryOperator(BinaryOperator *b) {
      if (b->isComparisonOp() && b != itself && sm->isBeforeInTranslationUnit(b->getOperatorLoc(), at))
        found |= mentions(b, d);
      return !found;
    }
    bool VisitCallExpr(CallExpr *c) { // `std::min(n, room)`, `v.empty()`
      if (sm->isBeforeInTranslationUnit(c->getExprLoc(), at) && c->getDirectCallee() &&
          c->getDirectCallee()->getDeclName().isIdentifier() &&
          (llvm::is_contained({"min", "empty"}, c->getDirectCallee()->getName()) || comparesInTest(c)))
        found |= mentions(c, d);
      return !found;
    }
  } v;
  v.d = d;
  v.itself = itself;
  v.at = itself->getExprLoc();
  v.sm = &ctx.getSourceManager();
  v.TraverseStmt(fn->getBody());
  return v.found;
}

} // namespace reloco::tidy
