// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// reloco-surprise, rule P2: numbers that are not what they seem.

#include "SurpriseCheck.h"
#include "SurpriseTypes.h"

#include "clang/AST/ExprCXX.h"
#include "clang/AST/ParentMapContext.h"
#include "clang/AST/RecursiveASTVisitor.h"

using namespace clang;

namespace reloco::tidy {
namespace {

const CallExpr *callOf(const Expr *e) {
  const auto *c = llvm::dyn_cast<CallExpr>(e->IgnoreParenImpCasts());
  return c && c->getDirectCallee() && c->getDirectCallee()->getDeclName().isIdentifier() ? c : nullptr;
}

// `s.find(...)`: a position, or npos.
bool findsPosition(const Expr *e) {
  const auto *c = llvm::dyn_cast_or_null<CXXMemberCallExpr>(callOf(e));
  if (!c || !c->getType()->isUnsignedIntegerType())
    return false;
  const llvm::StringRef name = c->getDirectCallee()->getName();
  if (!name.starts_with("find") && name != "rfind")
    return false;
  IdentifierInfo &npos = c->getDirectCallee()->getASTContext().Idents.get("npos");
  const CXXRecordDecl *rd = c->getRecordDecl();
  return rd && rd->hasDefinition() && !rd->getDefinition()->lookup(DeclarationName(&npos)).empty();
}
bool comparesMemory(const Expr *e) {
  const CallExpr *c = callOf(e);
  if (!c || !c->getType()->isSignedIntegerType())
    return false;
  const llvm::StringRef name = c->getDirectCallee()->getName();
  return llvm::is_contained(
             {"memcmp", "strcmp", "strncmp", "strcoll", "strcasecmp", "strncasecmp", "wmemcmp", "wcscmp"}, name) ||
         (name == "compare" && llvm::isa<CXXMemberCallExpr>(c));
}
bool readsCharacter(const Expr *e) {
  const CallExpr *c = callOf(e);
  return c && c->getType()->isSpecificBuiltinType(BuiltinType::Int) &&
         llvm::is_contained({"getchar", "getc", "fgetc", "get", "peek"}, c->getDirectCallee()->getName()) &&
         c->getNumArgs() <= 1;
}

// `!e` and `if (e)`, `e && x`, `e ? a : b`: asked as a condition, not kept.
bool asCondition(const Expr *e, ASTContext &ctx) {
  for (DynTypedNodeList p = ctx.getParents(*e); !p.empty(); p = ctx.getParents(p[0])) {
    if (p[0].get<ParenExpr>() || p[0].get<ImplicitCastExpr>())
      continue;
    if (const auto *u = p[0].get<UnaryOperator>())
      return u->getOpcode() == UO_LNot;
    if (const auto *b = p[0].get<BinaryOperator>())
      return b->isLogicalOp() || b->isComparisonOp();
    if (const auto *c = p[0].get<ConditionalOperator>())
      return c->getCond()->IgnoreParenImpCasts() == e->IgnoreParenImpCasts();
    return p[0].get<IfStmt>() || p[0].get<WhileStmt>() || p[0].get<ForStmt>() || p[0].get<DoStmt>();
  }
  return false;
}

const ValueDecl *namedIn(const Expr *e) {
  e = e->IgnoreParenImpCasts();
  if (const auto *d = llvm::dyn_cast<DeclRefExpr>(e))
    return llvm::dyn_cast<VarDecl>(d->getDecl());
  if (const auto *m = llvm::dyn_cast<MemberExpr>(e))
    return llvm::dyn_cast<FieldDecl>(m->getMemberDecl());
  if (const auto *c = llvm::dyn_cast<CXXMemberCallExpr>(e); c && c->getNumArgs() == 0)
    return namedIn(c->getImplicitObjectArgument());
  return nullptr;
}

bool isSize(const CallExpr *c) {
  return c->getNumArgs() == 0 && llvm::is_contained({"size", "length"}, c->getDirectCallee()->getName());
}

// `i == text.size()` inside the loop: the step past the end is meant.
bool compares(const Stmt *body, const ValueDecl *of, const ValueDecl *index) {
  struct V : RecursiveASTVisitor<V> {
    const ValueDecl *of = nullptr;
    const ValueDecl *index = nullptr;
    bool found = false;
    bool VisitBinaryOperator(BinaryOperator *b) {
      found |= b->isComparisonOp() && mentions(b, of) && mentions(b, index);
      return !found;
    }
  } v;
  v.of = of;
  v.index = index;
  v.TraverseStmt(const_cast<Stmt *>(body));
  return v.found;
}

const Expr *unsignedDifference(const Expr *e) {
  const auto *b = llvm::dyn_cast<BinaryOperator>(e->IgnoreParenImpCasts());
  if (!b || !b->getType()->isUnsignedIntegerType() || (b->getOpcode() != BO_Sub && b->getOpcode() != BO_Add))
    return nullptr;
  if (b->getOpcode() == BO_Add) {
    const Expr *l = unsignedDifference(b->getLHS());
    return l ? l : unsignedDifference(b->getRHS());
  }
  return b;
}

const Stmt *bodyOf(const Stmt *loop) {
  if (const auto *f = llvm::dyn_cast<ForStmt>(loop))
    return f->getBody();
  if (const auto *w = llvm::dyn_cast<WhileStmt>(loop))
    return w->getBody();
  const auto *d = llvm::dyn_cast<DoStmt>(loop);
  return d ? d->getBody() : nullptr;
}
bool leavesLoop(const Stmt *then) {
  if (const auto *c = llvm::dyn_cast<CompoundStmt>(then))
    then = c->body_empty() ? nullptr : c->body_back();
  return then && llvm::isa<BreakStmt, ReturnStmt>(then);
}

} // namespace

// A conversion between numbers that nobody wrote.
void SurpriseCheck::number(const ImplicitCastExpr *cast, ASTContext &ctx) {
  const Expr *from = cast->getSubExpr();
  const SourceLocation at = cast->getExprLoc();
  if (cast->isPartOfExplicitCast() || from->isValueDependent())
    return;
  if (cast->getCastKind() == CK_IntegralToBoolean) {
    if (findsPosition(from) && once(at))
      diag(at, "a position is asked for being true: 0 is a match at the start, and npos is true; compare it with npos");
    else if (comparesMemory(from) && !asCondition(cast, ctx) && once(at))
      diag(at, "a comparison gives 0 for equal, which is false: compare the result with 0");
    else if (from->getType()->isSignedIntegerType() && callOf(from) && !asCondition(cast, ctx)) {
      const FunctionDecl *fd = callOf(from)->getDirectCallee();
      // `bool letter = isalpha(c);`, `has_value()`: a question, whose answer is any number.
      if (!fd->getName().starts_with("is") && !fd->getName().starts_with("has") && once(at))
        diag(at, "the number that %0 returns becomes a bool, and an error such as -1 becomes true: compare it") << fd;
    }
    return;
  }
  if (cast->getCastKind() == CK_IntegralToFloating) {
    const auto *b = llvm::dyn_cast<BinaryOperator>(from->IgnoreParenImpCasts());
    Expr::EvalResult r;
    if (b && b->getOpcode() == BO_Div && !b->EvaluateAsInt(r, ctx) && once(at))
      diag(at, "the division is one of integers, and only its result becomes a %0: convert an operand first")
          << cast->getType();
    return;
  }
  if (cast->getCastKind() != CK_IntegralCast || !from->getType()->isIntegerType() ||
      !cast->getType()->isIntegerType() || cast->getType()->isBooleanType())
    return;
  const uint64_t to = ctx.getTypeSize(cast->getType());
  const uint64_t was = ctx.getTypeSize(from->getType());
  if (to < was) {
    if (comparesMemory(from)) {
      if (once(at))
        diag(at, "the result of a comparison is cut to %0, and may become 0, which means equal: keep it as an int, or "
                 "compare it with 0 here")
            << cast->getType();
      return;
    }
    if (readsCharacter(from) && isText(cast->getType())) {
      if (once(at))
        diag(at, "the end of the input becomes a character like any other: keep the result as an int until it is "
                 "compared with the end");
      return;
    }
    if (findsPosition(from)) {
      if (once(at))
        diag(at, "a position is cut to %0, which npos does not fit: keep it as a std::size_t") << cast->getType();
      return;
    }
  }
  // `std::uint64_t x = 1 << n;`
  if (to == 64 && was == 32) {
    const auto *b = llvm::dyn_cast<BinaryOperator>(from->IgnoreParens());
    Expr::EvalResult r;
    // `1 << n` makes a mask; what else is shifted is mostly known to be small. An explicit cast names the width.
    const bool mask = b && b->getLHS()->EvaluateAsInt(r, ctx) && !llvm::isa<ExplicitCastExpr>(plain(b->getLHS()));
    if (b && b->getOpcode() == BO_Shl && (mask || strict_) && !b->EvaluateAsInt(r, ctx)) {
      Ranges ranges(ctx, changes(ctx), b);
      const auto value = ranges.of(b->getLHS());
      const auto by = ranges.of(b->getRHS());
      const auto type = Ranges::ofType(b->getType(), ctx);
      const bool fits = value && by && type && value->lo >= 0 && by->lo >= 0 && by->hi < 32 &&
                        (value->hi << static_cast<int>(by->hi)) <= type->hi;
      if (!fits && once(b->getOperatorLoc()))
        diag(b->getOperatorLoc(), "the shift is done in 32 bits (%0), and only its result is widened to %1: widen the "
                                  "value first")
            << b->getType() << cast->getType();
    }
    return;
  }
  // What the type cannot hold is dropped. Rust has no such conversion; `as` or try_from says it.
  if (to >= was)
    return;
  Expr::EvalResult r;
  if (from->EvaluateAsInt(r, ctx))
    return;
  Ranges ranges(ctx, changes(ctx), cast);
  const auto value = ranges.of(from);
  const auto type = Ranges::ofType(cast->getType(), ctx);
  if (value && type && (value->lo < type->lo || value->hi > type->hi) && once(at))
    diag(at, "%0 is cut to %1 without a word, and may lose its upper bits: check that it fits, and write the "
             "conversion")
        << from->getType() << cast->getType();
}

// `x >= 0`, `x < 0` and `a - b > 0` of unsigned numbers.
void SurpriseCheck::oneAnswer(const BinaryOperator *b, ASTContext &ctx) {
  const auto zero = [&ctx](const Expr *e) {
    const auto *l = llvm::dyn_cast<IntegerLiteral>(e->IgnoreParenImpCasts());
    return l && l->getValue() == 0;
  };
  const bool right = zero(b->getRHS());
  if (!right && !zero(b->getLHS()))
    return;
  const Expr *value = right ? b->getLHS() : b->getRHS();
  const BinaryOperatorKind op = right ? b->getOpcode() : BinaryOperator::reverseComparisonOp(b->getOpcode());
  Expr::EvalResult r;
  if (!value->getType()->isUnsignedIntegerType() || value->EvaluateAsInt(r, ctx) || b->getOperatorLoc().isMacroID())
    return;
  if (op == BO_GE || op == BO_LT) {
    if (once(b->getOperatorLoc()))
      diag(b->getOperatorLoc(), "an unsigned number is never below 0, so this is always %select{false|true}0")
          << (op == BO_GE ? 1 : 0);
    return;
  }
  const auto *d = llvm::dyn_cast<BinaryOperator>(value->IgnoreParenImpCasts());
  if (op != BO_GT || !d || d->getOpcode() != BO_Sub || !d->getType()->isUnsignedIntegerType())
    return;
  Ranges ranges(ctx, changes(ctx), d);
  const auto l = ranges.of(d->getLHS());
  const auto s = ranges.of(d->getRHS());
  if (l && s && l->lo < s->hi && once(b->getOperatorLoc()))
    diag(b->getOperatorLoc(),
         "an unsigned difference is above 0 for every two different numbers, also if the right one "
         "is larger: compare the two");
}

// `for (at = 0; at != size; at += 4 + length)`: a step over the end goes on behind it. `<` ends the loop there, too.
void SurpriseCheck::steppedOver(const Stmt *loop, ASTContext &ctx) {
  const Expr *cond = nullptr;
  if (const auto *f = llvm::dyn_cast<ForStmt>(loop))
    cond = f->getCond();
  else if (const auto *w = llvm::dyn_cast<WhileStmt>(loop))
    cond = w->getCond();
  else if (const auto *d = llvm::dyn_cast<DoStmt>(loop))
    cond = d->getCond();
  // Each part of `x != end && ...` by itself, and of `if (x == end || ...) break;` at the top of the loop's body.
  llvm::SmallVector<std::pair<const Expr *, BinaryOperatorKind>, 4> parts;
  if (cond)
    parts.push_back({cond, BO_NE});
  bool always = false;
  // Where nothing else ends the loop.
  const bool forever = !cond || (!cond->isValueDependent() && cond->EvaluateAsBooleanCondition(always, ctx) && always);
  if (const auto *body = llvm::dyn_cast_or_null<CompoundStmt>(bodyOf(loop)); body && forever)
    for (const Stmt *one : body->body())
      if (const auto *i = llvm::dyn_cast<IfStmt>(one); i && leavesLoop(i->getThen()))
        parts.push_back({i->getCond(), BO_EQ});
  while (!parts.empty()) {
    const auto [part, ends] = parts.pop_back_val();
    const auto *b = llvm::dyn_cast<BinaryOperator>(part->IgnoreParenImpCasts());
    if (!b)
      continue;
    if (b->getOpcode() == (ends == BO_NE ? BO_LAnd : BO_LOr)) {
      parts.push_back({b->getLHS(), ends});
      parts.push_back({b->getRHS(), ends});
      continue;
    }
    if (b->getOpcode() != ends || b->isTypeDependent())
      continue;
    for (const auto &[one, limit] : {std::pair(b->getLHS(), b->getRHS()), std::pair(b->getRHS(), b->getLHS())}) {
      const ValueDecl *x = llvm::isa<CallExpr>(one->IgnoreParenImpCasts()) ? nullptr : namedIn(one);
      Expr::EvalResult k;
      if (!x || !(x->getType().getNonReferenceType()->isIntegerType() || x->getType()->isPointerType()))
        continue;
      const bool constant = !limit->isValueDependent() && limit->EvaluateAsInt(k, ctx);
      struct V : RecursiveASTVisitor<V> {
        ASTContext *ctx = nullptr;
        const ValueDecl *x = nullptr;
        const BinaryOperator *step = nullptr;
        bool other = false;
        bool is(const Expr *e) const {
          e = e->IgnoreParenImpCasts();
          return !llvm::isa<CallExpr>(e) && namedIn(e) == x;
        }
        bool VisitBinaryOperator(BinaryOperator *s) {
          if ((s->getOpcode() == BO_AddAssign || s->getOpcode() == BO_SubAssign) && is(s->getLHS())) {
            Expr::EvalResult by;
            if (!s->getRHS()->isValueDependent() && s->getRHS()->EvaluateAsInt(by, *ctx) &&
                by.Val.getInt().getExtValue() == 1)
              return true;
            step = s;
          } else if (s->getOpcode() == BO_Assign && is(s->getLHS())) {
            const auto *sum = llvm::dyn_cast<BinaryOperator>(s->getRHS()->IgnoreParenImpCasts());
            if (sum && sum->isAdditiveOp() && (is(sum->getLHS()) || is(sum->getRHS())))
              step = s;
            else
              other = true;
          }
          return true;
        }
      } v;
      v.ctx = &ctx;
      v.x = x;
      v.TraverseStmt(const_cast<Stmt *>(loop));
      // `left != 0` is `left > 0` of an unsigned number.
      if (!v.step || v.other || (constant && k.Val.isInt() && k.Val.getInt() == 0) ||
          limit->isNullPointerConstant(ctx, Expr::NPC_ValueDependentIsNotNull))
        continue;
      if (once(b->getOperatorLoc())) {
        diag(b->getOperatorLoc(), "%0 moves by more than one, and once it has stepped over the end this loop goes on: "
                                  "compare with %select{<|>|>=|<=}1")
            << x << (v.step->getOpcode() == BO_SubAssign ? 1 : 0) + (ends == BO_NE ? 0 : 2);
      }
      break;
    }
  }
}

// `a[i] != 0 && i < n`: the element is read before the index is checked.
void SurpriseCheck::askedLate(const BinaryOperator *both, ASTContext &ctx) {
  const auto *less = llvm::dyn_cast<BinaryOperator>(both->getRHS()->IgnoreParenImpCasts());
  while (less && less->getOpcode() == BO_LAnd)
    less = llvm::dyn_cast<BinaryOperator>(less->getLHS()->IgnoreParenImpCasts());
  if (!less || (less->getOpcode() != BO_LT && less->getOpcode() != BO_GT))
    return;
  const Expr *index = less->getOpcode() == BO_LT ? less->getLHS() : less->getRHS();
  const auto *ref = llvm::dyn_cast<DeclRefExpr>(index->IgnoreParenImpCasts());
  const auto *d = ref ? llvm::dyn_cast<VarDecl>(ref->getDecl()) : nullptr;
  if (!d)
    return;
  struct V : RecursiveASTVisitor<V> {
    const ValueDecl *d = nullptr;
    const Expr *found = nullptr;
    bool is(const Expr *e) const {
      const auto *r = llvm::dyn_cast<DeclRefExpr>(e->IgnoreParenImpCasts());
      return r && r->getDecl() == d;
    }
    bool VisitArraySubscriptExpr(ArraySubscriptExpr *a) {
      found = is(a->getIdx()) ? a : found;
      return !found;
    }
    bool VisitCXXOperatorCallExpr(CXXOperatorCallExpr *c) {
      found = c->getOperator() == OO_Subscript && c->getNumArgs() == 2 && is(c->getArg(1)) ? c : found;
      return !found;
    }
  } v;
  v.d = d;
  v.TraverseStmt(const_cast<Expr *>(both->getLHS()));
  if (v.found && !comparedBefore(d, v.found, ctx) && once(v.found->getExprLoc()))
    diag(v.found->getExprLoc(), "%0 is checked only after this element was read: ask for the index first") << d;
}

// A plain char above 127 is negative on most processors, and becomes 0xFFFFFF.. in a larger unsigned type.
void SurpriseCheck::signedCharacter(const CastExpr *cast, ASTContext &ctx) {
  const Expr *from = cast->getSubExpr()->IgnoreParens();
  const QualType to = cast->getType();
  if (from->isValueDependent() || !from->getType().getCanonicalType()->isSpecificBuiltinType(BuiltinType::Char_S) ||
      !to->isUnsignedIntegerType() || ctx.getTypeSize(to) < 32)
    return;
  Expr::EvalResult r;
  if (from->EvaluateAsInt(r, ctx))
    return;
  Ranges ranges(ctx, changes(ctx), cast);
  if (const auto value = ranges.of(from); value && value->lo >= 0)
    return;
  // Written out, it is reported where it is put together with other numbers: `static_cast<unsigned>(p[0]) << 8 | ..`.
  const Expr *whole = cast;
  const auto *hidden = llvm::dyn_cast<ImplicitCastExpr>(cast);
  const bool written = !hidden || hidden->isPartOfExplicitCast();
  bool put = !written;
  for (DynTypedNodeList p = ctx.getParents(*whole); written && !p.empty(); p = ctx.getParents(*whole)) {
    if (const auto *b = p[0].get<BinaryOperator>()) {
      put = b->isShiftOp() || b->isAdditiveOp() || b->isMultiplicativeOp() || b->getOpcode() == BO_Or ||
            b->getOpcode() == BO_Xor;
      break;
    }
    whole = p[0].get<Expr>();
    if (!whole || (!llvm::isa<ParenExpr>(whole) && !llvm::isa<CastExpr>(whole) && !llvm::isa<ConstantExpr>(whole)))
      break;
  }
  if (put && once(cast->getExprLoc()))
    diag(cast->getExprLoc(), "a char above 127 is negative, and becomes a very large %0: convert it to unsigned char "
                             "first")
        << to;
}

void SurpriseCheck::compare(const BinaryOperator *b, ASTContext &ctx) {
  if (!b->isRelationalOp() || b->isValueDependent())
    return;
  oneAnswer(b, ctx);
  // `i <= v.size()`: one too many.
  const bool lessEqual = b->getOpcode() == BO_LE;
  if (lessEqual || b->getOpcode() == BO_GE) {
    const Expr *size = lessEqual ? b->getRHS() : b->getLHS();
    const auto *c = llvm::dyn_cast_or_null<CXXMemberCallExpr>(callOf(size));
    const auto *loop = ctx.getParents(*b).empty() ? nullptr : ctx.getParents(*b)[0].get<ForStmt>();
    if (c && c->getNumArgs() == 0 && loop && loop->getCond() == b && isSize(c)) {
      const ValueDecl *index = namedIn(lessEqual ? b->getLHS() : b->getRHS());
      const ValueDecl *of = namedIn(c);
      if (index && of && subscripts(loop->getBody(), of, index) && !compares(loop->getBody(), of, index) &&
          once(b->getOperatorLoc())) {
        diag(b->getOperatorLoc(), "the loop goes one past the last element of %0: use <") << of;
        return;
      }
    }
  }
  // `len > max - used`: true for no len once used is more than max.
  for (const Expr *side : {b->getLHS(), b->getRHS()}) {
    const auto *d = llvm::dyn_cast_or_null<BinaryOperator>(unsignedDifference(side));
    if (!d)
      continue;
    Ranges ranges(ctx, changes(ctx), d);
    const auto l = ranges.of(d->getLHS());
    const auto r = ranges.of(d->getRHS());
    if (!l || !r || l->lo >= r->hi)
      continue;
    const ValueDecl *less = namedIn(d->getRHS());
    const ValueDecl *more = namedIn(d->getLHS());
    // Something has been checked, and the relation between two variables is not followed further than that.
    if ((less && comparedBefore(less, b, ctx)) || (more && comparedBefore(more, b, ctx)) || (!less && !more))
      continue;
    // `size - at < n` is right where `at` never goes past the size, which a class or a loop often sees to. A limit
    // less something nobody has looked at, and a size that may be 0 less a constant, seldom are.
    Expr::EvalResult v;
    const bool limitLess = less && llvm::isa<VarDecl>(less) && d->getLHS()->EvaluateAsInt(v, ctx) &&
                           l->hi < (ValueRange::Int(1) << (ctx.getTypeSize(d->getType()) - 1));
    const auto *size = llvm::dyn_cast_or_null<CXXMemberCallExpr>(callOf(d->getLHS()));
    const bool sizeLess = size && isSize(size) && more && d->getRHS()->EvaluateAsInt(v, ctx);
    // `for (i = n; i - 1 > last; --i)`: with an n of 0 the loop goes through all numbers there are.
    const auto over = ctx.getParents(*b);
    const auto *down = over.empty() ? nullptr : over[0].get<ForStmt>();
    const auto *step = down && down->getCond() == b ? llvm::dyn_cast_or_null<UnaryOperator>(down->getInc()) : nullptr;
    const bool loopLess = step && step->isDecrementOp() && more && namedIn(step->getSubExpr()) == more &&
                          side == b->getLHS() && (b->getOpcode() == BO_GT || b->getOpcode() == BO_GE) &&
                          d->getRHS()->EvaluateAsInt(v, ctx);
    // `len - 1 - start >= want`: a length that was given, less its header.
    const auto *head = llvm::dyn_cast<BinaryOperator>(d->getLHS()->IgnoreParenImpCasts());
    const auto *given = head && head->getOpcode() == BO_Sub && head->getRHS()->EvaluateAsInt(v, ctx)
                            ? llvm::dyn_cast<DeclRefExpr>(head->getLHS()->IgnoreParenImpCasts())
                            : nullptr;
    const bool headerLess = given && llvm::isa<ParmVarDecl>(given->getDecl()) &&
                            !comparedBefore(given->getDecl(), b, ctx) && less && llvm::isa<VarDecl>(less);
    if (!limitLess && !sizeLess && !loopLess && !headerLess && !strict_)
      continue;
    if (once(d->getOperatorLoc()))
      diag(d->getOperatorLoc(), "the difference wraps if the right side is larger, and the check passes when it should "
                                "not: compare the two first");
  }
}

} // namespace reloco::tidy
