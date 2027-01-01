// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// reloco-surprise, rule P5: conditions with one answer, orders that are none, and steps that need another one.

#include "SurpriseCheck.h"
#include "SurpriseTypes.h"

#include "Facts.h"
#include "Ranges.h"

#include "clang/AST/DeclTemplate.h"
#include "clang/AST/ExprCXX.h"
#include "clang/AST/ParentMapContext.h"
#include "clang/AST/RecursiveASTVisitor.h"

using namespace clang;

namespace reloco::tidy {
namespace {

std::optional<llvm::APSInt> constant(const Expr *e, const ASTContext &ctx) {
  Expr::EvalResult r;
  if (e->isValueDependent() || !e->getType()->isIntegralOrEnumerationType() || !e->EvaluateAsInt(r, ctx))
    return std::nullopt;
  return r.Val.getInt();
}

// The same words, which mean the same thing.
bool same(const Stmt *a, const Stmt *b, const ASTContext &ctx) {
  llvm::FoldingSetNodeID x, y;
  a->Profile(x, ctx, true);
  b->Profile(y, ctx, true);
  return x == y;
}

const Expr *bare(const Expr *e) { return e->IgnoreParenImpCasts(); }

const VarDecl *local(const Expr *e) {
  const auto *d = llvm::dyn_cast<DeclRefExpr>(bare(e));
  const auto *v = d ? llvm::dyn_cast<VarDecl>(d->getDecl()) : nullptr;
  return v && v->hasLocalStorage() ? v : nullptr;
}

const FunctionDecl *around(const Stmt *s, ASTContext &ctx) {
  for (DynTypedNodeList p = ctx.getParents(*s); !p.empty(); p = ctx.getParents(p[0]))
    if (const auto *f = p[0].get<FunctionDecl>())
      return f;
  return nullptr;
}

bool loops(const Stmt *s, ASTContext &ctx) {
  for (DynTypedNodeList p = ctx.getParents(*s); !p.empty(); p = ctx.getParents(p[0])) {
    if (p[0].get<WhileStmt>() || p[0].get<DoStmt>() || p[0].get<ForStmt>() || p[0].get<CXXForRangeStmt>())
      return true;
    if (p[0].get<FunctionDecl>())
      return false;
  }
  return false;
}

const CXXMemberCallExpr *memberCall(const Expr *e, llvm::ArrayRef<llvm::StringRef> names) {
  const auto *c = llvm::dyn_cast<CXXMemberCallExpr>(plain(e));
  const CXXMethodDecl *m = c ? c->getMethodDecl() : nullptr;
  return m && m->getDeclName().isIdentifier() && llvm::is_contained(names, m->getName()) ? c : nullptr;
}

bool atomicType(QualType t) {
  t = t.getNonReferenceType();
  const CXXRecordDecl *rd = t->getAsCXXRecordDecl();
  return t->isAtomicType() || (rd && rd->getDeclName().isIdentifier() && rd->getName().contains("atomic"));
}

bool relaxed(const CallExpr *c) {
  return llvm::any_of(c->arguments(), [](const Expr *a) {
    const auto *d = llvm::dyn_cast<DeclRefExpr>(bare(a));
    return d && d->getDecl()->getDeclName().isIdentifier() && d->getDecl()->getName().contains("relaxed");
  });
}

// What a lock variable locks: `lock_guard<mutex> g(m)`, `auto g = m.lock()`.
const Expr *locks(const VarDecl *v) {
  const Expr *init = v->getInit() ? plain(v->getInit()) : nullptr;
  if (!init)
    return nullptr;
  if (stdClass(v->getType(), {"lock_guard", "unique_lock", "scoped_lock"})) {
    const auto *c = llvm::dyn_cast<CXXConstructExpr>(init);
    return c && c->getNumArgs() == 1 ? bare(c->getArg(0)) : nullptr;
  }
  const CXXRecordDecl *rd = v->getType()->getAsCXXRecordDecl();
  const CXXMemberCallExpr *c = memberCall(init, {"lock"});
  return c && c->getNumArgs() == 0 && rd && rd->hasDefinition() && Facts::guard(rd)
             ? bare(c->getImplicitObjectArgument())
             : nullptr;
}

const VarDecl *onlyVariable(const Stmt *s) {
  const auto *d = llvm::dyn_cast<DeclStmt>(s);
  return d && d->isSingleDecl() ? llvm::dyn_cast<VarDecl>(d->getSingleDecl()) : nullptr;
}

// The body of a function that is one return.
const Expr *returned(const Stmt *body) {
  const auto *c = llvm::dyn_cast_or_null<CompoundStmt>(body);
  const auto *r = c && c->size() == 1 ? llvm::dyn_cast<ReturnStmt>(c->body_front()) : nullptr;
  return r && r->getRetValue() ? bare(r->getRetValue()) : nullptr;
}

// `a.x < b.x`: x.
const ValueDecl *lessMember(const Expr *e) {
  const auto *b = llvm::dyn_cast<BinaryOperator>(bare(e));
  if (!b || (b->getOpcode() != BO_LT && b->getOpcode() != BO_GT))
    return nullptr;
  const auto *l = llvm::dyn_cast<MemberExpr>(bare(b->getLHS()));
  const auto *r = llvm::dyn_cast<MemberExpr>(bare(b->getRHS()));
  return l && r && l->getMemberDecl() == r->getMemberDecl() ? l->getMemberDecl() : nullptr;
}

const CXXRecordDecl *smartPointer(QualType t) { return stdClass(t, {"unique_ptr", "shared_ptr"}); }

} // namespace

void SurpriseCheck::condition(const BinaryOperator *b, ASTContext &ctx) {
  const BinaryOperatorKind op = b->getOpcode();
  const SourceLocation at = b->getOperatorLoc();
  if (at.isMacroID() || b->isTypeDependent())
    return;
  if (b->isLogicalOp()) {
    const auto *l = llvm::dyn_cast<BinaryOperator>(bare(b->getLHS()));
    const auto *r = llvm::dyn_cast<BinaryOperator>(bare(b->getRHS()));
    // `x != 1 || x != 2`, `x == 1 && x == 2`
    const BinaryOperatorKind each = op == BO_LOr ? BO_NE : BO_EQ;
    if (l && r && l->getOpcode() == each && r->getOpcode() == each && same(bare(l->getLHS()), bare(r->getLHS()), ctx) &&
        !l->getLHS()->HasSideEffects(ctx)) {
      const auto x = constant(l->getRHS(), ctx), y = constant(r->getRHS(), ctx);
      if (x && y && !llvm::APSInt::isSameValue(*x, *y) && once(at))
        diag(at, "this is %select{never|always}0 true, as nothing is equal to both: write %select{||\\|&&}0")
            << (op == BO_LOr ? 1 : 0);
    }
    // `x == 1 || 2`
    for (const Expr *side : {b->getLHS(), b->getRHS()}) {
      const Expr *e = bare(side);
      const auto *n = llvm::dyn_cast<IntegerLiteral>(e);
      const auto *d = llvm::dyn_cast<DeclRefExpr>(e);
      if (((n && n->getValue().ugt(1)) || (d && llvm::isa<EnumConstantDecl>(d->getDecl()))) &&
          !e->getBeginLoc().isMacroID() && once(e->getBeginLoc()))
        diag(e->getBeginLoc(), "this number is a condition by itself, and always the same: compare something with it");
    }
    return;
  }
  if (!b->isComparisonOp())
    return;
  for (const auto &[value, with] : {std::pair(b->getLHS(), b->getRHS()), std::pair(b->getRHS(), b->getLHS())}) {
    const auto *of = llvm::dyn_cast<BinaryOperator>(bare(value));
    const auto k = constant(with, ctx);
    // `(flags & 3) == 4`
    if (of && of->getOpcode() == BO_And && b->isEqualityOp() && k)
      for (const Expr *side : {of->getLHS(), of->getRHS()})
        if (const auto mask = constant(side, ctx); mask && !(mask->isSigned() && mask->isNegative()) &&
                                                   !(k->isSigned() && k->isNegative()) &&
                                                   (k->getZExtValue() & ~mask->getZExtValue()) != 0 && once(at))
          diag(at, "the mask lets no such number pass, so this is always %select{false|true}0")
              << (op == BO_NE ? 1 : 0);
    // `x % 2 == 1` of a negative x
    if (of && of->getOpcode() == BO_Rem && b->isEqualityOp() && k && k->isStrictlyPositive() &&
        of->getType()->isSignedIntegerType()) {
      const auto r = Ranges(ctx, changes(ctx), of).of(of->getLHS());
      if (r && r->lo < 0 && once(at))
        diag(at, "the rest of a negative number is negative or 0, and never %0: compare it with 0, or use an unsigned "
                 "number")
            << static_cast<unsigned>(k->getZExtValue());
    }
    // `a + b < a`
    const BinaryOperatorKind less = value == b->getLHS() ? op : BinaryOperator::reverseComparisonOp(op);
    if (of && of->getOpcode() == BO_Add && (less == BO_LT || less == BO_GE) &&
        (of->getType()->isSignedIntegerType() || of->getType()->isPointerType()) && !k &&
        (same(bare(of->getLHS()), bare(with), ctx) || same(bare(of->getRHS()), bare(with), ctx)) &&
        !with->HasSideEffects(ctx)) {
      const Expr *other = same(bare(of->getLHS()), bare(with), ctx) ? of->getRHS() : of->getLHS();
      if (!constant(other, ctx) && once(at))
        diag(at, "a %select{sum of signed numbers|pointer}0 must not go over the end of its type, so the compiler may "
                 "take this question for answered: ask before, or use checked_add")
            << of->getType()->isPointerType();
    }
    // `sum == ~other` of two bytes: ~ works on an int.
    if (const auto *inv = llvm::dyn_cast<UnaryOperator>(bare(with));
        inv && inv->getOpcode() == UO_Not && b->isEqualityOp()) {
      const QualType small = bare(inv->getSubExpr())->getType(), left = bare(value)->getType();
      if (small->isUnsignedIntegerType() && left->isUnsignedIntegerType() && ctx.getTypeSize(small) < 32 &&
          ctx.getTypeSize(left) < 32 && once(at))
        diag(at, "~ makes an int of the %0, which is negative, and never equal: convert it back to %0 first")
            << small.getUnqualifiedType();
    }
  }
}

// `if (flags | 4)`
void SurpriseCheck::askedWithOr(const CastExpr *cast, ASTContext &ctx) {
  const auto *b = llvm::dyn_cast<BinaryOperator>(bare(cast->getSubExpr()));
  if (!b || b->getOpcode() != BO_Or || b->isValueDependent())
    return;
  for (const Expr *side : {b->getLHS(), b->getRHS()})
    if (const auto k = constant(side, ctx); k && !k->isZero() && once(b->getOperatorLoc()))
      diag(b->getOperatorLoc(), "with a bit that is always set, this is always true: ask with &");
}

// Whether the type of `e` is a parameter of a template that `e` stands in: there it is as wide as the template's user
// says. What an optional<std::int32_t> holds has a parameter for its type as well, but only inside of optional.
static bool ofOwnTemplate(const Expr *e, ASTContext &ctx) {
  const auto *t = e->IgnoreParenImpCasts()->getType()->getAs<SubstTemplateTypeParmType>();
  if (!t)
    return false;
  const Decl *of = t->getAssociatedDecl()->getCanonicalDecl();
  const auto is = [&](const Decl *d) { return d && d->getCanonicalDecl() == of; };
  DynTypedNodeList up = ctx.getParents(*e);
  while (!up.empty() && !up[0].get<Decl>())
    up = ctx.getParents(up[0]);
  while (!up.empty() && !up[0].get<FunctionDecl>() && !up[0].get<FieldDecl>())
    up = ctx.getParents(up[0]);
  if (up.empty())
    return true; // where it stands is not known
  const auto *d = up[0].get<Decl>();
  if (const auto *f = llvm::dyn_cast<FunctionDecl>(d); f && (is(f) || is(f->getPrimaryTemplate())))
    return true;
  for (const DeclContext *c = d->getDeclContext(); c; c = c->getParent()) {
    if (is(llvm::dyn_cast<Decl>(c)))
      return true;
    if (const auto *s = llvm::dyn_cast<ClassTemplateSpecializationDecl>(c); s && is(s->getSpecializedTemplate()))
      return true;
    if (const auto *f = llvm::dyn_cast<FunctionDecl>(c); f && is(f->getPrimaryTemplate())) // around a lambda
      return true;
  }
  return false;
}

// Whether nothing shows of either side of `b` that it is not any number of the type.
static bool bothMayBeAnything(const BinaryOperator *b, Changes &changes, ASTContext &ctx) {
  const auto type = Ranges::ofType(b->getType(), ctx);
  const auto anything = [&](const Expr *e) {
    if (ofOwnTemplate(e, ctx))
      return false;
    const auto r = Ranges(ctx, changes, b).of(e);
    return r && r->lo == type->lo && r->hi == type->hi;
  };
  return type && anything(b->getLHS()) && anything(b->getRHS());
}

// Two signed numbers of 64 bits that nothing is known of, such as those of a file: their product need not fit.
void SurpriseCheck::product(const BinaryOperator *b, ASTContext &ctx) {
  if (b->isTypeDependent() || b->isValueDependent() || !b->getType()->isSignedIntegerType() ||
      ctx.getTypeSize(b->getType()) != 64)
    return;
  if (bothMayBeAnything(b, changes(ctx), ctx) && once(b->getOperatorLoc()))
    diag(b->getOperatorLoc(),
         "nothing shows that this product fits, and signed overflow is undefined: use checked_mul");
}

// `static_cast<std::uint32_t>(a - b)` of two signed numbers: who converts it counts on the difference to wrap around,
// as that of unsigned numbers does, but it was worked out as a signed one. Without the conversion most sums are of
// numbers that are known to be small, if not to us: only Strict reports them.
void SurpriseCheck::signedSum(const BinaryOperator *b, ASTContext &ctx) {
  if (b->isTypeDependent() || b->isValueDependent() || (b->getOpcode() != BO_Add && b->getOpcode() != BO_Sub) ||
      !b->getType()->isSignedIntegerType() || ctx.getTypeSize(b->getType()) < 32)
    return;
  QualType to;
  DynTypedNodeList up = ctx.getParents(*b);
  while (!up.empty() && (up[0].get<ParenExpr>() || up[0].get<CastExpr>()) && to.isNull()) {
    if (const auto *c = up[0].get<CastExpr>(); c && c->getCastKind() == CK_IntegralCast)
      to = c->getType();
    up = ctx.getParents(up[0]);
  }
  const bool turned =
      !to.isNull() && to->isUnsignedIntegerType() && ctx.getTypeSize(to) == ctx.getTypeSize(b->getType());
  if ((!turned && !strict_) || !bothMayBeAnything(b, changes(ctx), ctx))
    return;
  // `a <= limit - b` shows that a sum fits. `b <= a` only shows that a difference is not negative.
  if (b->getOpcode() == BO_Add && Ranges(ctx, changes(ctx), b).stays(b))
    return;
  if (!once(b->getOperatorLoc()))
    return;
  if (turned)
    diag(b->getOperatorLoc(), "this %select{sum|difference}0 is worked out with signed numbers, where overflow is "
                              "undefined, and only then converted: convert both sides to %1 first")
        << (b->getOpcode() == BO_Sub) << to.getUnqualifiedType();
  else
    diag(b->getOperatorLoc(),
         "nothing shows that this %select{sum|difference}0 fits, and signed overflow is undefined: "
         "work it out in a wider type, or use %select{checked_add|checked_sub}0")
        << (b->getOpcode() == BO_Sub);
}

void SurpriseCheck::arithmetic(const BinaryOperator *b, ASTContext &ctx) {
  if (b->isTypeDependent() || b->isValueDependent())
    return;
  const SourceLocation at = b->getOperatorLoc();
  signedSum(b, ctx);
  // `x >> (32 - n)`: with an n of 0 it is a shift by all bits.
  if (b->getOpcode() == BO_Shl || b->getOpcode() == BO_Shr) {
    const auto *d = llvm::dyn_cast<BinaryOperator>(bare(b->getRHS()));
    const auto whole = d && d->getOpcode() == BO_Sub ? constant(d->getLHS(), ctx) : std::nullopt;
    if (!whole || whole->getExtValue() != static_cast<int64_t>(ctx.getTypeSize(b->getType())) ||
        constant(d->getRHS(), ctx))
      return;
    // A rotation, or a mask of n bits. In others n is mostly known not to be 0.
    const auto ones = constant(b->getLHS(), ctx);
    const DynTypedNodeList p = ctx.getParentMapContext().getParents(*b);
    const auto *put = p.empty() ? nullptr : p[0].get<BinaryOperator>();
    for (DynTypedNodeList q = p; !q.empty() && !put && q[0].get<ParenExpr>();) {
      q = ctx.getParents(q[0]);
      put = q.empty() ? nullptr : q[0].get<BinaryOperator>();
    }
    const auto *turned =
        put && (put->getOpcode() == BO_Or || put->getOpcode() == BO_Add || put->getOpcode() == BO_Xor)
            ? llvm::dyn_cast<BinaryOperator>(bare(put->getLHS()) == b ? bare(put->getRHS()) : bare(put->getLHS()))
            : nullptr;
    const bool rotation = turned && turned->isShiftOp() && turned->getOpcode() != b->getOpcode() &&
                          same(bare(turned->getRHS()), bare(d->getRHS()), ctx) &&
                          same(bare(turned->getLHS()), bare(b->getLHS()), ctx);
    const bool mask = b->getOpcode() == BO_Shr && ones && ones->isAllOnes();
    if (!rotation && !mask && !strict_)
      return;
    const auto n = Ranges(ctx, changes(ctx), d).of(d->getRHS());
    if (n && n->lo <= 0 && once(at))
      diag(at, "if %0 is 0, this shifts by all %1 bits, which is undefined: use %select{reloco::low_bits|"
               "rotate_left}2, or treat 0 apart")
          << (local(d->getRHS()) ? local(d->getRHS())->getName() : "the other number")
          << static_cast<unsigned>(whole->getZExtValue()) << (rotation ? 1 : 0);
    return;
  }
  // `part / total * 100`
  if (b->getOpcode() == BO_Mul && b->getType()->isIntegerType()) {
    const auto *d = llvm::dyn_cast<BinaryOperator>(bare(b->getLHS()));
    const auto k = constant(b->getRHS(), ctx);
    if (d && d->getOpcode() == BO_Div && k && (*k == 100 || *k == 1000) && !constant(d->getRHS(), ctx) &&
        !ctx.getParents(*b)[0].get<ConditionalOperator>() && once(at)) // where the product would not fit
      diag(at, "the division comes first, and drops what is after the point: multiply first");
    product(b, ctx);
    return;
  }
  if (strict_ && (b->getOpcode() == BO_Div || b->getOpcode() == BO_Rem) && b->getType()->isIntegerType() &&
      !constant(b->getRHS(), ctx)) {
    const auto r = Ranges(ctx, changes(ctx), b).of(b->getRHS());
    if (r && r->lo <= 0 && r->hi >= 0 && once(at))
      diag(at, "nothing shows that the divisor is not 0: ask first, or use checked_div");
  }
}

// `static_cast<unsigned>(-x)`, `static_cast<unsigned>(abs(x))`: the least number has no counterpart.
void SurpriseCheck::negated(const CastExpr *cast, ASTContext &ctx) {
  const Expr *e = cast->getSubExpr();
  if (cast->isValueDependent() || !cast->getType()->isUnsignedIntegerType() || !e->getType()->isSignedIntegerType() ||
      ctx.getTypeSize(e->getType()) < 32 || constant(e, ctx))
    return;
  const Expr *of = nullptr;
  if (const auto *u = llvm::dyn_cast<UnaryOperator>(bare(e)); u && u->getOpcode() == UO_Minus)
    of = u->getSubExpr();
  else if (const auto *c = llvm::dyn_cast<CallExpr>(bare(e));
           c && c->getNumArgs() == 1 && c->getDirectCallee() && c->getDirectCallee()->getDeclName().isIdentifier() &&
           llvm::is_contained({"abs", "labs", "llabs"}, c->getDirectCallee()->getName()))
    of = c->getArg(0);
  const auto type = Ranges::ofType(e->getType(), ctx);
  const auto r = of ? Ranges(ctx, changes(ctx), cast).of(of) : std::nullopt;
  if (r && type && r->lo <= type->lo && once(e->getExprLoc()))
    diag(e->getExprLoc(), "the least %0 has no positive counterpart, and this overflows: convert it first, and "
                          "subtract it from 0u")
        << e->getType().getUnqualifiedType();
}

// `for (std::uint8_t i = 0; i < n; ++i)` with an n that may be 256.
void SurpriseCheck::smallCounter(const Stmt *loop, ASTContext &ctx) {
  const Expr *cond = nullptr;
  if (const auto *f = llvm::dyn_cast<ForStmt>(loop))
    cond = f->getCond();
  else if (const auto *w = llvm::dyn_cast<WhileStmt>(loop))
    cond = w->getCond();
  const auto *b = cond ? llvm::dyn_cast<BinaryOperator>(bare(cond)) : nullptr;
  if (!b || b->isValueDependent() || (b->getOpcode() != BO_LT && b->getOpcode() != BO_LE && b->getOpcode() != BO_NE))
    return;
  const VarDecl *i = local(b->getLHS());
  const QualType t = i ? i->getType().getNonReferenceType() : QualType();
  if (!i || !t->isIntegerType() || t->isBooleanType() ||
      ctx.getTypeSize(t) >= ctx.getTypeSize(bare(b->getRHS())->getType()) ||
      (ctx.getTypeSize(t) >= 32 && !strict_)) // more than 4 billion elements are rare
    return;
  struct V : RecursiveASTVisitor<V> {
    const VarDecl *i = nullptr;
    bool up = false;
    bool VisitUnaryOperator(UnaryOperator *u) {
      up |= u->isIncrementOp() && local(u->getSubExpr()) == i;
      return !up;
    }
  } v;
  v.i = i;
  v.TraverseStmt(const_cast<Stmt *>(loop));
  if (!v.up)
    return;
  const auto limit = Ranges(ctx, changes(ctx), b->getRHS()).of(b->getRHS());
  const auto type = Ranges::ofType(t, ctx);
  if (limit && type && limit->hi > type->hi + (b->getOpcode() == BO_LE ? 0 : 1) && once(b->getOperatorLoc()))
    diag(b->getOperatorLoc(), "%0 is a %1, and starts again at 0 before it reaches a larger limit: give it the type of "
                              "the limit")
        << i << t.getUnqualifiedType();
}

void SurpriseCheck::chain(const IfStmt *s, ASTContext &ctx) {
  if (s->getCond()->isTypeDependent() || s->hasVarStorage() || s->hasInitStorage() || s->isConstexpr())
    return;
  // `if (x == 1) .. else if (x == 1)`
  if (!s->getCond()->HasSideEffects(ctx))
    for (const auto *e = llvm::dyn_cast_or_null<IfStmt>(s->getElse()); e;
         e = llvm::dyn_cast_or_null<IfStmt>(e->getElse()))
      if (!e->hasVarStorage() && !e->hasInitStorage() && same(s->getCond(), e->getCond(), ctx) &&
          once(e->getCond()->getExprLoc()))
        diag(e->getCond()->getExprLoc(), "this was asked before in the same chain, so this branch never runs");
  // `if (!ready) { lock; if (!ready) ..`
  const auto *body = llvm::dyn_cast<CompoundStmt>(s->getThen());
  const VarDecl *lock = nullptr;
  if (!body)
    return;
  for (const Stmt *one : body->body()) {
    if (const VarDecl *v = onlyVariable(one); v && locks(v))
      lock = v;
    const auto *again = llvm::dyn_cast<IfStmt>(one);
    if (!lock || !again || !same(s->getCond(), again->getCond(), ctx))
      continue;
    const Expr *asked = bare(s->getCond());
    while (true) {
      if (const auto *u = llvm::dyn_cast<UnaryOperator>(asked); u && u->getOpcode() == UO_LNot)
        asked = bare(u->getSubExpr());
      else if (const auto *b = llvm::dyn_cast<BinaryOperator>(asked); b && b->isEqualityOp())
        asked = bare(b->getLHS());
      else
        break;
    }
    if ((llvm::isa<MemberExpr>(asked) || llvm::isa<DeclRefExpr>(asked)) && !atomicType(asked->getType()) &&
        once(s->getCond()->getExprLoc()))
      diag(s->getCond()->getExprLoc(), "this is asked without the lock while another thread may write it: make it "
                                       "atomic, with acquire and release, or use a once_flag");
  }
}

void SurpriseCheck::atomics(const CallExpr *c, ASTContext &ctx) {
  if (const CXXMemberCallExpr *sub = memberCall(c, {"fetch_sub"});
      sub && atomicType(sub->getImplicitObjectArgument()->getType()) && relaxed(sub)) {
    // `if (n.fetch_sub(1, relaxed) == 1) delete this;`
    const DynTypedNodeList p = ctx.getParents(*c);
    const auto *b = p.empty() ? nullptr : p[0].get<BinaryOperator>();
    const auto k = b && b->isEqualityOp() ? constant(b->getRHS(), ctx) : std::nullopt;
    if (k && *k == 1 && once(c->getExprLoc()))
      diag(c->getExprLoc(), "the last owner may destroy the object before the writes of the others have arrived: "
                            "release here, and acquire before it is destroyed");
  }
  const CXXMemberCallExpr *cas = memberCall(c, {"compare_exchange_weak", "compare_exchange_strong"});
  if (!cas || c->getNumArgs() < 2 || !atomicType(cas->getImplicitObjectArgument()->getType()))
    return;
  if (cas->getMethodDecl()->getName() == "compare_exchange_weak" && !loops(c, ctx) && once(c->getExprLoc()))
    diag(c->getExprLoc(), "compare_exchange_weak may fail although the value is the expected one: repeat it, or use "
                          "compare_exchange_strong");
  // `int free = 0; while (!a.compare_exchange_strong(free, 1)) {}`: the second time it expects what it has found.
  const VarDecl *expected = local(c->getArg(0));
  if (!expected || !expected->getInit() || !constant(expected->getInit(), ctx) || mentions(c->getArg(1), expected))
    return;
  const Stmt *loop = nullptr, *cond = nullptr;
  for (DynTypedNodeList p = ctx.getParents(*c); !p.empty() && !loop; p = ctx.getParents(p[0])) {
    if (const auto *w = p[0].get<WhileStmt>())
      loop = w, cond = w->getCond();
    else if (const auto *d = p[0].get<DoStmt>())
      loop = d, cond = d->getCond();
    else if (const auto *f = p[0].get<ForStmt>())
      loop = f, cond = f->getCond();
    else if (p[0].get<FunctionDecl>())
      break;
  }
  if (!cond || c->getBeginLoc() < cond->getBeginLoc() || cond->getEndLoc() < c->getBeginLoc())
    return;
  struct V : RecursiveASTVisitor<V> {
    const VarDecl *d = nullptr;
    unsigned uses = 0;
    bool declared = false;
    bool VisitDeclRefExpr(DeclRefExpr *e) {
      uses += e->getDecl() == d;
      return true;
    }
    bool VisitVarDecl(VarDecl *x) {
      declared |= x == d;
      return true;
    }
  } v;
  v.d = expected;
  v.TraverseStmt(const_cast<Stmt *>(loop));
  if (v.uses == 1 && !v.declared && once(c->getExprLoc()))
    diag(c->getExprLoc(), "a failure puts the value it has found into %0, and the next try succeeds with that: set %0 "
                          "again in the loop")
        << expected;
}

// Two locks of one mutex, `vector` with room and no elements.
void SurpriseCheck::twice(const VarDecl *v, ASTContext &ctx) {
  const Expr *m = locks(v);
  if (!m || m->HasSideEffects(ctx) || llvm::isa<CallExpr>(m))
    return;
  const CXXRecordDecl *rd = m->getType()->getAsCXXRecordDecl();
  if (rd && rd->getDeclName().isIdentifier() && rd->getName().contains("recursive"))
    return;
  const Stmt *inner = nullptr;
  for (DynTypedNodeList p = ctx.getParents(*v); !p.empty(); p = ctx.getParents(p[0])) {
    if (p[0].get<FunctionDecl>())
      return;
    if (const auto *block = p[0].get<CompoundStmt>())
      for (const Stmt *one : block->body()) {
        if (one == inner)
          break;
        const VarDecl *first = onlyVariable(one);
        if (first == v)
          break;
        const Expr *held = first ? locks(first) : nullptr;
        if (held && same(held, m, ctx)) {
          struct Released : RecursiveASTVisitor<Released> {
            const VarDecl *d = nullptr;
            bool found = false;
            bool VisitDeclRefExpr(DeclRefExpr *e) {
              found |= e->getDecl() == d;
              return !found;
            }
          } r;
          r.d = first;
          r.TraverseStmt(const_cast<CompoundStmt *>(block));
          if (!r.found && once(v->getLocation()))
            diag(v->getLocation(), "%0 already holds this mutex, and it cannot be locked twice by one thread") << first;
          return;
        }
      }
    if (const auto *s = p[0].get<Stmt>())
      inner = s;
  }
}

void SurpriseCheck::onlyReserved(const CXXOperatorCallExpr *c, ASTContext &ctx) {
  if (c->getOperator() != OO_Subscript || c->getNumArgs() != 2)
    return;
  const VarDecl *v = local(c->getArg(0));
  const CXXRecordDecl *rd = v ? v->getType()->getAsCXXRecordDecl() : nullptr;
  if (!rd || llvm::isa<ParmVarDecl>(v) || !rd->getDeclName().isIdentifier() || !rd->getName().contains("vector"))
    return;
  const auto *made = v->getInit() ? llvm::dyn_cast<CXXConstructExpr>(plain(v->getInit())) : nullptr;
  if (!made || !made->getConstructor()->isDefaultConstructor())
    return;
  struct V : RecursiveASTVisitor<V> {
    const VarDecl *v = nullptr;
    SourceLocation at;
    bool reserved = false;
    unsigned uses = 0, known = 0;
    bool VisitDeclRefExpr(DeclRefExpr *e) {
      uses += e->getDecl() == v && e->getBeginLoc() < at;
      return true;
    }
    bool VisitCXXMemberCallExpr(CXXMemberCallExpr *m) {
      if (local(m->getImplicitObjectArgument()) == v && m->getBeginLoc() < at &&
          memberCall(m, {"reserve", "try_reserve"})) {
        reserved = true;
        ++known;
      }
      return true;
    }
  } f;
  f.v = v;
  f.at = c->getBeginLoc();
  const FunctionDecl *fn = around(c, ctx);
  if (!fn || !fn->getBody())
    return;
  f.TraverseStmt(fn->getBody());
  if (f.reserved && f.uses == f.known && once(c->getExprLoc()))
    diag(c->getExprLoc(), "reserve makes room, but no elements, and %0 is still empty: use resize, or push_back") << v;
}

void SurpriseCheck::owner(const CXXConstructExpr *c, ASTContext &ctx) {
  const CXXRecordDecl *rd = smartPointer(c->getType());
  if (!rd || c->getNumArgs() == 0 || c->isTypeDependent())
    return;
  const Expr *p = bare(c->getArg(0));
  if (!p->getType()->isPointerType())
    return;
  const auto *spec = llvm::dyn_cast<ClassTemplateSpecializationDecl>(rd);
  const bool shared = rd->getName() == "shared_ptr";
  const bool deleter = spec && !shared && spec->getTemplateArgs().size() > 1 &&
                       !stdClass(spec->getTemplateArgs()[1].getAsType(), {"default_delete"});
  const unsigned given = llvm::count_if(c->arguments(), [](const Expr *a) { return !llvm::isa<CXXDefaultArgExpr>(a); });
  if (const auto *n = llvm::dyn_cast<CXXNewExpr>(p); n && n->isArray() && spec && !deleter && given == 1 &&
                                                     !spec->getTemplateArgs()[0].getAsType()->isArrayType() &&
                                                     once(c->getExprLoc())) {
    diag(c->getExprLoc(), "this frees an array with delete, not delete[]: name the array type, as in %0<T[]>") << rd;
    return;
  }
  if (shared && llvm::isa<CXXThisExpr>(p) && given == 1 && once(c->getExprLoc())) {
    diag(c->getExprLoc(), "this shared_ptr knows of no other owner, and destroys the object with its last copy: use "
                          "shared_from_this()");
    return;
  }
  // `shared_ptr<T> a(p), b(p);`
  const VarDecl *raw = local(p);
  const FunctionDecl *fn = raw ? around(c, ctx) : nullptr;
  if (!fn || !fn->getBody() || !changes(ctx).of(fn->getBody(), raw).empty())
    return;
  struct V : RecursiveASTVisitor<V> {
    const VarDecl *raw = nullptr;
    const CXXConstructExpr *second = nullptr;
    const CXXConstructExpr *first = nullptr;
    ASTContext *ctx = nullptr;
    bool VisitCXXConstructExpr(CXXConstructExpr *x) {
      if (x != second && x->getBeginLoc() < second->getBeginLoc() && x->getNumArgs() != 0 &&
          smartPointer(x->getType()) && local(x->getArg(0)) == raw)
        first = x;
      return true;
    }
  } v;
  v.raw = raw;
  v.second = c;
  v.ctx = &ctx;
  v.TraverseStmt(fn->getBody());
  if (!v.first)
    return;
  // Not on two ways of one branch.
  for (DynTypedNodeList q = ctx.getParents(*v.first); !q.empty(); q = ctx.getParents(q[0])) {
    if (q[0].get<IfStmt>() || q[0].get<SwitchStmt>() || q[0].get<ConditionalOperator>())
      return;
    if (q[0].get<FunctionDecl>())
      break;
  }
  if (once(c->getExprLoc()))
    diag(c->getExprLoc(), "another owner has %0 already, and both will destroy it: copy or move that owner") << raw;
}

void SurpriseCheck::order(const FunctionDecl *fn) {
  const Expr *e = fn->getBody() ? returned(fn->getBody()) : nullptr;
  const auto *b = e ? llvm::dyn_cast<BinaryOperator>(e) : nullptr;
  if (!b || !b->isLogicalOp())
    return;
  const ValueDecl *l = lessMember(b->getLHS()), *r = lessMember(b->getRHS());
  if (l && r && l != r && once(b->getOperatorLoc()))
    diag(b->getOperatorLoc(), "this is no order: %select{two objects may each come before the other|objects that are "
                              "equal by it may differ from a third one}0, and a sort by it may read past the end; "
                              "compare the second members only if the first ones are equal")
        << (b->getOpcode() == BO_LAnd ? 1 : 0);
}

void SurpriseCheck::standardCall(const CallExpr *c, ASTContext &ctx) {
  const FunctionDecl *fd = c->getDirectCallee();
  if (!fd || c->isTypeDependent() || !fd->getDeclName().isIdentifier())
    return;
  const llvm::StringRef name = fd->getName();
  if (stdFunction(fd, {"clamp"}) && c->getNumArgs() >= 3) {
    const auto lo = constant(c->getArg(1), ctx), hi = constant(c->getArg(2), ctx);
    if (lo && hi && llvm::APSInt::compareValues(*lo, *hi) > 0 && once(c->getExprLoc()))
      diag(c->getExprLoc(), "the least number comes before the greatest one, and the result is undefined otherwise");
    return;
  }
  // `owners.emplace_back(new T)`: if there is no memory for the element, nobody owns the T.
  if (const auto *m = llvm::dyn_cast<CXXMemberCallExpr>(c);
      m && llvm::is_contained({"emplace_back", "emplace", "emplace_front"}, name) && m->getRecordDecl() &&
      m->getRecordDecl()->isInStdNamespace())
    if (const auto *spec = llvm::dyn_cast<ClassTemplateSpecializationDecl>(m->getRecordDecl());
        spec && spec->getTemplateArgs().size() != 0 && spec->getTemplateArgs()[0].getKind() == TemplateArgument::Type &&
        smartPointer(spec->getTemplateArgs()[0].getAsType()))
      for (const Expr *a : c->arguments())
        if (llvm::isa<CXXNewExpr>(plain(a)) && once(a->getExprLoc()))
          diag(a->getExprLoc(), "if there is no memory for the element, nobody frees this: pass make_unique or "
                                "make_shared");
  // `memset(key, 0, sizeof(key)); }`
  if (name == "memset" && (fd->isExternC() || fd->isInStdNamespace()) && c->getNumArgs() == 3) {
    const Expr *to = bare(c->getArg(0)->IgnoreParenCasts());
    if (const auto *u = llvm::dyn_cast<UnaryOperator>(to); u && u->getOpcode() == UO_AddrOf)
      to = u->getSubExpr();
    const VarDecl *v = local(to);
    const FunctionDecl *fn = v ? around(c, ctx) : nullptr;
    if (!fn || !fn->getBody() || llvm::isa<ParmVarDecl>(v) || v->getType()->isPointerType() ||
        v->getType()->isReferenceType() || v->getType().isVolatileQualified() || loops(c, ctx))
      return;
    struct V : RecursiveASTVisitor<V> {
      const VarDecl *d = nullptr;
      SourceLocation end;
      bool before = false, after = false;
      bool VisitDeclRefExpr(DeclRefExpr *e) {
        if (e->getDecl() == d) {
          after |= end < e->getBeginLoc();
          before = true;
        }
        return true;
      }
    } u;
    u.d = v;
    u.end = c->getEndLoc();
    u.TraverseStmt(fn->getBody());
    if (!u.after && once(c->getExprLoc()))
      diag(c->getExprLoc(), "nobody reads %0 after this, so the compiler may leave it out, and a secret stays in "
                            "memory: use reloco::secure_wipe, or explicit_bzero")
          << v;
  }
}

} // namespace reloco::tidy
