// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

// RELOCO_KEPT handles (allocator_ref): whoever receives one keeps it, so an object built from one borrows what the
// handle was made from for as long as the object lives. Shared by reloco-borrow-check, reloco-escaping-local and
// reloco-member-order.

#include "clang/AST/Attr.h"
#include "clang/AST/DeclCXX.h"
#include "clang/AST/DeclTemplate.h"
#include "clang/AST/Expr.h"
#include "clang/AST/ExprCXX.h"

#include <vector>

namespace reloco::tidy::kept {

inline const clang::Expr *strip(const clang::Expr *e) {
  using namespace clang;
  while (e) {
    const Expr *next = e->IgnoreParenImpCasts();
    if (const auto *m = llvm::dyn_cast<MaterializeTemporaryExpr>(next))
      next = m->getSubExpr();
    else if (const auto *b = llvm::dyn_cast<CXXBindTemporaryExpr>(next))
      next = b->getSubExpr();
    else if (const auto *c = llvm::dyn_cast<ExprWithCleanups>(next))
      next = c->getSubExpr();
    else if (const auto *f = llvm::dyn_cast<CXXFunctionalCastExpr>(next);
             f && (f->getCastKind() == CK_NoOp || f->getCastKind() == CK_ConstructorConversion))
      next = f->getSubExpr();
    if (next == e)
      return e;
    e = next;
  }
  return e;
}

// A RELOCO_KEPT handle type.
inline bool isHandle(clang::QualType t) {
  const clang::CXXRecordDecl *rd =
      t.isNull() ? nullptr : t.getNonReferenceType().getCanonicalType()->getAsCXXRecordDecl();
  if (!rd)
    return false;
  for (const auto *a : rd->specific_attrs<clang::AnnotateAttr>())
    if (a->getAnnotation() == "reloco_kept")
      return true;
  return false;
}

// Whether an object of type `t` can keep a handle: it (or a base, a member, or a type it wraps such as the T of
// result<T>) has a field of that type. A call returning anything else (a bool, a test assertion) only used it.
inline bool canKeep(clang::QualType t, unsigned depth = 0) {
  using namespace clang;
  const CXXRecordDecl *rd =
      t.isNull() || depth > 4 ? nullptr : t.getNonReferenceType().getCanonicalType()->getAsCXXRecordDecl();
  if (!rd || !rd->hasDefinition())
    return false;
  if (isHandle(t))
    return true;
  // A pointer, view or reference_wrapper refers to its T without owning it: it keeps no handle of its own.
  if (rd->hasAttr<PointerAttr>() || (rd->isInStdNamespace() && rd->getIdentifier() && rd->getName() == "reference_wrapper"))
    return false;
  for (const FieldDecl *f : rd->fields())
    if (canKeep(f->getType(), depth + 1))
      return true;
  for (const CXXBaseSpecifier &b : rd->bases())
    if (canKeep(b.getType(), depth + 1))
      return true;
  if (const auto *spec = llvm::dyn_cast<ClassTemplateSpecializationDecl>(rd))
    for (const TemplateArgument &a : spec->getTemplateArgs().asArray())
      if (a.getKind() == TemplateArgument::Type && canKeep(a.getAsType(), depth + 1))
        return true;
  return false;
}

// RELOCO_LIFETIMEBOUND on the implicit object parameter (written after the parameter list: a type attribute).
inline bool thisLifetimeBound(const clang::FunctionDecl *fd) {
  using namespace clang;
  const auto *md = llvm::dyn_cast_or_null<CXXMethodDecl>(fd);
  if (!md || md->isStatic())
    return false;
  if (md->hasAttr<LifetimeBoundAttr>())
    return true;
  for (QualType t = md->getType();;) {
    if (const auto *at = llvm::dyn_cast<AttributedType>(t.getTypePtr()); at && at->getAttrKind() == attr::LifetimeBound)
      return true;
    const QualType next = t.getSingleStepDesugaredType(md->getASTContext());
    if (next == t)
      return false;
    t = next;
  }
}

inline bool isMoveOrForward(const clang::FunctionDecl *fd) {
  if (!fd || !fd->isInStdNamespace() || !fd->getIdentifier())
    return false;
  return fd->getName() == "move" || fd->getName() == "forward";
}

// The objects the value of `e` keeps borrowed through handles: `vector<int>(arena.ref())` keeps `arena`;
// `make_vec(arena)` keeps `arena` when that parameter is RELOCO_LIFETIMEBOUND; `pick(arena)` (returning a handle) the
// same; a local handle variable what it was made from. A handle copied from storage elsewhere (`v.get_allocator()`,
// a parameter) borrows nothing of this function: it yields nothing.
inline void origins(const clang::Expr *e, std::vector<const clang::Expr *> &out, unsigned depth = 0) {
  using namespace clang;
  e = strip(e);
  if (!e || depth > 8)
    return;
  const QualType t = e->getType();
  if (t.isNull() || t->isDependentType())
    return;
  const bool handle = isHandle(t);
  if (!handle && !canKeep(t))
    return;
  if (const auto *ce = llvm::dyn_cast<CXXConstructExpr>(e)) {
    for (const Expr *a : ce->arguments())
      origins(a, out, depth + 1);
    return;
  }
  if (const auto *il = llvm::dyn_cast<InitListExpr>(e)) {
    for (const Expr *a : il->inits())
      origins(a, out, depth + 1);
    return;
  }
  if (const auto *dre = llvm::dyn_cast<DeclRefExpr>(e)) {
    if (const auto *v = llvm::dyn_cast<VarDecl>(dre->getDecl());
        handle && v && v->hasLocalStorage() && !llvm::isa<ParmVarDecl>(v) && v->getInit())
      origins(v->getInit(), out, depth + 1);
    return;
  }
  const auto *call = llvm::dyn_cast<CallExpr>(e);
  const FunctionDecl *fd = call ? call->getDirectCallee() : nullptr;
  if (!fd)
    return;
  if (isMoveOrForward(fd)) {
    if (call->getNumArgs() == 1)
      origins(call->getArg(0), out, depth + 1);
    return;
  }
  const auto *oc = llvm::dyn_cast<CXXOperatorCallExpr>(call);
  const bool memberOp = oc && llvm::isa<CXXMethodDecl>(fd);
  const Expr *object = nullptr;
  if (const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(call))
    object = mc->getImplicitObjectArgument();
  else if (memberOp && call->getNumArgs() > 0)
    object = call->getArg(0);
  if (fd->getReturnType()->isReferenceType()) {
    // `make(alloc).value()`, `*make(alloc)`: an accessor of a temporary hands out part of it.
    if (object && strip(object)->isPRValue())
      origins(object, out, depth + 1);
    return;
  }
  if (object && thisLifetimeBound(fd))
    out.push_back(object); // `arena.ref()`
  const unsigned skip = memberOp ? 1u : 0u;
  for (unsigned i = skip; i < call->getNumArgs() && i - skip < fd->getNumParams(); ++i) {
    const Expr *arg = call->getArg(i);
    const QualType at = arg->getType();
    if (fd->getParamDecl(i - skip)->hasAttr<LifetimeBoundAttr>() && !isHandle(at))
      out.push_back(arg); // `make_vec(arena)`: the result borrows the argument itself
    origins(arg, out, depth + 1);
  }
}

inline std::vector<const clang::Expr *> origins(const clang::Expr *e) {
  std::vector<const clang::Expr *> out;
  origins(e, out);
  return out;
}

} // namespace reloco::tidy::kept
