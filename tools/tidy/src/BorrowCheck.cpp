// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

// reloco-borrow-check: best-effort, intra-procedural emulation of Rust's borrow rules.
//
//  * A *borrow* is a local reference / raw pointer / gsl::Pointer view (span, string_view, value_ref...)
//    initialised from a *place*: a local or parameter plus an optional field path.
//  * A borrow is live (non-lexical lifetimes) from its initialiser to its last use; a use inside a loop
//    that does not contain the borrow's declaration extends the borrow to the end of that loop.
//  * While a shared borrow is live, mutating an overlapping place is an error; while a mutable borrow
//    is live, any other use of an overlapping place is an error. Disjoint field paths do not overlap.
//  * `for (auto &e : c)` borrows `c` for the whole loop body, which catches iterator invalidation.
//
// Exemptions: RELOCO_BORROW_EXEMPT on a function or class, RELOCO_BEGIN/END_UNSAFE_CODE,
// RELOCO_BEGIN/END_UNSAFE_BUFFER_USAGE, unsafe_* / RELOCO_UNSAFE_BUFFER_USAGE functions, NOLINT.

#include "Checks.h"
#include "KeptHandle.h"

#include "LifetimeNames.h"
#include "clang/AST/Attr.h"
#include "clang/AST/ParentMapContext.h"
#include "clang/AST/RecursiveASTVisitor.h"
#include "llvm/ADT/SmallVector.h"

#include <algorithm>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace reloco::tidy {

namespace {

// The root of a place is a tracked local/parameter, or the enclosing method standing for `this`.
struct Place {
  const ValueDecl *var = nullptr;
  llvm::SmallVector<const FieldDecl *, 2> path;
  // The place is the object a pointer at `var.path` points to (reached through `*p` / `p->`), not `var.path` itself.
  bool pointee = false;

  explicit operator bool() const { return var != nullptr; }

  // One path is a prefix of the other: the places share storage. A pointee is another object than the pointer's own
  // storage, so it only compares with a pointee of the same pointer.
  [[nodiscard]] bool overlaps(const Place &o) const {
    if (var != o.var || pointee != o.pointee)
      return false;
    if (pointee)
      return path == o.path;
    const size_t n = std::min(path.size(), o.path.size());
    return std::equal(path.begin(), path.begin() + static_cast<std::ptrdiff_t>(n), o.path.begin());
  }
};

const Expr *strip(const Expr *e) {
  while (e) {
    const Expr *next = e->IgnoreParenImpCasts();
    if (const auto *m = llvm::dyn_cast<MaterializeTemporaryExpr>(next))
      next = m->getSubExpr();
    else if (const auto *b = llvm::dyn_cast<CXXBindTemporaryExpr>(next))
      next = b->getSubExpr();
    else if (const auto *c = llvm::dyn_cast<ExprWithCleanups>(next))
      next = c->getSubExpr();
    else if (const auto *f = llvm::dyn_cast<CXXFunctionalCastExpr>(next))
      next = f->getSubExpr();
    if (next == e)
      return e;
    e = next;
  }
  return e;
}

// A class with a RELOCO_LT(name) field holds a borrow: it behaves like a view for the borrow checker.
bool isLabelledHandle(const CXXRecordDecl *rd) {
  if (!rd || !rd->hasDefinition())
    return false;
  for (const FieldDecl *f : rd->fields())
    for (const std::string &n : declLifetimes(f))
      if (n != "static")
        return true;
  return false;
}

// Whether some field of `rd` carries one of the labels in `names` (the labelled result is then read out of the
// object's stored borrow rather than out of the object itself).
bool fieldCarries(const CXXRecordDecl *rd, const LifetimeSet &names) {
  if (!rd || !rd->hasDefinition())
    return false;
  for (const FieldDecl *f : rd->fields())
    if (sharesLifetime(declLifetimes(f), names))
      return true;
  return false;
}

// A class with a reference member holds a borrow, as a Rust struct with a reference field has a lifetime parameter.
bool hasReferenceMember(const CXXRecordDecl *rd) {
  if (!rd || !rd->hasDefinition() || rd->isLambda())
    return false;
  for (const FieldDecl *f : rd->fields())
    if (f->getType()->isReferenceType())
      return true;
  return false;
}

// Whether constructor parameter `i` is bound to a reference member: annotated RELOCO_LIFETIMEBOUND, or (the
// constructor's lifetime elision) the definition initialises a reference member straight from it (`s(x)`).
bool ctorBindsReference(const CXXConstructorDecl *ctor, unsigned i) {
  if (!ctor || i >= ctor->getNumParams() || !ctor->getParamDecl(i)->getType()->isReferenceType())
    return false;
  for (const FunctionDecl *r : ctor->redecls())
    if (r->getParamDecl(i)->hasAttr<LifetimeBoundAttr>())
      return true;
  const auto *def = llvm::dyn_cast_or_null<CXXConstructorDecl>(ctor->getDefinition());
  if (!def)
    return false;
  for (const CXXCtorInitializer *init : def->inits()) {
    const FieldDecl *f = init->getMember();
    if (!f || !f->getType()->isReferenceType() || !init->getInit())
      continue;
    const auto *dre = llvm::dyn_cast<DeclRefExpr>(init->getInit()->IgnoreParenImpCasts());
    if (dre && dre->getDecl() == def->getParamDecl(i))
      return true;
  }
  return false;
}

bool isAliasingType(QualType t, unsigned depth = 0);

// RELOCO_INTERIOR_MUTABLE: its non-const methods change it through any reference (Rust's `&self` with interior
// mutability), so calling them, or passing it by non-const reference, is a use and not a change.
bool isInteriorMutable(QualType t) {
  if (t.isNull())
    return false;
  t = t.getNonReferenceType();
  const CXXRecordDecl *rd = t.getCanonicalType()->getAsCXXRecordDecl();
  if (!rd || !rd->hasDefinition())
    return false;
  auto marked = [](const CXXRecordDecl *r) {
    for (const auto *a : r->specific_attrs<AnnotateAttr>())
      if (a->getAnnotation() == "reloco_interior_mutable")
        return true;
    if (const auto *spec = llvm::dyn_cast<ClassTemplateSpecializationDecl>(r))
      if (const ClassTemplateDecl *tmpl = spec->getSpecializedTemplate())
        for (const auto *a : tmpl->getTemplatedDecl()->specific_attrs<AnnotateAttr>())
          if (a->getAnnotation() == "reloco_interior_mutable")
            return true;
    return false;
  };
  if (marked(rd))
    return true;
  for (const CXXBaseSpecifier &b : rd->getDefinition()->bases())
    if (const CXXRecordDecl *base = b.getType()->getAsCXXRecordDecl(); base && marked(base))
      return true;
  return false;
}

bool isStdReferenceWrapper(const CXXRecordDecl *rd) {
  if (!rd || !rd->getIdentifier() || rd->getName() != "reference_wrapper")
    return false;
  const auto *ns = llvm::dyn_cast<NamespaceDecl>(rd->getDeclContext()->getRedeclContext());
  while (ns && ns->isInline())
    ns = llvm::dyn_cast<NamespaceDecl>(ns->getDeclContext()->getRedeclContext());
  return ns && ns->getIdentifier() && ns->getName() == "std";
}

// The type argument that makes a wrapper borrow, as Rust's Option<&T> or Result<&T, E> borrows like &T: a reference,
// a reference_wrapper or a view. A raw pointer argument is a link (vector<node *>), not a borrow.
QualType borrowingTemplateArg(const CXXRecordDecl *rd, unsigned depth) {
  const auto *spec = llvm::dyn_cast_or_null<ClassTemplateSpecializationDecl>(rd);
  if (!spec || depth > 3)
    return {};
  for (const TemplateArgument &a : spec->getTemplateArgs().asArray())
    if (a.getKind() == TemplateArgument::Type && !a.getAsType()->isPointerType() &&
        isAliasingType(a.getAsType(), depth + 1))
      return a.getAsType();
  return {};
}

bool isAliasingType(QualType t, unsigned depth) {
  if (t.isNull() || t->isDependentType())
    return false;
  if (t->isReferenceType() || t->isPointerType())
    return true;
  const CXXRecordDecl *rd = t.getCanonicalType()->getAsCXXRecordDecl();
  return rd && rd->hasDefinition() &&
         (rd->hasAttr<PointerAttr>() || isLabelledHandle(rd) || hasReferenceMember(rd) || isStdReferenceWrapper(rd) ||
          (!rd->isLambda() && !borrowingTemplateArg(rd, depth).isNull()));
}

bool isTrackedVar(const VarDecl *v) {
  return v && v->hasLocalStorage() && !v->isImplicit();
}

// Resolves the storage an expression designates or aliases; empty when it is not rooted in a
// tracked local/parameter (temporaries, globals, heap, unknown calls).
QualType calleeReturn(const CallExpr *c) {
  const FunctionDecl *fd = c->getDirectCallee();
  return fd ? fd->getReturnType() : c->getType();
}

// The method whose `this` roots places in the function being analysed (null outside methods).
const ValueDecl *g_thisRoot = nullptr;

bool isThisRoot(const ValueDecl *v) { return llvm::isa_and_nonnull<FunctionDecl>(v); }

bool isInteriorMutable(QualType t);

bool isKeptHandle(QualType t) { return kept::isHandle(t); }
bool canKeepHandle(QualType t) { return kept::canKeep(t); }

// The borrowed object is RELOCO_INTERIOR_MUTABLE: whoever holds it only ever has shared access.
bool placeIsInteriorMutable(const Place &p) {
  if (!p.var || p.pointee)
    return false;
  if (!p.path.empty())
    return isInteriorMutable(p.path.back()->getType());
  return !llvm::isa<FunctionDecl>(p.var) && isInteriorMutable(p.var->getType());
}

bool rootIsConst(const ValueDecl *v) {
  if (const auto *md = llvm::dyn_cast_or_null<CXXMethodDecl>(v))
    return md->isConst();
  return v && v->getType().getNonReferenceType().isConstQualified();
}

// An iterator (a class with a nested `iterator_category`, as the standard requires) designates an element it does not
// own: `*it` is the element, not storage inside the iterator, even when the iterator type carries no gsl::Pointer.
bool isIteratorType(QualType t) {
  const CXXRecordDecl *rd = t.isNull() ? nullptr : t.getNonReferenceType().getCanonicalType()->getAsCXXRecordDecl();
  if (!rd || !rd->hasDefinition())
    return false;
  for (const Decl *d : rd->decls())
    if (const auto *nd = llvm::dyn_cast<TypedefNameDecl>(d); nd && nd->getName() == "iterator_category")
      return true;
  for (const CXXBaseSpecifier &b : rd->bases())
    if (isIteratorType(b.getType()))
      return true;
  return false;
}

// `p->` through an overloaded operator (a smart pointer or view): placeOf of that call already designates the pointee.
bool isOverloadedArrow(const Expr *e) {
  const auto *oc = llvm::dyn_cast_or_null<CXXOperatorCallExpr>(strip(e));
  return oc && oc->getOperator() == OO_Arrow;
}

// A non-owning link to another object: a raw pointer, or reloco::value_ptr, which stands in for one.
// A class that borrows only through its contents: a reference_wrapper, or a class template over a borrow
// (optional<T &>, result<reference_wrapper<T>>, an adaptor over a view). Not a view, labelled handle or reference holder.
bool isBorrowWrapper(QualType t) {
  const CXXRecordDecl *rd = t.isNull() ? nullptr : t.getCanonicalType()->getAsCXXRecordDecl();
  if (!rd || !rd->hasDefinition() || rd->isLambda() || rd->hasAttr<PointerAttr>() || isLabelledHandle(rd) ||
      hasReferenceMember(rd))
    return false;
  return isStdReferenceWrapper(rd) || !borrowingTemplateArg(rd, 0).isNull();
}

bool isLinkPointer(QualType t) {
  if (t.isNull())
    return false;
  if (t->isPointerType() || isBorrowWrapper(t))
    return true;
  const auto *spec = llvm::dyn_cast_or_null<ClassTemplateSpecializationDecl>(t.getCanonicalType()->getAsCXXRecordDecl());
  return spec && spec->getQualifiedNameAsString() == "reloco::value_ptr";
}

// Whether a pointer/view returned by `fd` keeps borrowing the receiver. A library method that returns a bare
// `T *` (or `reloco::value_ptr<T>`, or a wrapper such as `result<reference_wrapper<T>>`) without RELOCO_LIFETIMEBOUND
// hands out a handle to an object the receiver merely links to (intrusive-list `pop_front()`, a tree node's parent,
// an intrusive lookup), not to the receiver's own storage.
// Standard-library and other results keep the conservative answer.
bool receiverBorrowed(const FunctionDecl *fd) {
  if (!fd || !isLinkPointer(fd->getReturnType()) || fd->hasAttr<LifetimeBoundAttr>())
    return true;
  const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd);
  // A pointer returned by value that is the class's own element type is a copy of a stored value
  // (`atomic<T *>::load()`, `optional<T *>::value_or()`), not a pointer into the object.
  if (md && !fd->getReturnType()->isReferenceType())
    if (const auto *spec = llvm::dyn_cast<ClassTemplateSpecializationDecl>(md->getParent()))
      for (const TemplateArgument &a : spec->getTemplateArgs().asArray())
        if (a.getKind() == TemplateArgument::Type &&
            a.getAsType().getCanonicalType().getUnqualifiedType() ==
                fd->getReturnType().getCanonicalType().getUnqualifiedType())
          return false;
  if (md) {
    for (QualType t = md->getType();;) {
      if (const auto *at = llvm::dyn_cast<AttributedType>(t.getTypePtr()); at && at->getAttrKind() == attr::LifetimeBound)
        return true;
      const QualType next = t.getSingleStepDesugaredType(md->getASTContext());
      if (next == t)
        break;
      t = next;
    }
  }
  const DeclContext *dc = fd->getDeclContext()->getEnclosingNamespaceContext();
  while (dc && dc->getParent() && !dc->getParent()->isTranslationUnit())
    dc = dc->getParent()->getEnclosingNamespaceContext();
  const auto *ns = llvm::dyn_cast_or_null<NamespaceDecl>(dc);
  return ns && (ns->getName() == "std" || ns->getName() == "__gnu_cxx" || ns->getName() == "__cxx11");
}

Place placeOf(const Expr *e);

// Rust's lifetime elision for an unannotated free function: with exactly one reference, pointer or view parameter, a
// returned reference/pointer/view borrows from that parameter (`T &same(T &v)`, `const char *find(string_view s)`).
// Any lifetime annotation on the function replaces the rule; members follow the receiver instead (receiverBorrowed).
// A raw pointer parameter is a link, as everywhere else: `T *leftmost(T *node)` walks to another linked object.
bool elidedFlowsToReturn(const FunctionDecl *fd, unsigned i) {
  if (!fd || i >= fd->getNumParams() || !isAliasingType(fd->getReturnType()))
    return false;
  if (const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd); md && md->isInstance())
    return false;
  if (!declReturnLifetimes(fd).empty())
    return false;
  unsigned aliasing = 0;
  for (unsigned p = 0; p < fd->getNumParams(); ++p) {
    if (fd->getParamDecl(p)->hasAttr<LifetimeBoundAttr>() || !declParamLifetimes(fd, p).empty())
      return false;
    aliasing += isAliasingType(fd->getParamDecl(p)->getType()) ? 1u : 0u;
  }
  const QualType pt = fd->getParamDecl(i)->getType();
  return aliasing == 1 && isAliasingType(pt) && !pt->isPointerType();
}

// A pointer value read out of a place (`string_view(argv[0])`, `span(p.data_)`) designates what that pointer
// points at, not the place that stores the pointer.
Place placeOfPointerRead(const Expr *e) {
  for (const Expr *cur = e->IgnoreParens(); const auto *ic = llvm::dyn_cast<ImplicitCastExpr>(cur);
       cur = ic->getSubExpr()->IgnoreParens()) {
    if (ic->getCastKind() == CK_LValueToRValue && ic->getType()->isPointerType()) {
      Place p = placeOf(ic->getSubExpr());
      if (p)
        p.pointee = !p.pointee;
      return p;
    }
  }
  return placeOf(e);
}

bool isMutableTarget(QualType t);

// The places a labelled handle constructor call borrows: one per argument bound to a RELOCO_LT(name) parameter.
// `mut` tells, per place, whether the argument hands out mutable access.
std::vector<Place> ctorLabelPlaces(const CXXConstructExpr *ce, std::vector<bool> *mut = nullptr) {
  std::vector<Place> out;
  const CXXConstructorDecl *ctor = ce->getConstructor();
  if (!ctor || ctor->isCopyOrMoveConstructor())
    return out;
  for (unsigned i = 0; i < ce->getNumArgs() && i < ctor->getNumParams(); ++i) {
    bool labelled = ctorBindsReference(ctor, i);
    for (const std::string &n : declParamLifetimes(ctor, i))
      labelled = labelled || n != "static";
    if (!labelled)
      continue;
    const bool byReference = ctorBindsReference(ctor, i);
    Place p = byReference ? placeOf(ce->getArg(i)) : placeOfPointerRead(ce->getArg(i));
    if (!p)
      continue;
    out.push_back(std::move(p));
    if (mut)
      mut->push_back(byReference ? !ctor->getParamDecl(i)->getType().getNonReferenceType().isConstQualified()
                                 : isMutableTarget(ce->getArg(i)->getType()));
  }
  return out;
}

Place placeOf(const Expr *e) {
  e = strip(e);
  if (!e)
    return {};
  if (llvm::isa<CXXThisExpr>(e))
    return g_thisRoot ? Place{g_thisRoot, {}} : Place{};
  if (const auto *dre = llvm::dyn_cast<DeclRefExpr>(e)) {
    const auto *v = llvm::dyn_cast<VarDecl>(dre->getDecl());
    return isTrackedVar(v) ? Place{v, {}} : Place{};
  }
  if (const auto *me = llvm::dyn_cast<MemberExpr>(e)) {
    // Through an overloaded `operator->` (`opt->field`, `view->field`) placeOf of the operator call has already
    // stepped to the object the field belongs to. Through a raw pointer local, `p->field` is `(*p).field`: a field of
    // the pointee (one step; `p->next->v` is a linked object and is not tracked).
    const bool rawArrow = me->isArrow() && !llvm::isa<CXXThisExpr>(strip(me->getBase())) && !isOverloadedArrow(me->getBase());
    Place p = placeOf(me->getBase());
    if (!p)
      return {};
    if (rawArrow) {
      if (p.pointee || !p.path.empty() || !me->getBase()->getType()->isPointerType())
        return {};
      p.pointee = true;
    }
    if (const auto *fd = llvm::dyn_cast<FieldDecl>(me->getMemberDecl()))
      p.path.push_back(fd);
    return p;
  }
  if (const auto *uo = llvm::dyn_cast<UnaryOperator>(e)) {
    if (uo->getOpcode() == UO_AddrOf)
      return placeOf(uo->getSubExpr());
    if (uo->getOpcode() == UO_Deref) {
      Place p = placeOf(uo->getSubExpr());
      // `*this` is the object itself; `*p` for any other pointer is the pointee.
      if (p && !llvm::isa<CXXThisExpr>(strip(uo->getSubExpr())))
        p.pointee = !p.pointee;
      return p;
    }
    return {};
  }
  if (const auto *as = llvm::dyn_cast<ArraySubscriptExpr>(e))
    return placeOf(as->getBase());
  if (const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(e)) {
    if (const Expr *obj = mc->getImplicitObjectArgument()) {
      // RELOCO_LT_RETURN states exactly which arguments and which receiver the result borrows.
      if (const FunctionDecl *fd = mc->getDirectCallee()) {
        if (const LifetimeSet ret = declReturnLifetimes(fd); !ret.empty()) {
          for (unsigned i = 0; i < mc->getNumArgs(); ++i)
            if (paramFlowsToReturn(fd, i))
              if (Place p = placeOf(mc->getArg(i)))
                return p;
          if (!sharesLifetime(declThisLifetimes(fd), ret))
            return {};
        }
      }
      if (!isAliasingType(calleeReturn(mc)) || !receiverBorrowed(mc->getDirectCallee()))
        return {};
      Place p = placeOf(obj);
      // `p->m()`: the receiver is the pointee, not the pointer's own storage. Through an overloaded `operator->`
      // (`view->m()`), placeOf of the operator call has already stepped to the pointee: do not step back.
      const auto *callee = llvm::dyn_cast<MemberExpr>(mc->getCallee());
      if (p && callee && callee->isArrow() && !isOverloadedArrow(obj) && !llvm::isa<CXXThisExpr>(strip(obj)))
        p.pointee = !p.pointee;
      return p;
    }
    return {};
  }
  if (const auto *oc = llvm::dyn_cast<CXXOperatorCallExpr>(e)) {
    if (oc->getNumArgs() > 0 && isAliasingType(calleeReturn(oc)) && receiverBorrowed(oc->getDirectCallee())) {
      Place p = placeOf(oc->getArg(0));
      // `view->m` / `*view` reach the object the view points at, not the view's own storage.
      const bool deref = oc->getOperator() == OO_Arrow || (oc->getOperator() == OO_Star && oc->getNumArgs() == 1);
      if (p && deref && (isAliasingType(oc->getArg(0)->getType()) || isIteratorType(oc->getArg(0)->getType())))
        p.pointee = !p.pointee;
      return p;
    }
    return {};
  }
  if (const auto *ce = llvm::dyn_cast<CXXConstructExpr>(e)) {
    if (const CXXRecordDecl *rd = ce->getType().getCanonicalType()->getAsCXXRecordDecl();
        isLabelledHandle(rd) || hasReferenceMember(rd)) {
      const std::vector<Place> labelled = ctorLabelPlaces(ce);
      return labelled.empty() ? Place{} : labelled.front();
    }
    // A wrapper of a borrow (optional<string_view>, result<reference_wrapper<T>>) built from an existing view copies
    // that view: it borrows what the view borrows (a derived borrow), not the view variable. A view made on the spot
    // (std::ref(x)) is followed to what it borrows.
    if (const CXXRecordDecl *wrd = ce->getType().getCanonicalType()->getAsCXXRecordDecl();
        ce->getNumArgs() > 0 && !ce->getConstructor()->isCopyOrMoveConstructor() && wrd &&
        !wrd->hasAttr<PointerAttr>() && !isStdReferenceWrapper(wrd) && !borrowingTemplateArg(wrd, 0).isNull()) {
      const Expr *arg = strip(ce->getArg(0));
      if (arg && arg->getType()->isRecordType() && isAliasingType(arg->getType()))
        return arg->isGLValue() ? Place{} : placeOf(arg);
      // Otherwise only what a RELOCO_LIFETIMEBOUND parameter takes is held (an operation's reactor); the rest (an
      // allocator, a policy) is not.
      const CXXConstructorDecl *ctor = ce->getConstructor();
      for (unsigned i = 0; i < ce->getNumArgs() && i < ctor->getNumParams(); ++i)
        for (const FunctionDecl *r : ctor->redecls())
          if (r->getParamDecl(i)->hasAttr<LifetimeBoundAttr>())
            return ctor->getParamDecl(i)->getType()->isPointerType() ? placeOfPointerRead(ce->getArg(i))
                                                                     : placeOf(ce->getArg(i));
      return {};
    }
    // Views are built from the storage they borrow: span(buf), string_view(s), value_ref(x).
    if (ce->getNumArgs() > 0 && isAliasingType(ce->getType()) && !ce->getConstructor()->isCopyOrMoveConstructor())
      return placeOfPointerRead(ce->getArg(0));
    return {};
  }
  if (const auto *call = llvm::dyn_cast<CallExpr>(e)) {
    const FunctionDecl *fd = call->getDirectCallee();
    if (!fd || !isAliasingType(calleeReturn(call)))
      return {};
    if (hasStatic(declReturnLifetimes(fd)))
      return {}; // a 'static result borrows from no caller-owned object
    for (unsigned i = 0; i < call->getNumArgs() && i < fd->getNumParams(); ++i)
      if (paramFlowsToReturn(fd, i) || elidedFlowsToReturn(fd, i))
        if (Place p = placeOf(call->getArg(i)))
          return p;
    return {};
  }
  return {};
}

// Every argument place a RELOCO_LT_RETURN call result borrows (placeOf only reports the first one).
std::vector<Place> extraBorrowPlaces(const Expr *e) {
  std::vector<Place> out;
  const auto *call = llvm::dyn_cast_or_null<CallExpr>(strip(e));
  const FunctionDecl *fd = call ? call->getDirectCallee() : nullptr;
  if (!fd || llvm::isa<CXXOperatorCallExpr>(call) || declReturnLifetimes(fd).empty() || !isAliasingType(calleeReturn(call)))
    return out;
  for (unsigned i = 0; i < call->getNumArgs() && i < fd->getNumParams(); ++i)
    if (paramFlowsToReturn(fd, i))
      if (Place p = placeOf(call->getArg(i)))
        out.push_back(std::move(p));
  return out;
}

bool isMutableTarget(QualType t) {
  t = t.getNonReferenceType();
  if (t->isPointerType())
    return !t->getPointeeType().isConstQualified() && !isInteriorMutable(t->getPointeeType());
  if (isInteriorMutable(t))
    return false; // a reference to it is shared, as `&T` to a type with interior mutability
  if (const auto *rd = t->getAsCXXRecordDecl()) {
    // A view whose data() gives only pointers to const (string_view over char) reads its target, whatever the
    // element type it is templated on.
    bool hasData = false;
    bool mutableData = false;
    if (const CXXRecordDecl *def = rd->getDefinition()) {
      for (const CXXMethodDecl *md : def->methods()) {
        if (md->getIdentifier() && md->getName() == "data" && md->getReturnType()->isPointerType()) {
          hasData = true;
          mutableData = mutableData || !md->getReturnType()->getPointeeType().isConstQualified();
        }
      }
    }
    if (hasData && !mutableData)
      return false;
    // A wrapper of a borrow (result<reference_wrapper<T>>, optional<T &>) has the access of what it wraps.
    if (!rd->hasAttr<PointerAttr>() && !isStdReferenceWrapper(rd))
      if (const QualType inner = borrowingTemplateArg(rd, 0); !inner.isNull())
        return isMutableTarget(inner);
    // gsl::Pointer views are templated on the element: span<T> mutable, span<const T> shared.
    if (rd->hasAttr<PointerAttr>() || isStdReferenceWrapper(rd)) {
      if (const auto *spec = llvm::dyn_cast<ClassTemplateSpecializationDecl>(rd)) {
        const auto &args = spec->getTemplateArgs();
        if (args.size() > 0 && args[0].getKind() == TemplateArgument::Type)
          return !args[0].getAsType().isConstQualified();
      }
      return false;
    }
    // An owner (string, vector<int>, a struct): `const T &` reads it, `T &` may change it.
  }
  return !t.isConstQualified();
}

// The lambda an expression stores: the closure itself, or a callable wrapper built from one.
const LambdaExpr *storedLambda(const Expr *e) {
  while (e) {
    e = strip(e);
    if (const auto *le = llvm::dyn_cast<LambdaExpr>(e))
      return le;
    const auto *ce = llvm::dyn_cast<CXXConstructExpr>(e);
    if (!ce || ce->getNumArgs() != 1)
      return nullptr;
    e = ce->getArg(0);
  }
  return nullptr;
}

struct Borrow {
  const VarDecl *var = nullptr;     // the borrowing variable; null for a range-for
  Place place;
  bool mut = false;
  SourceLocation declLoc;           // diagnostic anchor for the note
  SourceLocation start;             // end of the initialiser
  SourceLocation end;               // last use (loop-extended)
  SourceLocation lastUse;
  SourceLocation scopeEnd;          // set: live to here regardless of uses (the holder's destructor uses it)
};

enum class Access { read, mutate, borrow_mut };

class Analyzer : public RecursiveASTVisitor<Analyzer> {
public:
  // A class declared inside the function has its own `this` and methods, which are analysed on their own.
  bool TraverseCXXRecordDecl(CXXRecordDecl *rd) {
    return rd->isLambda() ? RecursiveASTVisitor::TraverseCXXRecordDecl(rd) : true;
  }

  // The last argument is the access inside a named lambda's body when the reported use is a call of that lambda.
  using Reporter = std::function<void(const Expr *, llvm::StringRef, const Borrow &, Access, const Expr *)>;

  Analyzer(ASTContext &ctx) : ctx_(ctx), sm_(ctx.getSourceManager()) {}

  bool shouldVisitTemplateInstantiations() const { return false; }

  bool VisitVarDecl(VarDecl *vd) {
    if (!isTrackedVar(vd) || llvm::isa<ParmVarDecl>(vd) || !vd->hasInit())
      return true;
    if (const LambdaExpr *le = storedLambda(vd->getInit()))
      lambdas_.push_back({vd, le});
    const QualType t = vd->getType();
    if (!t.isNull() && !t->isDependentType() && !t->isReferenceType() && !isKeptHandle(t))
      for (const Expr *origin : kept::origins(vd->getInit()))
        if (Place p = placeOf(origin); p && p.var != vd) {
          Borrow b;
          b.var = vd;
          b.place = std::move(p);
          b.declLoc = vd->getLocation();
          b.start = vd->getInit()->getEndLoc();
          b.scopeEnd = enclosingBlockEnd(vd);
          addBorrow(std::move(b));
        }
    if (t.isNull() || t->isDependentType() || !isAliasingType(t))
      return true;
    const Expr *init = strip(vd->getInit());
    // Copying a pointer or view out of another variable copies its value: the copy keeps whatever the original
    // borrows, but does not borrow the original itself.
    if (const auto *ic = llvm::dyn_cast<ImplicitCastExpr>(vd->getInit()->IgnoreParens());
        ic && ic->getCastKind() == CK_LValueToRValue) {
      if (Place src = placeOf(ic->getSubExpr()); src && src.path.empty())
        inheritBorrows(vd, src.var);
      return true;
    }
    if (const auto *ce = llvm::dyn_cast_or_null<CXXConstructExpr>(init);
        ce && ce->getConstructor()->isCopyOrMoveConstructor() && ce->getNumArgs() == 1) {
      if (Place src = placeOf(ce->getArg(0)); src && src.path.empty())
        inheritBorrows(vd, src.var);
      return true;
    }
    // `h.get()` where get() returns a label stored in a field of `h`: the result borrows what `h` borrows, not `h`.
    if (const auto *mc = llvm::dyn_cast_or_null<CXXMemberCallExpr>(init); mc && mc->getMethodDecl() && mc->getImplicitObjectArgument()) {
      const LifetimeSet ret = declReturnLifetimes(mc->getMethodDecl());
      if (!ret.empty() && !hasStatic(ret) && !sharesLifetime(declThisLifetimes(mc->getMethodDecl()), ret) &&
          fieldCarries(mc->getMethodDecl()->getParent(), ret)) {
        if (Place src = placeOf(mc->getImplicitObjectArgument()); src && src.path.empty())
          inheritBorrows(vd, src.var);
        return true;
      }
    }
    std::vector<bool> argMut;
    std::vector<Place> places;
    if (const auto *ce = llvm::dyn_cast_or_null<CXXConstructExpr>(init);
        ce && (isLabelledHandle(t.getCanonicalType()->getAsCXXRecordDecl()) ||
               hasReferenceMember(t.getCanonicalType()->getAsCXXRecordDecl()))) {
      places = ctorLabelPlaces(ce, &argMut);
    } else {
      Place p = placeOf(vd->getInit());
      if (!p || p.var == vd)
        return true;
      // 'auto *self = this;' is a view of the whole object, not a borrow of one member.
      if (isThisRoot(p.var) && p.path.empty() && llvm::isa<CXXThisExpr>(strip(vd->getInit())))
        return true;
      places.push_back(std::move(p));
      for (Place &q : extraBorrowPlaces(vd->getInit()))
        if (std::none_of(places.begin(), places.end(), [&](const Place &o) { return o.var == q.var && o.path == q.path && o.pointee == q.pointee; }))
          places.push_back(std::move(q));
    }
    const bool viaAddress = llvm::isa_and_nonnull<UnaryOperator>(init) && llvm::cast<UnaryOperator>(init)->getOpcode() == UO_AddrOf;
    for (size_t i = 0; i < places.size(); ++i) {
      Place &pl = places[i];
      if (pl.var == vd)
        continue;
      Borrow b;
      b.var = vd;
      b.place = pl;
      b.mut = (argMut.empty() ? isMutableTarget(t) : argMut[i]) && !rootIsConst(b.place.var) &&
              !placeIsInteriorMutable(b.place);
      b.declLoc = vd->getLocation();
      b.start = vd->getInit()->getEndLoc();
      addBorrow(std::move(b));
      // A view derived from another view (`span.data()`, `*ref`) keeps the original storage borrowed as well.
      if (!viaAddress && !isThisRoot(pl.var))
        inheritBorrows(vd, pl.var);
    }
    return true;
  }

  SourceLocation enclosingBlockEnd(const VarDecl *vd) {
    for (DynTypedNode cur = DynTypedNode::create(*vd);;) {
      auto parents = ctx_.getParents(cur);
      if (parents.empty())
        return {};
      cur = parents[0];
      if (const auto *cs = cur.get<CompoundStmt>())
        return cs->getEndLoc();
    }
  }

  bool VisitCXXForRangeStmt(CXXForRangeStmt *fs) {
    const Expr *init = fs->getRangeInit();
    Place p = placeOf(init);
    if (!p || !fs->getLoopVariable())
      return true;
    Borrow b;
    b.place = std::move(p);
    const QualType lt = fs->getLoopVariable()->getType();
    b.mut = lt->isReferenceType() && isMutableTarget(lt) && !rootIsConst(b.place.var);
    b.declLoc = fs->getForLoc();
    b.start = fs->getBody()->getBeginLoc();
    b.end = fs->getBody()->getEndLoc();
    b.lastUse = b.end;
    borrows_.push_back(std::move(b));
    return true;
  }

  bool VisitDeclRefExpr(DeclRefExpr *dre) {
    if (const auto *v = llvm::dyn_cast<VarDecl>(dre->getDecl()); isTrackedVar(v) && !namesStaticMember(dre))
      refs_.push_back(dre);
    return true;
  }

  // `obj.size()` where size() is static (or `obj.kMax`): the object is only named, never accessed.
  bool namesStaticMember(const DeclRefExpr *dre) {
    const Stmt *cur = dre;
    for (const Stmt *p = parentOf(cur); p; cur = p, p = parentOf(p)) {
      if (const auto *ic = llvm::dyn_cast<ImplicitCastExpr>(p); ic && ic->getCastKind() == CK_NoOp)
        continue;
      if (llvm::isa<ParenExpr>(p))
        continue;
      const auto *me = llvm::dyn_cast<MemberExpr>(p);
      if (!me || me->getBase()->IgnoreParenImpCasts() != dre)
        return false;
      const ValueDecl *m = me->getMemberDecl();
      const auto *md = llvm::dyn_cast<CXXMethodDecl>(m);
      return (md && md->isStatic()) || llvm::isa<VarDecl>(m);
    }
    return false;
  }

  bool VisitCompoundStmt(CompoundStmt *cs) {
    blocks_.push_back(cs);
    return true;
  }

  bool VisitStmt(Stmt *st) {
    if (llvm::isa<ForStmt>(st) || llvm::isa<WhileStmt>(st) || llvm::isa<DoStmt>(st) || llvm::isa<CXXForRangeStmt>(st))
      loops_.push_back(st);
    return true;
  }

  bool VisitCXXThisExpr(CXXThisExpr *te) {
    // Capturing `this` copies a pointer; what the lambda body does through it is analysed where it happens.
    if (g_thisRoot && !llvm::isa_and_nonnull<LambdaExpr>(parentOf(te)))
      refs_.push_back(te);
    return true;
  }

  void finish(const Reporter &report) {
    computeLiveRanges();
    for (const Borrow &b : borrows_) {
      // A call of a named lambda performs, at the call, what its body does to the objects it captures by reference.
      for (const NamedLambda &nl : lambdas_)
        for (const Expr *call : callsOf(nl))
          for (const Expr *root : refs_) {
            if (!inBody(root, nl) || !capturedByReference(root, nl.lambda))
              continue;
            const ValueDecl *v = rootDecl(root);
            if (v != b.place.var || v == b.var || !later(call->getBeginLoc(), b.start) ||
                later(call->getBeginLoc(), b.end) || sm_.isBeforeInTranslationUnit(call->getBeginLoc(), nl.var->getLocation()))
              continue;
            Place q;
            const Expr *top = topOfPlace(root, q);
            if (!q || !q.overlaps(b.place))
              continue;
            const Access a = classify(top);
            if (!b.mut && a == Access::read)
              continue;
            const std::string name = isThisRoot(q.var) ? (q.path.empty() ? "this" : q.path.front()->getName().str())
                                                        : q.var->getName().str();
            if (leavesAfter(call, b))
              continue;
            report(call, name, b, a, root);
          }
      for (const Expr *root : refs_) {
        if (insideNamedLambda(root))
          continue; // runs where the lambda is called (above), not where it is defined
        const ValueDecl *v = rootDecl(root);
        if (v != b.place.var && v != b.var)
          continue;
        if (v == b.var || !later(root->getBeginLoc(), b.start) || later(root->getBeginLoc(), b.end))
          continue;
        Place q;
        const Expr *top = topOfPlace(root, q);
        if (!q || !q.overlaps(b.place))
          continue;
        if (onlyComparesPosition(top) || handsOverBorrower(top, b))
          continue;
        const Access a = classify(top);
        if (!b.mut && a == Access::read)
          continue;
        const std::string name = isThisRoot(q.var) ? (q.path.empty() ? "this" : q.path.front()->getName().str())
                                                    : q.var->getName().str();
        if (leavesAfter(root, b))
          continue;
        report(root, name, b, a, nullptr);
      }
    }
  }


private:
  struct NamedLambda {
    const VarDecl *var;     // the closure, or a std::function/reloco::function initialised from it
    const LambdaExpr *lambda;
  };

  bool inBody(const Expr *e, const NamedLambda &nl) const {
    const SourceRange r = nl.lambda->getBody()->getSourceRange();
    return !sm_.isBeforeInTranslationUnit(e->getBeginLoc(), r.getBegin()) &&
           !sm_.isBeforeInTranslationUnit(r.getEnd(), e->getBeginLoc());
  }

  bool insideNamedLambda(const Expr *e) const {
    return std::any_of(lambdas_.begin(), lambdas_.end(), [&](const NamedLambda &nl) { return inBody(e, nl); });
  }

  // Whether the body's reference reaches the enclosing function's object: a by-reference capture, or `this`.
  static bool capturedByReference(const Expr *root, const LambdaExpr *le) {
    if (llvm::isa<CXXThisExpr>(root)) {
      for (const LambdaCapture &c : le->captures())
        if (c.capturesThis() && c.getCaptureKind() == LCK_This)
          return true;
      return false;
    }
    const ValueDecl *v = rootDecl(root);
    for (const LambdaCapture &c : le->captures())
      if (c.capturesVariable() && c.getCapturedVar() == v)
        return c.getCaptureKind() == LCK_ByRef;
    return false;
  }

  // Where a named lambda may run: every use of its variable after the declaration (a call, or handing it to code that
  // may call it).
  std::vector<const Expr *> callsOf(const NamedLambda &nl) const {
    std::vector<const Expr *> out;
    for (const Expr *r : refs_)
      if (rootDecl(r) == nl.var && !insideNamedLambda(r))
        out.push_back(r);
    return out;
  }

  void addBorrow(Borrow b) {
    for (const Borrow &o : borrows_)
      if (o.var == b.var && o.place.var == b.place.var && o.place.path == b.place.path && o.place.pointee == b.place.pointee)
        return;
    borrows_.push_back(std::move(b));
  }

  // `vd` is derived from the variable `src`: it keeps everything `src` borrows alive for as long as `vd` is used.
  void inheritBorrows(const VarDecl *vd, const ValueDecl *src) {
    if (!src || src == vd)
      return;
    const QualType t = vd->getType();
    const size_t n = borrows_.size();
    for (size_t i = 0; i < n; ++i) {
      if (borrows_[i].var != src)
        continue;
      Borrow b;
      b.var = vd;
      b.place = borrows_[i].place;
      // A labelled handle holds exactly the access it was built with.
      const bool handle = isLabelledHandle(t.getCanonicalType()->getAsCXXRecordDecl());
      b.mut = (handle || isMutableTarget(t)) && borrows_[i].mut;
      b.declLoc = vd->getLocation();
      b.start = vd->getInit()->getEndLoc();
      addBorrow(std::move(b));
    }
  }

  // A write that is directly followed by `return`/`co_return` (or by `break`/`continue` leaving the loop that
  // the borrow lives in) can never be observed through the borrow, so it is not a conflict.
  bool leavesAfter(const Expr *use, const Borrow &b) {
    if (b.scopeEnd.isValid())
      return false; // the holder's destructor still uses the borrow on the way out
    // Located by source position: an implicit `this` in a dependent member access has no parent node.
    const SourceLocation at = use->getBeginLoc();
    auto contains = [&](const Stmt *s) {
      return !sm_.isBeforeInTranslationUnit(at, s->getBeginLoc()) && !sm_.isBeforeInTranslationUnit(s->getEndLoc(), at);
    };
    const Stmt *stmt = nullptr;
    const CompoundStmt *block = nullptr;
    const Stmt *loop = nullptr;
    for (const CompoundStmt *cs : blocks_) {
      if (!contains(cs))
        continue;
      for (const Stmt *child : cs->body())
        if (contains(child) && (!block || sm_.isBeforeInTranslationUnit(block->getBeginLoc(), cs->getBeginLoc()))) {
          block = cs;
          stmt = child;
        }
    }
    for (const Stmt *l : loops_)
      if (contains(l) && (!loop || sm_.isBeforeInTranslationUnit(loop->getBeginLoc(), l->getBeginLoc())))
        loop = l;
    if (!block || !stmt)
      return false;
    const ValueDecl *loopVar = nullptr;
    if (const auto *fr = llvm::dyn_cast_or_null<CXXForRangeStmt>(loop))
      loopVar = fr->getLoopVariable();
    auto mentionsBorrow = [&](const Stmt *s) {
      for (const Expr *r : refs_) {
        const ValueDecl *v = rootDecl(r);
        if (v && (v == b.var || v == loopVar) && !sm_.isBeforeInTranslationUnit(r->getBeginLoc(), s->getBeginLoc()) &&
            !sm_.isBeforeInTranslationUnit(s->getEndLoc(), r->getBeginLoc()))
          return true;
      }
      return false;
    };
    auto it = block->body_begin();
    while (it != block->body_end() && *it != stmt)
      ++it;
    if (it == block->body_end())
      return false;
    if (llvm::isa<ReturnStmt>(stmt) || llvm::isa<CoreturnStmt>(stmt))
      return true;
    // Statements between the write and the exit must not read through the borrow.
    for (++it; it != block->body_end(); ++it) {
      const Stmt *next = *it;
      if (llvm::isa<ReturnStmt>(next) || llvm::isa<CoreturnStmt>(next))
        return !mentionsBorrow(next);
      if (llvm::isa<ContinueStmt>(next) || llvm::isa<BreakStmt>(next)) {
        if (!loop)
          return false;
        // The borrow must die with the iteration (declared in the body) or with the loop (the range-for itself).
        const bool declaredInLoop = b.var && !sm_.isBeforeInTranslationUnit(b.var->getLocation(), loop->getBeginLoc()) &&
                                    sm_.isBeforeInTranslationUnit(b.var->getLocation(), loop->getEndLoc());
        const bool isThisRangeFor = !b.var && llvm::isa<CXXForRangeStmt>(loop) && b.declLoc == loop->getBeginLoc();
        return llvm::isa<ContinueStmt>(next) ? declaredInLoop : (declaredInLoop || isThisRangeFor);
      }
      if (mentionsBorrow(next))
        return false;
    }
    return false;
  }

  bool later(SourceLocation a, SourceLocation b) const { return sm_.isBeforeInTranslationUnit(b, a); }

  // The member call `top` is the receiver of, if any.
  const CXXMemberCallExpr *receiverCall(const Expr *top) {
    // Through an owner's `operator->` (`v->end()` on an optional or result), the call is on what it owns.
    if (const auto *oc = llvm::dyn_cast_or_null<CXXOperatorCallExpr>(parentOf(top));
        oc && oc->getOperator() == OO_Arrow && oc->getNumArgs() == 1 && strip(oc->getArg(0)) == strip(top))
      top = oc;
    const auto *me = llvm::dyn_cast_or_null<MemberExpr>(parentOf(top));
    if (!me || strip(me->getBase()) != strip(top))
      return nullptr;
    const auto *mc = llvm::dyn_cast_or_null<CXXMemberCallExpr>(parentOf(me));
    return mc && mc->getCallee()->IgnoreParens() == me ? mc : nullptr;
  }

  // `it != v.end()`: a position of the container compared with another; no element or link of it is touched.
  bool onlyComparesPosition(const Expr *top) {
    const CXXMemberCallExpr *mc = receiverCall(top);
    const CXXMethodDecl *md = mc ? mc->getMethodDecl() : nullptr;
    if (!md || !md->getIdentifier() || mc->getNumArgs() != 0)
      return false;
    static const llvm::StringRef names[] = {"begin", "end", "rbegin", "rend", "cbegin", "cend", "crbegin", "crend",
                                            "before_begin", "cbefore_begin"};
    if (std::find(std::begin(names), std::end(names), md->getName()) == std::end(names))
      return false;
    const Stmt *use = parentOf(mc);
    if (const auto *ce = llvm::dyn_cast_or_null<CXXConstructExpr>(use); ce && ce->getNumArgs() == 1)
      use = parentOf(ce); // iterator -> const_iterator conversion
    if (const auto *bo = llvm::dyn_cast_or_null<BinaryOperator>(use))
      return bo->getOpcode() == BO_EQ || bo->getOpcode() == BO_NE;
    if (const auto *oc = llvm::dyn_cast_or_null<CXXOperatorCallExpr>(use))
      return oc->getOperator() == OO_EqualEqual || oc->getOperator() == OO_ExclaimEqual;
    return llvm::isa_and_nonnull<CXXRewrittenBinaryOperator>(use);
  }

  // `tree.erase(it)`, `a.splice(pos, b)`: the borrowing position itself is handed to the call on its owner, as its
  // last use; the container takes the position over. (`v.push_back(*it)` hands over an element, not the position.)
  bool handsOverBorrower(const Expr *top, const Borrow &b) {
    const CXXMemberCallExpr *mc = receiverCall(top);
    if (!mc || !b.var || later(b.lastUse, mc->getEndLoc()))
      return false;
    for (const Expr *arg : mc->arguments()) {
      const Expr *a = strip(arg);
      if (const auto *ce = llvm::dyn_cast_or_null<CXXConstructExpr>(a); ce && ce->getNumArgs() == 1)
        a = strip(ce->getArg(0)); // iterator -> const_iterator
      if (const auto *dre = llvm::dyn_cast_or_null<DeclRefExpr>(a); dre && dre->getDecl() == b.var)
        return true;
    }
    return false;
  }

  static const ValueDecl *rootDecl(const Expr *root) {
    if (const auto *dre = llvm::dyn_cast<DeclRefExpr>(root))
      return dre->getDecl();
    return g_thisRoot;
  }

  // Climbs from a root (a variable reference or `this`) through field accesses to the full place expression.
  const Expr *topOfPlace(const Expr *root, Place &out) {
    const Expr *top = root;
    out = Place{rootDecl(root), {}};
    const bool thisRooted = llvm::isa<CXXThisExpr>(root);
    for (;;) {
      const auto *parent = parentOf(top);
      // `*p` and `p->field` reach the object a pointer local points at: the pointee place, as placeOf builds it for
      // borrows, so `int &r = (*p)[0]; (*p).push_back(1); use(r);` conflicts. One step only: `p->next->v` is a
      // linked object.
      if (const auto *uo = parent ? llvm::dyn_cast<UnaryOperator>(parent) : nullptr;
          uo && uo->getOpcode() == UO_Deref && !thisRooted && !out.pointee && out.path.empty() &&
          strip(uo->getSubExpr()) == strip(top) && top->getType()->isPointerType()) {
        out.pointee = true;
        top = uo;
        continue;
      }
      // `owner->field` through an overloaded `operator->` reaches the field as placeOf builds it for a borrow
      // (`lock(shared_->guard)` borrows `shared_->guard`), so `shared_->count` is a different place, not all of `shared_`.
      if (const auto *oc = parent ? llvm::dyn_cast<CXXOperatorCallExpr>(parent) : nullptr;
          oc && oc->getOperator() == OO_Arrow && oc->getNumArgs() == 1 && strip(oc->getArg(0)) == strip(top) &&
          isAliasingType(calleeReturn(oc)) && receiverBorrowed(oc->getDirectCallee())) {
        const auto *field = llvm::dyn_cast_or_null<MemberExpr>(parentOf(oc));
        if (!field || strip(field->getBase()) != oc || !llvm::isa<FieldDecl>(field->getMemberDecl()))
          break;
        if (isAliasingType(top->getType()) || isIteratorType(top->getType()))
          out.pointee = !out.pointee;
        out.path.push_back(llvm::cast<FieldDecl>(field->getMemberDecl()));
        top = field;
        continue;
      }
      const auto *me = parent ? llvm::dyn_cast<MemberExpr>(parent) : nullptr;
      if (!me || strip(me->getBase()) != strip(top))
        break;
      if (me->isArrow() && !thisRooted) {
        if (out.pointee || !out.path.empty() || !top->getType()->isPointerType())
          break;
        out.pointee = true;
      }
      if (const auto *fd = llvm::dyn_cast<FieldDecl>(me->getMemberDecl()))
        out.path.push_back(fd);
      else
        break;
      top = me;
    }
    return top;
  }

  const Stmt *parentOf(const Stmt *s) {
    for (const Stmt *cur = s;;) {
      auto parents = ctx_.getParents(*cur);
      if (parents.empty())
        return nullptr;
      const Stmt *p = parents[0].get<Stmt>();
      if (!p)
        return nullptr;
      if (llvm::isa<ImplicitCastExpr>(p) || llvm::isa<ParenExpr>(p) || llvm::isa<MaterializeTemporaryExpr>(p) ||
          llvm::isa<CXXBindTemporaryExpr>(p) || llvm::isa<ExprWithCleanups>(p)) {
        cur = p;
        continue;
      }
      return p;
    }
  }

  // The variable whose initialiser is exactly this expression (binding a new reference/view).
  const VarDecl *initializedVar(const Expr *e) {
    for (DynTypedNode cur = DynTypedNode::create(*e);;) {
      auto parents = ctx_.getParents(cur);
      if (parents.empty())
        return nullptr;
      cur = parents[0];
      if (const auto *vd = cur.get<VarDecl>())
        return vd;
      const auto *st = cur.get<Stmt>();
      if (!st || !(llvm::isa<ImplicitCastExpr>(st) || llvm::isa<ParenExpr>(st) ||
                   llvm::isa<MaterializeTemporaryExpr>(st) || llvm::isa<CXXBindTemporaryExpr>(st) ||
                   llvm::isa<ExprWithCleanups>(st) || llvm::isa<CXXConstructExpr>(st)))
        return nullptr;
    }
  }

  // How the place expression is used by its parent.
  Access classify(const Expr *top) {
    if (const VarDecl *init = initializedVar(top))
      return isMutableTarget(init->getType()) && isAliasingType(init->getType()) && !isInteriorMutable(top->getType())
                 ? Access::borrow_mut
                 : Access::read;
    const Stmt *parent = parentOf(top);
    if (!parent)
      return Access::read;
    if (const auto *me = llvm::dyn_cast<MemberExpr>(parent))
      if (const auto *md = llvm::dyn_cast<CXXMethodDecl>(me->getMemberDecl()); md && strip(me->getBase()) == strip(top)) {
        if (md->isConst() || md->isStatic() || sharedCall(md, top))
          return Access::read;
        const auto *call = llvm::dyn_cast_or_null<CXXMemberCallExpr>(parentOf(me));
        return call && hasConstTwin(md) ? classifyResult(call) : Access::mutate;
      }
    if (const auto *bo = llvm::dyn_cast<BinaryOperator>(parent))
      return bo->isAssignmentOp() && strip(bo->getLHS()) == strip(top) ? Access::mutate : Access::read;
    if (const auto *uo = llvm::dyn_cast<UnaryOperator>(parent)) {
      if (uo->isIncrementDecrementOp())
        return Access::mutate;
      if (uo->getOpcode() == UO_AddrOf)
        return top->getType().isConstQualified() || isInteriorMutable(top->getType()) ? Access::read
                                                                                       : Access::borrow_mut;
      return Access::read;
    }
    if (const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(parent)) {
      if (strip(mc->getImplicitObjectArgument()) == strip(top))
        if (const auto *md = mc->getMethodDecl()) {
          if (md->isConst() || md->isStatic() || sharedCall(md, top))
            return Access::read;
          return hasConstTwin(md) ? classifyResult(mc) : Access::mutate;
        }
      return argAccess(mc->getDirectCallee(), mc, top);
    }
    if (const auto *oc = llvm::dyn_cast<CXXOperatorCallExpr>(parent)) {
      if (const auto *md = llvm::dyn_cast_or_null<CXXMethodDecl>(oc->getDirectCallee());
          md && oc->getNumArgs() > 0 && strip(oc->getArg(0)) == strip(top))
        return md->isConst() ? Access::read : hasConstTwin(md) ? classifyResult(oc) : Access::mutate;
      return argAccess(oc->getDirectCallee(), oc, top);
    }
    if (const auto *call = llvm::dyn_cast<CallExpr>(parent)) {
      // `std::move(x)` / `std::forward<T>(x)` only casts: what happens to x is what happens to the cast's result.
      if (const FunctionDecl *fd = call->getDirectCallee();
          fd && fd->isInStdNamespace() && fd->getIdentifier() && (fd->getName() == "move" || fd->getName() == "forward") &&
          call->getNumArgs() == 1 && strip(call->getArg(0)) == strip(top)) {
        const Expr *cast = call;
        for (const Stmt *p = parentOf(cast); p && (llvm::isa<ImplicitCastExpr>(p) || llvm::isa<ParenExpr>(p) ||
                                                   llvm::isa<MaterializeTemporaryExpr>(p));
             p = parentOf(p))
          cast = llvm::cast<Expr>(p);
        // Initialising a value from it moves out of x; binding a reference to it does not.
        if (const VarDecl *into = initializedVar(cast); into && !into->getType()->isReferenceType())
          return Access::mutate;
        return classify(cast);
      }
      return argAccess(call->getDirectCallee(), call, top);
    }
    if (const auto *ce = llvm::dyn_cast<CXXConstructExpr>(parent))
      return argAccess(ce->getConstructor(), ce, top);
    return Access::read;
  }

  template <typename CallLike> static Access argAccess(const FunctionDecl *fd, const CallLike *call, const Expr *top) {
    if (!fd)
      return Access::read;
    const unsigned skip = llvm::isa<CXXOperatorCallExpr>(call) && llvm::isa<CXXMethodDecl>(fd) ? 1u : 0u;
    for (unsigned i = 0; i < call->getNumArgs(); ++i) {
      if (strip(call->getArg(i)) != strip(top) || i < skip)
        continue;
      const unsigned pi = i - skip;
      if (pi >= fd->getNumParams())
        return Access::read;
      const QualType pt = fd->getParamDecl(pi)->getType();
      if (pt->isRValueReferenceType())
        return Access::mutate; // moved from
      if (pt->isLValueReferenceType() && !pt.getNonReferenceType().isConstQualified())
        return isInteriorMutable(top->getType()) ? Access::read : Access::borrow_mut;
    }
    return Access::read;
  }

  // What an accessor's caller does with the handle it returns is what it does to the object: `buf[0]` compared is a
  // read, `*owner` moved from or `owner->grow()` a change. Binding the handle borrows (initializedVar, in classify).
  Access classifyResult(const Expr *call) {
    // Through a returned pointer, view or iterator (`ctx()->release()`, `*it = x`): what is done to what it designates.
    const Expr *cur = call;
    for (;;) {
      const Stmt *p = parentOf(cur);
      if (const auto *oc = llvm::dyn_cast_or_null<CXXOperatorCallExpr>(p);
          oc && (oc->getOperator() == OO_Arrow || oc->getOperator() == OO_Star) && oc->getNumArgs() == 1 &&
          strip(oc->getArg(0)) == strip(cur)) {
        cur = oc;
        continue;
      }
      if (const auto *uo = llvm::dyn_cast_or_null<UnaryOperator>(p); uo && uo->getOpcode() == UO_Deref) {
        cur = uo;
        continue;
      }
      break;
    }
    return classify(cur);
  }

  // An accessor overloaded on const (`begin()`, `operator[]`, `data()`, `find()`): the non-const one hands out a mutable
  // handle to what the const one reads, and changes nothing by itself. Writes through the handle are element writes.
  static bool hasConstTwin(const CXXMethodDecl *md) {
    if (md->isConst() || !md->getDeclName() || llvm::isa<CXXConstructorDecl>(md) || md->getOverloadedOperator() == OO_Equal)
      return false;
    if (const FunctionDecl *pattern = md->getInstantiatedFromMemberFunction())
      md = llvm::cast<CXXMethodDecl>(pattern);
    for (const NamedDecl *nd : md->getParent()->lookup(md->getDeclName())) {
      const auto *other = llvm::dyn_cast<CXXMethodDecl>(nd);
      if (const auto *ft = llvm::dyn_cast<FunctionTemplateDecl>(nd))
        other = llvm::dyn_cast<CXXMethodDecl>(ft->getTemplatedDecl());
      if (!other || other == md || !other->isConst() || other->getNumParams() != md->getNumParams())
        continue;
      bool same = true;
      for (unsigned i = 0; i < md->getNumParams() && same; ++i)
        same = md->getParamDecl(i)->getType().getCanonicalType().getUnqualifiedType() ==
               other->getParamDecl(i)->getType().getCanonicalType().getUnqualifiedType();
      if (same)
        return true;
    }
    return false;
  }

  // A non-const method of a RELOCO_INTERIOR_MUTABLE object other than assignment: Rust's `&self` method.
  static bool sharedCall(const CXXMethodDecl *md, const Expr *obj) {
    if (llvm::isa<CXXConstructorDecl>(md) || llvm::isa<CXXDestructorDecl>(md) || md->isCopyAssignmentOperator() ||
        md->isMoveAssignmentOperator() || md->getOverloadedOperator() == OO_Equal ||
        md->getRefQualifier() == RQ_RValue)
      return false;
    // RELOCO_EXCLUSIVE: a `&mut self` member of an otherwise `&self` type (once_cell::take()).
    const FunctionDecl *pattern = md->getInstantiatedFromMemberFunction() ? md->getInstantiatedFromMemberFunction() : md;
    for (const FunctionDecl *m : {static_cast<const FunctionDecl *>(md), pattern})
      for (const FunctionDecl *r : m->redecls())
        for (const auto *a : r->specific_attrs<AnnotateAttr>())
          if (a->getAnnotation() == "reloco_exclusive")
            return false;
    return isInteriorMutable(obj->getType());
  }

  // `x = ...;` as a statement of the block that declares `x`: from there on `x` holds a new value, so the borrows of
  // the old one end. (An assignment inside a branch or loop may not run, and keeps them.)
  bool isUnconditionalReassignment(const Expr *dre, const VarDecl *v) {
    if (v->getType()->isReferenceType())
      return false; // `r = ...` writes through a reference, it does not rebind it
    const Stmt *assign = nullptr;
    auto parents = ctx_.getParents(*dre);
    while (!parents.empty() && (parents[0].get<ImplicitCastExpr>() || parents[0].get<ParenExpr>()))
      parents = ctx_.getParents(parents[0]);
    if (parents.empty())
      return false;
    if (const auto *bo = parents[0].get<BinaryOperator>(); bo && bo->getOpcode() == BO_Assign && strip(bo->getLHS()) == dre)
      assign = bo;
    else if (const auto *oc = parents[0].get<CXXOperatorCallExpr>();
             oc && oc->getOperator() == OO_Equal && oc->getNumArgs() == 2 && strip(oc->getArg(0)) == dre)
      assign = oc;
    if (!assign)
      return false;
    auto up = ctx_.getParents(*assign);
    while (!up.empty() && up[0].get<ExprWithCleanups>())
      up = ctx_.getParents(up[0]);
    const auto *block = up.empty() ? nullptr : up[0].get<CompoundStmt>();
    if (!block)
      return false;
    auto declParents = ctx_.getParents(*v);
    const auto *ds = declParents.empty() ? nullptr : declParents[0].get<DeclStmt>();
    if (!ds)
      return false;
    auto dsParents = ctx_.getParents(*ds);
    return !dsParents.empty() && dsParents[0].get<CompoundStmt>() == block;
  }

  void computeLiveRanges() {
    for (Borrow &b : borrows_) {
      if (!b.var)
        continue; // range-for: whole loop body
      b.end = b.start;
      b.lastUse = b.start;
      // The first unconditional reassignment after the borrow starts ends it.
      SourceLocation killedAt;
      if (const auto *v = llvm::dyn_cast<VarDecl>(b.var))
        for (const Expr *dre : refs_)
          if (rootDecl(dre) == b.var && later(dre->getBeginLoc(), b.start) &&
              (killedAt.isInvalid() || later(killedAt, dre->getBeginLoc())) && isUnconditionalReassignment(dre, v))
            killedAt = dre->getBeginLoc();
      for (const Expr *dre : refs_) {
        if (rootDecl(dre) != b.var)
          continue;
        if (killedAt.isValid() && !later(killedAt, dre->getBeginLoc()))
          continue;
        // A borrow used inside a named lambda's body stays live up to the lambda's last call.
        bool viaLambda = false;
        for (const NamedLambda &nl : lambdas_) {
          if (!inBody(dre, nl))
            continue;
          viaLambda = true;
          for (const Expr *call : callsOf(nl))
            if (later(call->getEndLoc(), b.end)) {
              b.end = call->getEndLoc();
              b.lastUse = call->getBeginLoc();
            }
        }
        if (viaLambda)
          continue;
        SourceLocation use = dre->getEndLoc();
        // A use inside a loop that does not contain the declaration is live until the loop ends.
        for (const Stmt *cur = dre;;) {
          auto parents = ctx_.getParents(*cur);
          if (parents.empty() || !parents[0].get<Stmt>())
            break;
          cur = parents[0].get<Stmt>();
          if (llvm::isa<ForStmt>(cur) || llvm::isa<WhileStmt>(cur) || llvm::isa<DoStmt>(cur) ||
              llvm::isa<CXXForRangeStmt>(cur)) {
            const SourceRange r = cur->getSourceRange();
            const bool containsDecl = !later(b.declLoc, r.getEnd()) && !later(r.getBegin(), b.declLoc);
            if (!containsDecl && later(r.getEnd(), use))
              use = r.getEnd();
          }
        }
        if (later(use, b.end)) {
          b.end = use;
          b.lastUse = dre->getBeginLoc();
        }
      }
      if (b.scopeEnd.isValid() && later(b.scopeEnd, b.end) && killedAt.isInvalid()) {
        b.end = b.scopeEnd;
        b.lastUse = b.scopeEnd;
      }
    }
  }

  ASTContext &ctx_;
  const SourceManager &sm_;

public:
  std::vector<Borrow> borrows_;
  std::vector<const Expr *> refs_;
  std::vector<const CompoundStmt *> blocks_;
  std::vector<const Stmt *> loops_;
  std::vector<NamedLambda> lambdas_;
};

// One call argument together with how the callee binds it.
struct ArgBinding {
  const Expr *expr;
  bool mut;
  Place place;
};

// An index or an unknown pointer makes overlap undecidable: treat those arguments as unrelated.
bool hasUndecidableStep(const Expr *e) {
  for (e = strip(e); e;) {
    if (llvm::isa<ArraySubscriptExpr>(e))
      return true;
    if (const auto *me = llvm::dyn_cast<MemberExpr>(e))
      e = strip(me->getBase());
    else if (const auto *uo = llvm::dyn_cast<UnaryOperator>(e))
      e = strip(uo->getSubExpr());
    else
      return false;
  }
  return false;
}

void addBinding(std::vector<ArgBinding> &out, const Expr *arg, QualType paramType) {
  if (!arg || paramType.isNull() || paramType->isDependentType() || arg->isTypeDependent() || hasUndecidableStep(arg))
    return;
  bool mut = false;
  const Expr *source = arg;
  if (paramType->isLValueReferenceType()) {
    mut = !paramType.getNonReferenceType().isConstQualified();
    // A const reference bound to a temporary names a fresh object: 'v = v.substr(1)' copies the view's value
    // (pointer and size), so the temporary's storage never overlaps the receiver.
    if (!mut && llvm::isa<MaterializeTemporaryExpr>(arg->IgnoreParens()))
      return;
  } else if (paramType->isPointerType()) {
    const Expr *s = strip(arg);
    const auto *uo = llvm::dyn_cast<UnaryOperator>(s);
    if (!uo || uo->getOpcode() != UO_AddrOf)
      return; // only an explicit '&place' names the pointee
    mut = !paramType->getPointeeType().isConstQualified();
    source = uo;
  } else {
    return; // by value (copy) or rvalue reference (move): no aliasing borrow
  }
  if (Place p = placeOf(source))
    out.push_back({arg, mut, std::move(p)});
}

class AliasVisitor : public RecursiveASTVisitor<AliasVisitor> {
public:
  explicit AliasVisitor(std::vector<std::vector<ArgBinding>> &calls) : calls_(calls) {}

  bool VisitCallExpr(CallExpr *call) {
    const FunctionDecl *fd = call->getDirectCallee();
    if (!fd)
      return true;
    std::vector<ArgBinding> args;
    unsigned firstArg = 0;
    const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd);
    if (const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(call)) {
      if (md && !md->isStatic())
        if (const Expr *obj = mc->getImplicitObjectArgument(); obj && !obj->isTypeDependent())
          // An implicit 'this' receiver would conflict with every member argument: 'g(x_)' is idiomatic.
          if (!hasUndecidableStep(obj) && !llvm::isa<CXXThisExpr>(strip(obj)))
            if (Place p = placeOf(obj)) {
              // `ptr_->f()`: the receiver is the pointee, not the pointer member (an overloaded `->` got there already).
              if (obj->getType()->isPointerType() && !isOverloadedArrow(obj))
                p.pointee = !p.pointee;
              args.push_back({obj, !md->isConst(), std::move(p)});
            }
    } else if (llvm::isa<CXXOperatorCallExpr>(call) && md && !md->isStatic() && call->getNumArgs() > 0) {
      const Expr *obj = call->getArg(0);
      if (!obj->isTypeDependent() && !hasUndecidableStep(obj))
        if (Place p = placeOf(obj))
          args.push_back({obj, !md->isConst(), std::move(p)});
      firstArg = 1;
    }
    for (unsigned i = firstArg; i < call->getNumArgs(); ++i) {
      const unsigned pi = i - firstArg;
      if (pi < fd->getNumParams())
        addBinding(args, call->getArg(i), fd->getParamDecl(pi)->getType());
    }
    calls_.push_back(std::move(args));
    return true;
  }

  bool VisitCXXConstructExpr(CXXConstructExpr *ce) {
    const CXXConstructorDecl *ctor = ce->getConstructor();
    std::vector<ArgBinding> args;
    for (unsigned i = 0; i < ce->getNumArgs() && i < ctor->getNumParams(); ++i)
      addBinding(args, ce->getArg(i), ctor->getParamDecl(i)->getType());
    calls_.push_back(std::move(args));
    return true;
  }

private:
  std::vector<std::vector<ArgBinding>> &calls_;
};

// --- reloco-escaping-local ------------------------------------------------------

bool thisBound(const CXXMethodDecl *md, const ASTContext &ctx) {
  if (md->hasAttr<LifetimeBoundAttr>())
    return true;
  for (QualType t = md->getType();;) {
    if (const auto *at = llvm::dyn_cast<AttributedType>(t.getTypePtr()); at && at->getAttrKind() == attr::LifetimeBound)
      return true;
    const QualType next = t.getSingleStepDesugaredType(ctx);
    if (next == t)
      return false;
    t = next;
  }
}

// The automatic variable that owns the storage `e` designates, or null when it may point elsewhere
// (references, pointers, views, dereferences, statics).
const VarDecl *localObjectRoot(const Expr *e) {
  e = strip(e);
  if (!e)
    return nullptr;
  if (const auto *dre = llvm::dyn_cast<DeclRefExpr>(e)) {
    const auto *v = llvm::dyn_cast<VarDecl>(dre->getDecl());
    if (!v || !v->hasLocalStorage() || v->isStaticLocal() || v->isImplicit())
      return nullptr;
    const QualType t = v->getType();
    return t->isDependentType() || isAliasingType(t) ? nullptr : v;
  }
  if (const auto *me = llvm::dyn_cast<MemberExpr>(e))
    return me->isArrow() ? nullptr : localObjectRoot(me->getBase());
  if (const auto *as = llvm::dyn_cast<ArraySubscriptExpr>(e))
    return strip(as->getBase())->getType()->isArrayType() ? localObjectRoot(as->getBase()) : nullptr;
  return nullptr;
}

// The local whose storage the value of `e` points into, when `e` is a pointer/view derived from it.
const VarDecl *borrowedLocal(const Expr *e, const ASTContext &ctx) {
  e = strip(e);
  if (!e || e->getType().isNull() || e->getType()->isDependentType())
    return nullptr;
  if (const auto *uo = llvm::dyn_cast<UnaryOperator>(e))
    return uo->getOpcode() == UO_AddrOf ? localObjectRoot(uo->getSubExpr()) : nullptr;
  if (e->getType()->isArrayType()) // decays to a pointer to the first element
    return localObjectRoot(e);
  if (const auto *ce = llvm::dyn_cast<CXXConstructExpr>(e))
    return ce->getNumArgs() > 0 && isAliasingType(ce->getType()) ? borrowedLocal(ce->getArg(0), ctx) : nullptr;
  if (const auto *call = llvm::dyn_cast<CallExpr>(e)) {
    const FunctionDecl *fd = call->getDirectCallee();
    if (!fd || !isAliasingType(fd->getReturnType()) || hasStatic(declReturnLifetimes(fd)))
      return nullptr;
    if (const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(call)) {
      const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd);
      if (md && (thisBound(md, ctx) || sharesLifetime(declThisLifetimes(md), declReturnLifetimes(md))))
        if (const VarDecl *v = localObjectRoot(mc->getImplicitObjectArgument()))
          return v;
    }
    const unsigned skip = llvm::isa<CXXOperatorCallExpr>(call) && llvm::isa<CXXMethodDecl>(fd) ? 1u : 0u;
    for (unsigned i = skip; i < call->getNumArgs() && i - skip < fd->getNumParams(); ++i)
      if (paramFlowsToReturn(fd, i - skip))
        if (const VarDecl *v = localObjectRoot(call->getArg(i)))
          return v;
  }
  return nullptr;
}

// --- borrows of temporaries ----------------------------------------------------------------------------------------

// The temporary a borrowing expression keeps referring to after the full expression ends, if any: the same resolution
// as placeOf (annotated or elided call arguments, the receiver of a member call, a view built from a container), but
// ending at a temporary that is not lifetime-extended. `int *p = first_of(item{});`, `const char *s =
// std::string(n, 'x').c_str();`, `span<const int> v = make_vector();`.
const Expr *borrowedTemporary(const Expr *e) {
  if (!e)
    return nullptr;
  e = e->IgnoreParens();
  if (const auto *mte = llvm::dyn_cast<MaterializeTemporaryExpr>(e))
    return mte->getExtendingDecl() ? nullptr : mte;
  if (const auto *ew = llvm::dyn_cast<ExprWithCleanups>(e))
    return borrowedTemporary(ew->getSubExpr());
  if (const auto *ce = llvm::dyn_cast<CastExpr>(e)) {
    switch (ce->getCastKind()) {
    case CK_NoOp:
    case CK_DerivedToBase:
    case CK_UncheckedDerivedToBase:
    case CK_UserDefinedConversion:
    case CK_ConstructorConversion:
    case CK_ArrayToPointerDecay:
      return borrowedTemporary(ce->getSubExpr());
    default:
      return nullptr; // a value read out (a copy), or a pointer value: its pointee is not the temporary
    }
  }
  if (const auto *me = llvm::dyn_cast<MemberExpr>(e))
    return !me->isArrow() && llvm::isa<FieldDecl>(me->getMemberDecl()) ? borrowedTemporary(me->getBase()) : nullptr;
  if (const auto *uo = llvm::dyn_cast<UnaryOperator>(e))
    return uo->getOpcode() == UO_AddrOf ? borrowedTemporary(uo->getSubExpr()) : nullptr;
  if (const auto *as = llvm::dyn_cast<ArraySubscriptExpr>(e))
    return as->getBase()->IgnoreParenImpCasts()->getType()->isArrayType() ? borrowedTemporary(as->getBase()) : nullptr;
  if (const auto *co = llvm::dyn_cast<AbstractConditionalOperator>(e)) {
    if (const Expr *t = borrowedTemporary(co->getTrueExpr()))
      return t;
    return borrowedTemporary(co->getFalseExpr());
  }
  if (const auto *ctor = llvm::dyn_cast<CXXConstructExpr>(e)) {
    if (ctor->getConstructor()->isCopyOrMoveConstructor() || !isAliasingType(ctor->getType()))
      return nullptr;
    // A class with reference members borrows the arguments its constructor binds to them.
    if (hasReferenceMember(ctor->getType().getCanonicalType()->getAsCXXRecordDecl())) {
      for (unsigned i = 0; i < ctor->getNumArgs(); ++i)
        if (ctorBindsReference(ctor->getConstructor(), i))
          if (const Expr *t = borrowedTemporary(ctor->getArg(i)))
            return t;
      return nullptr;
    }
    if (ctor->getNumArgs() == 0)
      return nullptr;
    // A view converted from a temporary view (`span<const T> w = out.first(n);`) copies it: it borrows what that view
    // borrows, not the temporary view object.
    if (const Expr *arg = strip(ctor->getArg(0));
        arg && arg->isPRValue() && arg->getType()->isRecordType() && isAliasingType(arg->getType()))
      return borrowedTemporary(arg);
    return borrowedTemporary(ctor->getArg(0));
  }
  const auto *call = llvm::dyn_cast<CallExpr>(e);
  if (!call || !isAliasingType(calleeReturn(call)))
    return nullptr;
  const FunctionDecl *fd = call->getDirectCallee();
  if (!fd || hasStatic(declReturnLifetimes(fd)))
    return nullptr;
  unsigned skip = 0;
  const Expr *receiver = nullptr;
  bool receiverIsPointee = false;
  if (const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(call)) {
    receiver = mc->getImplicitObjectArgument();
    const auto *callee = llvm::dyn_cast<MemberExpr>(mc->getCallee());
    receiverIsPointee = callee && callee->isArrow();
  } else if (const auto *oc = llvm::dyn_cast<CXXOperatorCallExpr>(call); oc && llvm::isa<CXXMethodDecl>(fd)) {
    skip = 1;
    receiver = oc->getNumArgs() > 0 ? oc->getArg(0) : nullptr;
    // `*view` / `view->` reach what a temporary view points at, not the view itself.
    receiverIsPointee = (oc->getOperator() == OO_Star || oc->getOperator() == OO_Arrow) && receiver &&
                        isAliasingType(receiver->getType());
  }
  // A call on a temporary view (`span<int>(v).first(1)`, `std::ref(x).get()`) reaches what the view borrows, not the
  // view object: follow the view's own construction instead.
  if (receiver && !receiverIsPointee) {
    const CXXRecordDecl *rrd = receiver->getType()->getAsCXXRecordDecl();
    if (rrd && (rrd->hasAttr<PointerAttr>() || isStdReferenceWrapper(rrd))) {
      if (const Expr *view = strip(receiver); view && view->isPRValue())
        if (const Expr *t = borrowedTemporary(view))
          return t;
      receiverIsPointee = true;
    }
  }
  if (receiver && !receiverIsPointee && receiverBorrowed(fd)) {
    const LifetimeSet ret = declReturnLifetimes(fd);
    if (ret.empty() || sharesLifetime(declThisLifetimes(fd), ret))
      if (const Expr *t = borrowedTemporary(receiver))
        return t;
  }
  for (unsigned i = skip; i < call->getNumArgs(); ++i)
    if (paramFlowsToReturn(fd, i - skip) || elidedFlowsToReturn(fd, i - skip))
      if (const Expr *t = borrowedTemporary(call->getArg(i)))
        return t;
  return nullptr;
}

struct TemporaryBorrow {
  const VarDecl *var = nullptr;           // the local borrowing it; null for a range-for
  const Expr *temporary = nullptr;
  const CXXForRangeStmt *loop = nullptr;
};

class TemporaryVisitor : public RecursiveASTVisitor<TemporaryVisitor> {
public:
  explicit TemporaryVisitor(const LangOptions &lo) : lo_(lo) {}
  bool shouldVisitTemplateInstantiations() const { return false; }

  bool VisitVarDecl(VarDecl *vd) {
    if (!isTrackedVar(vd) || llvm::isa<ParmVarDecl>(vd) || !vd->hasInit() || !isAliasingType(vd->getType()))
      return true;
    if (const Expr *t = borrowedTemporary(vd->getInit()))
      found.push_back({vd, t, nullptr});
    return true;
  }

  bool VisitCXXForRangeStmt(CXXForRangeStmt *fs) {
    // C++23 extends every temporary of the range initialiser to the end of the loop.
    if (lo_.CPlusPlus23 || !fs->getRangeInit())
      return true;
    if (const Expr *t = borrowedTemporary(fs->getRangeInit()))
      found.push_back({nullptr, t, fs});
    return true;
  }

  bool VisitDeclRefExpr(DeclRefExpr *dre) {
    if (const auto *v = llvm::dyn_cast<VarDecl>(dre->getDecl()))
      refs.push_back({v, dre});
    return true;
  }

  std::vector<TemporaryBorrow> found;
  std::vector<std::pair<const VarDecl *, const DeclRefExpr *>> refs;

private:
  const LangOptions &lo_;
};

// --- captured borrows outliving their object ------------------------------------------------------------------

// Whether parameter `p` is stored into the object the member function is called on (RELOCO_LIFETIME_CAPTURE_BY_THIS).
bool capturedByThis(const ParmVarDecl *p) {
#if RELOCO_TIDY_LLVM_MAJOR >= 20
  for (const auto *a : p->specific_attrs<LifetimeCaptureByAttr>()) {
    if (a->isThis())
      return true;
    for (const int i : a->params())
      if (i == LifetimeCaptureByAttr::This)
        return true;
  }
#else
  (void)p;
#endif
  return false;
}

// `x.f(y)` where f stores its parameter into x: the local `x` borrows the local `y` from then on.
struct Capture {
  const VarDecl *holder = nullptr;
  const VarDecl *held = nullptr;
  const Expr *arg = nullptr;
  const FunctionDecl *callee = nullptr; // null: a lambda capturing `held` by reference was stored in `holder`
  const FieldDecl *field = nullptr;     // set: a pointer or view into `held` was stored in this field of `holder`
  const FieldDecl *outer = nullptr;     // the member of `holder` that contains `field` (`field` itself when direct)
  bool owned = false;                   // the captured object is `*held`, which `held` (an owner) may free early
};


// The automatic object `e` names, handles included (unlike localObjectRoot): a capture is stored in the object itself.
const VarDecl *holderRoot(const Expr *e) {
  // A member of a local (`h.list`) is stored in that local.
  while (const auto *me = llvm::dyn_cast_or_null<MemberExpr>(strip(e))) {
    if (!llvm::isa<FieldDecl>(me->getMemberDecl()))
      return nullptr;
    if (me->isArrow()) // `p->list`: the object `p` points at, named by the local pointer
      return holderRoot(me->getBase());
    e = me->getBase();
  }
  e = strip(e);
  // `*p` names what the local pointer points at; `same(x)` (a helper returning its reference argument) names `x`.
  if (const auto *uo = llvm::dyn_cast_or_null<UnaryOperator>(e); uo && uo->getOpcode() == UO_Deref)
    return holderRoot(uo->getSubExpr());
  if (const auto *call = llvm::dyn_cast_or_null<CallExpr>(e); call && !llvm::isa<CXXMemberCallExpr>(call)) {
    const FunctionDecl *fd = call->getDirectCallee();
    if (!fd || !fd->getReturnType()->isLValueReferenceType())
      return nullptr;
    for (unsigned i = 0; i < call->getNumArgs() && i < fd->getNumParams(); ++i)
      if (paramFlowsToReturn(fd, i) || elidedFlowsToReturn(fd, i))
        return holderRoot(call->getArg(i));
    return nullptr;
  }
  const auto *dre = llvm::dyn_cast_or_null<DeclRefExpr>(e);
  const auto *v = dre ? llvm::dyn_cast<VarDecl>(dre->getDecl()) : nullptr;
  if (!v || !v->hasLocalStorage() || v->isStaticLocal() || v->isImplicit() || llvm::isa<ParmVarDecl>(v))
    return nullptr;
  // A local reference or pointer to the holder stands for it: its uses are the holder's uses.
  return v->getType()->isDependentType() ? nullptr : v;
}

// `p.reset()`, `p = ...`, `std::move(p)`: the owner `p` gives up the object it held.
bool releasesOwner(const DeclRefExpr *r, ASTContext &ctx) {
  const Stmt *cur = r;
  for (;;) {
    auto parents = ctx.getParents(*cur);
    if (parents.empty() || !parents[0].get<Stmt>())
      return false;
    const Stmt *p = parents[0].get<Stmt>();
    if (llvm::isa<ImplicitCastExpr>(p) || llvm::isa<ParenExpr>(p)) {
      cur = p;
      continue;
    }
    if (const auto *me = llvm::dyn_cast<MemberExpr>(p)) {
      const auto *md = llvm::dyn_cast<CXXMethodDecl>(me->getMemberDecl());
      return md && md->getIdentifier() && (md->getName() == "reset" || md->getName() == "release" ||
                                           md->getName() == "take" || md->getName() == "swap");
    }
    if (const auto *oc = llvm::dyn_cast<CXXOperatorCallExpr>(p))
      return oc->getOperator() == OO_Equal && oc->getNumArgs() == 2 && strip(oc->getArg(0)) == r;
    if (const auto *call = llvm::dyn_cast<CallExpr>(p)) {
      const FunctionDecl *fd = call->getDirectCallee();
      return fd && fd->isInStdNamespace() && fd->getIdentifier() && fd->getName() == "move";
    }
    return false;
  }
}

class CaptureVisitor : public RecursiveASTVisitor<CaptureVisitor> {
public:
  bool shouldVisitTemplateInstantiations() const { return false; }

  bool VisitCXXMemberCallExpr(CXXMemberCallExpr *mc) {
    const CXXMethodDecl *md = mc->getMethodDecl();
    if (!md || md->isStatic())
      return true;
    const VarDecl *holder = holderRoot(mc->getImplicitObjectArgument());
    if (!holder)
      return true;
    for (unsigned i = 0; i < mc->getNumArgs() && i < md->getNumParams(); ++i) {
      const ParmVarDecl *p = md->getParamDecl(i);
      const Expr *arg = mc->getArg(i);
      // `keep.emplace(arena.ref())`: a kept handle (allocator_ref) is held by whatever receives it.
      if (canKeepHandle(holder->getType()) && canKeepHandle(arg->getType())) {
        bool kept = false;
        for (const Expr *origin : kept::origins(arg))
          if (const VarDecl *src = localObjectRoot(origin); src && src != holder) {
            captures.push_back({holder, src, arg, md});
            kept = true;
          }
        if (kept)
          continue;
      }
      if (!capturedByThis(p))
        continue;
      const VarDecl *held = p->getType()->isReferenceType() ? localObjectRoot(arg) : nullptr;
      if (!held)
        if (const auto *uo = llvm::dyn_cast_or_null<UnaryOperator>(strip(arg)); uo && uo->getOpcode() == UO_AddrOf)
          held = localObjectRoot(uo->getSubExpr());
      if (held && held != holder) {
        captures.push_back({holder, held, arg, md});
        continue;
      }
      // `list.push_front(*node)`: the object a local owner (unique_ptr, rc, optional) holds.
      if (const VarDecl *owner = p->getType()->isReferenceType() ? ownerOfPointee(arg) : nullptr; owner && owner != holder) {
        Capture c{holder, owner, arg, md};
        c.owned = true;
        captures.push_back(c);
      }
    }
    return true;
  }

  // `vector<int> v(arena.ref());`: the local keeps the handle, and its destructor uses it.
  bool VisitVarDecl(VarDecl *vd) {
    if (!vd->hasLocalStorage() || llvm::isa<ParmVarDecl>(vd) || !vd->getInit() || vd->getType()->isReferenceType() ||
        isKeptHandle(vd->getType()))
      return true;
    for (const Expr *arg : kept::origins(vd->getInit()))
      if (const VarDecl *src = localObjectRoot(arg); src && src != vd) {
        const auto *ce = llvm::dyn_cast<CXXConstructExpr>(strip(vd->getInit()));
        const FunctionDecl *callee = ce ? ce->getConstructor() : nullptr;
        if (const auto *call = llvm::dyn_cast<CallExpr>(strip(vd->getInit())))
          callee = call->getDirectCallee();
        if (callee)
          captures.push_back({vd, src, arg, callee});
      }
    return true;
  }

  // The local owner whose held object `e` is: `*p` through an overloaded operator* of a non-view class.
  static const VarDecl *ownerOfPointee(const Expr *e) {
    const auto *oc = llvm::dyn_cast_or_null<CXXOperatorCallExpr>(strip(e));
    if (!oc || oc->getOperator() != OO_Star || oc->getNumArgs() != 1)
      return nullptr;
    const auto *dre = llvm::dyn_cast_or_null<DeclRefExpr>(strip(oc->getArg(0)));
    const auto *v = dre ? llvm::dyn_cast<VarDecl>(dre->getDecl()) : nullptr;
    if (!v || !v->hasLocalStorage() || v->getType()->isReferenceType() || isAliasingType(v->getType()))
      return nullptr;
    return v;
  }

  // `b.p = &x;`: a pointer into a local stored in a field of another local (a Rust struct with a reference field).
  bool VisitBinaryOperator(BinaryOperator *bo) {
    if (bo->getOpcode() == BO_Assign)
      fieldStore(bo->getLHS(), bo->getRHS());
    return true;
  }

  // `f = [&s] { ... };`: the callable in `f` keeps referring to `s`. `b.s = span(v);`: the field keeps viewing `v`.
  bool VisitCXXOperatorCallExpr(CXXOperatorCallExpr *oc) {
    if (oc->getOperator() != OO_Equal || oc->getNumArgs() != 2)
      return true;
    fieldStore(oc->getArg(0), oc->getArg(1));
    const VarDecl *holder = holderRoot(oc->getArg(0));
    const LambdaExpr *le = storedLambda(oc->getArg(1));
    if (!holder || !le)
      return true;
    for (const LambdaCapture &c : le->captures()) {
      if (!c.capturesVariable() || c.getCaptureKind() != LCK_ByRef)
        continue;
      const auto *held = llvm::dyn_cast<VarDecl>(c.getCapturedVar());
      if (held && held != holder && held->hasLocalStorage() && !held->getType()->isReferenceType())
        captures.push_back({holder, held, le, nullptr});
    }
    return true;
  }

  bool VisitDeclRefExpr(DeclRefExpr *dre) {
    refs.push_back(dre);
    return true;
  }

  std::vector<Capture> captures;
  std::vector<const DeclRefExpr *> refs;

private:
  void fieldStore(const Expr *lhs, const Expr *rhs) {
    const auto *me = llvm::dyn_cast_or_null<MemberExpr>(strip(lhs));
    const auto *field = me ? llvm::dyn_cast<FieldDecl>(me->getMemberDecl()) : nullptr;
    if (!field || !isAliasingType(field->getType()) || field->getType()->isReferenceType())
      return;
    const Expr *base = me;
    const FieldDecl *outer = field;
    while (const auto *m = llvm::dyn_cast_or_null<MemberExpr>(strip(base))) {
      if (m->isArrow())
        return; // a field reached through a pointer belongs to another object
      outer = llvm::dyn_cast<FieldDecl>(m->getMemberDecl());
      base = m->getBase();
    }
    const VarDecl *holder = holderRoot(base);
    if (!holder || !outer)
      return;
    const VarDecl *held = borrowedLocal(rhs, holder->getASTContext());
    // A view built over a container or object (`span(v)`, `string_view(s)`) borrows that object.
    if (const auto *ce = llvm::dyn_cast_or_null<CXXConstructExpr>(strip(rhs));
        !held && ce && ce->getNumArgs() > 0 && !ce->getConstructor()->isCopyOrMoveConstructor() &&
        isAliasingType(ce->getType()) && strip(ce->getArg(0))->isGLValue())
      held = localObjectRoot(ce->getArg(0));
    if (held && held != holder)
      captures.push_back({holder, held, rhs, nullptr, field, outer});
  }
};

// The statement at whose end `v` is destroyed: its block, or the if/for/while/switch that declares it.
const Stmt *scopeOf(const VarDecl *v, ASTContext &ctx) {
  for (DynTypedNode cur = DynTypedNode::create(*v);;) {
    auto parents = ctx.getParents(cur);
    if (parents.empty())
      return nullptr;
    cur = parents[0];
    const Stmt *st = cur.get<Stmt>();
    if (!st)
      continue;
    if (llvm::isa<CompoundStmt>(st) || llvm::isa<IfStmt>(st) || llvm::isa<ForStmt>(st) || llvm::isa<WhileStmt>(st) ||
        llvm::isa<SwitchStmt>(st) || llvm::isa<CXXForRangeStmt>(st))
      return st;
  }
}

bool hasNonTrivialDestructor(const VarDecl *v) {
  const CXXRecordDecl *rd = v->getType().getCanonicalType()->getAsCXXRecordDecl();
  return rd && rd->hasDefinition() && !rd->hasTrivialDestructor();
}

// The parameter through which an assignment target reaches caller-owned storage, or null.
const ParmVarDecl *callerStorageParam(const Expr *e, bool indirect) {
  e = strip(e);
  if (!e)
    return nullptr;
  if (const auto *dre = llvm::dyn_cast<DeclRefExpr>(e)) {
    const auto *p = llvm::dyn_cast<ParmVarDecl>(dre->getDecl());
    if (!p)
      return nullptr;
    const QualType t = p->getType();
    if (t->isLValueReferenceType() && !t.getNonReferenceType().isConstQualified())
      return p; // a non-const reference parameter is caller storage itself
    return indirect && t->isPointerType() ? p : nullptr;
  }
  if (const auto *me = llvm::dyn_cast<MemberExpr>(e))
    return callerStorageParam(me->getBase(), indirect || me->isArrow());
  if (const auto *uo = llvm::dyn_cast<UnaryOperator>(e))
    return uo->getOpcode() == UO_Deref ? callerStorageParam(uo->getSubExpr(), true) : nullptr;
  if (const auto *as = llvm::dyn_cast<ArraySubscriptExpr>(e))
    return callerStorageParam(as->getBase(), true);
  return nullptr;
}

class EscapeVisitor : public RecursiveASTVisitor<EscapeVisitor> {
public:
  struct Hit {
    const Expr *rhs;
    const VarDecl *local;
    const ParmVarDecl *param;
  };

  // A lambda capturing a local by reference that outlives the call: returned, or stored through a parameter or into
  // a member of the object.
  struct LambdaHit {
    const LambdaExpr *lambda;
    const VarDecl *local;
    const LambdaCapture *capture;
    int where; // 0 returned, 1 stored through a parameter, 2 stored in a member
    const NamedDecl *target;
  };

  EscapeVisitor(ASTContext &ctx, const FunctionDecl *fn) : ctx_(ctx), fn_(fn) {}
  bool shouldVisitTemplateInstantiations() const { return false; }

  bool VisitReturnStmt(ReturnStmt *rs) {
    if (rs->getRetValue() && enclosingFunction(rs) == fn_)
      if (const LambdaExpr *le = storedLambda(rs->getRetValue()))
        addLambda(le, 0, nullptr);
    return true;
  }

  bool VisitBinaryOperator(BinaryOperator *bo) {
    if (bo->getOpcode() == BO_Assign)
      consider(bo->getLHS(), bo->getRHS());
    return true;
  }

  bool VisitCXXOperatorCallExpr(CXXOperatorCallExpr *oc) {
    if (oc->getOperator() == OO_Equal && oc->getNumArgs() == 2) {
      consider(oc->getArg(0), oc->getArg(1));
      if (const LambdaExpr *le = storedLambda(oc->getArg(1))) {
        if (const ParmVarDecl *param = callerStorageParam(oc->getArg(0), false))
          addLambda(le, 1, param);
        else if (const auto *me = llvm::dyn_cast_or_null<MemberExpr>(strip(oc->getArg(0)));
                 me && llvm::isa<CXXThisExpr>(strip(me->getBase())))
          addLambda(le, 2, me->getMemberDecl());
      }
    }
    return true;
  }

  std::vector<Hit> hits;
  std::vector<LambdaHit> lambdaHits;

private:
  // The function or lambda whose body directly contains `s`.
  const Decl *enclosingFunction(const Stmt *s) {
    for (DynTypedNode cur = DynTypedNode::create(*s);;) {
      auto parents = ctx_.getParents(cur);
      if (parents.empty())
        return nullptr;
      cur = parents[0];
      if (const auto *le = cur.get<LambdaExpr>())
        return le->getCallOperator();
      if (const auto *fd = cur.get<FunctionDecl>())
        return fd;
    }
  }

  void addLambda(const LambdaExpr *le, int where, const NamedDecl *target) {
    for (const LambdaCapture &c : le->captures()) {
      if (!c.capturesVariable() || c.getCaptureKind() != LCK_ByRef)
        continue;
      const auto *v = llvm::dyn_cast<VarDecl>(c.getCapturedVar());
      // A reference variable captured by reference refers to its referent, which is not this function's.
      if (v && v->hasLocalStorage() && !v->getType()->isReferenceType() && v->getDeclContext() == fn_)
        lambdaHits.push_back({le, v, &c, where, target});
    }
  }

  void consider(const Expr *lhs, const Expr *rhs) {
    const QualType lt = lhs->getType();
    if (lt.isNull() || lt->isDependentType() || lt->isReferenceType() || !isAliasingType(lt))
      return;
    const ParmVarDecl *param = callerStorageParam(lhs, false);
    if (!param)
      return;
    if (const VarDecl *local = borrowedLocal(rhs, ctx_))
      hits.push_back({rhs, local, param});
  }

  ASTContext &ctx_;
  const FunctionDecl *fn_;
};

// --- reloco-lifetime-names ------------------------------------------------------

// The field of `this` that `e` designates directly (`arena_`, `pools_.small`), or null.
const FieldDecl *thisMemberRoot(const Expr *e) {
  for (e = strip(e); e;) {
    const auto *me = llvm::dyn_cast<MemberExpr>(e);
    const auto *fd = me ? llvm::dyn_cast<FieldDecl>(me->getMemberDecl()) : nullptr;
    if (!fd)
      return nullptr;
    const Expr *base = strip(me->getBase());
    if (llvm::isa<CXXThisExpr>(base))
      return fd;
    if (me->isArrow())
      return nullptr;
    e = base;
  }
  return nullptr;
}

// Values that keep allocator handles (RELOCO_KEPT) leaving the function: a returned container allocating from a local
// arena, one stored in the caller's or the object's storage, and one allocating from a reference parameter or member
// the signature does not declare RELOCO_LIFETIMEBOUND (callers then cannot see the borrow).
class KeptEscapeVisitor : public RecursiveASTVisitor<KeptEscapeVisitor> {
public:
  enum Where { returned, throughParam, inMember, unboundParam, unboundThis };
  struct Hit {
    const Expr *at;
    const NamedDecl *source;
    Where where;
    const NamedDecl *target;
  };

  explicit KeptEscapeVisitor(const FunctionDecl *fn) : fn_(fn) {}
  bool shouldVisitTemplateInstantiations() const { return false; }
  bool TraverseLambdaExpr(LambdaExpr *) { return true; }

  bool VisitVarDecl(VarDecl *vd) {
    if (vd->hasLocalStorage() && !llvm::isa<ParmVarDecl>(vd) && vd->getInit() && !vd->getType()->isReferenceType())
      kept::origins(vd->getInit(), attached_[vd]);
    return true;
  }

  bool VisitCXXMemberCallExpr(CXXMemberCallExpr *mc) {
    const CXXMethodDecl *md = mc->getMethodDecl();
    const Expr *recv = mc->getImplicitObjectArgument();
    if (!md || md->isStatic() || !recv || !kept::canKeep(recv->getType()))
      return true;
    for (const Expr *arg : mc->arguments())
      store(recv, arg);
    return true;
  }

  bool VisitBinaryOperator(BinaryOperator *bo) {
    if (bo->getOpcode() == BO_Assign)
      store(bo->getLHS(), bo->getRHS());
    return true;
  }

  bool VisitCXXOperatorCallExpr(CXXOperatorCallExpr *oc) {
    if (oc->getOperator() == OO_Equal && oc->getNumArgs() == 2)
      store(oc->getArg(0), oc->getArg(1));
    return true;
  }

  bool VisitReturnStmt(ReturnStmt *rs) {
    const QualType rt = fn_->getReturnType();
    if (rs->getRetValue() && !rt.isNull() && !rt->isDependentType() && !rt->isReferenceType() && kept::canKeep(rt))
      sinks_.push_back({rs->getRetValue(), returned, nullptr, kept::isHandle(rt)});
    return true;
  }

  std::vector<Hit> finish() {
    std::vector<Hit> hits;
    auto add = [&](const Hit &h) {
      if (std::none_of(hits.begin(), hits.end(), [&](const Hit &u) { return u.at == h.at && u.source == h.source; }))
        hits.push_back(h);
    };
    for (const Sink &sk : sinks_) {
      std::vector<const Expr *> from = kept::origins(sk.value);
      if (const VarDecl *v = movedLocal(sk.value))
        if (auto it = attached_.find(v); it != attached_.end())
          from.insert(from.end(), it->second.begin(), it->second.end());
      for (const Expr *o : from) {
        if (const VarDecl *local = localObjectRoot(o); local && local->getDeclContext() == fn_) {
          if (!sk.handle) // a returned handle to a local is -Wreturn-stack-address
            add({sk.value, local, sk.where, sk.target});
          continue;
        }
        if (sk.where != returned)
          continue;
        if (const auto *dre = llvm::dyn_cast_or_null<DeclRefExpr>(strip(o)))
          if (const auto *p = llvm::dyn_cast<ParmVarDecl>(dre->getDecl());
              p && p->getType()->isReferenceType() && !p->hasAttr<LifetimeBoundAttr>())
            add({sk.value, p, unboundParam, nullptr});
        if (const FieldDecl *f = thisMemberRoot(o); f && !kept::thisLifetimeBound(fn_))
          add({sk.value, f, unboundThis, nullptr});
      }
    }
    return hits;
  }

private:
  struct Sink {
    const Expr *value;
    Where where;
    const NamedDecl *target;
    bool handle;
  };

  // `holder.emplace(arena.ref())`, `holder = vector<int>(arena.ref())`: into a local, the caller's or the object's
  // storage.
  void store(const Expr *holder, const Expr *value) {
    if (!value || !kept::canKeep(value->getType()) || !kept::canKeep(holder->getType()))
      return;
    if (const VarDecl *local = localObjectRoot(holder)) {
      kept::origins(value, attached_[local]);
      return;
    }
    if (const ParmVarDecl *p = callerStorageParam(holder, false))
      sinks_.push_back({value, throughParam, p, false});
    else if (const FieldDecl *f = thisMemberRoot(holder))
      sinks_.push_back({value, inMember, f, false});
  }

  static const VarDecl *movedLocal(const Expr *e) {
    e = kept::strip(e);
    if (const auto *ce = llvm::dyn_cast_or_null<CXXConstructExpr>(e); ce && ce->getNumArgs() == 1)
      e = kept::strip(ce->getArg(0));
    if (const auto *call = llvm::dyn_cast_or_null<CallExpr>(e);
        call && kept::isMoveOrForward(call->getDirectCallee()) && call->getNumArgs() == 1)
      e = kept::strip(call->getArg(0));
    const auto *dre = llvm::dyn_cast_or_null<DeclRefExpr>(e);
    return dre ? llvm::dyn_cast<VarDecl>(dre->getDecl()) : nullptr;
  }

  const FunctionDecl *fn_;
  std::map<const VarDecl *, std::vector<const Expr *>> attached_;
  std::vector<Sink> sinks_;
};

// The caller-owned or local object `e` borrows from when it is not of static duration, or null when `e` is static
// (string literal, global, function, `RELOCO_LT(static)` parameter) or its origin is unknown.
const NamedDecl *nonStaticOrigin(const Expr *e, bool byRef, const ASTContext &ctx) {
  e = strip(e);
  if (!e || e->isTypeDependent() || e->getType().isNull())
    return nullptr;
  if (const VarDecl *v = borrowedLocal(e, ctx))
    return v;
  if (byRef)
    if (const VarDecl *v = localObjectRoot(e))
      return v;
  if (const auto *dre = llvm::dyn_cast<DeclRefExpr>(e))
    if (const auto *p = llvm::dyn_cast<ParmVarDecl>(dre->getDecl()))
      if (isAliasingType(p->getType()) && !hasStatic(paramLifetimes(p)))
        return p;
  return nullptr;
}

class NamesVisitor : public RecursiveASTVisitor<NamesVisitor> {
public:
  struct Finding {
    const Expr *expr;
    const NamedDecl *origin;
    const FunctionDecl *callee; // null for a return statement or a store
    unsigned param;
    bool isStatic;
    const ValueDecl *target = nullptr; // the labelled field or variable a value is stored into
  };

  NamesVisitor(const FunctionDecl *fn, ASTContext &ctx) : fn_(fn), ctx_(ctx) {
    if (!fn)
      return; // initialisers of fields and variables outside any function
    ret_ = declReturnLifetimes(fn);
    this_ = llvm::isa<CXXMethodDecl>(fn) ? declThisLifetimes(fn) : LifetimeSet{};
  }

  bool shouldVisitTemplateInstantiations() const { return false; }
  bool TraverseLambdaExpr(LambdaExpr *) { return true; } // its returns belong to the lambda

  bool VisitReturnStmt(ReturnStmt *rs) {
    const Expr *v = rs->getRetValue();
    const QualType rt = fn_->getReturnType();
    if (ret_.empty() || !v || rt.isNull() || rt->isDependentType() || !isAliasingType(rt))
      return true;
    const bool byRef = rt->isReferenceType();
    const bool onlyStatic = std::all_of(ret_.begin(), ret_.end(), [](const std::string &n) { return n == "static"; });
    if (onlyStatic) {
      if (const NamedDecl *o = nonStaticOrigin(v, byRef, ctx_))
        findings.push_back({v, o, nullptr, 0, true});
      return true;
    }
    // A field tagged with a returned lifetime hands that lifetime out: `RELOCO_LT(a) const T *p_; ... return p_;`.
    if (const auto *me = llvm::dyn_cast<MemberExpr>(strip(v)))
      if (const auto *fd = llvm::dyn_cast<FieldDecl>(me->getMemberDecl()); fd && sharesLifetime(declLifetimes(fd), ret_))
        return true;
    Place pl = placeOfPointerRead(v);
    if (!pl)
      return true;
    if (const auto *p = llvm::dyn_cast<ParmVarDecl>(pl.var)) {
      if (isAliasingType(p->getType()) && !hasStatic(paramLifetimes(p)) && !sharesLifetime(declParamLifetimes(fn_, p->getFunctionScopeIndex()), ret_))
        findings.push_back({v, p, nullptr, 0, false});
    } else if (isThisRoot(pl.var) && !sharesLifetime(this_, ret_)) {
      findings.push_back({v, fn_, nullptr, 0, false});
    }
    return true;
  }

  bool VisitBinaryOperator(BinaryOperator *bo) {
    if (bo->getOpcode() == BO_Assign)
      checkStore(bo->getLHS(), bo->getRHS());
    return true;
  }

  bool VisitCallExpr(CallExpr *call) {
    const FunctionDecl *fd = call->getDirectCallee();
    if (!fd)
      return true;
    if (const auto *oc = llvm::dyn_cast<CXXOperatorCallExpr>(call); oc && oc->getOperator() == OO_Equal && oc->getNumArgs() == 2)
      checkStore(oc->getArg(0), oc->getArg(1));
    checkArgs(call, fd, llvm::isa<CXXOperatorCallExpr>(call) && llvm::isa<CXXMethodDecl>(fd) ? 1u : 0u);
    return true;
  }
  bool VisitCXXConstructExpr(CXXConstructExpr *ce) {
    checkArgs(ce, ce->getConstructor(), 0);
    return true;
  }

  std::vector<Finding> findings;

  // `value` is stored into the labelled field or variable `target`.
  void checkValueStore(const ValueDecl *target, const Expr *value) {
    const LifetimeSet want = declLifetimes(target);
    const QualType tt = target->getType();
    if (want.empty() || !value || value->isTypeDependent() || tt->isDependentType())
      return;
    const bool byRef = tt->isReferenceType();
    if (hasStatic(want)) {
      if (const NamedDecl *o = nonStaticOrigin(value, byRef, ctx_))
        findings.push_back({value, o, nullptr, 0, true, target});
      return;
    }
    if (const VarDecl *local = borrowedLocal(value, ctx_)) {
      findings.push_back({value, local, nullptr, 0, false, target});
      return;
    }
    const Expr *e = strip(value);
    if (const auto *dre = llvm::dyn_cast<DeclRefExpr>(e))
      if (const auto *p = llvm::dyn_cast<ParmVarDecl>(dre->getDecl()); p && isAliasingType(p->getType())) {
        const LifetimeSet have = fn_ ? declParamLifetimes(fn_, p->getFunctionScopeIndex()) : LifetimeSet{};
        if (!hasStatic(have) && !sharesLifetime(have, want))
          findings.push_back({value, p, nullptr, 0, false, target});
      }
  }

private:
  void checkStore(const Expr *lhs, const Expr *rhs) {
    if (const auto *me = llvm::dyn_cast<MemberExpr>(strip(lhs)))
      if (const auto *fd = llvm::dyn_cast<FieldDecl>(me->getMemberDecl()))
        checkValueStore(fd, rhs);
  }

  template <class C> void checkArgs(C *call, const FunctionDecl *fd, unsigned skip) {
    for (unsigned i = skip; i < call->getNumArgs() && i - skip < fd->getNumParams(); ++i) {
      if (!hasStatic(declParamLifetimes(fd, i - skip)))
        continue;
      const Expr *arg = call->getArg(i);
      const bool byRef = fd->getParamDecl(i - skip)->getType()->isReferenceType();
      if (const NamedDecl *o = nonStaticOrigin(arg, byRef, ctx_))
        findings.push_back({arg, o, fd, i - skip, true});
    }
  }

  const FunctionDecl *fn_;
  ASTContext &ctx_;
  LifetimeSet ret_, this_;
};

bool hasExemptAnnotation(const Decl *d) {
  while (d) {
    for (const auto *an : d->specific_attrs<AnnotateAttr>())
      if (an->getAnnotation() == "reloco_borrow_exempt")
        return true;
    if (llvm::isa<TranslationUnitDecl>(d))
      break;
    // A lambda inside a variable template initialiser can have no enclosing context.
    const DeclContext *dc = d->getDeclContext();
    d = dc ? Decl::castFromDeclContext(dc) : nullptr;
  }
  return false;
}

} // namespace

// Templates are analysed per instantiation, where types are concrete (the pattern only has dependent types); clang-tidy
// merges identical diagnostics from several instantiations. Exemptions are read from the pattern the user wrote.
static const FunctionDecl *writtenDecl(const FunctionDecl *fn) {
  if (const FunctionDecl *pattern = fn->getTemplateInstantiationPattern())
    return pattern;
  return fn;
}

void BorrowCheck::registerMatchers(MatchFinder *finder) {
  finder->addMatcher(functionDecl(isDefinition(), unless(isImplicit())).bind("fn"),
                     this);
}

void BorrowCheck::check(const MatchFinder::MatchResult &result) {
  const auto *fn = result.Nodes.getNodeAs<FunctionDecl>("fn");
  if (!fn || !fn->hasBody() || hasExemptAnnotation(writtenDecl(fn)) || inUnsafeTier(writtenDecl(fn)) ||
      exempt(*result.SourceManager, fn->getLocation()))
    return;
  if (const auto *md = llvm::dyn_cast<CXXMethodDecl>(fn); md && md->getParent()->isLambda())
    return; // analysed as part of the enclosing function

  Analyzer an(*result.Context);
  const auto *method = llvm::dyn_cast<CXXMethodDecl>(fn);
  g_thisRoot = method && !method->isStatic() ? method : nullptr;
  an.TraverseStmt(fn->getBody());

  const SourceManager &sm = *result.SourceManager;
  an.finish([&](const Expr *use, llvm::StringRef name, const Borrow &b, Access a, const Expr *inLambda) {
    if (exempt(sm, use->getBeginLoc()) || exempt(sm, b.declLoc))
      return;
    const llvm::StringRef what = a == Access::read ? "use" : a == Access::mutate ? "mutation" : "mutable borrow";
    const std::string borrower = b.var ? "'" + b.var->getName().str() + "'" : "the enclosing range-for loop";
    diag(use->getBeginLoc(), "%0 of '%1'%select{| by this call of the lambda}2 while it is %3 borrowed by %4")
        << what << name << (inLambda != nullptr) << (b.mut ? "mutably" : "shared") << borrower;
    if (inLambda)
      diag(inLambda->getBeginLoc(), "the lambda accesses '%0' here", DiagnosticIDs::Note) << name;
    diag(b.declLoc, "borrow created here", DiagnosticIDs::Note);
    if (b.var)
      diag(b.lastUse, "borrow is still used here", DiagnosticIDs::Note);
    howToFix(use->getBeginLoc(), "end the borrow first (copy the value out: 'int v = r;' and use v later), reorder so the "
                                 "last use of the borrow comes before this access, or borrow disjoint fields. If the "
                                 "aliasing is sound, mark the function RELOCO_BORROW_EXEMPT with a comment");
  });
  g_thisRoot = nullptr;

  // A local reference, pointer or view that borrows a temporary dangles once its statement ends.
  {
    TemporaryVisitor tv(result.Context->getLangOpts());
    tv.TraverseStmt(fn->getBody());
    for (const TemporaryBorrow &tb : tv.found) {
      if (exempt(sm, tb.temporary->getBeginLoc()))
        continue;
      if (tb.loop) {
        diag(tb.loop->getRangeInit()->getBeginLoc(), "the range-for iterates over part of a temporary that is "
                                                     "destroyed before the loop body runs (before C++23)");
        diag(tb.temporary->getBeginLoc(), "temporary created here", DiagnosticIDs::Note);
        howToFix(tb.loop->getRangeInit()->getBeginLoc(), "keep the object alive first: 'const auto obj = make(); "
                                                         "for (auto &x : obj.items()) ...'");
        continue;
      }
      const DeclRefExpr *laterUse = nullptr;
      for (const auto &[v, r] : tv.refs)
        if (v == tb.var && sm.isBeforeInTranslationUnit(tb.var->getInit()->getEndLoc(), r->getBeginLoc()) &&
            (!laterUse || sm.isBeforeInTranslationUnit(r->getBeginLoc(), laterUse->getBeginLoc())))
          laterUse = r;
      if (!laterUse)
        continue;
      diag(laterUse->getBeginLoc(), "use of '%0', which borrows a temporary destroyed at the end of its declaration")
          << tb.var->getName();
      diag(tb.temporary->getBeginLoc(), "temporary created here, borrowed by '%0'", DiagnosticIDs::Note)
          << tb.var->getName();
      howToFix(laterUse->getBeginLoc(), "store the object in a local first ('const auto obj = make(); auto *p = "
                                        "first_of(obj);'), or keep a copy of the value instead of a reference");
    }
  }

  // A captured borrow must not outlive what it borrows: `holder.f(held)` with f's parameter
  // RELOCO_LIFETIME_CAPTURE_BY_THIS, then `held` destroyed while `holder` is still used, or before a `holder` whose
  // destructor may still reach it.
  CaptureVisitor cv;
  cv.TraverseStmt(fn->getBody());
  ASTContext &ctx = *result.Context;
  auto before = [&](SourceLocation a, SourceLocation b) { return sm.isBeforeInTranslationUnit(a, b); };
  for (const Capture &c : cv.captures) {
    const Stmt *heldScope = scopeOf(c.held, ctx);
    const Stmt *holderScope = scopeOf(c.holder, ctx);
    if (!heldScope || !holderScope || exempt(sm, c.arg->getBeginLoc()))
      continue;
    SourceLocation heldEnd = heldScope->getEndLoc();
    // An owner frees the captured object early when it is reset, reassigned or moved from.
    const Expr *release = nullptr;
    if (c.owned)
      for (const DeclRefExpr *r : cv.refs)
        if (r->getDecl() == c.held && before(c.arg->getEndLoc(), r->getBeginLoc()) &&
            (!release || before(r->getBeginLoc(), release->getBeginLoc())) && releasesOwner(r, ctx))
          release = r;
    if (release)
      heldEnd = release->getEndLoc();
    // The holder's destructor runs after the held object's when the held object is declared later in the same scope,
    // or lives in a scope nested inside the holder's.
    const bool destroyedFirst = heldScope == holderScope ? before(c.holder->getLocation(), c.held->getLocation())
                                                         : before(heldEnd, holderScope->getEndLoc());
    // A stored lambda is not run by its holder's destructor: only a later use (a call) dangles.
    if (!release && destroyedFirst && c.callee && hasNonTrivialDestructor(c.holder)) {
      diag(c.arg->getBeginLoc(), "'%0' is destroyed before '%1', which keeps a borrow of it (captured by %2) and "
                                 "whose destructor may still use it")
          << c.held->getName() << c.holder->getName() << c.callee;
      diag(heldEnd, "'%0' is destroyed here", DiagnosticIDs::Note) << c.held->getName();
      howToFix(c.arg->getBeginLoc(), "declare the borrowed object before its holder, or end the link before it goes "
                                     "away; if the two unlink each other on destruction, drop "
                                     "RELOCO_LIFETIME_CAPTURE_BY_THIS from the parameter");
      continue;
    }
    // Otherwise only a use of the holder after the held object's scope ends (a loop that resumes counts) dangles.
    for (const DeclRefExpr *r : cv.refs) {
      if (r->getDecl() != c.holder)
        continue;
      // A loop that contains the held object's declaration but not the holder's comes back to every use inside it,
      // after the held object of the previous iteration is gone.
      bool nextIteration = false;
      for (DynTypedNode cur = DynTypedNode::create(*r);;) {
        auto parents = ctx.getParents(cur);
        if (parents.empty() || !parents[0].get<Stmt>())
          break;
        cur = parents[0];
        const Stmt *st = cur.get<Stmt>();
        const bool loop = llvm::isa<ForStmt>(st) || llvm::isa<WhileStmt>(st) || llvm::isa<DoStmt>(st) ||
                          llvm::isa<CXXForRangeStmt>(st);
        if (loop && before(st->getBeginLoc(), c.held->getLocation()) &&
            before(c.held->getLocation(), st->getEndLoc()) && before(c.holder->getLocation(), st->getBeginLoc()))
          nextIteration = true;
      }
      if (!nextIteration && !(before(c.arg->getEndLoc(), r->getBeginLoc()) && before(heldEnd, r->getBeginLoc())))
        continue;
      // Only a use that can reach the stored field counts: `b` or `b.field`, not `b.other`.
      if (c.outer) {
        auto parents = ctx.getParents(*r);
        while (!parents.empty() && parents[0].get<ImplicitCastExpr>())
          parents = ctx.getParents(parents[0]);
        const auto *me = parents.empty() ? nullptr : parents[0].get<MemberExpr>();
        if (me && llvm::isa<FieldDecl>(me->getMemberDecl()) && me->getMemberDecl() != c.outer)
          continue;
      }
      if (c.owned)
        diag(r->getBeginLoc(), "use of '%0' after the object '%1' owns, which it borrows (captured by %2), was "
                               "freed")
            << c.holder->getName() << c.held->getName() << c.callee;
      else if (c.callee)
        diag(r->getBeginLoc(), "use of '%0' after '%1', which it borrows (captured by %2), was destroyed")
            << c.holder->getName() << c.held->getName() << c.callee;
      else if (c.field)
        diag(r->getBeginLoc(), "use of '%0' after '%1', which its field '%2' borrows, was destroyed")
            << c.holder->getName() << c.held->getName() << c.field->getName();
      else
        diag(r->getBeginLoc(), "use of '%0' after '%1', which the lambda stored in it captures by reference, was "
                               "destroyed")
            << c.holder->getName() << c.held->getName();
      diag(c.arg->getBeginLoc(), "borrow captured here", DiagnosticIDs::Note);
      diag(heldEnd, release ? "'%0' frees it here" : "'%0' is destroyed here", DiagnosticIDs::Note) << c.held->getName();
      howToFix(r->getBeginLoc(), "keep the borrowed object alive as long as its holder, or link the holder to "
                                 "something else first");
      break;
    }
  }
}

void AliasedArgumentsCheck::registerMatchers(MatchFinder *finder) {
  finder->addMatcher(functionDecl(isDefinition(), unless(isImplicit())).bind("fn"),
                     this);
}

void AliasedArgumentsCheck::check(const MatchFinder::MatchResult &result) {
  const auto *fn = result.Nodes.getNodeAs<FunctionDecl>("fn");
  if (!fn || !fn->hasBody() || hasExemptAnnotation(writtenDecl(fn)) || inUnsafeTier(writtenDecl(fn)) ||
      exempt(*result.SourceManager, fn->getLocation()))
    return;
  if (const auto *md = llvm::dyn_cast<CXXMethodDecl>(fn); md && md->getParent()->isLambda())
    return;

  const auto *method = llvm::dyn_cast<CXXMethodDecl>(fn);
  g_thisRoot = method && !method->isStatic() ? method : nullptr;
  std::vector<std::vector<ArgBinding>> calls;
  AliasVisitor visitor(calls);
  visitor.TraverseStmt(fn->getBody());

  const SourceManager &sm = *result.SourceManager;
  for (const auto &args : calls) {
    for (size_t j = 1; j < args.size(); ++j) {
      for (size_t i = 0; i < j; ++i) {
        if ((!args[i].mut && !args[j].mut) || !args[i].place.overlaps(args[j].place))
          continue;
        if (exempt(sm, args[j].expr->getBeginLoc()))
          continue;
        diag(args[j].expr->getBeginLoc(), "argument aliases another argument of the same call that is passed as a "
                                          "mutable reference/pointer (%0 vs %1)")
            << (args[j].mut ? "mutable" : "shared") << (args[i].mut ? "mutable" : "shared");
        diag(args[i].expr->getBeginLoc(), "the other argument is here", DiagnosticIDs::Note);
        howToFix(args[j].expr->getBeginLoc(),
                 "pass a copy for the read-only argument ('int v = x.a; f(x, v);'), split the call, or use a "
                 "single parameter; if the callee supports aliasing, mark the function RELOCO_BORROW_EXEMPT with a "
                 "comment");
        break;
      }
    }
  }
  g_thisRoot = nullptr;
}

void LifetimeNamesCheck::registerMatchers(MatchFinder *finder) {
  finder->addMatcher(functionDecl(unless(isImplicit()), unless(isTemplateInstantiation())).bind("fn"), this);
  finder->addMatcher(fieldDecl(unless(isImplicit())).bind("field"), this);
  finder->addMatcher(varDecl(hasInitializer(expr().bind("value")), unless(parmVarDecl()), unless(isImplicit())).bind("var"),
                     this);
}

void LifetimeNamesCheck::check(const MatchFinder::MatchResult &result) {
  const SourceManager &sourceMgr = *result.SourceManager;
  auto reportStore = [&](const NamesVisitor::Finding &h) {
    if (exempt(sourceMgr, h.expr->getBeginLoc()))
      return;
    const char *kind = llvm::isa<ParmVarDecl>(h.origin) ? "parameter" : "local";
    if (h.isStatic) {
      diag(h.expr->getBeginLoc(), "'%0' is RELOCO_LT(static) but is given a borrow of %1 '%2'") << h.target << kind << h.origin;
      howToFix(h.expr->getBeginLoc(), "store a string literal or a global/static object, or tag the source RELOCO_LT(static)");
      return;
    }
    std::string names;
    for (const std::string &n : declLifetimes(h.target))
      names += (names.empty() ? "" : ", ") + n;
    diag(h.expr->getBeginLoc(), "'%0' has lifetime '%1' but is given a borrow of %2 '%3' that does not carry it")
        << h.target << names << kind << h.origin;
    howToFix(h.expr->getBeginLoc(), "tag the parameter with the same RELOCO_LT lifetime as the field, or store something "
                                    "that outlives it");
  };
  // Declarations of labelled fields, and initialisers of labelled fields and variables.
  if (const auto *field = result.Nodes.getNodeAs<FieldDecl>("field")) {
    const LifetimeSet want = declLifetimes(field);
    if (want.empty() || field->getParent()->isLambda() || exempt(sourceMgr, field->getLocation()) || inUnsafeTier(field))
      return;
    const QualType t = field->getType();
    if (!t->isDependentType() && !isAliasingType(t))
      diag(field->getLocation(), "RELOCO_LT on field '%0', which is neither a reference, pointer nor view") << field;
    if (field->hasInClassInitializer()) {
      NamesVisitor v(nullptr, *result.Context);
      v.checkValueStore(field, field->getInClassInitializer());
      for (const auto &h : v.findings)
        reportStore(h);
    }
    return;
  }
  if (const auto *var = result.Nodes.getNodeAs<VarDecl>("var")) {
    if (declLifetimes(var).empty() || exempt(sourceMgr, var->getLocation()) || inUnsafeTier(var))
      return;
    NamesVisitor v(nullptr, *result.Context);
    v.checkValueStore(var, var->getInit());
    for (const auto &h : v.findings)
      reportStore(h);
    return;
  }

  const auto *fn = result.Nodes.getNodeAs<FunctionDecl>("fn");
  if (!fn || fn->isTemplateInstantiation() || inUnsafeTier(fn) || exempt(*result.SourceManager, fn->getLocation()))
    return;
  if (const auto *md = llvm::dyn_cast<CXXMethodDecl>(fn); md && md->getParent()->isLambda())
    return;

  // A constructor must give every labelled field a value, otherwise the field holds a borrow nobody checked.
  // Classes whose storage is legitimately left uninitialised opt out with RELOCO_BORROW_EXEMPT on the field, the
  // class or the constructor.
  if (const auto *ctor = llvm::dyn_cast<CXXConstructorDecl>(fn);
      ctor && ctor->doesThisDeclarationHaveABody() && !ctor->isDelegatingConstructor() &&
      !ctor->isCopyOrMoveConstructor() && !ctor->getParent()->isUnion() && !hasExemptAnnotation(ctor)) {
    for (const FieldDecl *f : ctor->getParent()->fields()) {
      if (declLifetimes(f).empty() || f->hasInClassInitializer() || f->isUnnamedBitField() || hasExemptAnnotation(f))
        continue;
      const bool set = std::any_of(ctor->init_begin(), ctor->init_end(), [&](const CXXCtorInitializer *i) {
        return i->isWritten() && i->getMember() == f;
      });
      if (!set) {
        diag(ctor->getLocation(), "constructor does not initialise the lifetime-labelled field '%0'") << f;
        howToFix(ctor->getLocation(), "initialise it in the member initialiser list or with a default member initialiser; if "
                                      "the storage is intentionally left uninitialised, mark the field, the class or this "
                                      "constructor RELOCO_BORROW_EXEMPT with a comment");
      }
    }
  }

  // Declaration rules, reported once on the canonical declaration (annotations of all redeclarations are merged).
  if (fn->getCanonicalDecl() == fn) {
    const LifetimeSet ret = declReturnLifetimes(fn);
    const LifetimeSet self = declThisLifetimes(fn);
    const QualType rt = fn->getReturnType();
    if (!ret.empty() && !rt->isDependentType() && !isAliasingType(rt))
      diag(fn->getLocation(), "RELOCO_LT_RETURN on '%0', which does not return a reference, pointer or view") << fn;
    for (const std::string &n : ret) {
      if (n == "static")
        continue;
      bool carried = sharesLifetime(self, {n});
      for (unsigned i = 0; i < fn->getNumParams() && !carried; ++i)
        carried = sharesLifetime(declParamLifetimes(fn, i), {n});
      if (const auto *md = llvm::dyn_cast<CXXMethodDecl>(fn); md && !md->isStatic())
        for (const FieldDecl *f : md->getParent()->fields())
          carried = carried || sharesLifetime(declLifetimes(f), {n});
      if (!carried)
        diag(fn->getLocation(), "RELOCO_LT_RETURN(%0) names a lifetime that no parameter, field or RELOCO_LT_THIS carries")
            << n;
    }
    for (const ParmVarDecl *p : fn->parameters()) {
      const QualType t = p->getType();
      if (!paramLifetimes(p).empty() && !t->isDependentType() && !isAliasingType(t))
        diag(p->getLocation(), "RELOCO_LT on parameter '%0', which is neither a reference, pointer nor view") << p;
    }
    if (!self.empty() && !llvm::isa<CXXMethodDecl>(fn))
      diag(fn->getLocation(), "RELOCO_LT_THIS on '%0', which is not a member function") << fn;
  }

  if (!fn->isThisDeclarationADefinition() || !fn->hasBody() || hasExemptAnnotation(fn))
    return;
  const auto *method = llvm::dyn_cast<CXXMethodDecl>(fn);
  g_thisRoot = method && !method->isStatic() ? method : nullptr;
  NamesVisitor visitor(fn, *result.Context);
  if (const auto *ctor = llvm::dyn_cast<CXXConstructorDecl>(fn))
    for (const CXXCtorInitializer *init : ctor->inits())
      if (init->isMemberInitializer() && !init->isInClassMemberInitializer())
        visitor.checkValueStore(init->getMember(), init->getInit());
  visitor.TraverseStmt(fn->getBody());
  g_thisRoot = nullptr;

  const SourceManager &sm = *result.SourceManager;
  for (const auto &h : visitor.findings) {
    if (exempt(sm, h.expr->getBeginLoc()))
      continue;
    if (h.target) {
      reportStore(h);
    } else if (h.callee) {
      diag(h.expr->getBeginLoc(), "argument %0 of '%1' must be 'static (RELOCO_LT(static)) but borrows %2 '%3'")
          << (h.param + 1) << h.callee << (llvm::isa<ParmVarDecl>(h.origin) ? "parameter" : "local") << h.origin;
      howToFix(h.expr->getBeginLoc(), "pass a string literal, a global/static object or a function; to forward a parameter, "
                                      "declare it RELOCO_LT(static) in this function too");
    } else if (h.isStatic) {
      diag(h.expr->getBeginLoc(), "'%0' is declared to return a 'static lifetime (RELOCO_LT_RETURN(static)) but returns "
                                  "a borrow of %1 '%2'")
          << fn << (llvm::isa<ParmVarDecl>(h.origin) ? "parameter" : "local") << h.origin;
      howToFix(h.expr->getBeginLoc(), "return a string literal or a global/static object, or tag the parameter "
                                      "RELOCO_LT(static)");
    } else {
      diag(h.expr->getBeginLoc(), "return value borrows %0, which does not carry a lifetime named by RELOCO_LT_RETURN")
          << (llvm::isa<ParmVarDecl>(h.origin) ? "parameter '" + h.origin->getNameAsString() + "'" : std::string("'this'"));
      howToFix(h.expr->getBeginLoc(), "tag the parameter (or the method with RELOCO_LT_THIS) with a lifetime listed in "
                                      "RELOCO_LT_RETURN, or return something it does not borrow");
    }
  }
}

void EscapingLocalCheck::registerMatchers(MatchFinder *finder) {
  finder->addMatcher(functionDecl(isDefinition(), unless(isImplicit())).bind("fn"),
                     this);
}

void EscapingLocalCheck::check(const MatchFinder::MatchResult &result) {
  const auto *fn = result.Nodes.getNodeAs<FunctionDecl>("fn");
  if (!fn || !fn->hasBody() || hasExemptAnnotation(writtenDecl(fn)) || inUnsafeTier(writtenDecl(fn)) ||
      exempt(*result.SourceManager, fn->getLocation()))
    return;
  EscapeVisitor visitor(*result.Context, fn);
  visitor.TraverseStmt(fn->getBody());
  for (const auto &h : visitor.lambdaHits) {
    const SourceLocation at = h.capture->getLocation().isValid() ? h.capture->getLocation() : h.lambda->getBeginLoc();
    if (exempt(*result.SourceManager, at))
      continue;
    if (h.where == 0)
      diag(at, "the returned lambda captures local %0 by reference, which dangles when the function returns")
          << h.local;
    else
      diag(at, "a lambda capturing local %0 by reference is stored %select{|through parameter %2|in member %2}1 "
               "and dangles when the function returns")
          << h.local << h.where << h.target;
    diag(h.local->getLocation(), "local declared here", DiagnosticIDs::Note);
    howToFix(at, "capture it by value ('[s]', or '[s = std::move(s)]'), or capture an object that outlives the "
                 "lambda");
  }
  KeptEscapeVisitor kv(fn);
  kv.TraverseStmt(fn->getBody());
  for (const KeptEscapeVisitor::Hit &h : kv.finish()) {
    const SourceLocation at = h.at->getBeginLoc();
    if (exempt(*result.SourceManager, at))
      continue;
    if (h.where == KeptEscapeVisitor::unboundParam || h.where == KeptEscapeVisitor::unboundThis) {
      const bool self = h.where == KeptEscapeVisitor::unboundThis;
      diag(at, "the returned value allocates from %select{parameter|member}1 %0 (through an allocator handle), but "
               "%select{the parameter|the function}1 is not RELOCO_LIFETIMEBOUND, so callers cannot see that it must "
               "outlive the result")
          << h.source << self;
      howToFix(at, self ? "add RELOCO_LIFETIMEBOUND after the parameter list ('make() & noexcept RELOCO_LIFETIMEBOUND')"
                        : "add RELOCO_LIFETIMEBOUND to the parameter, or take an allocator_ref instead");
      continue;
    }
    diag(at, "%select{the returned value|a value stored through parameter %2|a value stored in member %2}1 "
             "allocates from local %0 (through an allocator handle), which is destroyed when the function returns")
        << h.source << static_cast<int>(h.where) << h.target;
    diag(h.source->getLocation(), "local declared here", DiagnosticIDs::Note);
    howToFix(at, "allocate it from an allocator the caller owns (take an allocator_ref parameter), or keep the "
                 "allocator alongside the container in an object that declares the allocator first");
  }
  for (const auto &h : visitor.hits) {
    if (exempt(*result.SourceManager, h.rhs->getBeginLoc()))
      continue;
    diag(h.rhs->getBeginLoc(), "pointer into local %0 is stored through parameter %1 and dangles when the "
                               "function returns")
        << h.local << h.param;
    diag(h.local->getLocation(), "local declared here", DiagnosticIDs::Note);
    howToFix(h.rhs->getBeginLoc(), "return the value instead, let the caller provide the storage (take it as a "
                                   "parameter), or allocate it with an allocator the caller owns; if the pointee "
                                   "really outlives the call, mark the function RELOCO_BORROW_EXEMPT with a comment");
  }
}

namespace {

// --- reloco-lending-iterator -------------------------------------------------------------------------------------

bool isIteratorStep(const CXXMethodDecl *md) {
  if (!md->getIdentifier() || md->isStatic())
    return false;
  const llvm::StringRef n = md->getName();
  if (n != "next" && n != "next_impl" && n != "next_back" && n != "next_back_impl")
    return false;
  // An Iterator hands out optional<Item>; a cursor returning `T &` is an accessor, held to the accessor rules.
  const auto *spec =
      llvm::dyn_cast_or_null<ClassTemplateSpecializationDecl>(md->getReturnType().getCanonicalType()->getAsCXXRecordDecl());
  return spec && spec->getName() == "optional" && isAliasingType(md->getReturnType());
}

// The place `e` borrows, following a local the value went through (`item_type ref(*it_); return ref;`) and the copy of
// a view into a wrapper (`optional<reference_wrapper<T>>(ref)`), which borrows what the view borrows.
Place lentPlace(const Expr *e, unsigned depth = 0) {
  e = strip(e);
  if (!e || depth > 4)
    return {};
  if (const auto *ce = llvm::dyn_cast<CXXConstructExpr>(e)) {
    if (!isAliasingType(ce->getType()) || ce->getNumArgs() == 0)
      return {};
    const Expr *arg = strip(ce->getArg(0));
    if (arg && isAliasingType(arg->getType()) && !arg->getType()->isPointerType() &&
        (ce->getConstructor()->isCopyOrMoveConstructor() || arg->isGLValue() ||
         !borrowingTemplateArg(ce->getType().getCanonicalType()->getAsCXXRecordDecl(), 0).isNull()))
      return lentPlace(arg, depth + 1);
  }
  // A lambda's result borrows the lambda only through what it captures by copy (a captured string it returns a view
  // of); by-reference and pointer/view captures refer elsewhere, and its arguments are followed as for any call.
  if (const auto *oc = llvm::dyn_cast<CXXOperatorCallExpr>(e); oc && oc->getOperator() == OO_Call) {
    const CXXRecordDecl *closure = oc->getArg(0)->getType()->getAsCXXRecordDecl();
    if (closure && closure->isLambda()) {
      bool ownsCaptures = false;
      for (const LambdaCapture &c : closure->captures())
        ownsCaptures = ownsCaptures || (c.getCaptureKind() == LCK_ByCopy && c.capturesVariable() &&
                                        !isAliasingType(c.getCapturedVar()->getType()));
      if (!ownsCaptures) {
        const auto *op = llvm::dyn_cast_or_null<FunctionDecl>(oc->getCalleeDecl());
        for (unsigned i = 1; op && i < oc->getNumArgs() && i - 1 < op->getNumParams(); ++i)
          if (isAliasingType(op->getParamDecl(i - 1)->getType()))
            if (Place p = placeOf(oc->getArg(i)))
              return p;
        return {};
      }
    }
  }
  if (const auto *dre = llvm::dyn_cast<DeclRefExpr>(e))
    if (const auto *v = llvm::dyn_cast<VarDecl>(dre->getDecl());
        v && !llvm::isa<ParmVarDecl>(v) && v->hasLocalStorage() && v->getInit() &&
        (v->getType()->isReferenceType() || isAliasingType(v->getType())))
      return lentPlace(v->getInit(), depth + 1);
  return placeOf(e);
}

class LendingAnalysis {
public:
  explicit LendingAnalysis(const CXXRecordDecl *rd) : rd_(rd) {}

  // Whether `p` (rooted at method `md`'s `this`) is storage the iterator owns, and so changes under the item.
  bool owned(const Place &p, const CXXMethodDecl *md, unsigned depth = 0) {
    if (!p || p.var != md || depth > 3)
      return false;
    for (const FieldDecl *f : p.path)
      if (f->getType()->isReferenceType())
        return false; // a reference member refers to an object somewhere else
    if (!p.pointee) {
      owner_ = p.path.empty() ? nullptr : p.path.front();
      return true;
    }
    // The object a member pointer/iterator designates: owned when the member is set to point into owned storage.
    if (p.path.empty() || !pointsIntoSelf(p.path.back(), depth + 1))
      return false;
    via_ = p.path.back();
    return true;
  }

  void resetWitness() {
    owner_ = nullptr;
    via_ = nullptr;
  }

  // The owned member the item borrows (null: the iterator itself), and the member pointer it is reached through.
  const FieldDecl *owner() const { return owner_; }
  const FieldDecl *via() const { return via_; }

private:
  struct Store {
    const FieldDecl *field;
    const Expr *value;
    const CXXMethodDecl *in;
  };

  bool pointsIntoSelf(const FieldDecl *f, unsigned depth) {
    collect();
    for (const Store &st : stores_) {
      if (st.field != f)
        continue;
      const ValueDecl *saved = g_thisRoot;
      g_thisRoot = st.in;
      const Place src = lentPlace(st.value);
      g_thisRoot = saved;
      if (owned(src, st.in, depth))
        return true;
    }
    return false;
  }

  void collect() {
    if (collected_)
      return;
    collected_ = true;
    struct V : RecursiveASTVisitor<V> {
      std::vector<Store> *out;
      const CXXMethodDecl *in;
      bool TraverseLambdaExpr(LambdaExpr *) { return true; }
      void store(const Expr *lhs, const Expr *rhs) {
        const auto *me = llvm::dyn_cast_or_null<MemberExpr>(strip(lhs));
        if (!me || !llvm::isa<CXXThisExpr>(strip(me->getBase())))
          return;
        if (const auto *f = llvm::dyn_cast<FieldDecl>(me->getMemberDecl()))
          out->push_back({f, rhs, in});
      }
      bool VisitBinaryOperator(BinaryOperator *bo) {
        if (bo->getOpcode() == BO_Assign)
          store(bo->getLHS(), bo->getRHS());
        return true;
      }
      bool VisitCXXOperatorCallExpr(CXXOperatorCallExpr *oc) {
        if (oc->getOperator() == OO_Equal && oc->getNumArgs() == 2)
          store(oc->getArg(0), oc->getArg(1));
        return true;
      }
    };
    for (const CXXMethodDecl *m : rd_->methods()) {
      const FunctionDecl *def = nullptr;
      if (!m->hasBody(def) || !def)
        continue;
      const auto *dm = llvm::cast<CXXMethodDecl>(def);
      if (const auto *ctor = llvm::dyn_cast<CXXConstructorDecl>(dm))
        for (const CXXCtorInitializer *init : ctor->inits())
          if (init->getMember() && init->getInit())
            stores_.push_back({init->getMember(), init->getInit(), dm});
      V v;
      v.out = &stores_;
      v.in = dm;
      v.TraverseStmt(def->getBody());
    }
  }

  const CXXRecordDecl *rd_;
  std::vector<Store> stores_;
  bool collected_ = false;
  const FieldDecl *owner_ = nullptr;
  const FieldDecl *via_ = nullptr;
};

std::vector<const ReturnStmt *> returnsOf(const Stmt *body) {
  struct V : RecursiveASTVisitor<V> {
    std::vector<const ReturnStmt *> out;
    bool TraverseLambdaExpr(LambdaExpr *) { return true; }
    bool VisitReturnStmt(ReturnStmt *rs) {
      out.push_back(rs);
      return true;
    }
  } v;
  v.TraverseStmt(const_cast<Stmt *>(body));
  return v.out;
}

} // namespace

void LendingIteratorCheck::registerMatchers(MatchFinder *finder) {
  finder->addMatcher(cxxMethodDecl(isDefinition(), unless(isImplicit()), unless(isStaticStorageClass()),
                                   hasAnyName("next", "next_impl", "next_back", "next_back_impl"))
                         .bind("next"),
                     this);
}

void LendingIteratorCheck::check(const MatchFinder::MatchResult &result) {
  const auto *md = result.Nodes.getNodeAs<CXXMethodDecl>("next");
  if (!md || !md->hasBody() || md->isDependentContext() || md->getParent()->isLambda() || !isIteratorStep(md) ||
      hasExemptAnnotation(writtenDecl(md)) || inUnsafeTier(writtenDecl(md)))
    return;
  const SourceManager &sm = *result.SourceManager;
  LendingAnalysis an(md->getParent());
  const ValueDecl *saved = g_thisRoot;
  g_thisRoot = md;
  for (const ReturnStmt *rs : returnsOf(md->getBody())) {
    if (!rs->getRetValue())
      continue;
    const Place p = lentPlace(rs->getRetValue());
    an.resetWitness();
    if (!an.owned(p, md))
      continue;
    const SourceLocation at = sm.getExpansionLoc(rs->getRetValue()->getBeginLoc());
    if (exempt(sm, at) || !reported_.insert(at.getRawEncoding()).second)
      continue;
    const FieldDecl *owner = an.owner();
    const FieldDecl *via = an.via();
    diag(at, "%0 hands out an item that borrows %select{the iterator itself|storage the iterator owns ('%2')}1%select{|"
             " through '%4'}3; the next call overwrites or destroys it")
        << md << (owner ? 1 : 0) << (owner ? owner->getName() : llvm::StringRef()) << (via ? 1 : 0)
        << (via ? via->getName() : llvm::StringRef());
    howToFix(at, "yield the element by value (move it out of the buffer or range the iterator holds), or refer to a "
                 "range that outlives the iterator; a cursor whose item is valid only until the next step needs "
                 "another name than next(), like Rust's lending iterators");
  }
  g_thisRoot = saved;
}

} // namespace reloco::tidy
