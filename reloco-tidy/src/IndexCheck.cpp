// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "IndexCheck.h"

#include "clang/AST/DeclTemplate.h"
#include "clang/AST/ExprCXX.h"
#include "clang/AST/ParentMapContext.h"
#include "clang/AST/RecursiveASTVisitor.h"
#include "clang/ASTMatchers/ASTMatchFinder.h"

#include <functional>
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

// array<T, N>
std::optional<std::uint64_t> sizeOf(const CXXRecordDecl *r) {
  const auto *s = llvm::dyn_cast_or_null<ClassTemplateSpecializationDecl>(r);
  if (!s || s->getName() != "array" || s->getTemplateArgs().size() < 2 ||
      s->getTemplateArgs()[1].getKind() != TemplateArgument::Integral)
    return std::nullopt;
  return s->getTemplateArgs()[1].getAsIntegral().getZExtValue();
}

std::optional<std::uint64_t> constant(const Expr *e, const ASTContext &ctx) {
  Expr::EvalResult r;
  if (e->isValueDependent() || !e->getType()->isIntegralOrEnumerationType() || !e->EvaluateAsInt(r, ctx) ||
      r.Val.getInt().isNegative() || r.Val.getInt().getActiveBits() > 64)
    return std::nullopt;
  return r.Val.getInt().getZExtValue();
}

const std::uint64_t theRest = ~std::uint64_t{0};

// The name of a class of ranges: `span<T>` is "span"; empty for others.
llvm::StringRef rangeName(QualType t) {
  const CXXRecordDecl *r = t.getNonReferenceType()->getAsCXXRecordDecl();
  return r && r->getIdentifier() && llvm::isa<ClassTemplateSpecializationDecl>(r) &&
                 llvm::is_contained({"array", "span"}, r->getName())
             ? r->getName()
             : "";
}

// How many elements a range has, if the code says so in one place: an array<T, N>, a C array, a span of one of those,
// a part of constant size of any, or a constant that was made from one. A constant that is wrong here says nothing.
std::optional<std::uint64_t> knownSize(const Expr *e, const ASTContext &ctx, unsigned depth = 0) {
  if (depth > 8)
    return std::nullopt;
  e = e->IgnoreParenImpCasts();
  if (const auto *m = llvm::dyn_cast<MaterializeTemporaryExpr>(e))
    return knownSize(m->getSubExpr(), ctx, depth + 1);
  if (const auto *b = llvm::dyn_cast<CXXBindTemporaryExpr>(e))
    return knownSize(b->getSubExpr(), ctx, depth + 1);
  if (const auto *w = llvm::dyn_cast<ExprWithCleanups>(e))
    return knownSize(w->getSubExpr(), ctx, depth + 1);
  if (const auto *c = llvm::dyn_cast<CXXFunctionalCastExpr>(e))
    return knownSize(c->getSubExpr(), ctx, depth + 1);
  if (const auto *at = ctx.getAsConstantArrayType(e->getType())) {
    if (at->getZExtSize() <= 1 && llvm::isa<MemberExpr>(e))
      return std::nullopt; // as many as there is memory for
    return at->getZExtSize();
  }
  const llvm::StringRef name = rangeName(e->getType());
  if (name.empty())
    return std::nullopt;
  if (name == "array")
    return sizeOf(e->getType()->getAsCXXRecordDecl());
  if (const auto *d = llvm::dyn_cast<DeclRefExpr>(e)) {
    const auto *vd = llvm::dyn_cast<VarDecl>(d->getDecl());
    return vd && vd->isLocalVarDecl() && vd->getType().isConstQualified() && vd->getInit() &&
                   !vd->getInit()->isValueDependent()
               ? knownSize(vd->getInit(), ctx, depth + 1)
               : std::nullopt;
  }
  if (const auto *c = llvm::dyn_cast<CXXConstructExpr>(e)) {
    const unsigned given = llvm::count_if(c->arguments(), [](const Expr *a) { return !a->isDefaultArgument(); });
    return given == 1 ? knownSize(c->getArg(0), ctx, depth + 1) : std::nullopt;
  }
  const auto *call = llvm::dyn_cast<CXXMemberCallExpr>(e);
  if (!call || !call->getMethodDecl() || !call->getMethodDecl()->getDeclName().isIdentifier())
    return std::nullopt;
  const llvm::StringRef what = call->getMethodDecl()->getName();
  if (what == "as_span" && call->getNumArgs() == 0)
    return knownSize(call->getImplicitObjectArgument(), ctx, depth + 1);
  if (!call->getMethodDecl()->getParent()->getIdentifier() || rangeName(call->getObjectType()).empty())
    return std::nullopt;
  if ((what == "first" || what == "last") && call->getNumArgs() == 1)
    return constant(call->getArg(0), ctx);
  if (what != "subspan" || call->getNumArgs() == 0)
    return std::nullopt;
  if (call->getNumArgs() > 1 && !call->getArg(1)->isDefaultArgument()) {
    if (const auto n = constant(call->getArg(1), ctx); !n || *n != theRest)
      return n;
  }
  const auto all = knownSize(call->getImplicitObjectArgument(), ctx, depth + 1);
  const auto offset = constant(call->getArg(0), ctx);
  return all && offset && *offset <= *all ? std::optional<std::uint64_t>(*all - *offset) : std::nullopt;
}

// Below a condition that is a constant and false: `if (N > 1) a.first(2)` in the instantiation for 1.
bool behindFalse(const Expr *e, ASTContext &ctx) {
  const auto is = [&ctx](const Expr *c, bool v) {
    bool r = false;
    return c && !c->isValueDependent() && c->EvaluateAsBooleanCondition(r, ctx) && r == v;
  };
  const Stmt *from = e;
  for (DynTypedNodeList p = ctx.getParents(*e); !p.empty();) {
    const auto *s = p[0].get<Stmt>();
    if (!s) {
      const auto *d = p[0].get<Decl>();
      if (!d || llvm::isa<FunctionDecl>(d))
        return false;
      p = ctx.getParents(*d);
      continue;
    }
    if (const auto *i = llvm::dyn_cast<IfStmt>(s)) {
      if ((from == i->getThen() && is(i->getCond(), false)) || (from == i->getElse() && is(i->getCond(), true)))
        return true;
    } else if (const auto *q = llvm::dyn_cast<ConditionalOperator>(s)) {
      if ((from == q->getTrueExpr() && is(q->getCond(), false)) ||
          (from == q->getFalseExpr() && is(q->getCond(), true)))
        return true;
    } else if (const auto *b = llvm::dyn_cast<BinaryOperator>(s)) {
      if (from == b->getRHS() && ((b->getOpcode() == BO_LAnd && is(b->getLHS(), false)) ||
                                  (b->getOpcode() == BO_LOr && is(b->getLHS(), true))))
        return true;
    } else if (const auto *w = llvm::dyn_cast<WhileStmt>(s)) {
      if (from == w->getBody() && is(w->getCond(), false))
        return true;
    } else if (const auto *f = llvm::dyn_cast<ForStmt>(s)) {
      if (from == f->getBody() && is(f->getCond(), false))
        return true;
    }
    from = s;
    p = ctx.getParents(*s);
  }
  return false;
}

// Code that never runs as written: an operand of sizeof or noexcept, or a template itself, where a limit may depend on
// what is not known yet. Its instantiations are checked.
bool neverRuns(const Expr *e, ASTContext &ctx, bool templates = true) {
  for (DynTypedNodeList p = ctx.getParents(*e); !p.empty();) {
    const auto *s = p[0].get<Stmt>();
    if (!s) {
      const auto *d = p[0].get<Decl>();
      if (!d)
        return p[0].get<TypeLoc>() != nullptr;
      const auto *own = llvm::dyn_cast<DeclContext>(d);
      if (templates &&
          ((own && own->isDependentContext()) || (d->getDeclContext() && d->getDeclContext()->isDependentContext())))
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
      if (b->getOpcode() == BO_Add && b->getType()->isUnsignedIntegerType())
        out.push_back(b); // `pos += 4 + len`; a signed sum traps
    }
  }
}

// Whether the function around @p at also uses `d >> n`.
bool shifted(const ValueDecl *d, const Expr *at, ASTContext &ctx) {
  const FunctionDecl *fn = nullptr;
  for (DynTypedNodeList p = ctx.getParents(*at); !p.empty() && !fn; p = ctx.getParents(p[0]))
    fn = p[0].get<FunctionDecl>();
  struct V : RecursiveASTVisitor<V> {
    const ValueDecl *d = nullptr;
    bool found = false;
    bool VisitBinaryOperator(BinaryOperator *b) {
      found |= b->getOpcode() == BO_Shr && mentions(b->getLHS(), d);
      return !found;
    }
  } v;
  v.d = d;
  if (fn && fn->getBody())
    v.TraverseStmt(fn->getBody());
  return v.found;
}

// Whether a variable of @p e is compared with something that only an instantiation knows: `i < N`.
bool limitedByTemplate(const Expr *e, ASTContext &ctx) {
  const FunctionDecl *fn = nullptr;
  for (DynTypedNodeList p = ctx.getParents(*e); !p.empty() && !fn; p = ctx.getParents(p[0]))
    fn = p[0].get<FunctionDecl>();
  if (!fn || !fn->getBody())
    return false;
  struct Names : RecursiveASTVisitor<Names> {
    llvm::SmallPtrSet<const ValueDecl *, 4> all;
    bool VisitDeclRefExpr(DeclRefExpr *d) {
      if (llvm::isa<VarDecl>(d->getDecl()))
        all.insert(d->getDecl());
      return true;
    }
  } names;
  names.TraverseStmt(const_cast<Expr *>(e));
  struct V : RecursiveASTVisitor<V> {
    const llvm::SmallPtrSet<const ValueDecl *, 4> *all = nullptr;
    bool found = false;
    bool VisitBinaryOperator(BinaryOperator *b) {
      if (b->isComparisonOp() && b->isInstantiationDependent())
        for (const ValueDecl *d : *all)
          found |= mentions(b, d);
      return !found;
    }
  } v;
  v.all = &names.all;
  v.TraverseStmt(fn->getBody());
  return v.found;
}

// Whether a number that the program does not bound comes into the expression from outside of the class: a parameter,
// what a function returns, a field of another object. A class keeps its own fields within limits that its members do
// not repeat (`at_ <= size_`).
bool fromOutside(const Expr *e, Ranges &ranges, Changes &changes, ASTContext &ctx, unsigned depth) {
  e = withoutCasts(e, ctx);
  const std::optional<ValueRange> r = ranges.of(e);
  if (!r || r->hi < (ValueRange::Int(1) << 32) - 1 || depth > 6)
    return false;
  if (const auto *b = llvm::dyn_cast<BinaryOperator>(e))
    return fromOutside(b->getLHS(), ranges, changes, ctx, depth + 1) ||
           fromOutside(b->getRHS(), ranges, changes, ctx, depth + 1);
  if (const auto *c = llvm::dyn_cast<ConditionalOperator>(e))
    return fromOutside(c->getTrueExpr(), ranges, changes, ctx, depth + 1) ||
           fromOutside(c->getFalseExpr(), ranges, changes, ctx, depth + 1);
  if (const auto *m = llvm::dyn_cast<MemberExpr>(e))
    return !llvm::isa<CXXThisExpr>(m->getBase()->IgnoreParenImpCasts());
  if (const auto *d = llvm::dyn_cast<DeclRefExpr>(e)) {
    const auto *vd = llvm::dyn_cast<VarDecl>(d->getDecl());
    if (!vd)
      return false;
    if (llvm::isa<ParmVarDecl>(vd))
      return true;
    return vd->isLocalVarDecl() && vd->getInit() && !vd->getInit()->isValueDependent() &&
           fromOutside(vd->getInit(), ranges, changes, ctx, depth + 1);
  }
  if (const auto *c = llvm::dyn_cast<CallExpr>(e)) {
    const FunctionDecl *fd = c->getDirectCallee();
    const llvm::StringRef name = fd && fd->getIdentifier() ? fd->getName() : "";
    if (name == "min" || name == "max")
      return llvm::any_of(c->arguments(),
                          [&](const Expr *a) { return fromOutside(a, ranges, changes, ctx, depth + 1); });
    if (const auto *m = llvm::dyn_cast<CXXMemberCallExpr>(c))
      return !llvm::isa<CXXThisExpr>(m->getImplicitObjectArgument()->IgnoreParenImpCasts()) &&
             !(m->getNumArgs() == 0 && (name == "size" || name == "length"));
    return fd != nullptr;
  }
  return false;
}

} // namespace

void IndexCheck::registerMatchers(MatchFinder *finder) {
  // In instantiations: only there are the types and the constants known.
  finder->addMatcher(binaryOperator(hasAnyOperatorName("&", "*"), unless(isExpansionInSystemHeader())).bind("rounded"),
                     this);
  finder->addMatcher(arraySubscriptExpr().bind("subscript"), this);
  finder->addMatcher(cxxMemberCallExpr(callee(cxxMethodDecl(hasName("unchecked_at"))), argumentCountIs(1)).bind("at"),
                     this);
  finder->addMatcher(implicitCastExpr(hasCastKind(CK_IntegralCast)).bind("cast"), this);
  finder->addMatcher(callExpr().bind("call"), this);
  finder->addMatcher(binaryOperator(hasAnyOperatorName("<", "<=", ">", ">=")).bind("compared"), this);
  finder->addMatcher(implicitCastExpr(hasCastKind(CK_LValueToRValue)).bind("read"), this);
  finder->addMatcher(explicitCastExpr(hasType(isInteger())).bind("written"), this);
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
    if (!outside(as) && !llvm::isa<ArrayInitIndexExpr>(as->getIdx()))
      index(as, as->getIdx(), sizeOf(as, ctx), ctx, regions_->contains(sm, as->getBeginLoc()));
  } else if (const auto *call = result.Nodes.getNodeAs<CXXMemberCallExpr>("at")) {
    if (!outside(call) && regions_->contains(sm, call->getExprLoc()))
      index(call, call->getArg(0), sizeOf(call->getMethodDecl()->getParent()), ctx, true);
  } else if (const auto *cast = result.Nodes.getNodeAs<ImplicitCastExpr>("cast")) {
    if (!outside(cast))
      widened(cast, ctx);
  } else if (const auto *c = result.Nodes.getNodeAs<CallExpr>("call")) {
    if (outside(c))
      return;
    sizeArgument(c, ctx);
    outOfRange(c, ctx);
    if (const FunctionDecl *fd = c->getDirectCallee(); fd && llvm::isa<CXXMethodDecl>(fd) &&
                                                       fd->getDeclName().isIdentifier() && fd->getName() == "load" &&
                                                       c->getType()->isIntegerType())
      readAgain(c, ctx);
  } else if (const auto *b = result.Nodes.getNodeAs<BinaryOperator>("compared")) {
    if (!outside(b))
      sizeCompared(b, ctx);
  } else if (const auto *up = result.Nodes.getNodeAs<BinaryOperator>("rounded")) {
    if (!outside(up))
      roundedUp(up, ctx);
  } else if (const auto *read = result.Nodes.getNodeAs<ImplicitCastExpr>("read")) {
    if (read->getSubExpr()->getType().isVolatileQualified() && !outside(read) && read->getType()->isIntegerType())
      readAgain(read, ctx);
  } else if (const auto *w = result.Nodes.getNodeAs<ExplicitCastExpr>("written")) {
    if (!outside(w))
      cut(w, ctx);
  }
}

void IndexCheck::index(const Expr *use, const Expr *index, std::optional<std::uint64_t> size, ASTContext &ctx,
                       bool nothingChecks) {
  const Expr *plain = withoutCasts(index, ctx);
  if (!plain->getType()->isIntegralOrEnumerationType() || neverRuns(use, ctx))
    return;
  Ranges ranges(ctx, *changes_, use);
  const std::optional<ValueRange> r = ranges.of(plain);
  if (!r)
    return;
  const SourceLocation at = index->getExprLoc();
  const unsigned key = ctx.getSourceManager().getExpansionLoc(at).getRawEncoding();
  // Where the program checks it, only a limit of the index itself is enough: the parts of a sum may have others that
  // are not seen.
  const auto *sum = llvm::dyn_cast<BinaryOperator>(plain);
  if (!nothingChecks && (ranges.neverRuns() || (sum && sum->getOpcode() != BO_And && sum->getOpcode() != BO_Rem)))
    return;
  if (size && r->stated && r->hi >= ValueRange::Int(*size)) {
    if (reported_.insert(key).second)
      diag(at, "the index can be %0 by its own limits, but the array has %1 elements") << text(r->hi) << text(*size);
    return;
  }
  if (nothingChecks && r->lo < 0 && llvm::isa<DeclRefExpr, MemberExpr>(plain) && ranges.checkedAbove(plain) &&
      !ranges.changed(plain) && ranges.neverComparedBelow(plain) && reported_.insert(key).second)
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
  // A template that nothing uses yet is looked at, too: `outside` left out what depends on its parameters.
  if (neverRuns(cast, ctx, false) || (neverRuns(cast, ctx) && limitedByTemplate(cast, ctx)))
    return;
  if (from->isUnsignedIntegerType() && onlyLowBits(cast, ctx))
    return;
  for (const BinaryOperator *b : all) {
    Expr::EvalResult k;
    if (b->isInstantiationDependent() || b->EvaluateAsInt(k, ctx))
      continue;
    Ranges ranges(ctx, *changes_, b);
    const std::optional<ValueRange> l = ranges.of(b->getLHS());
    const std::optional<ValueRange> r = ranges.of(b->getRHS());
    const std::optional<ValueRange> type = Ranges::ofType(b->getType(), ctx);
    if (!l || !r || !type)
      continue;
    const bool sum = b->getOpcode() == BO_Add;
    bool fits = true; // 33 bits by 33 bits: no overflow here
    for (const ValueRange::Int x : {l->lo, l->hi})
      for (const ValueRange::Int y : {r->lo, r->hi})
        fits = fits && (sum ? x + y : x * y) >= type->lo && (sum ? x + y : x * y) <= type->hi;
    if (fits || !reported_.insert(ctx.getSourceManager().getExpansionLoc(b->getOperatorLoc()).getRawEncoding()).second)
      continue;
    diag(b->getOperatorLoc(), "the %2 is computed in 32 bits (%0) and only then widened to %1, when it may have "
                              "wrapped: widen an operand first")
        << b->getType() << cast->getType() << (sum ? "sum" : "product");
  }
}

// `const std::size_t end = at + n; if (end < at) return false;`
bool checkedByHand(const VarDecl *vd, ASTContext &ctx) {
  const auto *sum = llvm::dyn_cast<BinaryOperator>(withoutCasts(vd->getInit(), ctx));
  const auto *fn = llvm::dyn_cast_or_null<FunctionDecl>(vd->getParentFunctionOrMethod());
  if (!sum || sum->getOpcode() != BO_Add || !fn || !fn->getBody())
    return false;
  struct V : RecursiveASTVisitor<V> {
    ASTContext *ctx = nullptr;
    const VarDecl *vd = nullptr;
    llvm::FoldingSetNodeID parts[2];
    bool found = false;
    bool VisitBinaryOperator(BinaryOperator *b) {
      if (!b->isRelationalOp())
        return true;
      for (const auto &[one, other] : {std::pair(b->getLHS(), b->getRHS()), std::pair(b->getRHS(), b->getLHS())}) {
        const auto *d = llvm::dyn_cast<DeclRefExpr>(withoutCasts(one, *ctx));
        if (!d || d->getDecl() != vd)
          continue;
        llvm::FoldingSetNodeID id;
        withoutCasts(other, *ctx)->Profile(id, *ctx, true);
        found |= id == parts[0] || id == parts[1];
      }
      return !found;
    }
  } v;
  v.ctx = &ctx;
  v.vd = vd;
  withoutCasts(sum->getLHS(), ctx)->Profile(v.parts[0], ctx, true);
  withoutCasts(sum->getRHS(), ctx)->Profile(v.parts[1], ctx, true);
  v.TraverseStmt(fn->getBody());
  return v.found;
}

// A number that is a size: every sum and product in it has to fit, or be checked.
void IndexCheck::computed(const Expr *size, ASTContext &ctx) {
  size = withoutCasts(size, ctx);
  // `const std::size_t end = at + n;`: what it was made from counts, not that it has a name.
  if (const auto *d = llvm::dyn_cast<DeclRefExpr>(size)) {
    const auto *vd = llvm::dyn_cast<VarDecl>(d->getDecl());
    if (vd && vd->isLocalVarDecl() && !llvm::isa<ParmVarDecl>(vd) && vd->getType().isConstQualified() &&
        !vd->getType()->isReferenceType() && vd->getInit() && !vd->getInit()->isValueDependent() &&
        !vd->isConstexpr() && !checkedByHand(vd, ctx))
      computed(vd->getInit(), ctx);
    return;
  }
  const auto *b = llvm::dyn_cast<BinaryOperator>(size);
  if (!b || (!b->isAdditiveOp() && b->getOpcode() != BO_Mul))
    return;
  computed(b->getLHS(), ctx);
  computed(b->getRHS(), ctx);
  Expr::EvalResult k;
  if (b->getOpcode() == BO_Sub || !b->getType()->isUnsignedIntegerType() || b->isValueDependent() ||
      b->EvaluateAsInt(k, ctx))
    return;
  Ranges ranges(ctx, *changes_, b);
  if (ranges.stays(b) ||
      (!strict_ && !fromOutside(b->getLHS(), ranges, *changes_, ctx, 0) &&
       !fromOutside(b->getRHS(), ranges, *changes_, ctx, 0)) ||
      neverRuns(b, ctx) ||
      !reported_.insert(ctx.getSourceManager().getExpansionLoc(b->getOperatorLoc()).getRawEncoding()).second)
    return;
  diag(b->getOperatorLoc(), "nothing shows that this size fits %0, and once it has wrapped it is small: use %1")
      << b->getType() << (b->getOpcode() == BO_Mul ? "checked_mul" : "checked_add");
}

// `(n + a - 1) / a * a`, `(n + a - 1) & ~(a - 1)`: rounded up to the next multiple, which may not fit. It is then 0.
void IndexCheck::roundedUp(const BinaryOperator *b, ASTContext &ctx) {
  if (b->isValueDependent())
    return;
  const auto same = [&ctx](const Expr *x, const Expr *y) {
    llvm::FoldingSetNodeID a;
    llvm::FoldingSetNodeID c;
    withoutCasts(x, ctx)->Profile(a, ctx, true);
    withoutCasts(y, ctx)->Profile(c, ctx, true);
    return a == c;
  };
  const auto number = [&ctx](const Expr *e) -> std::optional<std::uint64_t> {
    Expr::EvalResult r;
    if (!e->getType()->isIntegerType() || !e->EvaluateAsInt(r, ctx) || r.Val.getInt().getBitWidth() > 64)
      return std::nullopt;
    return static_cast<std::uint64_t>(r.Val.getInt().getExtValue());
  };
  // What a sum adds, and the numbers in it: `n + a - 1`, `n + (a - 1)`.
  struct Terms {
    llvm::SmallVector<const Expr *, 4> added;
    std::uint64_t constant = 0;
  };
  const std::function<void(const Expr *, Terms &)> split = [&](const Expr *e, Terms &out) {
    const auto *s = llvm::dyn_cast<BinaryOperator>(withoutCasts(e, ctx));
    if (const auto k = number(e)) {
      out.constant += *k;
    } else if (s && s->getOpcode() == BO_Add) {
      split(s->getLHS(), out);
      split(s->getRHS(), out);
    } else if (const auto k = s && s->getOpcode() == BO_Sub ? number(s->getRHS()) : std::nullopt) {
      split(s->getLHS(), out);
      out.constant -= *k;
    } else {
      out.added.push_back(e);
    }
  };
  // Whether @p sum adds @p less less than @p multiple.
  const auto addsRest = [&](const Expr *sum, const Expr *multiple, std::uint64_t less) {
    Terms t;
    split(sum, t);
    if (t.added.empty())
      return false;
    if (const auto m = number(multiple))
      return t.constant != 0 && t.constant == *m - less;
    Terms of;
    split(multiple, of);
    return of.added.size() == 1 && t.constant + less == of.constant &&
           llvm::any_of(t.added, [&](const Expr *e) { return same(e, of.added[0]); });
  };
  const auto rounds = [&](const Expr *by, const Expr *other) {
    if (b->getOpcode() == BO_And) {
      const auto *n = llvm::dyn_cast<UnaryOperator>(withoutCasts(by, ctx));
      if (const auto k = number(by)) { // `& ~7`, already worked out
        const unsigned bits = static_cast<unsigned>(ctx.getTypeSize(b->getType()));
        const std::uint64_t rest = ~*k & (bits >= 64 ? ~std::uint64_t{0} : (std::uint64_t{1} << bits) - 1);
        Terms t;
        split(other, t);
        if (rest != 0 && !t.added.empty() && t.constant == rest)
          computed(other, ctx);
      } else if (n && n->getOpcode() == UO_Not && addsRest(other, n->getSubExpr(), 0)) {
        computed(other, ctx);
      }
      return;
    }
    const auto *d = llvm::dyn_cast<BinaryOperator>(withoutCasts(other, ctx));
    if (d && d->getOpcode() == BO_Div && same(by, d->getRHS()) && addsRest(d->getLHS(), by, 1))
      computed(d->getLHS(), ctx);
  };
  rounds(b->getRHS(), b->getLHS());
  rounds(b->getLHS(), b->getRHS());
}

void IndexCheck::sizeCompared(const BinaryOperator *b, ASTContext &ctx) {
  computed(b->getLHS(), ctx);
  computed(b->getRHS(), ctx);
}

void IndexCheck::sizeArgument(const CallExpr *call, ASTContext &ctx) {
  const FunctionDecl *fd = call->getDirectCallee();
  if (!fd)
    return;
  const llvm::StringRef name = fd->getDeclName().isIdentifier() ? fd->getName() : "";
  const bool member = llvm::isa<CXXMethodDecl>(fd);
  const bool raw = fd->getOverloadedOperator() == OO_New || fd->getOverloadedOperator() == OO_Array_New ||
                   llvm::is_contained({"malloc", "realloc", "aligned_alloc", "alloca", "__builtin_alloca"}, name);
  const bool sized = member && llvm::is_contained({"allocate", "unsafe_allocate", "first", "last", "subspan",
                                                   "nth_chunk", "first_chunks", "skip_chunks", "substr", "reserve",
                                                   "resize", "try_reserve", "try_resize", "try_allocate"},
                                                  name);
  if (!raw && !sized)
    return;
  for (const Expr *arg : call->arguments())
    if (arg->getType()->isUnsignedIntegerType() && !arg->isValueDependent())
      computed(arg, ctx);
}

// `a[8]`, `a.first(9)`, `a.subspan(4, 5)` of 8 elements: the program stops there each time, so it was never run.
void IndexCheck::outOfRange(const CallExpr *call, ASTContext &ctx) {
  const auto *op = llvm::dyn_cast<CXXOperatorCallExpr>(call);
  const auto *member = llvm::dyn_cast<CXXMemberCallExpr>(call);
  const Expr *range = nullptr;
  llvm::SmallVector<const Expr *, 2> args;
  llvm::StringRef name;
  if (op && op->getOperator() == OO_Subscript && op->getNumArgs() == 2) {
    range = op->getArg(0);
    args.push_back(op->getArg(1));
  } else if (member && member->getMethodDecl() && member->getMethodDecl()->getDeclName().isIdentifier()) {
    name = member->getMethodDecl()->getName();
    range = member->getImplicitObjectArgument();
    if (!llvm::is_contained({"first", "last", "subspan"}, name) || member->getNumArgs() == 0)
      return;
    for (const Expr *a : member->arguments())
      if (!a->isDefaultArgument())
        args.push_back(a);
  }
  if (!range || args.empty() || rangeName(range->getType()).empty())
    return;
  const auto first = constant(args[0], ctx);
  const auto second = args.size() > 1 ? constant(args[1], ctx) : std::nullopt;
  const auto size = knownSize(range, ctx);
  if (!size)
    return;
  if (op && !first) // `i <= 8 ? a[i] : 0`
    return index(call, args[0], size, ctx, false);
  if (!first && !second)
    return;
  const bool takesOffset = name == "subspan";
  const Expr *wrong = nullptr;
  if (op ? *first >= *size : first && *first > *size)
    wrong = args[0];
  else if (takesOffset && second && *second != theRest && *second > *size - first.value_or(0))
    wrong = args[1];
  if (!wrong || neverRuns(call, ctx) || behindFalse(call, ctx) ||
      !reported_.insert(ctx.getSourceManager().getExpansionLoc(wrong->getExprLoc()).getRawEncoding()).second)
    return;
  if (op)
    diag(wrong->getExprLoc(), "the index is %0, but there are %1 elements") << text(*first) << text(*size);
  else if (wrong == args[0] && takesOffset)
    diag(wrong->getExprLoc(), "this part begins at %0, but there are %1 elements") << text(*first) << text(*size);
  else if (takesOffset)
    diag(wrong->getExprLoc(), "this part has %0 elements from %1 on, but there are %2")
        << text(*second) << text(first.value_or(0)) << text(*size);
  else
    diag(wrong->getExprLoc(), "this part has %0 elements, but there are %1") << text(*first) << text(*size);
}

// `if (*length <= room) copy(to, from, *length);`: another thread, a device or a user program may write in between.
void IndexCheck::readAgain(const Expr *read, ASTContext &ctx) {
  // Used as an index, or as an argument.
  const Expr *e = read;
  bool used = false;
  const FunctionDecl *fn = nullptr;
  for (DynTypedNodeList p = ctx.getParents(*read); !p.empty(); p = ctx.getParents(p[0])) {
    if (const auto *f = p[0].get<FunctionDecl>()) {
      fn = f;
      break;
    }
    const auto *up = p[0].get<Expr>();
    if (!up || used)
      continue;
    if (const auto *as = llvm::dyn_cast<ArraySubscriptExpr>(up)) {
      used = as->getIdx() == e;
    } else if (const auto *c = llvm::dyn_cast<CallExpr>(up)) {
      const FunctionDecl *callee = c->getDirectCallee();
      used = c->getCallee() != e && e->getType()->isIntegerType() && callee &&
             !(llvm::isa<CXXOperatorCallExpr>(c) && c->getDirectCallee()->getOverloadedOperator() != OO_Subscript);
      if (!used)
        return;
    } else if (!llvm::isa<ParenExpr, CastExpr>(up)) {
      const auto *b = llvm::dyn_cast<BinaryOperator>(up);
      if (!b || !b->isAdditiveOp())
        return;
    }
    e = up;
  }
  if (!used || !fn || !fn->getBody())
    return;
  struct V : RecursiveASTVisitor<V> {
    ASTContext *ctx = nullptr;
    llvm::FoldingSetNodeID wanted;
    const Expr *read = nullptr;
    bool found = false;
    bool same(const Expr *x) const {
      llvm::FoldingSetNodeID id;
      x->Profile(id, *ctx, true);
      return id == wanted;
    }
    bool VisitBinaryOperator(BinaryOperator *b) {
      if (b->isRelationalOp() &&
          ctx->getSourceManager().isBeforeInTranslationUnit(b->getOperatorLoc(), read->getExprLoc()))
        for (const Expr *side : {b->getLHS(), b->getRHS()})
          found |= same(withoutCasts(side, *ctx)) || same(side->IgnoreParenImpCasts());
      return !found;
    }
  } v;
  v.ctx = &ctx;
  v.read = read;
  read->IgnoreParenImpCasts()->Profile(v.wanted, ctx, true);
  v.TraverseStmt(fn->getBody());
  if (v.found && !neverRuns(read, ctx) &&
      reported_.insert(ctx.getSourceManager().getExpansionLoc(read->getExprLoc()).getRawEncoding()).second)
    diag(read->getExprLoc(), "this is read again after it was compared, and may have changed since: read it once into "
                             "a local, and compare and use that");
}

void IndexCheck::cut(const ExplicitCastExpr *cast, ASTContext &ctx) {
  const Expr *from = cast->getSubExprAsWritten()->IgnoreParens();
  if (!llvm::isa<DeclRefExpr, MemberExpr>(from) || !from->getType()->isIntegerType() ||
      cast->getType()->isBooleanType() || ctx.getTypeSize(cast->getType()) >= ctx.getTypeSize(from->getType()))
    return;
  Ranges ranges(ctx, *changes_, cast);
  const std::optional<ValueRange> r = ranges.of(from);
  const std::optional<ValueRange> type = Ranges::ofType(cast->getType(), ctx);
  // The same number of bits with the other sign loses nothing.
  if (!r || !type || !r->stated || r->hi <= type->hi ||
      r->hi >> static_cast<int>(ctx.getTypeSize(cast->getType())) == 0)
    return;
  // `out[0] = x >> 8; out[1] = static_cast<std::uint8_t>(x);`: the value is taken apart.
  const ValueDecl *d = llvm::isa<DeclRefExpr>(from) ? llvm::cast<DeclRefExpr>(from)->getDecl()
                                                    : llvm::cast<MemberExpr>(from)->getMemberDecl();
  if (shifted(d, cast, ctx))
    return;
  if (!neverRuns(cast, ctx) &&
      reported_.insert(ctx.getSourceManager().getExpansionLoc(cast->getExprLoc()).getRawEncoding()).second)
    diag(cast->getExprLoc(), "the value can be %0 by its own limits, which does not fit %1")
        << text(r->hi) << cast->getType();
}

} // namespace reloco::tidy
