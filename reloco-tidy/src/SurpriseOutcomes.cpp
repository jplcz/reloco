// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// reloco-surprise, rule P10: what happens in the other case. Memory that is not there, a room that is noted down before
// it exists, a length from before the text grew, a step of 0, and lengths that are added up as int. They are what was
// wrong in parsers of XML again and again, and RELOCO_UNSAFE does not hide them.

#include "SurpriseCheck.h"
#include "SurpriseTypes.h"

#include "Ranges.h"

#include "clang/AST/ExprCXX.h"
#include "clang/AST/ParentMapContext.h"
#include "clang/AST/RecursiveASTVisitor.h"

#include <vector>

using namespace clang;

namespace reloco::tidy {
namespace {

using Names = llvm::ArrayRef<llvm::StringRef>;

constexpr llvm::StringRef allocating[] = {"malloc", "calloc",        "realloc", "reallocarray",
                                          "strdup", "aligned_alloc", "strndup"};
constexpr llvm::StringRef touching[] = {"memcpy", "memmove", "memset",  "strcpy",  "strncpy",
                                        "strcat", "sprintf", "strncat", "snprintf"};

const CallExpr *cCall(const Expr *e, Names names) {
  const auto *c = e ? llvm::dyn_cast<CallExpr>(e->IgnoreParenCasts()) : nullptr;
  const FunctionDecl *fd = c ? c->getDirectCallee() : nullptr;
  return fd && !llvm::isa<CXXMethodDecl>(fd) && fd->getDeclName().isIdentifier() &&
                 (fd->isExternC() || fd->isInStdNamespace()) && llvm::is_contained(names, fd->getName())
             ? c
             : nullptr;
}
const VarDecl *localOf(const Expr *e) {
  const auto *d = e ? llvm::dyn_cast<DeclRefExpr>(e->IgnoreParenCasts()) : nullptr;
  const auto *v = d ? llvm::dyn_cast<VarDecl>(d->getDecl()) : nullptr;
  return v && v->hasLocalStorage() ? v : nullptr;
}
const ValueDecl *named(const Expr *e) {
  const auto *d = e ? llvm::dyn_cast<DeclRefExpr>(e->IgnoreParenCasts()) : nullptr;
  return d ? d->getDecl() : nullptr;
}
const Stmt *parentOf(const Stmt *s, ASTContext &ctx) {
  const DynTypedNodeList p = ctx.getParents(*s);
  if (p.empty())
    return nullptr;
  if (const auto *v = p[0].get<VarDecl>()) { // through the DeclStmt
    const DynTypedNodeList d = ctx.getParents(*v);
    return d.empty() ? nullptr : d[0].get<Stmt>();
  }
  return p[0].get<Stmt>();
}
bool contains(const Stmt *all, const Stmt *part, ASTContext &ctx) {
  for (const Stmt *s = part; s; s = parentOf(s, ctx))
    if (s == all)
      return true;
  return false;
}
// Whether what follows @p s is not reached: it ends with a jump.
bool leaves(const Stmt *s) {
  if (!s)
    return false;
  if (const auto *c = llvm::dyn_cast<CompoundStmt>(s))
    return !c->body_empty() && leaves(c->body_back());
  if (const auto *a = llvm::dyn_cast<AttributedStmt>(s))
    return leaves(a->getSubStmt());
  if (const auto *e = llvm::dyn_cast<Expr>(s)) {
    const auto *c = llvm::dyn_cast<CallExpr>(e->IgnoreParenCasts());
    return llvm::isa<CXXThrowExpr>(e->IgnoreParens()) ||
           (c && c->getDirectCallee() && c->getDirectCallee()->isNoReturn());
  }
  return llvm::isa<ReturnStmt, BreakStmt, ContinueStmt, GotoStmt, CoreturnStmt>(s);
}
// Whether @p to, which is written after @p from, can come after it.
bool reaches(const Stmt *from, const Stmt *to, ASTContext &ctx) {
  const Stmt *below = from;
  for (const Stmt *s = parentOf(from, ctx); s; below = s, s = parentOf(s, ctx)) {
    if (const auto *i = llvm::dyn_cast<IfStmt>(s); i && below != i->getCond()) {
      const Stmt *other = below == i->getThen() ? i->getElse() : i->getThen();
      if (other && contains(other, to, ctx))
        return false;
    }
    if (contains(s, to, ctx))
      return true;
    if (leaves(s))
      return false;
  }
  return false;
}

// Where a function refers to a variable, in the order in which it is written.
std::vector<const DeclRefExpr *> mentionsOf(const Stmt *body, const ValueDecl *d) {
  struct V : RecursiveASTVisitor<V> {
    const ValueDecl *d = nullptr;
    std::vector<const DeclRefExpr *> found;
    bool TraverseUnaryExprOrTypeTraitExpr(UnaryExprOrTypeTraitExpr *) { return true; } // `sizeof(*p)` reads nothing
    bool VisitDeclRefExpr(DeclRefExpr *r) {
      if (r->getDecl() == d)
        found.push_back(r);
      return true;
    }
  } v;
  v.d = d;
  v.TraverseStmt(const_cast<Stmt *>(body));
  return v.found;
}
// The first expression around @p e that is no cast and no parenthesis.
const Expr *user(const Expr *e, ASTContext &ctx) {
  const Stmt *s = parentOf(e, ctx);
  while (s && llvm::isa<CastExpr, ParenExpr>(s))
    s = parentOf(s, ctx);
  return llvm::dyn_cast_or_null<Expr>(s);
}
// Whether the memory that the pointer @p p is for is touched here.
bool touches(const DeclRefExpr *p, ASTContext &ctx) {
  const Expr *u = user(p, ctx);
  if (const auto *o = llvm::dyn_cast_or_null<UnaryOperator>(u))
    return o->getOpcode() == UO_Deref;
  if (const auto *a = llvm::dyn_cast_or_null<ArraySubscriptExpr>(u))
    return named(a->getBase()) == p->getDecl();
  if (const auto *m = llvm::dyn_cast_or_null<MemberExpr>(u))
    return m->isArrow();
  const CallExpr *c = cCall(u, touching);
  return c && c->getNumArgs() != 0 && named(c->getArg(0)) == p->getDecl();
}

// A member of something that is there after this function: not of a local object.
const ValueDecl *memberOfOther(const Expr *e) {
  const auto *m = llvm::dyn_cast<MemberExpr>(e->IgnoreParenCasts());
  if (!m || !llvm::isa<FieldDecl>(m->getMemberDecl()))
    return nullptr;
  const Expr *base = m->getBase()->IgnoreParenCasts();
  while (const auto *up = llvm::dyn_cast<MemberExpr>(base)) {
    if (up->isArrow())
      return m->getMemberDecl();
    base = up->getBase()->IgnoreParenCasts();
  }
  const VarDecl *v = localOf(base);
  if (v && !m->isArrow() && !v->getType()->isReferenceType())
    return nullptr;
  return m->getMemberDecl();
}
// What asks for memory: a C function, or a member that is called `allocate` or `reallocate`.
bool isAllocation(const CallExpr *c) {
  if (cCall(c, {"malloc", "calloc", "realloc", "reallocarray", "aligned_alloc"}))
    return true;
  const auto *m = llvm::dyn_cast<CXXMemberCallExpr>(c);
  const CXXMethodDecl *md = m ? m->getMethodDecl() : nullptr;
  return md && md->getDeclName().isIdentifier() &&
         llvm::is_contained({"allocate", "reallocate", "expand_in_place"}, md->getName());
}
bool anyIn(const Stmt *where, llvm::ArrayRef<const Expr *> what, ASTContext &ctx) {
  return llvm::any_of(what, [&](const Expr *e) { return contains(where, e, ctx); });
}

// Whether every way through @p s sets @p d, or leaves.
bool always(const Stmt *s, llvm::ArrayRef<const Expr *> sets, ASTContext &ctx) {
  if (!s)
    return false;
  if (const auto *c = llvm::dyn_cast<CompoundStmt>(s))
    return llvm::any_of(c->body(), [&](const Stmt *one) { return always(one, sets, ctx); });
  if (const auto *i = llvm::dyn_cast<IfStmt>(s))
    return anyIn(i->getCond(), sets, ctx) || (always(i->getThen(), sets, ctx) && always(i->getElse(), sets, ctx));
  if (llvm::isa<Expr, DeclStmt>(s))
    return leaves(s) || anyIn(s, sets, ctx);
  if (llvm::isa<SwitchStmt, ForStmt, WhileStmt, DoStmt, CXXForRangeStmt, CXXTryStmt>(s))
    return anyIn(s, sets, ctx); // not looked at closely: no report
  return leaves(s);
}
// Whether a table of constants has a 0 in it.
bool hasZero(const VarDecl *table, ASTContext &ctx) {
  const auto *array = ctx.getAsConstantArrayType(table->getType());
  const Expr *init = table->getAnyInitializer();
  if (!array || !array->getElementType().isConstQualified() || !init || init->isValueDependent())
    return false;
  const auto *list = llvm::dyn_cast<InitListExpr>(init->IgnoreParenImpCasts());
  if (!list || !array->getElementType()->isIntegerType())
    return false;
  if (array->getSize().ugt(list->getNumInits()))
    return true;
  return llvm::any_of(list->inits(), [&](const Expr *e) {
    Expr::EvalResult r;
    return e->EvaluateAsInt(r, ctx) && r.Val.getInt() == 0;
  });
}
const VarDecl *tableOf(const Expr *e) {
  const auto *a = e ? llvm::dyn_cast<ArraySubscriptExpr>(e->IgnoreParenCasts()) : nullptr;
  return a ? llvm::dyn_cast_or_null<VarDecl>(named(a->getBase())) : nullptr;
}

// The length of a text, made an int.
bool lengthAsInt(const Expr *e) {
  const auto *cast = e ? llvm::dyn_cast<CastExpr>(e->IgnoreParens()) : nullptr;
  if (!cast || !e->getType()->isSignedIntegerType())
    return false;
  const Expr *from = e->IgnoreParenCasts();
  if (cCall(from, {"strlen"}))
    return true;
  const auto *m = llvm::dyn_cast<CXXMemberCallExpr>(from);
  return m && m->getMethodDecl() && m->getMethodDecl()->getDeclName().isIdentifier() &&
         llvm::is_contained({"size", "length"}, m->getMethodDecl()->getName());
}
void summands(const Expr *e, std::vector<const Expr *> &out) {
  for (e = e->IgnoreParenImpCasts();; e = llvm::cast<BinaryOperator>(e)->getLHS()->IgnoreParenImpCasts()) {
    const auto *b = llvm::dyn_cast<BinaryOperator>(e);
    if (!b || b->getOpcode() != BO_Add) {
      out.push_back(e);
      return;
    }
    out.push_back(b->getRHS()->IgnoreParenImpCasts());
  }
}

} // namespace

// What is asked of one function; each is described where it is reported.
void SurpriseCheck::outcomes(const FunctionDecl *fn, ASTContext &ctx) {
  const Stmt *body = fn->getBody();
  if (!body || fn->isDependentContext() || fn->isTemplateInstantiation())
    return;
  struct Found : RecursiveASTVisitor<Found> {
    std::vector<const VarDecl *> locals;
    std::vector<const CallExpr *> calls;
    std::vector<const BinaryOperator *> comparisons;
    std::vector<const BinaryOperator *> steps;
    std::vector<const IfStmt *> ifs;
    bool TraverseLambdaExpr(LambdaExpr *) { return true; } // its body is a function of its own
    bool VisitVarDecl(VarDecl *v) {
      locals.push_back(v);
      return true;
    }
    bool VisitCallExpr(CallExpr *c) {
      calls.push_back(c);
      return true;
    }
    bool VisitBinaryOperator(BinaryOperator *b) {
      if (b->isComparisonOp())
        comparisons.push_back(b);
      if (b->getOpcode() == BO_AddAssign)
        steps.push_back(b);
      return true;
    }
    bool VisitIfStmt(IfStmt *i) {
      ifs.push_back(i);
      return true;
    }
  } found;
  found.TraverseStmt(const_cast<Stmt *>(body));

  for (const VarDecl *v : found.locals) {
    if (const CallExpr *c = cCall(v->getInit(), allocating)) {
      const auto uses = mentionsOf(body, v);
      if (!uses.empty() && touches(uses.front(), ctx) && once(uses.front()->getExprLoc()))
        diag(uses.front()->getExprLoc(), "%0 returns null if there is no memory, and nobody asked %1: compare it first")
            << c->getDirectCallee() << v;
    }
    if (const CallExpr *c = cCall(v->getInit(), {"strlen"}); c && c->getNumArgs() == 1)
      staleLength(v, named(c->getArg(0)), body, found.calls, ctx);
  }
  for (const CallExpr *c : found.calls)
    if (isAllocation(c))
      notedTooEarly(c, body, found.ifs, ctx);
  for (const BinaryOperator *b : found.steps)
    stepOfNone(b, ctx);
  for (const BinaryOperator *b : found.comparisons)
    for (const Expr *side : {b->getLHS(), b->getRHS()}) {
      if (!side->getType()->isSignedIntegerType() || side->isValueDependent())
        continue;
      std::vector<const Expr *> parts;
      summands(side, parts);
      unsigned open = 0;
      const Expr *length = nullptr;
      for (const Expr *p : parts) {
        if (p->isEvaluatable(ctx))
          continue;
        ++open;
        const VarDecl *v = localOf(p);
        if (lengthAsInt(p) || (v && v->getInit() && lengthAsInt(v->getInit()) && changes(ctx).of(body, v).empty() &&
                               !comparedBefore(v, b, ctx)))
          length = p;
      }
      if (parts.size() > 1 && open > 1 && length && once(side->getExprLoc()))
        diag(side->getExprLoc(),
             "lengths are added as %0, and long texts make the sum negative, which is less than any "
             "room: add them as std::size_t, and check that, too")
            << side->getType();
    }
  for (const IfStmt *i : found.ifs) {
    const auto *then = i->getThen();
    if (const auto *all = llvm::dyn_cast<CompoundStmt>(then); all && all->size() == 1)
      then = all->body_front();
    const auto *r = llvm::dyn_cast<ReturnStmt>(then);
    const auto *value =
        r && r->getRetValue() ? llvm::dyn_cast<CXXBoolLiteralExpr>(r->getRetValue()->IgnoreParenImpCasts()) : nullptr;
    const Expr *asked = i->getCond() ? i->getCond()->IgnoreParenImpCasts() : nullptr;
    const auto *no = llvm::dyn_cast_or_null<UnaryOperator>(asked);
    const bool negated = no && no->getOpcode() == UO_LNot;
    static constexpr llvm::StringRef zeroIsGood[] = {"getentropy",     "clock_gettime",  "gettimeofday", "pipe",
                                                     "pthread_create", "socketpair",     "sigaction",    "bind",
                                                     "listen",         "posix_memalign", "connect",      "setsockopt"};
    const CallExpr *c = cCall(negated ? no->getSubExpr() : asked, zeroIsGood);
    if (c && value && value->getValue() != negated && once(c->getExprLoc()))
      diag(c->getExprLoc(), "%0 returns 0 if it did what it should, so that this says the opposite: compare it with 0")
          << c->getDirectCallee();
  }
}

// `n = strlen(b); strcat(b, x); if (size - n < ..)`: there is less room than that by now.
void SurpriseCheck::staleLength(const VarDecl *length, const ValueDecl *text, const Stmt *body,
                                llvm::ArrayRef<const CallExpr *> calls, ASTContext &ctx) {
  if (!text)
    return;
  for (const DeclRefExpr *use : mentionsOf(body, length)) {
    const auto *b = llvm::dyn_cast_or_null<BinaryOperator>(user(use, ctx));
    const bool room = b && (b->isComparisonOp() || (b->getOpcode() == BO_Sub && named(b->getRHS()) == length));
    if (!room)
      continue;
    for (const CallExpr *c : calls) {
      if (!cCall(c, {"strcat", "strncat", "strcpy"}) || c->getNumArgs() == 0 || named(c->getArg(0)) != text ||
          !(c->getExprLoc() < use->getExprLoc()) || !reaches(c, use, ctx))
        continue;
      const bool again = llvm::any_of(changes(ctx).of(body, length), [&](const Expr *e) {
        return c->getExprLoc() < e->getExprLoc() && e->getExprLoc() < use->getExprLoc();
      });
      if (!again && once(use->getExprLoc()))
        diag(use->getExprLoc(), "%0 is the length that %1 had before %2 made it longer: there is less room than this "
                                "says, so ask for the length again")
            << length << text << c->getDirectCallee();
    }
  }
}

// `size *= 2; p = realloc(all, size); if (!p) return;`: the object says that it has room, and has none.
void SurpriseCheck::notedTooEarly(const CallExpr *allocation, const Stmt *body, llvm::ArrayRef<const IfStmt *> ifs,
                                  ASTContext &ctx) {
  struct Members : RecursiveASTVisitor<Members> {
    std::vector<const MemberExpr *> found;
    bool VisitMemberExpr(MemberExpr *m) {
      found.push_back(m);
      return true;
    }
  } members;
  for (const Expr *a : allocation->arguments())
    if (a->getType()->isIntegerType())
      members.TraverseStmt(const_cast<Expr *>(a));
  // Where the result goes, which is asked afterwards.
  const Stmt *holder = parentOf(allocation, ctx);
  while (holder && llvm::isa<CastExpr, ParenExpr, ExprWithCleanups, MaterializeTemporaryExpr, CXXConstructExpr>(holder))
    holder = parentOf(holder, ctx);
  const ValueDecl *result = nullptr;
  if (const auto *d = llvm::dyn_cast_or_null<DeclStmt>(holder); d && d->isSingleDecl())
    result = llvm::dyn_cast<VarDecl>(d->getSingleDecl());
  else if (const auto *b = llvm::dyn_cast_or_null<BinaryOperator>(holder); b && b->getOpcode() == BO_Assign)
    result = named(b->getLHS());
  if (!result)
    return;
  for (const MemberExpr *m : members.found) {
    const ValueDecl *field = memberOfOther(m);
    if (!field)
      continue;
    const auto &sets = changes(ctx).of(body, field);
    const Expr *before = nullptr;
    for (const Expr *e : sets)
      if (e->getExprLoc() < allocation->getEndLoc() && (contains(allocation, e, ctx) || reaches(e, allocation, ctx)))
        before = e;
    if (!before)
      continue;
    for (const IfStmt *i : ifs) {
      if (!(allocation->getExprLoc() < i->getIfLoc()) || !i->getCond() || !mentions(i->getCond(), result))
        continue;
      // The branch for no memory: `if (!p)`, `if (p == nullptr)`.
      const Expr *cond = i->getCond()->IgnoreParenImpCasts();
      const auto *no = llvm::dyn_cast<UnaryOperator>(cond);
      const auto *same = llvm::dyn_cast<BinaryOperator>(cond);
      const auto *op = llvm::dyn_cast<CXXOperatorCallExpr>(cond);
      const bool failed = (no && no->getOpcode() == UO_LNot) || (same && same->getOpcode() == BO_EQ) ||
                          (op && op->getOperator() == OO_Exclaim);
      if (failed && leaves(i->getThen()) && !anyIn(i->getThen(), sets, ctx) && once(before->getExprLoc()))
        diag(before->getExprLoc(), "%0 is changed before the memory is there, and stays so if there is none: whoever "
                                   "uses the object again writes past the end. Set it after the allocation")
            << field;
      break;
    }
  }
}

// `while (at < size) at += length_of[text[at]]`, with a 0 among the lengths.
void SurpriseCheck::stepOfNone(const BinaryOperator *step, ASTContext &ctx) {
  const VarDecl *at = localOf(step->getLHS());
  if (!at || step->isValueDependent())
    return;
  const Stmt *loop = parentOf(step, ctx);
  while (loop && !llvm::isa<WhileStmt, ForStmt, DoStmt, CXXForRangeStmt>(loop))
    loop = parentOf(loop, ctx);
  const auto *w = llvm::dyn_cast_or_null<WhileStmt>(loop);
  const auto *f = llvm::dyn_cast_or_null<ForStmt>(loop);
  const Expr *cond = w ? w->getCond() : f ? f->getCond() : nullptr;
  const Stmt *inside = w ? w->getBody() : f ? f->getBody() : nullptr;
  if (!cond || !mentions(cond, at) || changes(ctx).of(loop, at).size() != 1)
    return;
  const Expr *by = step->getRHS();
  const VarDecl *local = localOf(by);
  const VarDecl *table = tableOf(local ? local->getInit() : by);
  bool none = table && hasZero(table, ctx);
  if (local) {
    if (comparedBefore(local, step, ctx) || !contains(inside, step, ctx))
      return;
    const auto &sets = changes(ctx).of(loop, local);
    if (none)
      none = sets.empty();
    else if (const Expr *init = local->getInit(); init && !init->isValueDependent() && !sets.empty()) {
      // `step = 0`, and no case for the bytes that nobody thought of
      Expr::EvalResult r;
      const DynTypedNodeList p = ctx.getParents(*local);
      const auto *d = p.empty() ? nullptr : p[0].get<DeclStmt>();
      none = d && parentOf(d, ctx) == inside && init->EvaluateAsInt(r, ctx) && r.Val.getInt() == 0 &&
             !always(inside, sets, ctx);
    }
  }
  if (none && once(step->getExprLoc()))
    diag(step->getExprLoc(), "this step may be 0, and the loop then never ends: %0 has to move on, also for input that "
                             "is wrong")
        << at;
}

} // namespace reloco::tidy
