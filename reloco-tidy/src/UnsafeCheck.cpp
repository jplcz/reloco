// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "UnsafeCheck.h"

#include "BoundedCalls.h"

#include "FactDb.h"

#include "Facts.h"
#include "SendSync.h"
#include "StaticString.h"
#include "StaticValue.h"

#include "clang/AST/RecursiveASTVisitor.h"
#include "clang/ASTMatchers/ASTMatchFinder.h"
#include "clang/Lex/Preprocessor.h"

#include "llvm/ADT/DenseMap.h"

#include <cstdint>
#include <optional>
#include <utility>

using namespace clang;
using namespace clang::ast_matchers;

namespace reloco::tidy {

namespace {

const internal::VariadicDynCastAllOfMatcher<Stmt, AttributedStmt>
    attributedStmt; // NOLINT(readability-identifier-naming)

// The C allocator, by its C names.
// A compile-time constant, if the expression is one.
std::optional<std::int64_t> constant(const Expr *e, const ASTContext &ctx) {
  Expr::EvalResult r;
  if (e->isValueDependent() || !e->EvaluateAsInt(r, ctx))
    return std::nullopt;
  return r.Val.getInt().getExtValue();
}

// An array the code names directly, so it is alive where it is used: a variable, a reference to an array (which the
// borrow check keeps alive), or a member reached through `.`, `this` or other such arrays. Its constant size, or
// nothing when either its size or its life is not known.
std::optional<std::int64_t> livingArray(const Expr *e, const ASTContext &ctx) {
  e = e->IgnoreParens();
  if (const auto *ic = llvm::dyn_cast<ImplicitCastExpr>(e); ic && ic->getCastKind() == CK_ArrayToPointerDecay)
    e = ic->getSubExpr()->IgnoreParens();
  else if (!e->getType()->isArrayType())
    return std::nullopt;
  const ConstantArrayType *at = ctx.getAsConstantArrayType(e->getType());
  if (!at)
    return std::nullopt;
  for (const Expr *b = e;;) {
    b = b->IgnoreParenNoopCasts(ctx);
    if (llvm::isa<DeclRefExpr, CXXThisExpr>(b))
      break;
    if (const auto *m = llvm::dyn_cast<MemberExpr>(b)) {
      if (m->isArrow() && !llvm::isa<CXXThisExpr>(m->getBase()->IgnoreParenImpCasts()))
        return std::nullopt; // through a raw pointer: nothing shows what it points to is alive
      b = m->getBase();
      continue;
    }
    if (const auto *s = llvm::dyn_cast<ArraySubscriptExpr>(b)) { // a row of a nested array: checked on its own
      const auto *ic = llvm::dyn_cast<ImplicitCastExpr>(s->getBase()->IgnoreParens());
      if (!ic || ic->getCastKind() != CK_ArrayToPointerDecay)
        return std::nullopt;
      b = ic->getSubExpr();
      continue;
    }
    return std::nullopt;
  }
  return static_cast<std::int64_t>(at->getZExtSize());
}

// A pointer into a living array at a constant offset (`a`, `a + 2`, `2 + a`, `a + 3 - 1`): the array's size and the
// offset, both known at compile time.
std::optional<std::pair<std::int64_t, std::int64_t>> provenOffset(const Expr *e, const ASTContext &ctx) {
  e = e->IgnoreParens();
  if (std::optional<std::int64_t> n = livingArray(e, ctx))
    return std::make_pair(*n, std::int64_t{0});
  const auto *bo = llvm::dyn_cast<BinaryOperator>(e);
  if (!bo || !bo->getType()->isPointerType() || (bo->getOpcode() != BO_Add && bo->getOpcode() != BO_Sub))
    return std::nullopt;
  const Expr *ptr = bo->getLHS();
  const Expr *num = bo->getRHS();
  if (!ptr->getType()->isPointerType()) {
    if (bo->getOpcode() == BO_Sub)
      return std::nullopt;
    std::swap(ptr, num);
  }
  std::optional<std::pair<std::int64_t, std::int64_t>> base = provenOffset(ptr, ctx);
  std::optional<std::int64_t> k = constant(num, ctx);
  if (!base || !k)
    return std::nullopt;
  const std::int64_t off = bo->getOpcode() == BO_Add ? base->second + *k : base->second - *k;
  if (off < 0 || off > base->first) // beyond one past the end, even forming the pointer is undefined
    return std::nullopt;
  return std::make_pair(base->first, off);
}

// A pointer the compiler proves points at an element of a living array.
bool provenElement(const Expr *ptr, const ASTContext &ctx) {
  std::optional<std::pair<std::int64_t, std::int64_t>> p = provenOffset(ptr, ctx);
  return p && p->second < p->first;
}

// A subscript the language does not bound: through a pointer, or into an array with an index not known to fit.
bool uncheckedSubscript(const ArraySubscriptExpr *as, const ASTContext &ctx) {
  // In a template, `c[i]` on a dependent class type is an operator[] call in every instantiation.
  // Both sides are asked: which one clang takes for the base depends on the other one being an integer, which an index
  // of a class type (typed_index) is not.
  const auto isIndexed = [](const Expr *e) {
    const QualType t = e->IgnoreParenImpCasts()->getType();
    return t->isPointerType() || t->isArrayType();
  };
  const auto isDependent = [](const Expr *e) { return e->IgnoreParenImpCasts()->getType()->isDependentType(); };
  if ((isDependent(as->getLHS()) || isDependent(as->getRHS())) && !isIndexed(as->getLHS()) && !isIndexed(as->getRHS()))
    return false;
  // An array, decayed to a pointer, or still an array where a template does not spell the decay.
  const Expr *base = as->getBase()->IgnoreParens();
  const auto *decay = llvm::dyn_cast<ImplicitCastExpr>(base);
  if (decay && decay->getCastKind() == CK_ArrayToPointerDecay) {
    base = decay->getSubExpr();
  } else if (!base->getType()->isArrayType()) {
    // `(a + 1)[1]`: a pointer into a living array at a constant offset, and a constant index.
    std::optional<std::pair<std::int64_t, std::int64_t>> p = provenOffset(base, ctx);
    std::optional<std::int64_t> i = constant(as->getIdx(), ctx);
    return !(p && i && p->second + *i >= 0 && p->second + *i < p->first);
  }
  const auto *at = ctx.getAsConstantArrayType(base->getType());
  if (!at)
    return true;
  Expr::EvalResult r;
  if (as->getIdx()->isValueDependent() || !as->getIdx()->EvaluateAsInt(r, ctx))
    return true;
  const llvm::APSInt &i = r.Val.getInt();
  return i.isNegative() || i.getZExtValue() >= at->getZExtSize();
}

// Code that never runs as written: an unevaluated operand (sizeof, decltype, noexcept, a type), or code the compiler
// generates (a defaulted copy of an array member, an implicit special member).
bool notRunAsWritten(const Stmt *s, ASTContext &ctx) {
  if (const auto *as = llvm::dyn_cast<ArraySubscriptExpr>(s); as && llvm::isa<ArrayInitIndexExpr>(as->getIdx()))
    return true;
  DynTypedNodeList parents = ctx.getParents(*s);
  const Stmt *child = s;
  while (!parents.empty()) {
    const DynTypedNode &p = parents[0];
    if (const auto *ps = p.get<Stmt>()) {
      if (llvm::isa<UnaryExprOrTypeTraitExpr, CXXNoexceptExpr, ArrayInitLoopExpr>(ps))
        return true;
      // A coroutine's frame allocation, parameter copies, initial and final suspends are the compiler's, as a
      // Rust async fn's state machine is: only the body is code as written.
      if (const auto *cb = llvm::dyn_cast<CoroutineBodyStmt>(ps); cb && child != cb->getBody())
        return true;
      child = ps;
      if (const auto *ti = llvm::dyn_cast<CXXTypeidExpr>(ps); ti && !ti->isPotentiallyEvaluated())
        return true;
      parents = ctx.getParents(*ps);
      continue;
    }
    if (const auto *d = p.get<Decl>()) {
      // A range-for's hidden `__range` variable is initialized with the range as written (`for (x : items)`).
      if (const auto *vd = llvm::dyn_cast<VarDecl>(d); vd && vd->isImplicit())
        if (DynTypedNodeList up = ctx.getParents(*vd); !up.empty())
          if (const auto *ds = up[0].get<DeclStmt>())
            if (DynTypedNodeList up2 = ctx.getParents(*ds); !up2.empty())
              if (const auto *fr = up2[0].get<CXXForRangeStmt>(); fr && fr->getRangeStmt() == ds)
                return false;
      if (d->isImplicit())
        return true;
      if (const auto *fd = llvm::dyn_cast<FunctionDecl>(d); fd && fd->isDefaulted())
        return true;
      return false;
    }
    return true; // inside a type: decltype, a template argument
  }
  return false;
}

// A range-for's own steps over its iterator (`*__begin`, `++__begin`, `__begin != __end`): the loop, not the
// code, walks the range, as a Rust `for` walks a slice iterator.
bool rangeForStep(const Stmt *s, ASTContext &ctx) {
  const Stmt *child = s;
  DynTypedNodeList parents = ctx.getParents(*s);
  while (!parents.empty()) {
    const Stmt *p = parents[0].get<Stmt>();
    if (!p) {
      if (const auto *vd = parents[0].get<VarDecl>()) { // the loop variable's initializer: `auto x = *__begin`
        DynTypedNodeList up = ctx.getParents(*vd);
        if (!up.empty())
          if (const auto *ds = up[0].get<DeclStmt>()) {
            DynTypedNodeList up2 = ctx.getParents(*ds);
            if (!up2.empty())
              if (const auto *fr = up2[0].get<CXXForRangeStmt>())
                return fr->getLoopVarStmt() == ds;
          }
      }
      return false;
    }
    if (const auto *fr = llvm::dyn_cast<CXXForRangeStmt>(p))
      return child == fr->getInc() || child == fr->getCond();
    child = p;
    parents = ctx.getParents(*p);
  }
  return false;
}

// A raw object pointer (not `this`, not a function pointer): what Rust calls *const T / *mut T.
bool rawObjectPointer(const Expr *e) {
  const QualType t = e->IgnoreParenImpCasts()->getType();
  if (!t->isPointerType() || t->isFunctionPointerType())
    return false;
  e = e->IgnoreParenImpCasts();
  if (llvm::isa<CXXThisExpr>(e))
    return false;
  // `owner->member`: the class's operator-> hands out its own object, as Rust's Deref does.
  if (const auto *op = llvm::dyn_cast<CXXOperatorCallExpr>(e); op && op->getOperator() == OO_Arrow)
    return false;
  return true;
}

// The expression, a place, is written: assigned, incremented, changed by a non-const member call, or handed out as a
// mutable reference or pointer.
bool writtenPlace(const Expr *e, ASTContext &ctx) {
  const Stmt *child = e;
  DynTypedNodeList parents = ctx.getParents(*e);
  while (!parents.empty()) {
    const Stmt *p = parents[0].get<Stmt>();
    if (!p) {
      if (const auto *vd = parents[0].get<VarDecl>()) // `T *&r = s.p;`
        return vd->getType()->isLValueReferenceType() && !vd->getType().getNonReferenceType().isConstQualified();
      return false;
    }
    if (llvm::isa<ParenExpr>(p) ||
        (llvm::isa<ImplicitCastExpr>(p) && llvm::cast<ImplicitCastExpr>(p)->getCastKind() == CK_NoOp)) {
      child = p;
      parents = ctx.getParents(*p);
      continue;
    }
    if (const auto *as = llvm::dyn_cast<ArraySubscriptExpr>(p); as && as->getBase()->IgnoreParenImpCasts() == child) {
      child = p; // an element of a public array is the field too
      parents = ctx.getParents(*p);
      continue;
    }
    if (const auto *bo = llvm::dyn_cast<BinaryOperator>(p))
      return bo->isAssignmentOp() && bo->getLHS()->IgnoreParens() == child;
    if (const auto *uo = llvm::dyn_cast<UnaryOperator>(p)) {
      if (uo->isIncrementDecrementOp())
        return true;
      return uo->getOpcode() == UO_AddrOf && !uo->getType()->getPointeeType().isConstQualified();
    }
    if (const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(p)) {
      const CXXMethodDecl *md = mc->getMethodDecl();
      return mc->getImplicitObjectArgument()->IgnoreParenImpCasts() == child && md && !md->isConst() &&
             !llvm::isa<CXXDestructorDecl>(md);
    }
    if (const auto *oc = llvm::dyn_cast<CXXOperatorCallExpr>(p)) {
      if (const auto *md = llvm::dyn_cast_or_null<CXXMethodDecl>(oc->getDirectCallee()))
        if (oc->getNumArgs() > 0 && oc->getArg(0)->IgnoreParenImpCasts() == child)
          return !md->isConst();
    }
    // An argument bound to a non-const lvalue reference parameter, or a returned non-const reference.
    auto mutableRef = [](QualType t) {
      return t->isLValueReferenceType() && !t.getNonReferenceType().isConstQualified();
    };
    if (const auto *c = llvm::dyn_cast<CallExpr>(p)) {
      if (const FunctionDecl *fd = c->getDirectCallee())
        for (unsigned i = 0; i < c->getNumArgs() && i < fd->getNumParams(); ++i)
          if (c->getArg(i)->IgnoreParens() == child)
            return mutableRef(fd->getParamDecl(i)->getType());
      return false;
    }
    if (const auto *ce = llvm::dyn_cast<CXXConstructExpr>(p)) {
      const CXXConstructorDecl *cd = ce->getConstructor();
      for (unsigned i = 0; i < ce->getNumArgs() && i < cd->getNumParams(); ++i)
        if (ce->getArg(i)->IgnoreParens() == child)
          return mutableRef(cd->getParamDecl(i)->getType());
      return false;
    }
    if (llvm::isa<ReturnStmt>(p)) {
      for (DynTypedNodeList up = ctx.getParents(*p); !up.empty();) {
        if (const auto *fd = up[0].get<FunctionDecl>())
          return mutableRef(fd->getReturnType());
        if (const auto *st = up[0].get<Stmt>())
          up = ctx.getParents(*st);
        else
          break;
      }
      return false;
    }
    return false;
  }
  return false;
}

// `d` is written in the class `rd` (or a class nested in it): its own members may keep its invariants.
bool insideClass(const Decl *d, const RecordDecl *rd) {
  if (!d)
    return false;
  // A member of an anonymous union or struct belongs to the class that holds it.
  while (rd->isAnonymousStructOrUnion())
    if (const auto *outer = llvm::dyn_cast<RecordDecl>(rd->getParent()))
      rd = outer;
    else
      break;
  const auto *target = llvm::dyn_cast<CXXRecordDecl>(rd);
  auto same = [&](const DeclContext *dc) {
    const auto *r = llvm::dyn_cast<CXXRecordDecl>(dc);
    if (!r || !target)
      return dc == rd;
    if (r->getCanonicalDecl() == target->getCanonicalDecl())
      return true;
    const CXXRecordDecl *a = r->getTemplateInstantiationPattern();
    const CXXRecordDecl *b = target->getTemplateInstantiationPattern();
    return (a ? a : r)->getCanonicalDecl() == (b ? b : target)->getCanonicalDecl();
  };
  for (const DeclContext *dc = llvm::isa<DeclContext>(d) ? llvm::cast<DeclContext>(d) : d->getLexicalDeclContext(); dc;
       dc = dc->getLexicalParent())
    if (same(dc))
      return true;
  if (const auto *fd = llvm::dyn_cast<FunctionDecl>(d))
    if (const FunctionDecl *pattern = fd->getTemplateInstantiationPattern())
      return insideClass(pattern, rd);
  return false;
}

// A cast that makes memory visible as another type than the one it holds, or writable through a const view: Rust's
// transmute and pointer-to-reference casts. dynamic_cast checks and std::bit_cast copies; both stay safe, as does
// turning a pointer into an integer or into `void *`.
bool aliasingCast(const ExplicitCastExpr *c) {
  if (llvm::isa<CXXDynamicCastExpr>(c))
    return false;
  if (llvm::isa<CXXConstCastExpr>(c))
    return true;
  const QualType to = c->getType();
  const QualType from = c->getSubExpr()->getType();
  if (to->isDependentType() || from->isDependentType()) {
    // A template pattern: report what holds for every instantiation, so a template nothing instantiates is still
    // checked. A cast from `void *` to a pointer whose pointee is not `void` aliases whatever the arguments are.
    if (from->isDependentType() || !from->isPointerType() || !from->getPointeeType()->isVoidType())
      return false;
    if (!to->isPointerType())
      return false;
    const QualType pointee = to->getPointeeType();
    return !pointee->isVoidType();
  }
  // A pointer made from an address and back (Rust: `addr as *const T`, `ptr as usize`) aliases nothing until it is
  // dereferenced, which is unsafe on its own.
  if (llvm::isa<CXXReinterpretCastExpr>(c))
    return c->getCastKind() != CK_PointerToIntegral && c->getCastKind() != CK_IntegralToPointer &&
           c->getCastKind() != CK_NoOp;
  for (const Expr *e = c; e;) {
    const auto *ce = llvm::dyn_cast<CastExpr>(e);
    if (!ce)
      break;
    switch (ce->getCastKind()) {
    case CK_BaseToDerived:
    case CK_BaseToDerivedMemberPointer:
    case CK_LValueBitCast:
    case CK_LValueToRValueBitCast:
    case CK_ReinterpretMemberPointer:
      return true;
    case CK_BitCast: {
      const QualType t = ce->getType();
      if (t->isPointerType() && !t->getPointeeType()->isVoidType())
        return true;
      break;
    }
    default:
      break;
    }
    if (e != c && !llvm::isa<ImplicitCastExpr>(e))
      break;
    e = ce->getSubExpr();
    if (!llvm::isa<ImplicitCastExpr>(e))
      break;
  }
  return false;
}

// A C-style or functional cast that writes through what was const: what const_cast does, unsaid.
bool castsAwayConst(const ExplicitCastExpr *c, const ASTContext &ctx) {
  if (!llvm::isa<CStyleCastExpr, CXXFunctionalCastExpr>(c))
    return false;
  QualType a = c->getSubExpr()->IgnoreImpCasts()->getType();
  QualType b = c->getType();
  if (a->isDependentType() || b->isDependentType())
    return false;
  if (b->isReferenceType()) {
    b = b.getNonReferenceType();
  } else if (a->isPointerType() && b->isPointerType()) {
    a = a->getPointeeType();
    b = b->getPointeeType();
  } else {
    return false;
  }
  return !b.isAtLeastAsQualifiedAs(a, ctx);
}

// A variable every thread and caller shares, open to writes: Rust's `static mut`. Constants, thread_local
// variables, atomics, the standard synchronization types and classes declared RELOCO_SYNC are safe to share.
bool syncType(QualType t, const ASTContext &ctx, SendSync &traits, int depth = 0) {
  t = t.getNonReferenceType();
  // A const part changes only through interior mutability, so it is as safe to share as its type is Sync (an array
  // of const elements too: its canonical type carries their const).
  if (!t->isDependentType() && t.isConstant(ctx))
    return traits.holds(SendSync::sync, t);
  // A primitive that synchronizes itself (a pthread mutex, std::atomic), as the mutable-field check accepts it.
  if (SendSync::selfSynchronizing(t))
    return true;
  const auto *rd = t->getBaseElementTypeUnsafe()->getAsCXXRecordDecl();
  if (!rd)
    return false;
  // A class built only of such parts (an array of atomics) changes only through them, as a Rust `static` whose
  // type is Sync: none of it can be written plainly, and assigning it whole assigns each part. A `mutable` part is
  // one too when its own type is Sync (`mutable std::atomic<bool>` is Rust's `AtomicBool` field); any other mutable
  // part fails on its type.
  if (const CXXRecordDecl *def = rd->getDefinition(); def && !def->isUnion() && depth < 8 && !def->fields().empty()) {
    bool parts = true;
    for (const CXXBaseSpecifier &b : def->bases())
      parts = parts && syncType(b.getType(), ctx, traits, depth + 1);
    for (const FieldDecl *f : def->fields())
      parts = parts && syncType(f->getType(), ctx, traits, depth + 1);
    if (parts)
      return true;
  }
  for (const Attr *a : rd->attrs())
    if (const auto *an = llvm::dyn_cast<AnnotateAttr>(a); an && an->getAnnotation() == "reloco_sync")
      return true;
  if (const auto *pattern = rd->getTemplateInstantiationPattern())
    for (const Attr *a : pattern->attrs())
      if (const auto *an = llvm::dyn_cast<AnnotateAttr>(a); an && an->getAnnotation() == "reloco_sync")
        return true;
  return FactDb::get().hasTrait(rd, "sync_primitive"); // std.rfacts: atomics, mutexes, condition variables, ...
}

// A global its uses may not reach without unsafe code. A `const` one is a Rust `static`, sound to share when its type
// is Sync; a non-const one is a `static mut` unless it changes only through synchronized parts (syncType).
bool mutableGlobal(const VarDecl *vd, SendSync &traits) {
  if (!vd->hasGlobalStorage() || vd->getTLSKind() != VarDecl::TLS_None || vd->isConstexpr())
    return false;
  const QualType t = vd->getType().getNonReferenceType();
  // In a template's pattern the type is not known yet: each instantiation is checked with its own (Rust checks a
  // generic static's type against its bounds; C++ has none to check against).
  if (t->isDependentType())
    return false;
  return !syncType(t, vd->getASTContext(), traits);
}

// The global's use makes a reference to it (Rust 2024's `static_mut_refs`: `&X`, `&mut X`, a method call's
// autoref), rather than reading, writing or taking the address of a place: a member call or class operator on it, a
// reference bound to it (a variable, a parameter, a return, a range-for), a copy that is not a trivial one.
bool referenceToGlobal(const DeclRefExpr *g, ASTContext &ctx) {
  // A `const T &` argument of a trivially copyable type, to a call whose result is a value, lives for that call
  // and only reads: in effect a copy, as Rust's `NOW + period` copies a `Copy` value (a relaxation of
  // `static_mut_refs`, which C++ operators taking `const T &` would otherwise trip on every read). A result that is
  // a reference or a pointer could carry the reference out (`std::max(X, 3)`), so it is not one.
  auto byValue = [](const FunctionDecl *fd) {
    const QualType r = fd->getReturnType();
    return !r->isReferenceType() && !r->isPointerType();
  };
  auto readOnly = [&](QualType param) {
    const QualType pointee = param.getNonReferenceType();
    return param->isLValueReferenceType() && pointee.isConstQualified() && pointee.isTriviallyCopyableType(ctx);
  };
  const Stmt *child = g;
  for (DynTypedNodeList ps = ctx.getParents(*g); !ps.empty(); ps = ctx.getParents(ps[0])) {
    if (const auto *vd = ps[0].get<VarDecl>())
      return vd->getType()->isReferenceType(); // `T &r = X`, `const T &r = X`; `T y = X` copies (casts above)
    const Stmt *p = ps[0].get<Stmt>();
    if (!p)
      return false;
    if (llvm::isa<ParenExpr>(p) || llvm::isa<ArraySubscriptExpr>(p)) { // `X[i]` of an array: still a place
      if (const auto *as = llvm::dyn_cast<ArraySubscriptExpr>(p);
          as && as->getBase()->IgnoreParenImpCasts() != g && as->getBase() != child)
        return false; // X is the index
      child = p;
      continue;
    }
    if (const auto *ic = llvm::dyn_cast<ImplicitCastExpr>(p)) {
      switch (ic->getCastKind()) {
      case CK_NoOp:
      case CK_DerivedToBase:
      case CK_UncheckedDerivedToBase:
        child = p;
        continue;
      case CK_ArrayToPointerDecay: // a raw pointer to the array (`&raw`), safe until used
        if (const auto *as = ctx.getParents(*p).empty() ? nullptr : ctx.getParents(*p)[0].get<ArraySubscriptExpr>()) {
          child = as;
          continue; // `X[i]`: a place in the array
        }
        return false;
      default:
        return false; // a read of its value
      }
    }
    if (const auto *m = llvm::dyn_cast<MemberExpr>(p)) {
      if (m->isArrow())
        return false; // X is a pointer: its value is read
      if (llvm::isa<CXXMethodDecl>(m->getMemberDecl()))
        return true; // `X.f()`: autoref
      child = p;     // `X.field`: still a place
      continue;
    }
    if (const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(p))
      return mc->getImplicitObjectArgument() && mc->getImplicitObjectArgument()->IgnoreParens() == child;
    if (const auto *oc = llvm::dyn_cast<CXXOperatorCallExpr>(p)) {
      // `X = v` as a whole is an assignment to the place (Rust's `X = v`); every other operator borrows it, unless
      // it only reads a trivially copyable operand.
      if (oc->getOperator() == OO_Equal && oc->getNumArgs() == 2 && oc->getArg(0)->IgnoreParens() == child)
        return false;
      const auto *fd = llvm::dyn_cast_or_null<FunctionDecl>(oc->getCalleeDecl());
      if (!fd)
        return true;
      const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd);
      for (unsigned i = 0; i < oc->getNumArgs(); ++i) {
        if (oc->getArg(i)->IgnoreParens() != child)
          continue;
        if (!byValue(fd))
          return true;
        if (md && !md->isStatic() && i == 0) // the object of a member operator: `this`, a const one only reads
          return !(md->isConst() && oc->getArg(0)->getType().isTriviallyCopyableType(ctx));
        const unsigned param = md && !md->isStatic() ? i - 1 : i;
        return param >= fd->getNumParams() || !readOnly(fd->getParamDecl(param)->getType());
      }
      return true;
    }
    if (const auto *ce = llvm::dyn_cast<CXXConstructExpr>(p)) {
      const CXXConstructorDecl *ctor = ce->getConstructor();
      return !(ctor && ctor->isCopyOrMoveConstructor() && ctor->isTrivial()); // a trivial copy is Rust's Copy
    }
    if (const auto *c = llvm::dyn_cast<CallExpr>(p)) {
      const FunctionDecl *fd = c->getDirectCallee();
      for (unsigned i = 0; fd && i < c->getNumArgs() && i < fd->getNumParams(); ++i)
        if (c->getArg(i)->IgnoreParens() == child)
          return fd->getParamDecl(i)->getType()->isReferenceType() &&
                 !(byValue(fd) && readOnly(fd->getParamDecl(i)->getType()));
      return false;
    }
    if (const auto *r = llvm::dyn_cast<ReturnStmt>(p)) {
      for (DynTypedNodeList up = ctx.getParents(*r); !up.empty(); up = ctx.getParents(up[0]))
        if (const auto *fd = up[0].get<FunctionDecl>())
          return fd->getReturnType()->isReferenceType();
      return false;
    }
    if (llvm::isa<CXXForRangeStmt>(p))
      return true;
    return false; // `X = v`, `++X`, `X += v`, `&X`: the place itself
  }
  return false;
}

// A read of a union member: nothing records which member is alive. Assigning a member (with the built-in `=`) and
// taking its address are safe, as in Rust.
bool unionRead(const MemberExpr *m, ASTContext &ctx) {
  const auto *fd = llvm::dyn_cast<FieldDecl>(m->getMemberDecl());
  // A member of an anonymous union is reached through an unnamed field for the union: only the member's own access
  // counts.
  if (!fd || !fd->getParent()->isUnion() || fd->isAnonymousStructOrUnion())
    return false;
  DynTypedNodeList parents = ctx.getParents(*m);
  const Stmt *child = m;
  while (!parents.empty()) {
    const Stmt *p = parents[0].get<Stmt>();
    if (!p)
      return true;
    if (llvm::isa<ParenExpr>(p)) {
      child = p;
      parents = ctx.getParents(*p);
      continue;
    }
    if (const auto *bo = llvm::dyn_cast<BinaryOperator>(p))
      return !(bo->getOpcode() == BO_Assign && bo->getLHS()->IgnoreParens() == child && !fd->getType()->isRecordType());
    if (const auto *uo = llvm::dyn_cast<UnaryOperator>(p))
      return uo->getOpcode() != UO_AddrOf;
    return true;
  }
  return true;
}

// An argument a raw-pointer parameter may take safely: a string literal (static and terminated), null, or the
// parameter's default.
bool safePointerArgument(const Expr *e, const ASTContext &ctx) {
  if (llvm::isa<CXXDefaultArgExpr>(e))
    return true;
  e = e->IgnoreParenImpCasts();
  return llvm::isa<StringLiteral>(e) ||
         e->isNullPointerConstant(const_cast<ASTContext &>(ctx), Expr::NPC_ValueDependentIsNotNull);
}

// The length passed along with the pointer parameter @p i, if there is one: `string_view(p, n)`, `s.assign(p, n)`. The
// position that a search starts at is none.
const Expr *lengthWith(const FunctionDecl *fd, llvm::ArrayRef<const Expr *> args, unsigned i) {
  unsigned at = i + 1;
  const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd);
  if (md && !md->isStatic() && md->getDeclName().isIdentifier() &&
      (md->getName().starts_with("find") || md->getName() == "rfind"))
    ++at;
  if (at >= fd->getNumParams() || at >= args.size() || llvm::isa<CXXDefaultArgExpr>(args[at]))
    return nullptr;
  const QualType t = fd->getParamDecl(at)->getType();
  return t->isIntegerType() && !t->isBooleanType() && !t->isAnyCharacterType() ? args[at] : nullptr;
}

// A literal or null goes with a length that is known to fit; the terminator of a literal can be read, too.
bool lengthFits(const Expr *pointer, const Expr *length, const ASTContext &ctx) {
  if (!length || length->isValueDependent())
    return true;
  Expr::EvalResult n;
  if (!length->EvaluateAsInt(n, ctx))
    return false;
  const auto *lit = llvm::dyn_cast<StringLiteral>(pointer->IgnoreParenImpCasts());
  return n.Val.getInt().getLimitedValue() <= (lit ? std::uint64_t{lit->getLength()} + 1 : 0);
}

// `std::string(nullptr)`: the terminator is looked for at null.
bool nullForText(const FunctionDecl *fd, llvm::ArrayRef<const Expr *> args, const ASTContext &ctx) {
  const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd);
  if (!md || !md->getParent()->isInStdNamespace() || !md->getParent()->getDeclName().isIdentifier() ||
      (md->getParent()->getName() != "basic_string" && md->getParent()->getName() != "basic_string_view"))
    return false;
  for (unsigned i = 0; i < fd->getNumParams() && i < args.size(); ++i) {
    const QualType pt = fd->getParamDecl(i)->getType();
    if (pt->isPointerType() && !lengthWith(fd, args, i) && !llvm::isa<CXXDefaultArgExpr>(args[i]) &&
        args[i]->IgnoreParenImpCasts()->isNullPointerConstant(const_cast<ASTContext &>(ctx),
                                                              Expr::NPC_ValueDependentIsNotNull))
      return true;
  }
  return false;
}

// The name of a standard function's parameter without what a library puts around it: `__first2`, `_First2`.
std::string parameterName(const ParmVarDecl *p) {
  return p->getDeclName().isIdentifier() ? p->getName().ltrim('_').lower() : std::string();
}

// The container that `x.begin()` or `std::end(x)` is of, if it is named.
const ValueDecl *rangeOf(const Expr *e, bool &end) {
  e = e->IgnoreParenImpCasts();
  while (const auto *k = llvm::dyn_cast<CXXConstructExpr>(e)) { // begin() made a const_iterator
    if (k->getNumArgs() != 1)
      return nullptr;
    e = k->getArg(0)->IgnoreParenImpCasts();
    if (const auto *m = llvm::dyn_cast<MaterializeTemporaryExpr>(e))
      e = m->getSubExpr()->IgnoreParenImpCasts();
  }
  const auto *c = llvm::dyn_cast<CallExpr>(e);
  const FunctionDecl *fd = c ? c->getDirectCallee() : nullptr;
  if (!fd || !fd->getDeclName().isIdentifier())
    return nullptr;
  const llvm::StringRef name = fd->getName();
  end = name == "end" || name == "cend" || name == "rend" || name == "crend";
  if (!end && name != "begin" && name != "cbegin" && name != "rbegin" && name != "crbegin")
    return nullptr;
  const Expr *of = nullptr;
  if (const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(c))
    of = mc->getImplicitObjectArgument();
  else if (c->getNumArgs() == 1)
    of = c->getArg(0);
  of = of ? of->IgnoreParenImpCasts() : nullptr;
  if (const auto *d = llvm::dyn_cast_or_null<DeclRefExpr>(of))
    return d->getDecl();
  const auto *m = llvm::dyn_cast_or_null<MemberExpr>(of);
  return m && llvm::isa<CXXThisExpr>(m->getBase()->IgnoreParenImpCasts()) ? m->getMemberDecl() : nullptr;
}

// Two iterators that a function takes as one range, and that are of two containers: `sort(a.begin(), b.end())`.
bool mixedRange(llvm::ArrayRef<const Expr *> args) {
  for (std::size_t i = 0; i + 1 < args.size(); ++i) {
    bool firstEnds = false;
    bool lastEnds = false;
    const ValueDecl *first = rangeOf(args[i], firstEnds);
    const ValueDecl *last = first ? rangeOf(args[i + 1], lastEnds) : nullptr;
    if (last && !firstEnds && lastEnds && first->getCanonicalDecl() != last->getCanonicalDecl() &&
        args[i]->getType().getCanonicalType().getUnqualifiedType() ==
            args[i + 1]->getType().getCanonicalType().getUnqualifiedType())
      return true;
  }
  return false;
}

// An algorithm that takes only the start of a range that it writes, or of a second one that it reads, and trusts that
// there is enough behind it: `copy(a.begin(), a.end(), b.begin())`. An inserter makes room by itself.
bool trustsRoom(const FunctionDecl *fd, llvm::ArrayRef<const Expr *> args) {
  if (!fd->isInStdNamespace() || llvm::isa<CXXMethodDecl>(fd) || !fd->getDeclName().isIdentifier() ||
      fd->getNumParams() < 3)
    return false;
  const bool counted = fd->getName().ends_with("_n");
  bool second = false;
  for (const ParmVarDecl *p : fd->parameters())
    second |= parameterName(p) == "last2";
  for (unsigned i = 0; i < fd->getNumParams() && i < args.size(); ++i) {
    const std::string name = parameterName(fd->getParamDecl(i));
    const bool trusted = name == "result" || name == "dest" || name == "d_first" || (name == "first2" && !second) ||
                         (counted && name == "first");
    if (!trusted)
      continue;
    const QualType t = args[i]->getType().getNonReferenceType();
    const CXXRecordDecl *rd = t->getAsCXXRecordDecl();
    const bool grows = rd && rd->getDeclName().isIdentifier() &&
                       (rd->getName().contains("insert_iterator") || rd->getName().starts_with("ostream"));
    if (!grows && (t->isPointerType() || FactDb::systemIterator(t)))
      return true;
  }
  return false;
}

// A literal or null among the arguments with a length that may go past its end.
bool literalTooShort(const FunctionDecl *fd, llvm::ArrayRef<const Expr *> args, const ASTContext &ctx) {
  for (unsigned i = 0; i < fd->getNumParams() && i < args.size(); ++i)
    if (fd->getParamDecl(i)->getType()->isPointerType() && safePointerArgument(args[i], ctx) &&
        !lengthFits(args[i], lengthWith(fd, args, i), ctx))
      return true;
  return false;
}

// Whether the function trusts a pointer among its arguments: anything but a literal or null, or one of these with a
// length that may go past its end.
bool trustsPointer(const FunctionDecl *fd, llvm::ArrayRef<const Expr *> args, const ASTContext &ctx) {
  for (unsigned i = 0; i < fd->getNumParams() && i < args.size(); ++i) {
    const QualType pt = fd->getParamDecl(i)->getType();
    if (pt->isPointerType() && !pt->isFunctionPointerType() && !safePointerArgument(args[i], ctx))
      return true;
  }
  return literalTooShort(fd, args, ctx) || nullForText(fd, args, ctx);
}

// Makes one of reloco's own views from a pointer (Rust: slice::from_raw_parts, CStr::from_ptr).
bool makesView(const FunctionDecl *fd) {
  const auto *ctor = llvm::dyn_cast<CXXConstructorDecl>(fd);
  if (!ctor || !ctor->getParent()->getDeclName().isIdentifier())
    return false;
  const auto *ns = llvm::dyn_cast<NamespaceDecl>(ctor->getParent()->getDeclContext()->getRedeclContext());
  return ns && ns->getName() == "reloco" && ns->getParent()->getRedeclContext()->isTranslationUnit() &&
         (ctor->getParent()->getName() == "basic_string_view" || ctor->getParent()->getName() == "span");
}

bool sameExpr(const Expr *a, const Expr *b, const ASTContext &ctx) {
  llvm::FoldingSetNodeID x;
  llvm::FoldingSetNodeID y;
  a->IgnoreParenImpCasts()->Profile(x, ctx, true);
  b->IgnoreParenImpCasts()->Profile(y, ctx, true);
  return x == y;
}

// `x.data()`, `x.size()`: the object, for a call of that name without arguments.
const Expr *objectOf(const Expr *e, llvm::ArrayRef<llvm::StringRef> names) {
  const auto *c = llvm::dyn_cast<CallExpr>(e->IgnoreParenImpCasts());
  const auto *m =
      c && c->getNumArgs() == 0 ? llvm::dyn_cast<MemberExpr>(c->getCallee()->IgnoreParenImpCasts()) : nullptr;
  const auto *md = m ? llvm::dyn_cast<CXXMethodDecl>(m->getMemberDecl()) : nullptr;
  if (!md || !md->getDeclName().isIdentifier() || !llvm::is_contained(names, md->getName()))
    return nullptr;
  return m->getBase(); // not the implicit object, which a static size() has none of
}

// How many elements an array of this type has: `T[N]`, `array<T, N>`.
std::optional<std::uint64_t> extentOf(QualType t, const ASTContext &ctx) {
  t = t.getNonReferenceType();
  if (const auto *at = ctx.getAsConstantArrayType(t))
    return at->getZExtSize();
  const auto *s = llvm::dyn_cast_or_null<ClassTemplateSpecializationDecl>(t->getAsCXXRecordDecl());
  if (!s || !s->getDeclName().isIdentifier() || s->getName() != "array" || s->getTemplateArgs().size() < 2 ||
      s->getTemplateArgs()[1].getKind() != TemplateArgument::Integral)
    return std::nullopt;
  return s->getTemplateArgs()[1].getAsIntegral().getZExtValue();
}

// The literal that a constant names: `const char *const a = "x"`, `constexpr char b[] = "x"`.
bool literalConstant(const Expr *e) {
  const auto *ref = llvm::dyn_cast<DeclRefExpr>(e->IgnoreParenImpCasts());
  const auto *vd = ref ? llvm::dyn_cast<VarDecl>(ref->getDecl()) : nullptr;
  if (!vd)
    return false;
  const QualType t = vd->getType();
  const bool constant = t->isArrayType() ? vd->getASTContext().getBaseElementType(t).isConstQualified()
                                         : t.isConstQualified() || vd->isConstexpr();
  if (!constant)
    return false;
  const Expr *init = vd->getAnyInitializer();
  if (!init)
    return false;
  init = init->IgnoreParenImpCasts();
  if (llvm::isa<StringLiteral>(init))
    return true;
  if (const auto *c = llvm::dyn_cast<ConditionalOperator>(init))
    return llvm::isa<StringLiteral>(c->getTrueExpr()->IgnoreParenImpCasts()) &&
           llvm::isa<StringLiteral>(c->getFalseExpr()->IgnoreParenImpCasts());
  return false;
}

// A function that returns terminated text: one that returns nothing but literals (or null), or the standard library's.
bool returnsText(const Expr *e) {
  const auto *c = llvm::dyn_cast<CallExpr>(e->IgnoreParenImpCasts());
  const FunctionDecl *fd = c ? c->getDirectCallee() : nullptr;
  if (!fd)
    return false;
  if (const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd);
      md && md->getParent()->isInStdNamespace() && md->getDeclName().isIdentifier())
    return llvm::is_contained({"what", "name", "file_name", "function_name"}, md->getName());
  const FunctionDecl *def = nullptr;
  if (!fd->hasBody(def) || (llvm::isa<CXXMethodDecl>(def) && llvm::cast<CXXMethodDecl>(def)->isVirtual()))
    return false;
  struct V : RecursiveASTVisitor<V> {
    bool any = false;
    bool only = true;
    bool TraverseLambdaExpr(LambdaExpr *) { return true; }
    static bool text(const Expr *x) {
      x = x->IgnoreParenImpCasts();
      if (const auto *c = llvm::dyn_cast<ConditionalOperator>(x))
        return text(c->getTrueExpr()) && text(c->getFalseExpr());
      return llvm::isa<StringLiteral>(x);
    }
    bool VisitReturnStmt(ReturnStmt *r) {
      any = true;
      only = only && r->getRetValue() && text(r->getRetValue());
      return only;
    }
  } v;
  v.TraverseStmt(def->getBody());
  return v.any && v.only;
}

// A value of a type marked RELOCO_STATIC_STR, which reloco-static-string holds to text of the program. A static array
// has the storage, but may have no terminator.
bool staticText(const Expr *e) {
  e = e->IgnoreParenImpCasts();
  return !e->getType()->isArrayType() && !llvm::isa<UnaryOperator>(e) && isStaticValue(e);
}

// `for (const char *text : {"a", "b"})`: the braces that a loop variable goes through hold literals only.
bool loopOverLiterals(const Expr *e, ASTContext &ctx) {
  e = e->IgnoreParenImpCasts();
  // The variable may be a view made of each, from what the loop dereferences for the code.
  const auto *step = llvm::dyn_cast<UnaryOperator>(e);
  const auto *ref = llvm::dyn_cast<DeclRefExpr>(step ? step->getSubExpr()->IgnoreParenImpCasts() : e);
  const auto *vd = ref ? llvm::dyn_cast<VarDecl>(ref->getDecl()) : nullptr;
  if (!vd || (step ? !vd->isImplicit() : !vd->isCXXForRangeDecl()))
    return false;
  for (DynTypedNodeList p = ctx.getParents(*vd); !p.empty(); p = ctx.getParents(p[0])) {
    const auto *loop = p[0].get<CXXForRangeStmt>();
    if (!loop) {
      if (p[0].get<DeclStmt>())
        continue;
      return false;
    }
    const Expr *range = loop->getRangeInit() ? loop->getRangeInit()->IgnoreParenImpCasts() : nullptr;
    while (range) {
      if (const auto *w = llvm::dyn_cast<ExprWithCleanups>(range))
        range = w->getSubExpr()->IgnoreParenImpCasts();
      else if (const auto *m = llvm::dyn_cast<MaterializeTemporaryExpr>(range))
        range = m->getSubExpr()->IgnoreParenImpCasts();
      else if (const auto *i = llvm::dyn_cast<CXXStdInitializerListExpr>(range))
        range = i->getSubExpr()->IgnoreParenImpCasts();
      else
        break;
    }
    const auto *il = llvm::dyn_cast_or_null<InitListExpr>(range);
    return il &&
           llvm::all_of(il->inits(), [](const Expr *x) { return llvm::isa<StringLiteral>(x->IgnoreParenImpCasts()); });
  }
  return false;
}

// Whether the code itself shows that @p pointer has @p length elements behind it: `x.data(), x.size()`, `&one, 1`, an
// array of known size, a literal. Without a length: that it ends with a terminator.
bool shownLength(const Expr *pointer, const Expr *length, const ASTContext &ctx) {
  pointer = pointer->IgnoreParenImpCasts();
  if (const auto *c = llvm::dyn_cast<ConditionalOperator>(pointer))
    return shownLength(c->getTrueExpr(), length, ctx) && shownLength(c->getFalseExpr(), length, ctx);
  if (safePointerArgument(pointer, ctx))
    return !length || lengthFits(pointer, length, ctx);
  if (!length)
    return llvm::isa<PredefinedExpr>(pointer) || objectOf(pointer, {"c_str"}) != nullptr || literalConstant(pointer) ||
           returnsText(pointer) || staticText(pointer) || loopOverLiterals(pointer, const_cast<ASTContext &>(ctx));
  Expr::EvalResult r;
  const bool constant = !length->isValueDependent() && length->EvaluateAsInt(r, ctx);
  const std::uint64_t n = constant ? r.Val.getInt().getLimitedValue() : 0;
  if (constant && n == 0)
    return true;
  if (const auto *u = llvm::dyn_cast<UnaryOperator>(pointer); u && u->getOpcode() == UO_AddrOf)
    return constant && n == 1;
  if (constant)
    if (const auto have = extentOf(pointer->getType(), ctx))
      return n <= *have;
  const Expr *of = objectOf(pointer, {"data", "c_str"});
  if (!of)
    return false;
  if (constant)
    if (const auto have = extentOf(of->getType(), ctx))
      return n <= *have;
  const Expr *sized = objectOf(length, {"size", "length"});
  return sized && sameExpr(of, sized, ctx);
}

// Iterators that do not go together, or go too far. A facts entry that calls the algorithm safe speaks of raw pointers
// whose length is shown.
llvm::StringRef uncheckedRange(const FunctionDecl *fd, llvm::ArrayRef<const Expr *> args) {
  if (fd->isInStdNamespace() && mixedRange(args))
    return "a range from the begin of one container to the end of another";
  if (trustsRoom(fd, args))
    return "an algorithm that trusts an iterator to have enough elements behind it";
  return {};
}

// What an unchecked standard operation is (Rust's get_unchecked, unwrap_unchecked, from_raw_parts), or empty: an
// iterator step or dereference, or what std.rfacts states unsafe (the headers carry no marks).
llvm::StringRef stdUnchecked(const FunctionDecl *fd, llvm::ArrayRef<const Expr *> args, const ASTContext &ctx) {
  const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd);
  // Iterators: dereferencing, stepping and subtracting (member or free operators).
  if (const OverloadedOperatorKind op = fd->getOverloadedOperator(); op != OO_None) {
    switch (op) {
    case OO_Star:
    case OO_Arrow:
    case OO_PlusPlus:
    case OO_MinusMinus:
    case OO_Plus:
    case OO_Minus:
    case OO_PlusEqual:
    case OO_MinusEqual:
    case OO_Subscript: {
      // An entry stating the operator safe (std.rfacts: an output iterator, whose `*it` is the iterator and whose
      // `++it` does nothing) exempts it.
      if (const FnEntry *e = FactDb::get().safetyRule(fd); e && e->entry->safety == facts::Fn::Safety::safe)
        break;
      if (md && FactDb::systemIterator(ctx.getCanonicalTagType(md->getParent())))
        return "an unchecked iterator step or dereference";
      if (!md)
        for (const Expr *a : args)
          if (FactDb::systemIterator(a->getType()))
            return "an unchecked iterator step or dereference";
      break;
    }
    default:
      break;
    }
  }
  if (makesView(fd) && literalTooShort(fd, args, ctx))
    return "a view of a literal, or of null, with a length that may go past its end";
  if (makesView(fd) && fd->getNumParams() != 0 && !args.empty() && fd->getParamDecl(0)->getType()->isPointerType() &&
      !shownLength(args[0], fd->getNumParams() > 1 && args.size() > 1 ? args[1] : nullptr, ctx))
    return "a view made from a raw pointer, whose length is only a claim,";
  if (llvm::StringRef u = uncheckedRange(fd, args); !u.empty())
    return u;
  // What a facts file states unsafe: std.rfacts' unchecked element access and dereference and members trusting a raw
  // pointer or an iterator, a third-party library's own unsafe functions. `accepts(literal, null)` lets a raw pointer
  // parameter take a literal, null or its default safely.
  const FnEntry *e = FactDb::get().safetyRule(fd);
  if (!e || e->entry->safety != facts::Fn::Safety::unsafe)
    return {};
  const bool literalsOk = llvm::any_of(e->entry->modifiers, [](const facts::Modifier &m) {
    return m.name == "accepts" && llvm::any_of(m.args, [](const facts::Name &a) { return a.text == "literal"; });
  });
  if (literalsOk && !trustsPointer(fd, args, ctx))
    return {};
  return e->entry->reason;
}

// The arguments that bind the callee's parameters: a member operator call passes its object first.
llvm::ArrayRef<const Expr *> parameterArgs(const CallExpr *c) {
  llvm::ArrayRef<const Expr *> args(c->getArgs(), c->getNumArgs());
  if (llvm::isa<CXXOperatorCallExpr>(c) && llvm::isa_and_nonnull<CXXMethodDecl>(c->getDirectCallee()) && !args.empty())
    return args.drop_front();
  return args;
}

// A C function (extern "C", Rust's FFI) that takes a raw pointer.
bool foreignPointerFunction(const FunctionDecl *fd) {
  if (!fd->isExternC())
    return false;
  for (const ParmVarDecl *p : fd->parameters())
    if (p->getType()->isPointerType() && !p->getType()->isFunctionPointerType())
      return true;
  return false;
}

// `operator new` and `operator delete` (the C allocator and the raw memory functions are std.rfacts entries).
bool allocationFunction(const FunctionDecl *fd) {
  switch (fd->getOverloadedOperator()) {
  case OO_New:
  case OO_Array_New:
  case OO_Delete:
  case OO_Array_Delete:
    return true;
  default:
    return false;
  }
}

bool stackAllocation(const FunctionDecl *fd) {
  switch (fd->getBuiltinID()) {
  case Builtin::BIalloca:
  case Builtin::BI_alloca:
  case Builtin::BI__builtin_alloca:
  case Builtin::BI__builtin_alloca_uninitialized:
  case Builtin::BI__builtin_alloca_with_align:
  case Builtin::BI__builtin_alloca_with_align_uninitialized:
    return true;
  default:
    return false;
  }
}

// The function the expression is written in.
const Decl *enclosing(const MatchFinder::MatchResult &result, const Stmt *s) {
  DynTypedNodeList parents = result.Context->getParents(*s);
  while (!parents.empty()) {
    if (const auto *d = parents[0].get<Decl>())
      if (llvm::isa<FunctionDecl>(d) || llvm::isa<VarDecl>(d) || llvm::isa<FieldDecl>(d))
        return d;
    if (const auto *st = parents[0].get<Stmt>())
      parents = result.Context->getParents(*st);
    else if (const auto *d = parents[0].get<Decl>())
      parents = result.Context->getParents(*d);
    else
      break;
  }
  return nullptr;
}

} // namespace

bool UnsafeCheck::unsafeFieldType(QualType t) {
  // A static string (RELOCO_STATIC_STR) is &'static str: reloco-static-string proves each value written to it.
  if (t->isPointerType() && t->getPointeeType().isConstQualified() && isStaticString(t))
    return false;
  t = t.getCanonicalType().getNonReferenceType();
  if (t->isArrayType())
    return true; // a C array carries no bounds
  if (t->isPointerType())
    return !t->isFunctionPointerType();
  const auto *rd = t->getAsCXXRecordDecl();
  if (!rd || !rd->hasDefinition())
    return false;
  rd = rd->getDefinition();
  if (auto it = unsafeRecords_.find(rd); it != unsafeRecords_.end())
    return it->second;
  unsafeRecords_[rd] = false; // a class that contains itself through a pointer is decided by its pointer
  bool unsafe = false;
  // A public field marked RELOCO_UNSAFE states the invariant its class keeps (reloco::array's storage): touching
  // that field is unsafe, but writing the whole value is not (Rust: an unsafe field makes only its own accesses
  // unsafe), so it does not make the class an unsafe field type.
  for (const FieldDecl *f : rd->fields())
    if (f->getAccess() == AS_public && !unsafeMark(f) && unsafeFieldType(f->getType())) {
      unsafe = true;
      break;
    }
  for (const CXXBaseSpecifier &b : rd->bases())
    if (!unsafe && b.getAccessSpecifier() == AS_public)
      unsafe = unsafeFieldType(b.getType());
  unsafeRecords_[rd] = unsafe;
  return unsafe;
}

namespace {

const internal::VariadicDynCastAllOfMatcher<Stmt, VAArgExpr> vaArgExpr;

// An enum whose underlying type is not fixed holds only the values its enumerators' bits can: any other value is
// undefined behaviour (an enum class, or one declared `: int`, holds every value of its underlying type).
bool unfixedEnum(QualType t) {
  const auto *et = t.getCanonicalType()->getAs<EnumType>();
  return et && et->getDecl()->getDefinition() && !et->getDecl()->getDefinition()->isFixed();
}

// The enum `t` holds the value `v`: it fits the bits its enumerators need.
bool enumHolds(QualType t, const llvm::APSInt &v) {
  const EnumDecl *ed = t.getCanonicalType()->getAs<EnumType>()->getDecl()->getDefinition();
  const unsigned pos = ed->getNumPositiveBits();
  const unsigned neg = ed->getNumNegativeBits();
  if (neg == 0)
    return !v.isSigned() || !v.isNegative() ? v.getActiveBits() <= pos : false;
  const unsigned bits = std::max(pos + 1, neg);
  return v.getSignificantBits() <= bits;
}

// A type some bit patterns of which are not values (Rust: what transmute may make invalid): bool, an enum without a
// fixed underlying type, a pointer or member pointer (from bits, it points nowhere it may), or a class or array
// holding one.
bool invalidBits(QualType t, int depth = 0) {
  t = t.getCanonicalType();
  if (depth > 8)
    return true;
  if (t->isBooleanType() || unfixedEnum(t) || t->isPointerType() || t->isMemberPointerType() || t->isReferenceType())
    return true;
  if (const auto *at = llvm::dyn_cast<ArrayType>(t.getTypePtr()))
    return invalidBits(at->getElementType(), depth + 1);
  if (const CXXRecordDecl *rd = t->getAsCXXRecordDecl(); rd && rd->hasDefinition()) {
    for (const FieldDecl *f : rd->getDefinition()->fields())
      if (invalidBits(f->getType(), depth + 1))
        return true;
    for (const CXXBaseSpecifier &b : rd->getDefinition()->bases())
      if (invalidBits(b.getType(), depth + 1))
        return true;
  }
  return false;
}

// A positive specialization: it derives from integral_constant<..., true> (std::true_type), directly or not.
bool positiveImpl(const CXXRecordDecl *rd, int depth = 0) {
  if (!rd || !rd->hasDefinition() || depth > 8)
    return false;
  if (const auto *ic = llvm::dyn_cast<ClassTemplateSpecializationDecl>(rd);
      ic && ic->getIdentifier() && ic->getName() == "integral_constant" && ic->getTemplateArgs().size() == 2 &&
      ic->getTemplateArgs()[1].getKind() == TemplateArgument::Integral)
    return ic->getTemplateArgs()[1].getAsIntegral() != 0;
  for (const CXXBaseSpecifier &b : rd->getDefinition()->bases())
    if (positiveImpl(b.getType()->getAsCXXRecordDecl(), depth + 1))
      return true;
  return false;
}

// reloco::is_from_bytes, the trait zerocopy's FromBytes is in Rust.
bool fromBytesTrait(const ClassTemplateDecl *t) {
  if (!t || !t->getIdentifier() || t->getName() != "is_from_bytes")
    return false;
  const auto *ns = llvm::dyn_cast<NamespaceDecl>(t->getDeclContext());
  return ns && ns->getIdentifier() && ns->getName() == "reloco";
}

// Whether the partial specialization's pattern @p pat (`box<T>`, `pair<T, int>`) covers the concrete type @p t: a
// template parameter takes any type, the same one wherever it appears; the rest must be the same. Enough to find the
// impl that applies, as `impl<T> FromBytes for Box<T>` covers every `Box<_>`, without Sema to deduce.
bool patternMatches(QualType pat, QualType t, llvm::DenseMap<std::pair<unsigned, unsigned>, QualType> &bound,
                    int depth = 0) {
  if (depth > 8)
    return false;
  t = t.getCanonicalType();
  pat = pat.getCanonicalType();
  if (const auto *tp = pat->getAs<TemplateTypeParmType>()) {
    // `const T` takes `const char`: the parameter binds what remains once the pattern's qualifiers are taken off.
    const Qualifiers pq = pat.getLocalQualifiers();
    Qualifiers tq = t.getLocalQualifiers();
    if ((tq.getCVRQualifiers() & pq.getCVRQualifiers()) != pq.getCVRQualifiers())
      return false;
    tq.removeCVRQualifiers(pq.getCVRQualifiers());
    const QualType rest(t.getTypePtr(), tq.getAsOpaqueValue());
    auto [it, fresh] = bound.try_emplace({tp->getDepth(), tp->getIndex()}, rest);
    return fresh || it->second.getCanonicalType() == rest.getCanonicalType();
  }
  if (pat.getLocalQualifiers() != t.getLocalQualifiers())
    return false;
  if (const auto *pp = pat->getAs<PointerType>()) {
    const auto *tp = t->getAs<PointerType>();
    return tp && patternMatches(pp->getPointeeType(), tp->getPointeeType(), bound, depth + 1);
  }
  if (const auto *pa = llvm::dyn_cast<ArrayType>(pat.getTypePtr())) {
    const auto *ta = llvm::dyn_cast<ArrayType>(t.getTypePtr());
    if (!ta)
      return false;
    const auto *pc = llvm::dyn_cast<ConstantArrayType>(pa);
    const auto *tc = llvm::dyn_cast<ConstantArrayType>(ta);
    if (pc && (!tc || pc->getSize() != tc->getSize()))
      return false;
    return patternMatches(pa->getElementType(), ta->getElementType(), bound, depth + 1);
  }
  if (const auto *ps = pat->getAs<TemplateSpecializationType>()) {
    const auto *ts = llvm::dyn_cast_or_null<ClassTemplateSpecializationDecl>(t->getAsCXXRecordDecl());
    const TemplateDecl *td = ps->getTemplateName().getAsTemplateDecl();
    if (!ts || !td || ts->getSpecializedTemplate()->getCanonicalDecl() != td->getCanonicalDecl())
      return false;
    const llvm::ArrayRef<TemplateArgument> pargs = ps->template_arguments();
    const llvm::ArrayRef<TemplateArgument> targs = ts->getTemplateArgs().asArray();
    if (pargs.size() != targs.size())
      return false;
    for (size_t i = 0; i < pargs.size(); ++i) {
      if (pargs[i].getKind() == TemplateArgument::Type && targs[i].getKind() == TemplateArgument::Type) {
        if (!patternMatches(pargs[i].getAsType(), targs[i].getAsType(), bound, depth + 1))
          return false;
      } else if (pargs[i].isDependent()) {
        continue; // a value parameter (`array<T, N>`): any value, as `impl<T, const N: usize>` takes every N
      } else if (!pargs[i].structurallyEquals(targs[i])) {
        return false;
      }
    }
    return true;
  }
  return pat == t;
}

bool fromBytes(QualType t, const ClassTemplateDecl *trait, std::string &why, int depth = 0);

// What a partial specialization's argument, written in its parameters, names once @p bound binds them: a parameter
// (`T`), or one with its qualifiers taken off (`std::remove_cv_t<T>`). Null for any other form.
QualType boundType(QualType arg, const llvm::DenseMap<std::pair<unsigned, unsigned>, QualType> &bound) {
  if (const auto *tst = arg->getAs<TemplateSpecializationType>(); tst && tst->isTypeAlias()) {
    const TemplateDecl *td = tst->getTemplateName().getAsTemplateDecl();
    const auto args = tst->template_arguments();
    if (td && td->getIdentifier() && args.size() == 1 && args[0].getKind() == TemplateArgument::Type &&
        td->isInStdNamespace()) {
      const llvm::StringRef n = td->getName();
      if (n == "remove_cv_t" || n == "remove_const_t" || n == "remove_volatile_t") {
        const QualType inner = boundType(args[0].getAsType(), bound);
        return inner.isNull() ? inner : inner.getCanonicalType().getUnqualifiedType();
      }
    }
  }
  if (const auto *tp = arg.getCanonicalType()->getAs<TemplateTypeParmType>())
    if (auto it = bound.find({tp->getDepth(), tp->getIndex()}); it != bound.end())
      return it->second;
  return {};
}

// A generic impl that forwards to the trait for its parameter (`is_from_bytes<array<T, N>> :
// is_from_bytes<remove_cv_t<T>>`), as `impl<T: FromBytes> FromBytes for [T; N]`: whether @p t's bound parameter is
// from bytes. Nullopt when the impl has no such base.
std::optional<bool> forwardedImpl(const ClassTemplatePartialSpecializationDecl *ps, const ClassTemplateDecl *trait,
                                  const llvm::DenseMap<std::pair<unsigned, unsigned>, QualType> &bound,
                                  std::string &why, int depth) {
  for (const CXXBaseSpecifier &b : ps->bases()) {
    const auto *tst = b.getType()->getAs<TemplateSpecializationType>();
    if (!tst)
      continue;
    const TemplateDecl *td = tst->getTemplateName().getAsTemplateDecl();
    const auto args = tst->template_arguments();
    if (!td || td->getCanonicalDecl() != trait->getCanonicalDecl() || args.size() != 1 ||
        args[0].getKind() != TemplateArgument::Type)
      continue;
    const QualType of = boundType(args[0].getAsType(), bound);
    if (of.isNull())
      continue;
    return fromBytes(of, trait, why, depth + 1);
  }
  return std::nullopt;
}

// Whether every bit pattern of @p t is a value, as the trait states it: the built-in types as the trait's primary
// template decides them, a class by its own positive specialization (derive(FromBytes) needs every field FromBytes,
// not only fields whose bits happen to fit). @p why names what is not.
bool fromBytes(QualType t, const ClassTemplateDecl *trait, std::string &why, int depth) {
  t = t.getCanonicalType().getUnqualifiedType();
  if (depth > 8)
    return false;
  if (const auto *at = llvm::dyn_cast<ArrayType>(t.getTypePtr()))
    return fromBytes(at->getElementType(), trait, why, depth + 1);
  if (t->isBooleanType()) {
    why = "'bool' is not (only 0 and 1 are values)";
    return false;
  }
  if (t->isPointerType() || t->isMemberPointerType() || t->isReferenceType()) {
    why = "'" + t.getAsString() + "' is not (a pointer made from bits points nowhere it may)";
    return false;
  }
  if (const auto *et = t->getAs<EnumType>()) {
    if (et->getDecl()->isScoped())
      return true;
    why = "the unscoped enum '" + t.getAsString() +
          "' is not (declare it from bytes if its underlying type is fixed and every value of it is meant)";
    return false;
  }
  if (t->isArithmeticType())
    return true;
  if (const CXXRecordDecl *rd = t->getAsCXXRecordDecl()) {
    llvm::FoldingSetInsertToken pos;
    const TemplateArgument arg(t);
    if (const ClassTemplateSpecializationDecl *spec =
            const_cast<ClassTemplateDecl *>(trait)->findSpecialization(arg, pos);
        spec && positiveImpl(spec))
      return true;
    // A generic impl (`template <typename T> struct is_from_bytes<box<T>> : std::true_type`) covers every box.
    llvm::SmallVector<ClassTemplatePartialSpecializationDecl *, 4> partials;
    const_cast<ClassTemplateDecl *>(trait)->getPartialSpecializations(partials);
    for (const ClassTemplatePartialSpecializationDecl *ps : partials) {
      const TemplateArgumentList &pa = ps->getTemplateArgs();
      llvm::DenseMap<std::pair<unsigned, unsigned>, QualType> bound;
      if (pa.size() != 1 || pa[0].getKind() != TemplateArgument::Type || !patternMatches(pa[0].getAsType(), t, bound))
        continue;
      if (positiveImpl(ps))
        return true;
      if (const std::optional<bool> fwd = forwardedImpl(ps, trait, bound, why, depth))
        return *fwd;
    }
    why = "'" + rd->getNameAsString() + "' is not declared from bytes";
    return false;
  }
  why = "'" + t.getAsString() + "' is not";
  return false;
}

// A promise to the optimizer, or a way out of the language's rules: what Rust allows only in unsafe code.
llvm::StringRef promiseOrEscape(const FunctionDecl *fd) {
  switch (fd->getBuiltinID()) {
  case Builtin::BI__builtin_assume:
  case Builtin::BI__assume:
  case Builtin::BI__builtin_assume_aligned:
  case Builtin::BI__builtin_unreachable:
    return "a promise to the optimizer (assume, unreachable, assume_aligned)";
  case Builtin::BI__builtin_setjmp:
  case Builtin::BI__builtin_longjmp:
  case Builtin::BIsetjmp:
  case Builtin::BI_setjmp:
  case Builtin::BIlongjmp:
    return "setjmp or longjmp, which skip destructors";
  default:
    break;
  }
  if (isStd(fd, "unreachable") || isStd(fd, "assume_aligned"))
    return "a promise to the optimizer (assume, unreachable, assume_aligned)";
  if (fd->getDeclContext()->getRedeclContext()->isTranslationUnit() && fd->getIdentifier()) {
    const llvm::StringRef n = fd->getName();
    if (n == "sigsetjmp" || n == "__sigsetjmp" || n == "siglongjmp" || n == "_longjmp" || n == "__longjmp_chk" ||
        n == "_setjmp")
      return "setjmp or longjmp, which skip destructors";
  }
  return {};
}

} // namespace

void UnsafeCheck::registerMatchers(MatchFinder *finder) {
  // Templates are checked where they are written, once.
  finder->addMatcher(cxxNewExpr(unless(isInTemplateInstantiation())).bind("op"), this);
  finder->addMatcher(cxxDeleteExpr(unless(isInTemplateInstantiation())).bind("op"), this);
  // Calls in instantiations too: a dependent call there turns out to be an unsafe or unchecked one.
  finder->addMatcher(callExpr(callee(functionDecl())).bind("call"), this);
  // A call through a function pointer held by a field or variable marked RELOCO_UNSAFE: Rust's `unsafe fn` pointer.
  finder->addMatcher(callExpr(unless(callee(functionDecl())), unless(cxxMemberCallExpr())).bind("indirect"), this);
  finder->addMatcher(cxxConstructExpr().bind("ctor"), this);
  // Aliasing: casts that change what memory is seen as, union member reads, shared mutable variables.
  finder->addMatcher(explicitCastExpr().bind("cast"), this);
  finder->addMatcher(declRefExpr(to(varDecl(hasGlobalStorage()))).bind("global"), this);
  // Buffer use the language does not bound (what clang's -Wunsafe-buffer-usage reports).
  finder->addMatcher(binaryOperator(unless(isInTemplateInstantiation()), hasAnyOperatorName("+", "-", "+=", "-="),
                                    hasType(pointerType()))
                         .bind("arith"),
                     this);
  // The distance between two pointers (Rust's offset_from): undefined unless both point into one object.
  finder->addMatcher(binaryOperator(unless(isInTemplateInstantiation()), hasOperatorName("-"),
                                    hasLHS(expr(hasType(pointerType()))), hasRHS(expr(hasType(pointerType()))))
                         .bind("arith"),
                     this);
  finder->addMatcher(
      unaryOperator(unless(isInTemplateInstantiation()), hasAnyOperatorName("++", "--"), hasType(pointerType()))
          .bind("arith"),
      this);
  finder->addMatcher(arraySubscriptExpr(unless(isInTemplateInstantiation())).bind("subscript"), this);
  // Reading or writing through a raw pointer (Rust: dereferencing *const T / *mut T). Instantiations too: where the
  // template has a dependent operand (`*std::launder(p)`), only they show it is a raw pointer. An overloaded `*` or
  // `->` is an operator call there, so a built-in one is always through a pointer.
  finder->addMatcher(unaryOperator(hasOperatorName("*")).bind("deref"), this);
  finder->addMatcher(memberExpr(isArrow()).bind("arrow"), this);
  // Setting a public field of an unsafe field type (Rust's unsafe fields): outside its class, no invariant protects
  // it. Instantiations too, where a dependent member turns out to be such a field.
  finder->addMatcher(memberExpr(member(fieldDecl())).bind("field"), this);
  finder->addMatcher(initListExpr(hasType(recordDecl())).bind("init"), this);
  // C arrays carry no bounds: declaring one is unsafe code (reloco::array and span carry theirs).
  // Rust's unsafe impl: a specialization of a trait whose primary template is marked RELOCO_UNSAFE (an unsafe
  // trait), and a class declared Sync (RELOCO_SYNC).
  finder->addMatcher(classTemplateSpecializationDecl(isExplicitTemplateSpecialization()).bind("impl"), this);
  // Escapes from the language: inline assembly and va_arg (Rust: asm!, VaList::arg).
  finder->addMatcher(stmt(unless(isInTemplateInstantiation()), asmStmt()).bind("escape"), this);
  finder->addMatcher(stmt(unless(isInTemplateInstantiation()), vaArgExpr()).bind("escape"), this);
  finder->addMatcher(cxxRecordDecl(isDefinition(), unless(isImplicit())).bind("synctag"), this);
  // Promise attributes on a function (Rust 2024's unsafe attributes): the optimizer trusts them unchecked.
  finder->addMatcher(
      functionDecl(unless(isImplicit()), unless(isInstantiated()),
                   anyOf(hasAttr(attr::AssumeAligned), hasAttr(attr::ReturnsNonNull), hasAttr(attr::AllocSize),
                         hasAttr(attr::AllocAlign), hasAttr(attr::NonNull), hasAnyParameter(hasAttr(attr::NonNull))))
          .bind("promiseattr"),
      this);
  // Symbol attributes (Rust 2024's `#[unsafe(no_mangle)]`, `export_name`, `link_section`): a definition that
  // exports an unmangled name, names its own symbol, or places itself in a section.
  finder->addMatcher(functionDecl(isDefinition(), unless(isImplicit()), unless(isInstantiated())).bind("symbol"), this);
  finder->addMatcher(
      varDecl(isDefinition(), hasGlobalStorage(), unless(isImplicit()), unless(isInstantiated())).bind("symbol"), this);
  finder->addMatcher(varDecl(unless(isImplicit()), unless(isInstantiated())).bind("arraydecl"), this);
  finder->addMatcher(fieldDecl(unless(isImplicit()), unless(isInstantiated())).bind("arraydecl"), this);
  finder->addMatcher(fieldDecl(unless(isImplicit())).bind("mutablefield"), this);
  // Every RELOCO_UNSAFE mark gives its reason.
  finder->addMatcher(decl(unless(isInstantiated())).bind("marked"), this);
  finder->addMatcher(stmt(unless(isInTemplateInstantiation()), attributedStmt()).bind("block"), this);
}

void UnsafeCheck::check(const MatchFinder::MatchResult &result) {
  regions_->collect(*result.Context);
  const SourceManager &sm = *result.SourceManager;
  auto reasonless = [&](const AnnotateAttr *a) {
    if (!a || !unsafeReason(a).empty() || sm.isInSystemHeader(sm.getExpansionLoc(a->getLocation())))
      return;
    diag(a->getLocation(), "RELOCO_UNSAFE needs a reason: say why the code is sound (an unsafe function: what its "
                           "callers must ensure)");
  };
  if (const auto *d = result.Nodes.getNodeAs<Decl>("marked")) {
    reasonless(unsafeMark(d));
    return;
  }
  if (const auto *b = result.Nodes.getNodeAs<AttributedStmt>("block")) {
    reasonless(unsafeMark(b->getAttrs()));
    bool assume = false;
    for (const Attr *a : b->getAttrs())
      assume = assume || llvm::isa<CXXAssumeAttr>(a);
    const SourceLocation at = b->getBeginLoc();
    if (!assume || sm.isInSystemHeader(sm.getExpansionLoc(at)) || regions_->contains(sm, at))
      return;
    if (!reported_.insert({sm.getExpansionLoc(at).getRawEncoding(), 5U}).second)
      return;
    if (const Decl *d = enclosing(result, b); d)
      if (const UnsafeFn uf = unsafeFunctionOf(d); uf.fn) {
        reportInUnsafeFn(at, "a promise to the optimizer ([[assume]])", uf, sm);
        return;
      }
    diag(at, "a promise to the optimizer ([[assume]]) outside unsafe code: if it is false the behaviour is "
             "undefined; check it with RELOCO_ASSERT, or mark the code RELOCO_UNSAFE(\"why it holds\")");
    return;
  }
  if (const auto *spec = result.Nodes.getNodeAs<ClassTemplateSpecializationDecl>("impl")) {
    const SourceLocation at = spec->getLocation();
    if (!spec->isThisDeclarationADefinition() || at.isInvalid() || sm.isInSystemHeader(sm.getExpansionLoc(at)) ||
        unsafeMark(spec))
      return;
    const ClassTemplateDecl *trait = spec->getSpecializedTemplate();
    bool unsafeTrait = false;
    for (const TagDecl *r : trait->getTemplatedDecl()->redecls())
      unsafeTrait = unsafeTrait || unsafeMark(r);
    if (!unsafeTrait)
      return;
    // A specialization that only says no (std::false_type) promises nothing: Rust's negative impl.
    bool negative = spec->getNumBases() > 0;
    for (const CXXBaseSpecifier &b : spec->bases()) {
      const auto *ic = llvm::dyn_cast_or_null<ClassTemplateSpecializationDecl>(b.getType()->getAsCXXRecordDecl());
      const bool no = ic && ic->getIdentifier() && ic->getName() == "integral_constant" &&
                      ic->getTemplateArgs().size() == 2 &&
                      ic->getTemplateArgs()[1].getKind() == TemplateArgument::Integral &&
                      ic->getTemplateArgs()[1].getAsIntegral() == 0;
      negative = negative && no;
    }
    if (negative)
      return;
    // is_from_bytes is derived, as #[derive(FromBytes)]: a specialization for a qualified or array form of a type
    // that forwards to the trait for that type (`const T`, `T[N]`) promises nothing of its own; one whose type is
    // from bytes field by field is checked here. Forwarding for another type (`box<T> : is_from_bytes<T>`, box
    // holding a T *) is a promise like any other.
    if (fromBytesTrait(trait)) {
      auto element = [](QualType t) {
        t = t.getCanonicalType().getUnqualifiedType();
        while (const auto *at = llvm::dyn_cast<ArrayType>(t.getTypePtr()))
          t = at->getElementType().getCanonicalType().getUnqualifiedType();
        return t;
      };
      const TemplateArgumentList &own = spec->getTemplateArgs();
      bool forwards = spec->getNumBases() == 1 && own.size() == 1 && own[0].getKind() == TemplateArgument::Type;
      if (forwards) {
        const QualType base = spec->bases_begin()->getType();
        const auto *dep = base->getAs<TemplateSpecializationType>();
        const auto *bs = llvm::dyn_cast_or_null<ClassTemplateSpecializationDecl>(base->getAsCXXRecordDecl());
        const TemplateDecl *td = dep  ? dep->getTemplateName().getAsTemplateDecl()
                                 : bs ? bs->getSpecializedTemplate()
                                      : nullptr;
        llvm::ArrayRef<TemplateArgument> args;
        if (dep)
          args = dep->template_arguments();
        else if (bs)
          args = bs->getTemplateArgs().asArray();
        forwards = td && td->getCanonicalDecl() == trait->getCanonicalDecl() && args.size() == 1 &&
                   args[0].getKind() == TemplateArgument::Type &&
                   element(args[0].getAsType()) == element(own[0].getAsType()) &&
                   args[0].getAsType().getCanonicalType() != own[0].getAsType().getCanonicalType();
      }
      if (forwards)
        return;
      if (spec->getTemplateArgs().size() == 1 && spec->getTemplateArgs()[0].getKind() == TemplateArgument::Type &&
          !llvm::isa<ClassTemplatePartialSpecializationDecl>(spec)) {
        const QualType of = spec->getTemplateArgs()[0].getAsType();
        std::string why;
        const CXXRecordDecl *rd = of->getAsCXXRecordDecl();
        bool ok = rd && rd->hasDefinition();
        if (ok) {
          for (const CXXBaseSpecifier &b : rd->getDefinition()->bases())
            if (ok && !fromBytes(b.getType(), trait, why)) {
              ok = false;
              why = "its base " + why;
            }
          for (const FieldDecl *f : rd->getDefinition()->fields())
            if (ok && !fromBytes(f->getType(), trait, why)) {
              ok = false;
              why = "its field '" + f->getNameAsString() + "': " + why;
            }
        } else {
          ok = fromBytes(of, trait, why);
        }
        if (ok)
          return;
        if (!reported_.insert({sm.getExpansionLoc(at).getRawEncoding(), 3U}).second)
          return;
        diag(at, "'%0' is declared from bytes, but %1; as #[derive(FromBytes)], every base and field must be from "
                 "bytes, or the impl is unsafe: mark it RELOCO_UNSAFE(\"why every bit pattern is a value\")")
            << of.getAsString(PrintingPolicy(result.Context->getLangOpts())) << why;
        return;
      }
    }
    if (!reported_.insert({sm.getExpansionLoc(at).getRawEncoding(), 3U}).second)
      return;
    diag(at, "a specialization of the unsafe trait '%0' outside unsafe code: it promises what the trait states, "
             "which no check can prove; mark it RELOCO_UNSAFE(\"why it holds\")")
        << trait->getName();
    return;
  }
  if (const auto *fd = result.Nodes.getNodeAs<FunctionDecl>("promiseattr")) {
    const AnnotateAttr *why = nullptr;
    for (const auto *an : fd->specific_attrs<AnnotateAttr>())
      if (an->getAnnotation() == "reloco_unsafe_attr")
        why = an;
    // A definition of the global operator new inherits the promises of its implicit declaration, which are the
    // language's own (Rust's GlobalAlloc states them in the trait), or <new>'s: an inherited promise is judged where it
    // is written.
    bool written = false;
    auto look = [&](const Decl *d) {
      for (const Attr *a : d->attrs())
        written |= llvm::isa<AssumeAlignedAttr, ReturnsNonNullAttr, AllocSizeAttr, AllocAlignAttr, NonNullAttr>(a) &&
                   !a->isImplicit() && !a->isInherited() && a->getLocation().isValid();
    };
    look(fd);
    for (const ParmVarDecl *p : fd->parameters())
      look(p);
    if (!written)
      return;
    const SourceLocation at = fd->getLocation();
    if ((why && !unsafeReason(why).empty()) || sm.isInSystemHeader(sm.getExpansionLoc(at)) ||
        !reported_.insert({sm.getExpansionLoc(at).getRawEncoding(), 6U}).second)
      return;
    diag(at, "a promise attribute (assume_aligned, returns_nonnull, nonnull, alloc_size, alloc_align) without a "
             "reason: the optimizer trusts it unchecked; give it RELOCO_UNSAFE_ATTR(\"why it holds\"), or use the "
             "reloco macro, which takes one");
    return;
  }
  if (const auto *dd = result.Nodes.getNodeAs<DeclaratorDecl>("symbol")) {
    const SourceLocation at = dd->getLocation();
    if (at.isInvalid() || sm.isInSystemHeader(sm.getExpansionLoc(at)))
      return;
    const auto *fd = llvm::dyn_cast<FunctionDecl>(dd);
    const auto *vd = llvm::dyn_cast<VarDecl>(dd);
    if (fd && fd->isMain())
      return;
    const bool exported = (fd ? fd->isExternC() : vd && vd->isExternC()) && dd->hasExternalFormalLinkage();
    const char *what = exported                      ? "an unmangled exported symbol (extern \"C\")"
                       : dd->hasAttr<AsmLabelAttr>() ? "a symbol named by an asm label"
                       : dd->hasAttr<AliasAttr>()    ? "an alias of another symbol"
                       : dd->hasAttr<SectionAttr>()  ? "a definition placed in a named section"
                                                     : nullptr;
    if (!what)
      return;
    // RELOCO_UNSAFE_ATTR("why") on any declaration of it: a header declaring the export is a fine place.
    for (const Decl *r : dd->redecls())
      for (const auto *an : r->specific_attrs<AnnotateAttr>())
        if (an->getAnnotation() == "reloco_unsafe_attr" && !unsafeReason(an).empty())
          return;
    if (!reported_.insert({sm.getExpansionLoc(at).getRawEncoding(), 7U}).second)
      return;
    diag(at, "%0 outside unsafe code: another definition of the same name, or a section the linker does not expect, "
             "is undefined behaviour no check can see (Rust 2024: #[unsafe(no_mangle)], #[unsafe(link_section)]); "
             "give the definition or a declaration of it RELOCO_UNSAFE_ATTR(\"why the symbol is sound\")")
        << what;
    return;
  }
  if (const auto *rd = result.Nodes.getNodeAs<CXXRecordDecl>("synctag")) {
    bool sync = false;
    for (const auto *an : rd->specific_attrs<AnnotateAttr>())
      sync = sync || an->getAnnotation() == "reloco_sync";
    const SourceLocation at = rd->getLocation();
    if (!sync || unsafeMark(rd) || sm.isInSystemHeader(sm.getExpansionLoc(at)) ||
        !reported_.insert({sm.getExpansionLoc(at).getRawEncoding(), 4U}).second)
      return;
    diag(at, "a class declared Sync (RELOCO_SYNC) outside unsafe code: sharing it between threads is a promise no "
             "check can prove; mark it RELOCO_UNSAFE(\"why every change is synchronized\")");
    return;
  }
  if (const auto *fd = result.Nodes.getNodeAs<FieldDecl>("mutablefield")) {
    // Rust's UnsafeCell: a value changed through shared access, which no check follows. A primitive that
    // synchronizes itself (std::atomic, std::mutex) is sound to change so.
    const SourceLocation at = fd->getLocation();
    if (!fd->isMutable() || at.isInvalid() || sm.isInSystemHeader(sm.getExpansionLoc(at)) ||
        regions_->contains(sm, at) || unsafeMark(fd) || SendSync::selfSynchronizing(fd->getType()) ||
        fd->getParent()->isLambda())
      return;
    // A field of a template parameter's type (a `mutable Lock`) is decided per instantiation, with its own type; an
    // instantiated field whose pattern's type is not dependent was decided with the pattern.
    if (fd->getType()->isDependentType())
      return;
    if (const auto *spec = llvm::dyn_cast<ClassTemplateSpecializationDecl>(fd->getParent());
        spec && spec->getTemplateSpecializationKind() != TSK_ExplicitSpecialization) {
      const CXXRecordDecl *pattern = spec->getTemplateInstantiationPattern();
      const FieldDecl *from = nullptr;
      if (pattern && fd->getIdentifier())
        for (const FieldDecl *f : pattern->fields())
          if (f->getIdentifier() == fd->getIdentifier())
            from = f;
      if (!from || !from->getType()->isDependentType())
        return;
    }
    if (!reported_.insert({sm.getExpansionLoc(at).getRawEncoding(), 6U}).second)
      return;
    diag(at, "a mutable field outside unsafe code: it changes through shared (const) access, which nothing checks; "
             "hold the value in a cell, ref_cell, once_cell or a lock (their APIs are const: no mutable needed), or "
             "in an unsafe_cell, or mark the field RELOCO_UNSAFE(\"why changes through const are sound\")");
    return;
  }
  if (const auto *dd = result.Nodes.getNodeAs<DeclaratorDecl>("arraydecl")) {
    QualType t = dd->getType();
    if (const auto *pv = llvm::dyn_cast<ParmVarDecl>(dd))
      t = pv->getOriginalType(); // `int a[4]` is adjusted to a pointer: what was written is an array
    // A reference to an array carries its bound in its type (Rust's &[T; N]): a bounded view, not an array.
    if (!t->isArrayType())
      return;
    const SourceLocation at = dd->getLocation();
    if (at.isInvalid() || sm.isInSystemHeader(sm.getExpansionLoc(at)) || regions_->contains(sm, at) || unsafeMark(dd))
      return;
    if (const auto *vd = llvm::dyn_cast<VarDecl>(dd); vd && vd->isLocalVarDecl() == false && !vd->isFileVarDecl() &&
                                                      !llvm::isa<ParmVarDecl>(vd) && !vd->isStaticDataMember())
      return;
    // A parameter of an unsafe function: its signature, which states raw types (Rust: `unsafe fn f(a: *mut [T; 4])`).
    // A local there needs its own unsafe block, as the body is not unsafe code (Rust 2024).
    if (const DeclContext *dc = dd->getDeclContext();
        llvm::isa<ParmVarDecl>(dd) && dc && llvm::isa<FunctionDecl>(dc) && inUnsafeTier(llvm::cast<FunctionDecl>(dc)))
      return;
    if (!reported_.insert({sm.getExpansionLoc(at).getRawEncoding(), 0U}).second)
      return;
    diag(at, "a C array outside unsafe code: use reloco::array or a span, which carry their bounds, or mark the "
             "declaration RELOCO_UNSAFE(\"why it is sound\")");
    return;
  }
  const Stmt *s = result.Nodes.getNodeAs<Stmt>("op");
  llvm::StringRef what;
  std::string owned; // a message made here, which what views
  bool atUse = false; // a system macro builds it (setjmp, va_arg): reported where the macro is used
  if (const auto *a = result.Nodes.getNodeAs<Stmt>("arith")) {
    if (notRunAsWritten(a, *result.Context) || rangeForStep(a, *result.Context))
      return;
    if (const auto *e = llvm::dyn_cast<Expr>(a); e && e->getType()->isPointerType() && provenOffset(e, *result.Context))
      return; // a constant step within a living array: the compiler proves it stays in bounds
    s = a;
    what = "pointer arithmetic";
  } else if (const auto *as = result.Nodes.getNodeAs<ArraySubscriptExpr>("subscript")) {
    if (!uncheckedSubscript(as, *result.Context) || notRunAsWritten(as, *result.Context))
      return;
    s = as;
    what = "an unchecked subscript";
  } else if (const auto *u = result.Nodes.getNodeAs<UnaryOperator>("deref")) {
    if (!rawObjectPointer(u->getSubExpr()) || notRunAsWritten(u, *result.Context) || rangeForStep(u, *result.Context) ||
        provenElement(u->getSubExpr(), *result.Context))
      return;
    s = u;
    what = "a raw pointer dereference";
  } else if (const auto *m = result.Nodes.getNodeAs<MemberExpr>("arrow")) {
    if (!rawObjectPointer(m->getBase()) || notRunAsWritten(m, *result.Context) ||
        provenElement(m->getBase(), *result.Context))
      return;
    s = m;
    what = "a raw pointer dereference";
  } else if (const auto *fm = result.Nodes.getNodeAs<MemberExpr>("field")) {
    const auto *fd = llvm::cast<FieldDecl>(fm->getMemberDecl());
    if (unionRead(fm, *result.Context) && !notRunAsWritten(fm, *result.Context)) {
      s = fm;
      what = "a read of a union member";
    } else if (fd->getAccess() != AS_public || !unsafeFieldType(fd->getType()) ||
               notRunAsWritten(fm, *result.Context) || !writtenPlace(fm, *result.Context) ||
               insideClass(enclosing(result, fm), fd->getParent())) {
      return;
    } else {
      s = fm;
      what = "a write to a public field of an unsafe field type (a raw pointer, or a class with a public one)";
    }
  } else if (const auto *il = result.Nodes.getNodeAs<InitListExpr>("init")) {
    const InitListExpr *sem = il->isSemanticForm() ? il : il->getSemanticForm();
    const RecordDecl *rd = sem ? sem->getType()->getAsRecordDecl() : nullptr;
    if (!rd || rd->isUnion() || !il->isSemanticForm() || notRunAsWritten(il, *result.Context) ||
        insideClass(enclosing(result, il), rd))
      return;
    // T x{t} with a T is a copy, though clang writes it as a list of one.
    if (sem->getNumInits() == 1 && result.Context->hasSameUnqualifiedType(sem->getInit(0)->getType(), sem->getType()))
      return;
    unsigned i = 0;
    if (const auto *cxx = llvm::dyn_cast<CXXRecordDecl>(rd))
      i = cxx->getNumBases(); // aggregate bases come first
    for (const FieldDecl *fd : rd->fields()) {
      if (i >= sem->getNumInits())
        break;
      const Expr *init = sem->getInit(i++)->IgnoreParenImpCasts();
      // A default member initializer is the class's own code, written inside it.
      if (fd->getAccess() != AS_public || !unsafeFieldType(fd->getType()) || llvm::isa<ImplicitValueInitExpr>(init) ||
          llvm::isa<InitListExpr>(init) || llvm::isa<CXXDefaultInitExpr>(init) ||
          init->isNullPointerConstant(*result.Context, Expr::NPC_ValueDependentIsNull))
        continue;
      s = init;
      what =
          "an initialization of a public field of an unsafe field type (a raw pointer, or a class with a public one)";
      break;
    }
  } else if (const auto *ce = result.Nodes.getNodeAs<ExplicitCastExpr>("cast")) {
    if (notRunAsWritten(ce, *result.Context))
      return;
    if (aliasingCast(ce) || castsAwayConst(ce, *result.Context)) {
      s = ce;
      what = "a cast that aliases memory (reinterpret_cast, const_cast, a downcast, a cast from void *)";
    } else if (unfixedEnum(ce->getType()) && !unfixedEnum(ce->getSubExpr()->IgnoreParenImpCasts()->getType()) &&
               (ce->getCastKind() == CK_IntegralCast || ce->getCastKind() == CK_FloatingToIntegral)) {
      // A constant the enum holds is proven at compile time.
      if (Expr::EvalResult r; !ce->getSubExpr()->isValueDependent() &&
                              ce->getSubExpr()->EvaluateAsInt(r, *result.Context) &&
                              enumHolds(ce->getType(), r.Val.getInt()))
        return;
      s = ce;
      what = "a conversion to an enum without a fixed underlying type, of a value it may not hold";
    } else {
      return;
    }
  } else if (const auto *g = result.Nodes.getNodeAs<DeclRefExpr>("global")) {
    const auto *vd = llvm::cast<VarDecl>(g->getDecl());
    if (!mutableGlobal(vd, traits_) || notRunAsWritten(g, *result.Context))
      return;
    // Taking its address makes a raw pointer, which is safe until it is used.
    if (DynTypedNodeList ps = result.Context->getParents(*g); !ps.empty())
      if (const auto *uo = ps[0].get<UnaryOperator>(); uo && uo->getOpcode() == UO_AddrOf)
        return;
    // Rust 2024 denies a reference to a `static mut` even in unsafe code (`static_mut_refs`): only places and raw
    // pointers reach it. Outside unsafe code the use is reported below anyway.
    if (const SourceLocation at = g->getLocation();
        !vd->getType().isConstant(*result.Context) && !sm.isInSystemHeader(sm.getExpansionLoc(at)) &&
        regions_->contains(sm, at) && referenceToGlobal(g, *result.Context)) {
      if (reported_.insert({sm.getExpansionLoc(at).getRawEncoding(), 6U}).second)
        diag(at, "a reference to the mutable global '%0', which unsafe code does not permit either (Rust 2024: "
                 "static_mut_refs): reach it through its address (`&%0`, a raw pointer), read or write it as a "
                 "place, or make it a synchronized type")
            << vd->getName();
      return;
    }
    s = g;
    const QualType vt = vd->getType().getNonReferenceType();
    if (std::string why; !vt->isDependentType() && vt.isConstant(*result.Context) &&
                         !traits_.holds(SendSync::sync, vt, &why)) {
      // A Rust static must be Sync: this one may change through shared access.
      owned = "a use of a const global or static variable whose type is not Sync";
      if (!why.empty())
        owned += " (" + why + ")";
      what = owned;
    } else {
      what = "a use of a mutable global or static variable";
    }
  } else if (s) {
    what = llvm::isa<CXXNewExpr>(s) ? "'new'" : "'delete'";
  } else if (const auto *c = result.Nodes.getNodeAs<CallExpr>("call")) {
    const FunctionDecl *fd = c->getDirectCallee();
    // An implicit or defaulted member (a copy of a struct with a C array copies it with memcpy) runs code nobody
    // wrote; the fields it copies are judged where they are declared.
    if (!fd || notRunAsWritten(c, *result.Context))
      return;
    // A facts entry declares it safe over raw pointers: safe where the arguments show what it promises.
    const std::optional<std::string> bounded = boundedCall(c, fd, *result.Context);
    if (bounded && bounded->empty() && uncheckedRange(fd, parameterArgs(c)).empty())
      return;
    if (bounded && !bounded->empty())
      what = reasons_.emplace_back(*bounded);
    else if (allocationFunction(fd))
      what = "a raw allocation function";
    else if (stackAllocation(fd))
      what = "alloca, whose size nothing checks against the room on the stack,";
    else if (llvm::StringRef ce = fd->isExternC() ? stdUnchecked(fd, parameterArgs(c), *result.Context) : "";
             !ce.empty())
      what = ce; // a C entry's own reason (std.rfacts: the allocator, the raw memory functions), not the generic one
    else if (unsafeToCall(fd))
      what = "a call into the unsafe tier";
    else if (llvm::StringRef pe = promiseOrEscape(fd); !pe.empty()) {
      what = pe;
      atUse = true;
    } else if (fd->getBuiltinID() == Builtin::BI__builtin_va_start ||
               fd->getBuiltinID() == Builtin::BI__builtin_va_end || fd->getBuiltinID() == Builtin::BI__builtin_va_copy)
      return; // given a va_list (itself unsafe to declare), these only start, copy and end it
    else if (foreignPointerFunction(fd))
      what = "a C function taking a raw pointer";
    else if (isStd(fd, "bit_cast") && invalidBits(c->getType()))
      what = "a bit_cast to a type some bit patterns of which are not values (bool, an enum, a pointer)";
    else if (llvm::StringRef u = stdUnchecked(fd, parameterArgs(c), *result.Context);
             !u.empty() && !rangeForStep(c, *result.Context) && !notRunAsWritten(c, *result.Context))
      what = u;
    else
      return;
    s = c;
  }
  if (const auto *ic = result.Nodes.getNodeAs<CallExpr>("indirect")) {
    const Expr *callee = ic->getCallee()->IgnoreParenImpCasts();
    if (const auto *u = llvm::dyn_cast<UnaryOperator>(callee); u && u->getOpcode() == UO_Deref)
      callee = u->getSubExpr()->IgnoreParenImpCasts(); // `(*fp)(...)`
    const ValueDecl *held = nullptr;
    if (const auto *m = llvm::dyn_cast<MemberExpr>(callee))
      held = m->getMemberDecl();
    else if (const auto *d = llvm::dyn_cast<DeclRefExpr>(callee))
      held = d->getDecl();
    if (!held || !unsafeMark(held) || notRunAsWritten(ic, *result.Context))
      return;
    s = ic;
    what = "a call through an unsafe function pointer";
  }
  if (const auto *ce = result.Nodes.getNodeAs<CXXConstructExpr>("ctor")) {
    if (unsafeToCall(ce->getConstructor())) {
      what = "a call into the unsafe tier";
    } else {
      what = stdUnchecked(ce->getConstructor(), llvm::ArrayRef(ce->getArgs(), ce->getNumArgs()), *result.Context);
      if (what.empty() || notRunAsWritten(ce, *result.Context))
        return;
    }
    s = ce;
  }
  if (const auto *e = result.Nodes.getNodeAs<Stmt>("escape")) {
    s = e;
    what = llvm::isa<AsmStmt>(e) ? "inline assembly" : "va_arg, which reads an argument as whatever type it names";
    atUse = true;
  }
  if (!s)
    return;
  SourceLocation loc = s->getBeginLoc();
  if (atUse && sm.isInSystemMacro(loc))
    loc = sm.getExpansionLoc(loc); // `setjmp(env)`, `va_arg(ap, int)`: report where the macro is used

  if (sm.isInSystemHeader(sm.getExpansionLoc(loc)) || regions_->contains(sm, loc))
    return;
  if (!reported_.insert({sm.getExpansionLoc(loc).getRawEncoding(), static_cast<unsigned>(what.size())}).second)
    return;
  const Decl *d = enclosing(result, s);
  if (const UnsafeFn uf = d ? unsafeFunctionOf(d) : UnsafeFn{}; uf.fn) {
    reportInUnsafeFn(loc, what, uf, sm);
    return;
  }
  diag(loc, "%0 outside unsafe code: go through an owner type, a span or a container, or mark the code "
            "RELOCO_UNSAFE(\"why it is sound\")")
      << what;
}

// Rust 2024 (`unsafe_op_in_unsafe_fn`): the body of an unsafe function is not unsafe code. The first report in a
// function carries the fix `cargo fix` makes: its body wrapped in one block that gives the function's reason.
void UnsafeCheck::reportInUnsafeFn(SourceLocation loc, llvm::StringRef what, const UnsafeFn &uf,
                                   const SourceManager &sm) {
  auto d = diag(loc, "%0 in the body of an unsafe function: calling the function is unsafe, but its body is not "
                     "unsafe code (Rust 2024); mark the operation RELOCO_UNSAFE(\"why it is sound\")")
           << what;
  const auto *body = llvm::dyn_cast_or_null<CompoundStmt>(uf.fn->getBody());
  if (!body || body->getLBracLoc().isMacroID() || body->getRBracLoc().isMacroID() ||
      !sm.isBeforeInTranslationUnit(body->getLBracLoc(), sm.getExpansionLoc(loc)) ||
      !sm.isBeforeInTranslationUnit(sm.getExpansionLoc(loc), body->getRBracLoc()) ||
      !wrapped_.insert(sm.getExpansionLoc(body->getLBracLoc()).getRawEncoding()).second)
    return;
  std::string reason;
  for (const char c : unsafeReason(uf.mark)) {
    if (c == '"' || c == '\\')
      reason += '\\';
    reason += c;
  }
  d << FixItHint::CreateInsertion(body->getLBracLoc().getLocWithOffset(1), " RELOCO_UNSAFE(\"" + reason + "\") {")
    << FixItHint::CreateInsertion(body->getRBracLoc(), "}\n");
}

} // namespace reloco::tidy
