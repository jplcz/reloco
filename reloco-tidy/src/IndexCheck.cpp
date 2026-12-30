// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "IndexCheck.h"

#include "clang/AST/DeclTemplate.h"
#include "clang/AST/ExprCXX.h"
#include "clang/AST/ParentMapContext.h"
#include "clang/ASTMatchers/ASTMatchFinder.h"

#include <string>

using namespace clang;
using namespace clang::ast_matchers;

namespace reloco::tidy {
namespace {

std::string text(ValueRange::Int v) {
  return v < 0 ? "-" + std::to_string(static_cast<std::uint64_t>(-v)) : std::to_string(static_cast<std::uint64_t>(v));
}

// The elements of the array that is indexed, if its type says how many. A last member of one element or none stands
// for as many as there is memory for.
std::optional<std::uint64_t> sizeOf(const ArraySubscriptExpr *as, const ASTContext &ctx) {
  const Expr *base = as->getBase()->IgnoreParenImpCasts();
  const auto *at = ctx.getAsConstantArrayType(base->getType());
  if (!at || (at->getZExtSize() <= 1 && llvm::isa<MemberExpr>(base)))
    return std::nullopt;
  return at->getZExtSize();
}

// array<T, N>::unchecked_at
std::optional<std::uint64_t> sizeOf(const CXXMethodDecl *m) {
  const auto *s = llvm::dyn_cast<ClassTemplateSpecializationDecl>(m->getParent());
  if (!s || s->getName() != "array" || s->getTemplateArgs().size() < 2 ||
      s->getTemplateArgs()[1].getKind() != TemplateArgument::Integral)
    return std::nullopt;
  return s->getTemplateArgs()[1].getAsIntegral().getZExtValue();
}

// Code that never runs as written: an operand of sizeof or noexcept, or a template itself, where a limit may depend on
// what is not known yet. Its instantiations are checked.
bool neverRuns(const Expr *e, ASTContext &ctx) {
  for (DynTypedNodeList p = ctx.getParents(*e); !p.empty();) {
    const auto *s = p[0].get<Stmt>();
    if (!s) {
      const auto *d = p[0].get<Decl>();
      if (!d)
        return p[0].get<TypeLoc>() != nullptr;
      const auto *own = llvm::dyn_cast<DeclContext>(d);
      if ((own && own->isDependentContext()) || (d->getDeclContext() && d->getDeclContext()->isDependentContext()))
        return true;
      if (llvm::isa<FunctionDecl>(d))
        return false;
      p = ctx.getParents(*d);
      continue;
    }
    if (llvm::isa<UnaryExprOrTypeTraitExpr, CXXNoexceptExpr>(s))
      return true;
    p = ctx.getParents(*s);
  }
  return false;
}

// Only the lowest 32 bits or fewer of the widened value count: `(y * h + i) % 4`, `static_cast<std::uint32_t>(...)`.
// Those are right even if an unsigned product has wrapped.
bool onlyLowBits(const Expr *e, ASTContext &ctx) {
  for (DynTypedNodeList p = ctx.getParents(*e); !p.empty(); p = ctx.getParents(*e)) {
    const auto *s = p[0].get<Expr>();
    if (!s)
      return false;
    if (const auto *c = llvm::dyn_cast<CastExpr>(s)) {
      if (!c->getType()->isIntegralOrEnumerationType() || c->getType()->isBooleanType())
        return false;
      if (ctx.getTypeSize(c->getType()) <= 32)
        return true;
    } else if (const auto *b = llvm::dyn_cast<BinaryOperator>(s)) {
      const BinaryOperatorKind op = b->getOpcode();
      if (op == BO_Rem || op == BO_And) {
        const Expr *other = b->getLHS() == e ? b->getRHS() : b->getLHS();
        if (op == BO_Rem && b->getLHS() != e)
          return false;
        Expr::EvalResult r;
        if (other->isValueDependent() || !other->EvaluateAsInt(r, ctx) || r.Val.getInt().isNegative())
          return false;
        const std::uint64_t k = r.Val.getInt().getZExtValue();
        return op == BO_Rem ? k != 0 && (k & (k - 1)) == 0 && k <= (std::uint64_t{1} << 32U) : k <= 0xFFFFFFFFU;
      }
      if (op != BO_Add && op != BO_Sub && op != BO_Mul)
        return false;
    } else if (!llvm::isa<ParenExpr>(s)) {
      return false;
    }
    e = s;
  }
  return false;
}

// The products whose value becomes that of `e`.
void products(const Expr *e, llvm::SmallVectorImpl<const BinaryOperator *> &out) {
  e = e->IgnoreParens();
  if (const auto *c = llvm::dyn_cast<ConditionalOperator>(e)) {
    products(c->getTrueExpr(), out);
    products(c->getFalseExpr(), out);
  } else if (const auto *b = llvm::dyn_cast<BinaryOperator>(e)) {
    if (b->getOpcode() == BO_Mul) {
      out.push_back(b);
    } else if (b->getOpcode() == BO_Add || b->getOpcode() == BO_Sub) {
      products(b->getLHS(), out);
      products(b->getRHS(), out);
    }
  }
}

} // namespace

void IndexCheck::registerMatchers(MatchFinder *finder) {
  // In instantiations: only there are the types and the constants known.
  finder->addMatcher(arraySubscriptExpr().bind("subscript"), this);
  finder->addMatcher(cxxMemberCallExpr(callee(cxxMethodDecl(hasName("unchecked_at"))), argumentCountIs(1)).bind("at"),
                     this);
  finder->addMatcher(implicitCastExpr(hasCastKind(CK_IntegralCast)).bind("cast"), this);
}

void IndexCheck::check(const MatchFinder::MatchResult &result) {
  ASTContext &ctx = *result.Context;
  regions_->collect(ctx);
  if (!changes_)
    changes_ = std::make_unique<Changes>(ctx);
  const SourceManager &sm = *result.SourceManager;
  const auto outside = [&](const Expr *e) {
    const SourceLocation at = e->getBeginLoc();
    return at.isInvalid() || sm.isInSystemHeader(sm.getExpansionLoc(at)) || e->isTypeDependent() ||
           e->isValueDependent();
  };
  if (const auto *as = result.Nodes.getNodeAs<ArraySubscriptExpr>("subscript")) {
    if (!outside(as) && !llvm::isa<ArrayInitIndexExpr>(as->getIdx()) && regions_->contains(sm, as->getBeginLoc()))
      index(as, as->getIdx(), sizeOf(as, ctx), ctx);
  } else if (const auto *call = result.Nodes.getNodeAs<CXXMemberCallExpr>("at")) {
    if (!outside(call) && regions_->contains(sm, call->getExprLoc()))
      index(call, call->getArg(0), sizeOf(call->getMethodDecl()), ctx);
  } else if (const auto *cast = result.Nodes.getNodeAs<ImplicitCastExpr>("cast")) {
    if (!outside(cast))
      widened(cast, ctx);
  }
}

void IndexCheck::index(const Expr *use, const Expr *index, std::optional<std::uint64_t> size, ASTContext &ctx) {
  const Expr *plain = withoutCasts(index, ctx);
  if (!plain->getType()->isIntegralOrEnumerationType() || neverRuns(use, ctx))
    return;
  Ranges ranges(ctx, *changes_, use);
  const std::optional<ValueRange> r = ranges.of(plain);
  if (!r)
    return;
  const SourceLocation at = index->getExprLoc();
  const unsigned key = ctx.getSourceManager().getExpansionLoc(at).getRawEncoding();
  if (size && r->stated && r->hi >= ValueRange::Int(*size)) {
    if (reported_.insert(key).second)
      diag(at, "the index can be %0 by its own limits, but the array has %1 elements") << text(r->hi) << text(*size);
    return;
  }
  if (r->lo < 0 && llvm::isa<DeclRefExpr, MemberExpr>(plain) && ranges.checkedAbove(plain) && !ranges.changed(plain) &&
      ranges.neverComparedBelow(plain) && reported_.insert(key).second)
    diag(at, "a signed index that is checked against its upper limit, but not against 0: a negative one is outside "
             "too; use an unsigned type, or check both");
}

void IndexCheck::widened(const ImplicitCastExpr *cast, ASTContext &ctx) {
  const QualType from = cast->getSubExpr()->getType();
  if (!cast->getType()->isIntegerType() || !from->isIntegerType() || ctx.getTypeSize(cast->getType()) != 64 ||
      ctx.getTypeSize(from) > 32)
    return;
  llvm::SmallVector<const BinaryOperator *, 2> all;
  products(cast->getSubExpr(), all);
  if (all.empty())
    return;
  // `static_cast<std::size_t>(a * b)`, `std::size_t{a * b}`: the conversion is written out.
  if (cast->isPartOfExplicitCast())
    return;
  if (DynTypedNodeList p = ctx.getParents(*cast); !p.empty())
    if (const auto *il = p[0].get<InitListExpr>())
      if (DynTypedNodeList up = ctx.getParents(*il); !up.empty() && up[0].get<ExplicitCastExpr>())
        return;
  if (neverRuns(cast, ctx))
    return;
  if (from->isUnsignedIntegerType() && onlyLowBits(cast, ctx))
    return;
  for (const BinaryOperator *b : all) {
    Expr::EvalResult k;
    if (b->EvaluateAsInt(k, ctx))
      continue;
    Ranges ranges(ctx, *changes_, b);
    const std::optional<ValueRange> l = ranges.of(b->getLHS());
    const std::optional<ValueRange> r = ranges.of(b->getRHS());
    const std::optional<ValueRange> type = Ranges::ofType(b->getType(), ctx);
    if (!l || !r || !type)
      continue;
    bool fits = true; // 33 bits by 33 bits: no overflow here
    for (const ValueRange::Int x : {l->lo, l->hi})
      for (const ValueRange::Int y : {r->lo, r->hi})
        fits = fits && x * y >= type->lo && x * y <= type->hi;
    if (fits || !reported_.insert(ctx.getSourceManager().getExpansionLoc(b->getOperatorLoc()).getRawEncoding()).second)
      continue;
    diag(b->getOperatorLoc(), "the product is computed in 32 bits (%0) and only then widened to %1, when it may have "
                              "wrapped: widen an operand first")
        << b->getType() << cast->getType();
  }
}

} // namespace reloco::tidy
