// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// reloco-surprise, rule P8: a number that stands for "there is none", used as if it were one, and numbers that by
// their own conditions cannot be right where they are used.
#include "SurpriseCheck.h"
#include "SurpriseTypes.h"

#include "clang/AST/ParentMapContext.h"
#include "clang/AST/RecursiveASTVisitor.h"
#include "clang/Lex/Lexer.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"

#include <algorithm>
#include <optional>
#include <string>

using namespace clang;

namespace reloco::tidy {
namespace {

using Int = ValueRange::Int;

std::string text(Int v) {
  return v < 0 ? "-" + std::to_string(static_cast<std::uint64_t>(-v)) : std::to_string(static_cast<std::uint64_t>(v));
}

// A constant that is no count and no place. No object is larger than half of the address space, so for a type that is
// as wide as a pointer it is every value in the upper half: SIZE_MAX, SIZE_MAX - 1, 1 << 63. A narrower one may count
// that far, and only its greatest value is none. Of a signed type it is every negative value: -1, -EINVAL.
bool standsForNothing(const Expr *e, const ASTContext &ctx, Int &value) {
  const QualType t = e->getType();
  if (e->isValueDependent() || e->isTypeDependent() || !t->isIntegerType() || t->isBooleanType() ||
      ctx.getTypeSize(t) > 64)
    return false;
  Expr::EvalResult r;
  if (ctx.getTypeSize(t) < 16) {
    // 0xFF is a byte like any other, but not if it is written as -1.
    const Expr *inner = e->IgnoreParenCasts();
    if (!t->isUnsignedIntegerType() || inner == e || !inner->getType()->isSignedIntegerType() ||
        !inner->EvaluateAsInt(r, ctx) || !r.Val.getInt().isNegative())
      return false;
  }
  if (!e->EvaluateAsInt(r, ctx))
    return false;
  const llvm::APSInt &v = r.Val.getInt();
  const bool wide = ctx.getTypeSize(t) >= ctx.getTypeSize(ctx.getSizeType());
  if (t->isSignedIntegerType() || wide ? !v.isSignBitSet() : !v.isAllOnes())
    return false;
  value = t->isSignedIntegerType() ? Int(v.getSExtValue()) : Int(v.getZExtValue());
  return true;
}

// One more than it is 0: -1, or the greatest value of an unsigned type.
bool wrapsToZero(Int v) { return v == -1 || (v > 0 && ((v + 1) & v) == 0); }

bool isConstant(const Expr *e, const ASTContext &ctx) {
  Expr::EvalResult r;
  return !e->isValueDependent() && e->EvaluateAsInt(r, ctx);
}

// A value like any other: not one of a few constants, and not true or false.
bool isNumber(const Expr *e, const ASTContext &ctx) {
  e = e->IgnoreParenImpCasts();
  if (const auto *q = llvm::dyn_cast<ConditionalOperator>(e))
    return isNumber(q->getTrueExpr(), ctx) || isNumber(q->getFalseExpr(), ctx);
  return e->getType()->isIntegerType() && !e->getType()->isBooleanType() && !isConstant(e, ctx);
}

// `a + b`, `a * b + c`: next to it, the greatest value is that of a sum that is too large, and no room is enough.
bool isSum(const Expr *e, const ASTContext &ctx) {
  const auto *b = llvm::dyn_cast<BinaryOperator>(withoutCasts(e, ctx));
  return b && (b->getOpcode() == BO_Add || b->getOpcode() == BO_Mul) && isNumber(b->getLHS(), ctx) &&
         isNumber(b->getRHS(), ctx);
}

const FunctionDecl *functionOf(const Stmt *s, ASTContext &ctx) {
  for (DynTypedNodeList p = ctx.getParents(*s); !p.empty(); p = ctx.getParents(p[0]))
    if (const auto *fn = p[0].get<FunctionDecl>())
      return fn;
  return nullptr;
}

// Without what only holds the value: temporaries, casts that keep it, the conversion to result<T> or optional<T>, and
// the ways to take it out again (`*r`, `r.value()`, std::move).
const Expr *held(const Expr *e, const ASTContext &ctx) {
  for (;;) {
    const Expr *before = e;
    if (e->isTypeDependent())
      return e;
    e = plain(withoutCasts(e, ctx));
    if (const auto *m = llvm::dyn_cast<MaterializeTemporaryExpr>(e)) {
      e = m->getSubExpr();
    } else if (const auto *b = llvm::dyn_cast<CXXBindTemporaryExpr>(e)) {
      e = b->getSubExpr();
    } else if (const auto *f = llvm::dyn_cast<CXXFunctionalCastExpr>(e); f && f->getType()->isRecordType()) {
      e = f->getSubExpr();
    } else if (const auto *k = llvm::dyn_cast<CXXConstructExpr>(e)) {
      const unsigned given = llvm::count_if(k->arguments(), [](const Expr *a) { return !a->isDefaultArgument(); });
      const auto *s = llvm::dyn_cast<ClassTemplateSpecializationDecl>(k->getConstructor()->getParent());
      if (given == 1 && s && llvm::is_contained({"expected", "optional"}, s->getName()))
        e = k->getArg(0);
    } else if (const auto *o = llvm::dyn_cast<CXXOperatorCallExpr>(e)) {
      if (o->getOperator() == OO_Star && o->getNumArgs() == 1 && o->getType()->isIntegerType())
        e = o->getArg(0);
    } else if (const auto *c = llvm::dyn_cast<CXXMemberCallExpr>(e)) {
      if (const CXXMethodDecl *m = c->getMethodDecl(); m && c->getNumArgs() == 0 && m->getDeclName().isIdentifier() &&
                                                       c->getType()->isIntegerType() &&
                                                       llvm::is_contained({"value", "unsafe_value"}, m->getName()))
        e = c->getImplicitObjectArgument();
    } else if (const auto *c = llvm::dyn_cast<CallExpr>(e)) {
      if (const FunctionDecl *fd = c->getDirectCallee();
          fd && c->getNumArgs() == 1 && fd->getDeclName().isIdentifier() &&
          llvm::is_contained({"move", "forward", "try_unwrap"}, fd->getName()))
        e = c->getArg(0);
    }
    if (e == before)
      return e;
  }
}

const VarDecl *localOf(const Expr *e) {
  const auto *d = llvm::dyn_cast<DeclRefExpr>(e);
  const auto *v = d ? llvm::dyn_cast<VarDecl>(d->getDecl()) : nullptr;
  return v && v->isLocalVarDecl() && !llvm::isa<ParmVarDecl>(v) && !v->getType()->isReferenceType() ? v : nullptr;
}

// `s.find(x)` of a class with an npos.
bool findsPosition(const Expr *e) {
  const auto *c = llvm::dyn_cast<CXXMemberCallExpr>(e);
  const CXXMethodDecl *m = c ? c->getMethodDecl() : nullptr;
  if (!m || !m->getDeclName().isIdentifier() || !c->getType()->isUnsignedIntegerType() ||
      !(m->getName().starts_with("find") || m->getName() == "rfind"))
    return false;
  IdentifierInfo &npos = m->getASTContext().Idents.get("npos");
  const CXXRecordDecl *rd = c->getRecordDecl();
  return rd && rd->hasDefinition() && !rd->getDefinition()->lookup(DeclarationName(&npos)).empty();
}

// Whether the function asks about the variable before @p at: in a comparison, in a call that answers with a bool, or
// in one that is given what stands for nothing as well (`EXPECT_NE(at, npos)`).
// A question that has the same answer for @p none as for a number is no such question: `n == 0` if none is -1, and
// `n < 0` of an unsigned one.
bool askedBefore(const VarDecl *v, Int none, const Expr *at, ASTContext &ctx) {
  struct V : RecursiveASTVisitor<V> {
    ASTContext &ctx;
    const VarDecl *v;
    Int none;
    SourceLocation at;
    bool found = false;
    V(ASTContext &c, const VarDecl *d, Int n, SourceLocation l) : ctx(c), v(d), none(n), at(l) {}
    bool tells(const BinaryOperator *b) const {
      const auto is = [&](const Expr *x) {
        const auto *d = llvm::dyn_cast<DeclRefExpr>(x->IgnoreParenCasts());
        return d && d->getDecl() == v;
      };
      const Expr *other = is(b->getLHS()) ? b->getRHS() : is(b->getRHS()) ? b->getLHS() : nullptr;
      Expr::EvalResult r;
      if (!other || other->isValueDependent() || !other->EvaluateAsInt(r, ctx))
        return true;
      const llvm::APSInt &k = r.Val.getInt();
      if (b->isEqualityOp())
        return k.extOrTrunc(64).getZExtValue() == static_cast<std::uint64_t>(none) || Int(k.getExtValue()) == none;
      const bool below = other == b->getRHS() ? b->getOpcode() == BO_LT || b->getOpcode() == BO_GE
                                              : b->getOpcode() == BO_GT || b->getOpcode() == BO_LE;
      return !(k == 0 && below && v->getType()->isUnsignedIntegerType());
    }
    bool VisitBinaryOperator(BinaryOperator *b) {
      if (b->isComparisonOp() && ctx.getSourceManager().isBeforeInTranslationUnit(b->getOperatorLoc(), at) &&
          mentions(b, v))
        found |= tells(b);
      return !found;
    }
    bool VisitCallExpr(CallExpr *c) {
      const SourceManager &sm = ctx.getSourceManager();
      if (!sm.isBeforeInTranslationUnit(sm.getExpansionLoc(c->getBeginLoc()), sm.getExpansionLoc(at)) ||
          !llvm::any_of(c->arguments(), [&](const Expr *a) { return mentions(a, v); }))
        return true;
      Int none = 0;
      const FunctionDecl *fd = c->getDirectCallee();
      if (fd && fd->getDeclName().isIdentifier() && llvm::is_contained({"min", "clamp"}, fd->getName()))
        found = true;
      found |= c->getType()->isBooleanType() || llvm::any_of(c->arguments(), [&](const Expr *a) {
                 return standsForNothing(withoutCasts(a, ctx), ctx, none);
               });
      return !found;
    }
  } search(ctx, v, none, at->getExprLoc());
  const FunctionDecl *fn = functionOf(at, ctx);
  if (fn && fn->getBody())
    search.TraverseStmt(fn->getBody());
  return search.found;
}

// `hex_digit(c) >= 0 && ... hex_digit(c)`: the same call was compared before.
bool sameCallCompared(const Expr *call, ASTContext &ctx) {
  struct V : RecursiveASTVisitor<V> {
    ASTContext &ctx;
    llvm::StringRef what;
    SourceLocation at;
    bool found = false;
    V(ASTContext &c, llvm::StringRef w, SourceLocation l) : ctx(c), what(w), at(l) {}
    bool VisitBinaryOperator(BinaryOperator *b) {
      const SourceManager &sm = ctx.getSourceManager();
      if (b->isComparisonOp() && sm.isBeforeInTranslationUnit(sm.getExpansionLoc(b->getBeginLoc()), at))
        for (const Expr *side : {b->getLHS(), b->getRHS()})
          found |= written(withoutCasts(side, ctx), ctx) == what;
      return !found;
    }
    static llvm::StringRef written(const Expr *e, const ASTContext &ctx) {
      return Lexer::getSourceText(CharSourceRange::getTokenRange(e->getSourceRange()), ctx.getSourceManager(),
                                  ctx.getLangOpts());
    }
  };
  V v(ctx, V::written(call, ctx), ctx.getSourceManager().getExpansionLoc(call->getBeginLoc()));
  const FunctionDecl *fn = functionOf(call, ctx);
  if (fn && fn->getBody() && !v.what.empty())
    v.TraverseStmt(fn->getBody());
  return v.found;
}

// Whether @p change always runs before @p use: it stands before it in a block around it.
bool comesFirst(const Expr *change, const Expr *use, ASTContext &ctx) {
  const SourceManager &sm = ctx.getSourceManager();
  if (!sm.isBeforeInTranslationUnit(sm.getExpansionLoc(change->getBeginLoc()), sm.getExpansionLoc(use->getBeginLoc())))
    return false;
  const CompoundStmt *block = nullptr;
  for (DynTypedNodeList p = ctx.getParents(*change); !p.empty() && !block; p = ctx.getParents(p[0])) {
    if (p[0].get<IfStmt>() || p[0].get<ForStmt>() || p[0].get<WhileStmt>() || p[0].get<CXXForRangeStmt>() ||
        p[0].get<SwitchStmt>() || p[0].get<ConditionalOperator>())
      return false; // without braces
    block = p[0].get<CompoundStmt>();
  }
  for (DynTypedNodeList p = ctx.getParents(*use); block && !p.empty(); p = ctx.getParents(p[0]))
    if (p[0].get<CompoundStmt>() == block)
      return true;
  return false;
}

// A class whose operator[] takes a place, not a key.
bool takesPlace(const CXXOperatorCallExpr *o) {
  const auto *m = llvm::dyn_cast_or_null<CXXMethodDecl>(o->getDirectCallee());
  return o->getOperator() == OO_Subscript && o->getNumArgs() == 2 && m && m->getNumParams() == 1 &&
         m->getParamDecl(0)->getType()->isIntegerType() && m->getParent()->getIdentifier() &&
         !m->getParent()->getName().contains_insensitive("map");
}

enum class Use : std::uint8_t { sum, next, index, length }; // next: `x + 1`

// The expressions that a node takes for a place or a count, and how.
template <typename F> void usesOf(const Expr *e, const ASTContext &ctx, F each) {
  if (const auto *b = llvm::dyn_cast<BinaryOperator>(e)) {
    const BinaryOperatorKind op = b->getOpcode();
    if (op != BO_Add && op != BO_Sub && op != BO_Mul && op != BO_AddAssign && op != BO_SubAssign && op != BO_MulAssign)
      return;
    if (!b->getType()->isIntegerType() && !b->getType()->isPointerType())
      return;
    // -1 or the greatest value, and one more: 0. "Behind the last one, or the whole": s.substr(s.rfind('/') + 1).
    const auto one = [&](const Expr *x) {
      Expr::EvalResult r;
      return !x->isValueDependent() && x->getType()->isIntegerType() && x->EvaluateAsInt(r, ctx) && r.Val.getInt() == 1;
    };
    const Use how = op == BO_Add && (one(b->getLHS()) || one(b->getRHS())) ? Use::next : Use::sum;
    if (!b->isAssignmentOp())
      each(b->getLHS(), how);
    each(b->getRHS(), how);
  } else if (const auto *a = llvm::dyn_cast<ArraySubscriptExpr>(e)) {
    each(a->getIdx(), Use::index);
  } else if (const auto *o = llvm::dyn_cast<CXXOperatorCallExpr>(e)) {
    if (takesPlace(o))
      each(o->getArg(1), Use::index);
  } else if (const auto *c = llvm::dyn_cast<CXXMemberCallExpr>(e)) {
    const CXXMethodDecl *m = c->getMethodDecl();
    if (!m || !m->getDeclName().isIdentifier() || c->getNumArgs() == 0)
      return;
    if (m->getName() == "unchecked_at")
      each(c->getArg(0), Use::index);
    else if (llvm::is_contained({"first", "last", "subspan", "remove_prefix", "remove_suffix"}, m->getName()))
      for (const Expr *a : c->arguments())
        if (!a->isDefaultArgument())
          each(a, Use::length);
  } else if (const auto *c = llvm::dyn_cast<CallExpr>(e)) {
    if (const Expr *n = bytesTaken(c))
      each(n, Use::length);
  }
}

// `v[at + 1]`: the first one if there is none.
const Expr *oneBehind(const Expr *index, const ASTContext &ctx) {
  const auto *b = llvm::dyn_cast<BinaryOperator>(withoutCasts(index, ctx));
  if (!b || b->getOpcode() != BO_Add)
    return nullptr;
  Expr::EvalResult r;
  const Expr *k = b->getRHS();
  return !k->isValueDependent() && k->EvaluateAsInt(r, ctx) && r.Val.getInt() == 1 ? b->getLHS() : nullptr;
}

} // namespace

// What stands for nothing among the values of an expression, where no condition excludes it.
std::optional<SurpriseCheck::Marker> SurpriseCheck::marker(const Expr *e, const Expr *use, ASTContext &ctx,
                                                           unsigned depth) {
  if (depth > 6 || e->isTypeDependent() || e->isValueDependent())
    return std::nullopt;
  const Expr *number = withoutCasts(e, ctx);
  e = held(e, ctx);
  if (e->isTypeDependent() || e->isValueDependent())
    return std::nullopt;
  std::optional<Marker> m;
  const VarDecl *v = localOf(e);
  if (const auto *cast = llvm::dyn_cast<CastExpr>(e); cast && e->getType()->isIntegerType() &&
                                                      !e->getType()->isBooleanType() &&
                                                      cast->getSubExpr()->getType()->isIntegerType()) {
    // -1 as a size or as a uint16_t: the greatest value.
    m = marker(cast->getSubExpr(), use, ctx, depth + 1);
    const std::uint64_t bits = ctx.getTypeSize(e->getType());
    if (m && bits <= 64 && e->getType()->isUnsignedIntegerType())
      m->value = Int(static_cast<std::uint64_t>(m->value) & (~std::uint64_t(0) >> (64 - bits)));
  } else if (findsPosition(e)) {
    m = Marker{ValueRange::Int(llvm::APInt::getAllOnes(ctx.getTypeSize(e->getType())).getZExtValue()),
               llvm::cast<CallExpr>(e)->getDirectCallee(), nullptr};
  } else if (const auto *q = llvm::dyn_cast<ConditionalOperator>(e)) {
    Int value = 0;
    const Expr *yes = withoutCasts(q->getTrueExpr(), ctx);
    const Expr *no = withoutCasts(q->getFalseExpr(), ctx);
    // `n == 0 ? npos : n - 1`, given on as it is.
    if (e->getType()->isUnsignedIntegerType() &&
        ((standsForNothing(yes, ctx, value) && isNumber(no, ctx) && !isSum(no, ctx)) ||
         (standsForNothing(no, ctx, value) && isNumber(yes, ctx) && !isSum(yes, ctx))))
      m = Marker{value, nullptr, nullptr};
  } else if (const auto *c = llvm::dyn_cast<CallExpr>(e)) {
    m = returnedMarker(c->getDirectCallee(), ctx, depth);
  } else if (v && v->hasInit() && !v->getInit()->isValueDependent() && !v->isStaticLocal()) {
    const FunctionDecl *fn = functionOf(use, ctx);
    if (!fn || !fn->getBody())
      return std::nullopt;
    const std::vector<const Expr *> &all = changes(ctx).of(fn->getBody(), v);
    Int value = 0;
    if (all.empty()) {
      m = marker(v->getInit(), v->getInit(), ctx, depth + 1);
    } else if (standsForNothing(withoutCasts(v->getInit(), ctx), ctx, value)) {
      // `best = npos; for (..) if (..) best = i;`
      for (const Expr *c : all) {
        const DynTypedNodeList p = ctx.getParents(*c);
        const auto *b = p.empty() ? nullptr : p[0].get<BinaryOperator>();
        if (!b || b->getOpcode() != BO_Assign || b->getLHS()->IgnoreParens() != c || comesFirst(c, use, ctx))
          return std::nullopt;
      }
      m = Marker{value, nullptr, v};
    }
    if (m && askedBefore(v, m->value, use, ctx))
      return std::nullopt;
  }
  if (m && llvm::isa<CallExpr>(e) && sameCallCompared(e, ctx))
    return std::nullopt;
  if (!m || !number->getType()->isIntegerType() || llvm::isa<CastExpr>(e))
    return m;
  const std::optional<ValueRange> r = Ranges(ctx, changes(ctx), use).of(number);
  if (r && (r->hi < m->value || r->lo > m->value))
    return std::nullopt;
  return m;
}

// Whether a function whose body is seen returns what stands for nothing beside other values.
std::optional<SurpriseCheck::Marker> SurpriseCheck::returnedMarker(const FunctionDecl *fd, ASTContext &ctx,
                                                                   unsigned depth) {
  const FunctionDecl *def = nullptr;
  // A sum that stops at the greatest value is as near to the right one as there is.
  if (!fd || !fd->hasBody(def) || def->isDependentContext() ||
      (fd->getDeclName().isIdentifier() && fd->getName().contains_insensitive("saturat")))
    return std::nullopt;
  if (const auto *m = llvm::dyn_cast<CXXMethodDecl>(def); m && m->isVirtual())
    return std::nullopt;
  if (const auto it = markers_.find(def); it != markers_.end())
    return it->second;
  markers_.try_emplace(def, std::nullopt); // one that calls itself
  struct V : RecursiveASTVisitor<V> {
    llvm::SmallVector<const Expr *, 4> values;
    bool TraverseLambdaExpr(LambdaExpr *) { return true; }
    bool VisitReturnStmt(ReturnStmt *r) {
      if (r->getRetValue())
        values.push_back(r->getRetValue());
      return values.size() <= 16;
    }
  } v;
  v.TraverseStmt(def->getBody());
  std::optional<Marker> found;
  bool other = false;
  bool sums = false;
  for (std::size_t i = 0; i < v.values.size() && v.values.size() <= 32; ++i) {
    const Expr *x = held(v.values[i], ctx);
    if (const auto *q = llvm::dyn_cast<ConditionalOperator>(x)) {
      v.values.push_back(q->getTrueExpr());
      v.values.push_back(q->getFalseExpr());
      continue;
    }
    Int value = 0;
    Expr::EvalResult one;
    if (x->getType()->isSignedIntegerType() && !x->isValueDependent() && x->EvaluateAsInt(one, ctx) &&
        one.Val.getInt() == 1)
      return std::nullopt; // -1, 0 and 1: an order, or a side
    if (standsForNothing(x, ctx, value))
      found = Marker{value, fd, nullptr};
    else if (isNumber(x, ctx)) {
      other = true;
      sums |= isSum(x, ctx);
      if (const std::optional<Marker> m = marker(x, x, ctx, depth + 1); m && !found)
        found = Marker{m->value, fd, nullptr};
      // One that may be below 0 anyway: a difference, the result of a comparison.
      const std::optional<ValueRange> r = Ranges(ctx, changes(ctx), x).of(x);
      if (x->getType()->isSignedIntegerType() && llvm::isa<BinaryOperator>(x) && r && r->lo < 0)
        return std::nullopt;
    }
  }
  if (!other || (sums && found && found->value > 0))
    found.reset();
  markers_[def] = found;
  return found;
}

// A sum, an index or a length that takes "there is none" for a number, here or in the function that is called.
void SurpriseCheck::unasked(const Expr *e, ASTContext &ctx) {
  if (e->isTypeDependent() || e->isValueDependent())
    return;
  const auto report = [&](const Expr *at, const Marker &m, llvm::StringRef how) {
    if (!once(at->getExprLoc()))
      return;
    if (m.from)
      diag(at->getExprLoc(),
           "%0 may return %1, which stands for no result, and here it is %2: compare it first, or let "
           "%0 return an optional")
          << m.from << text(m.value) << how;
    else if (m.variable)
      diag(at->getExprLoc(), "%0 is %1, which stands for no result, until something else is assigned, and here it is "
                             "%2: compare it first, or make it an optional")
          << m.variable << text(m.value) << how;
    else
      diag(at->getExprLoc(), "this may be %0, which stands for no result, and here it is %1: compare it first")
          << text(m.value) << how;
  };
  usesOf(e, ctx, [&](const Expr *x, Use u) {
    if (x->isTypeDependent() || !x->getType()->isIntegerType())
      return;
    if (const std::optional<Marker> m = marker(x, x, ctx, 0)) {
      if (u != Use::next || !wrapsToZero(m->value))
        report(x, *m,
               u == Use::sum || u == Use::next ? "part of a sum or a product"
               : u == Use::index               ? "an index"
                                               : "a length");
      return;
    }
    if (const Expr *before = u == Use::index ? oneBehind(x, ctx) : nullptr)
      if (const std::optional<Marker> m = marker(before, before, ctx, 0))
        report(before, *m, "an index, the first one");
  });
  const auto *c = llvm::dyn_cast<CallExpr>(e);
  const FunctionDecl *fd = c && !llvm::isa<CXXOperatorCallExpr>(c) ? c->getDirectCallee() : nullptr;
  const FunctionDecl *def = nullptr;
  if (!fd || !fd->hasBody(def) || def->isDependentContext() ||
      ctx.getSourceManager().isInSystemHeader(def->getLocation()))
    return;
  if (const auto *m = llvm::dyn_cast<CXXMethodDecl>(def); m && m->isVirtual())
    return;
  for (unsigned i = 0; i < c->getNumArgs() && i < def->getNumParams(); ++i) {
    const ParmVarDecl *p = def->getParamDecl(i);
    const Expr *a = c->getArg(i);
    if (!p->getType()->isIntegerType() || a->isTypeDependent() || !a->getType()->isIntegerType() ||
        !takenUnasked(p, def, ctx))
      continue;
    if (const std::optional<Marker> m = marker(a, a, ctx, 0))
      report(a, *m, "given to '" + fd->getNameAsString() + "', which counts with it");
  }
}

// Whether the function counts with its parameter, or has it as an index, without a question about it.
bool SurpriseCheck::takenUnasked(const ParmVarDecl *p, const FunctionDecl *def, ASTContext &ctx) {
  if (const auto it = taken_.find(p); it != taken_.end())
    return it->second;
  struct V : RecursiveASTVisitor<V> {
    SurpriseCheck &check;
    ASTContext &ctx;
    const ParmVarDecl *p;
    bool found = false;
    V(SurpriseCheck &s, ASTContext &c, const ParmVarDecl *d) : check(s), ctx(c), p(d) {}
    bool TraverseLambdaExpr(LambdaExpr *) { return true; }
    bool VisitExpr(Expr *e) {
      if (e->isTypeDependent() || e->isValueDependent())
        return true;
      usesOf(e, ctx, [&](const Expr *x, Use u) {
        const auto *d = llvm::dyn_cast<DeclRefExpr>(withoutCasts(x, ctx));
        if (found || u == Use::next || !d || d->getDecl() != p || comparedBefore(p, x, ctx) ||
            askedBefore(p, -1, x, ctx))
          return;
        const std::optional<ValueRange> r = Ranges(ctx, check.changes(ctx), x).of(d);
        const std::optional<ValueRange> all = Ranges::ofType(p->getType(), ctx);
        found = r && all && r->hi == all->hi && r->lo == all->lo;
      });
      return !found;
    }
  } v(*this, ctx, p);
  if (changes(ctx).of(def->getBody(), p).empty())
    v.TraverseStmt(def->getBody());
  taken_[p] = v.found;
  return v.found;
}

// A shift by as many bits as there are, a difference that is always below 0, and a divisor that is always 0, all of it
// by the conditions around: `n <= 32 ? x << n : 0`, `if (n < 4) skip(n - 4)`.
void SurpriseCheck::impossible(const BinaryOperator *b, ASTContext &ctx) {
  if (b->isTypeDependent() || b->isValueDependent() || b->getRHS()->isTypeDependent() ||
      !b->getType()->isIntegerType() || !b->getRHS()->getType()->isIntegralOrEnumerationType() || isConstant(b, ctx))
    return;
  const auto range = [&](const Expr *x) { return Ranges(ctx, changes(ctx), b).of(x); };
  switch (b->getOpcode()) {
  case BO_Shl:
  case BO_Shr:
  case BO_ShlAssign:
  case BO_ShrAssign: {
    if (isConstant(b->getRHS(), ctx))
      return;
    const auto *assigned = llvm::dyn_cast<CompoundAssignOperator>(b);
    const std::uint64_t width = ctx.getTypeSize(assigned ? assigned->getComputationLHSType() : b->getType());
    const std::optional<ValueRange> by = range(b->getRHS());
    if (by && by->stated && by->hi >= Int(width) && once(b->getOperatorLoc()))
      diag(b->getOperatorLoc(), "by its own limits this shifts by up to %0 bits, and a shift by all %1 bits or more is "
                                "undefined: check for less than %1")
          << text(by->hi) << text(Int(width));
    return;
  }
  case BO_Sub: {
    if (!b->getType()->isUnsignedIntegerType() || isConstant(b->getLHS(), ctx))
      return;
    for (DynTypedNodeList p = ctx.getParents(*b); !p.empty(); p = ctx.getParents(p[0])) {
      if (const auto *up = p[0].get<BinaryOperator>(); up && up->getOpcode() == BO_Add)
        return; // `at - 4 + size`: it comes back
      if (!p[0].get<ParenExpr>() && !p[0].get<ImplicitCastExpr>())
        break;
    }
    const std::optional<ValueRange> l = range(b->getLHS());
    const std::optional<ValueRange> r = range(b->getRHS());
    if (l && r && l->hi < r->lo && once(b->getOperatorLoc()))
      diag(b->getOperatorLoc(), "by the conditions here this is at most %0 less at least %1, which is below 0 and "
                                "becomes a very large %2")
          << text(l->hi) << text(r->lo) << b->getType();
    return;
  }
  case BO_Div:
  case BO_Rem: {
    if (isConstant(b->getRHS(), ctx))
      return;
    const std::optional<ValueRange> by = range(b->getRHS());
    if (by && by->lo == 0 && by->hi == 0 && once(b->getOperatorLoc()))
      diag(b->getOperatorLoc(), "by the conditions here the divisor is always 0");
    return;
  }
  default:
    return;
  }
}

} // namespace reloco::tidy
