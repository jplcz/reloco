// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// reloco-surprise, rule P7: who was given an allocator uses it, and does not ask for the default one.

#include "SurpriseCheck.h"

#include "clang/AST/ExprCXX.h"
#include "clang/AST/RecursiveASTVisitor.h"

using namespace clang;

namespace reloco::tidy {
namespace {

bool isAllocator(QualType t) {
  const CXXRecordDecl *rd = t.getNonReferenceType()->getAsCXXRecordDecl();
  return rd && rd->getIdentifier() && rd->getName() == "allocator_ref" &&
         rd->getQualifiedNameAsString() == "reloco::allocator_ref";
}

bool asksForDefault(const FunctionDecl *fn) {
  return fn && fn->getDeclName().isIdentifier() && fn->getName() == "default_allocator" &&
         fn->getQualifiedNameAsString() == "reloco::default_allocator";
}

bool takesOne(const FunctionDecl *fn) {
  return fn && llvm::any_of(fn->parameters(), [](const ParmVarDecl *p) { return isAllocator(p->getType()); });
}

// Whether an object of @p rd keeps an allocator: a member of that type, or a `get_allocator()` that needs the object.
// A static one belongs to a container without an allocator, and gives the default.
const NamedDecl *keptBy(const CXXRecordDecl *rd) {
  if (!rd || !(rd = rd->getDefinition()))
    return nullptr;
  for (const CXXMethodDecl *m : rd->methods())
    if (m->getDeclName().isIdentifier() && m->getName() == "get_allocator")
      return m->isStatic() ? nullptr : m;
  for (const FieldDecl *f : rd->fields())
    if (isAllocator(f->getType()))
      return f;
  for (const CXXBaseSpecifier &b : rd->bases())
    if (const NamedDecl *d = keptBy(b.getType()->getAsCXXRecordDecl()))
      return d;
  return nullptr;
}

// The same, or a class that is made with an allocator and gives it to a container among its members.
const NamedDecl *handedDown(const CXXRecordDecl *rd) {
  if (const NamedDecl *d = keptBy(rd))
    return d;
  rd = rd ? rd->getDefinition() : nullptr;
  const auto made = [](const CXXMethodDecl *m) {
    return takesOne(m) && (llvm::isa<CXXConstructorDecl>(m) || m->isStatic());
  };
  if (!rd || !llvm::any_of(rd->methods(), made))
    return nullptr;
  for (const FieldDecl *f : rd->fields())
    if (keptBy(f->getType()->getAsCXXRecordDecl()))
      return f;
  return nullptr;
}

// Whether there is a way to hand an allocator to what @p fn does: another constructor, an overload, or the
// `try_allocate()` of a `try_create()`.
bool couldTakeOne(const FunctionDecl *fn) {
  if (const auto *c = llvm::dyn_cast<CXXConstructorDecl>(fn))
    return llvm::any_of(c->getParent()->ctors(), takesOne);
  if (!fn->getDeclName().isIdentifier())
    return false;
  const llvm::StringRef name = fn->getName();
  std::string other = name.str();
  if (const std::size_t at = other.find("create"); at != std::string::npos)
    other.replace(at, 6, "allocate");
  for (const Decl *d : fn->getDeclContext()->decls()) {
    const auto *t = llvm::dyn_cast<FunctionTemplateDecl>(d);
    const auto *o = t ? t->getTemplatedDecl() : llvm::dyn_cast<FunctionDecl>(d);
    if (o && o->getDeclName().isIdentifier() && (o->getName() == name || o->getName() == other) && takesOne(o))
      return true;
  }
  return false;
}

// `construction_helpers` picks what a type offers, and may only pass its arguments on.
bool picksForAnyType(const FunctionDecl *fn) {
  const auto *m = llvm::dyn_cast<CXXMethodDecl>(fn);
  return m && m->getParent()->getQualifiedNameAsString() == "reloco::construction_helpers";
}

// What gives @p fn an allocator: a parameter, or the object it is called on.
const NamedDecl *givenTo(const FunctionDecl *fn) {
  for (const ParmVarDecl *p : fn->parameters())
    if (isAllocator(p->getType()))
      return p;
  const auto *m = llvm::dyn_cast<CXXMethodDecl>(fn);
  if (!m || m->isStatic() || llvm::isa<CXXConstructorDecl>(m) || m->getParent()->isLambda())
    return nullptr;
  return handedDown(m->getParent());
}

struct Asks : RecursiveASTVisitor<Asks> {
  // Where the default allocator is asked for, and by what: null for a call that is written out.
  llvm::SmallVector<std::pair<SourceLocation, const FunctionDecl *>, 4> at;
  bool deep = true;

  bool shouldVisitTemplateInstantiations() const { return true; }
  bool shouldVisitImplicitCode() const { return true; }

  // Reported where the call is, and not in the declaration that has the argument.
  bool TraverseCXXDefaultArgExpr(CXXDefaultArgExpr *) { return true; }
  // The members of an aggregate, `entry e;`: it takes no allocator, and what it is filled with has one.
  bool TraverseCXXDefaultInitExpr(CXXDefaultInitExpr *) { return true; }

  // Only what runs: the default arguments of its own parameters are for its callers.
  void within(const FunctionDecl *fn) {
    if (const auto *c = llvm::dyn_cast<CXXConstructorDecl>(fn))
      for (const CXXCtorInitializer *i : c->inits()) {
        const auto *d = llvm::dyn_cast<CXXDefaultInitExpr>(i->getInit());
        TraverseStmt(d ? const_cast<Expr *>(d->getExpr()) : i->getInit());
      }
    TraverseStmt(fn->getBody());
  }

  // A function without an allocator of its own that asks: `try_create()`, a default constructor.
  static bool front(const FunctionDecl *fn) {
    const FunctionDecl *body = nullptr;
    if (!fn || !fn->hasBody(body) || givenTo(body) ||
        (body->getDeclName().isIdentifier() && body->getName() == "get_allocator"))
      return false;
    Asks inner;
    inner.deep = false;
    inner.within(body);
    return !inner.at.empty();
  }
  static bool byArgument(const Expr *arg) {
    const auto *d = llvm::dyn_cast<CXXDefaultArgExpr>(arg);
    if (!d || !isAllocator(d->getType()))
      return false;
    Asks inner;
    inner.deep = false;
    inner.TraverseStmt(const_cast<Expr *>(d->getExpr()));
    return !inner.at.empty();
  }
  template <typename Call> void look(const Call *c, const FunctionDecl *fn) {
    if (asksForDefault(fn)) {
      at.push_back({c->getBeginLoc(), nullptr});
      return;
    }
    for (const Expr *a : c->arguments())
      if (byArgument(a)) {
        at.push_back({c->getBeginLoc(), fn});
        return;
      }
    // The frames of coroutines are allocated once for the whole program (see reloco/coroutine.hpp).
    if (deep && fn && fn->getOverloadedOperator() != OO_New && couldTakeOne(fn) && front(fn))
      at.push_back({c->getBeginLoc(), fn});
  }
  bool VisitCallExpr(CallExpr *c) {
    look(c, c->getDirectCallee());
    return true;
  }
  bool VisitCXXConstructExpr(CXXConstructExpr *c) {
    look(c, c->getConstructor());
    return true;
  }
};

} // namespace

void SurpriseCheck::otherAllocator(const FunctionDecl *fn) {
  if (fn->isDefaulted() || fn->isDependentContext() || picksForAnyType(fn))
    return;
  const NamedDecl *given = givenTo(fn);
  if (!given)
    return;
  Asks asks;
  asks.within(fn);
  for (const auto &[at, by] : asks.at) {
    if (at.isInvalid() || !once(at))
      continue;
    if (by)
      diag(at,
           "%0 takes its memory from the default allocator, and not from that of %1, which is at hand: pass that on")
          << by << given;
    else
      diag(at, "this asks for the default allocator, and not for that of %0, which is at hand: use that") << given;
  }
}

} // namespace reloco::tidy
