// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "Facts.h"
#include "StaticString.h"

#include "clang/AST/RecursiveASTVisitor.h"
#include "clang/AST/StmtCXX.h"

using namespace clang;

namespace reloco::tidy {

namespace {

constexpr int maxDepth = 6;

// The declaration a place expression is rooted at through `.` members: `v`, `v.inner.x`. Pointer dereferences and
// `->` stop the chain (the place is then something the root points to, not part of the root).
const ValueDecl *rootDecl(const Expr *e) {
  e = strip(e);
  while (const auto *me = llvm::dyn_cast<MemberExpr>(e)) {
    if (me->isArrow())
      return nullptr;
    e = strip(me->getBase());
  }
  if (const auto *dre = llvm::dyn_cast<DeclRefExpr>(e))
    return dre->getDecl();
  return nullptr;
}

bool nonConstLvalueRef(QualType t) { return t->isLValueReferenceType() && !t->getPointeeType().isConstQualified(); }

const Stmt *bodyOf(const FunctionDecl *fd) {
  const FunctionDecl *def = nullptr;
  return fd && fd->hasBody(def) ? def->getBody() : nullptr;
}

const FunctionDecl *definitionOf(const FunctionDecl *fd) {
  const FunctionDecl *def = nullptr;
  return fd && fd->hasBody(def) ? def : nullptr;
}

} // namespace

const Expr *strip(const Expr *e) {
  for (;;) {
    if (!e)
      return nullptr;
    const Expr *next = e->IgnoreParenImpCasts();
    if (const auto *mt = llvm::dyn_cast<MaterializeTemporaryExpr>(next))
      next = mt->getSubExpr();
    else if (const auto *bt = llvm::dyn_cast<CXXBindTemporaryExpr>(next))
      next = bt->getSubExpr();
    else if (const auto *ec = llvm::dyn_cast<ExprWithCleanups>(next))
      next = ec->getSubExpr();
    else if (const auto *fc = llvm::dyn_cast<CXXFunctionalCastExpr>(next);
             fc && (fc->getCastKind() == CK_NoOp || fc->getCastKind() == CK_ConstructorConversion))
      next = fc->getSubExpr();
    if (next == e)
      return e;
    e = next;
  }
}

bool isStd(const FunctionDecl *fd, llvm::StringRef name) {
  return fd && fd->isInStdNamespace() && fd->getIdentifier() && fd->getName() == name;
}

bool rootedAtThis(const Expr *e) {
  e = strip(e);
  for (;;) {
    if (const auto *as = llvm::dyn_cast<ArraySubscriptExpr>(e)) {
      // An element of a member array is part of the object; through a pointer it is not.
      const Expr *base = as->getBase()->IgnoreParens();
      const auto *decay = llvm::dyn_cast<ImplicitCastExpr>(base);
      if (!decay || decay->getCastKind() != CK_ArrayToPointerDecay)
        return false;
      e = strip(decay->getSubExpr());
      continue;
    }
    const auto *me = llvm::dyn_cast<MemberExpr>(e);
    if (!me)
      return false;
    const Expr *base = strip(me->getBase());
    if (llvm::isa<CXXThisExpr>(base))
      return true;
    if (me->isArrow())
      return false;
    e = base;
  }
}

bool Facts::carrier(QualType t) {
  if (t.isNull() || isStaticString(t))
    return false; // &'static str: it can never dangle
  t = t.getCanonicalType();
  if (t->isReferenceType())
    return true;
  if (t->isPointerType())
    return !t->getPointeeType()->isFunctionType();
  if (const auto *at = llvm::dyn_cast<ArrayType>(t.getTypePtr()))
    return carrier(at->getElementType());
  const CXXRecordDecl *rd = t->getAsCXXRecordDecl();
  if (!rd)
    return false;
  if (auto it = carrier_.find(t.getTypePtr()); it != carrier_.end())
    return it->second;
  if (stdKind(rd) != StdKind::none) {
    carrier_[t.getTypePtr()] = false; // a recursive type holds what its other members hold
    const bool result = *stdCarrier(rd);
    carrier_[t.getTypePtr()] = result;
    return result;
  }
  carrier_[t.getTypePtr()] = false; // a recursive type holds what its other members hold
  const CXXRecordDecl *def = rd->getDefinition();
  bool result = !def; // an incomplete type may hold anything
  if (def) {
    for (const FieldDecl *f : def->fields())
      if (ownedField(f) ? ownedCarrier(f->getType()) : carrier(f->getType())) {
        result = true;
        break;
      }
    if (!result)
      for (const CXXBaseSpecifier &b : def->bases())
        if (carrier(b.getType())) {
          result = true;
          break;
        }
  }
  carrier_[t.getTypePtr()] = result;
  return result;
}

bool Facts::dropUses(QualType t) {
  if (t.isNull())
    return false;
  t = t.getCanonicalType();
  if (t->isReferenceType() || t->isPointerType() || !carrier(t))
    return false;
  if (const auto *at = llvm::dyn_cast<ArrayType>(t.getTypePtr()))
    return dropUses(at->getElementType());
  const CXXRecordDecl *rd = t->getAsCXXRecordDecl();
  if (!rd)
    return false;
  const CXXRecordDecl *def = rd->getDefinition();
  if (!def)
    return true; // an incomplete type may do anything
  if (def->isUnion() || def->hasTrivialDestructor())
    return false;
  if (auto it = dropUses_.find(t.getTypePtr()); it != dropUses_.end())
    return it->second;
  dropUses_[t.getTypePtr()] = false; // a recursive type uses what its other parts use
  bool result = false;
  if (auto s = stdDropUses(def)) {
    result = *s;
  } else {
    const CXXDestructorDecl *dd = def->getDestructor();
    if (dd && dd->isUserProvided()) {
      const FunctionDecl *body = nullptr;
      result = !dd->hasBody(body) || bodyUsesBorrows(body->getBody(), 0);
    }
    for (const FieldDecl *f : def->fields())
      if (!result)
        result = dropUses(f->getType());
    for (const CXXBaseSpecifier &b : def->bases())
      if (!result)
        result = dropUses(b.getType());
  }
  dropUses_[t.getTypePtr()] = result;
  return result;
}

// A destructor's body (or a member function it calls) uses the object's borrows: it reads a member that carries
// them, or hands the object on. Destroying a value explicitly uses what that value's destruction uses.
bool Facts::bodyUsesBorrows(const Stmt *s, int depth) {
  if (!s)
    return false;
  if (depth > 4)
    return true;
  // `x.~T()`, `p->~T()`: what destroying a T uses.
  if (const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(s)) {
    const CXXMethodDecl *md = mc->getMethodDecl();
    if (llvm::isa_and_nonnull<CXXDestructorDecl>(md))
      return dropUses(md->getThisType()->getPointeeType());
    const Expr *obj = mc->getImplicitObjectArgument();
    if (md && obj && llvm::isa<CXXThisExpr>(obj->IgnoreParenImpCasts())) {
      // A member function of the object: what its body does, and what its arguments read.
      const FunctionDecl *def = nullptr;
      if (md->isVirtual() || !md->hasBody(def))
        return true;
      for (const Expr *a : mc->arguments())
        if (bodyUsesBorrows(a, depth))
          return true;
      return bodyUsesBorrows(def->getBody(), depth + 1);
    }
  }
  if (llvm::isa<CXXPseudoDestructorExpr>(s))
    return false; // a scalar's destruction
  // `delete p`: what destroying the pointee uses; its dynamic type is unknown when it is polymorphic.
  if (const auto *de = llvm::dyn_cast<CXXDeleteExpr>(s)) {
    const QualType pointee = de->getDestroyedType();
    if (const CXXRecordDecl *prd = pointee->getAsCXXRecordDecl();
        prd && prd->hasDefinition() && prd->isPolymorphic() && !prd->hasAttr<FinalAttr>())
      return true;
    return dropUses(pointee);
  }
  // std::destroy_at(p), std::destroy(first, last): what destroying the pointee uses.
  if (const auto *c = llvm::dyn_cast<CallExpr>(s)) {
    const FunctionDecl *fd = c->getDirectCallee();
    if (fd && (isStd(fd, "destroy_at") || isStd(fd, "destroy") || isStd(fd, "destroy_n")) && c->getNumArgs() >= 1) {
      const QualType p = c->getArg(0)->getType();
      return p->isPointerType() ? dropUses(p->getPointeeType()) : true;
    }
  }
  if (const auto *me = llvm::dyn_cast<MemberExpr>(s)) {
    if (llvm::isa<CXXThisExpr>(me->getBase()->IgnoreParenImpCasts())) {
      if (const auto *f = llvm::dyn_cast<FieldDecl>(me->getMemberDecl()))
        return carrier(f->getType()) && !ownedField(f); // a borrowing member is read
      return false;
    }
  }
  if (llvm::isa<CXXThisExpr>(s))
    return true; // the object handed on
  for (const Stmt *c : s->children())
    if (bodyUsesBorrows(c, depth))
      return true;
  return false;
}

bool Facts::mayOwnField(const FieldDecl *fd) {
  if (ownedField(fd))
    return true;
  const auto *rd = llvm::dyn_cast<CXXRecordDecl>(fd->getParent());
  return maybeReleased_.lookup(fd) || (rd && opaque_.lookup(rd->getDefinition()));
}

// What an owned member carries: what its targets carry (a box of a view borrows what the view borrows).
bool Facts::ownedCarrier(QualType t) {
  t = t.getCanonicalType();
  if (t->isPointerType()) {
    const QualType target = t->getPointeeType();
    if (const CXXRecordDecl *rd = target->getAsCXXRecordDecl(); rd && rd->hasDefinition() && rd->isPolymorphic())
      return true; // the dynamic type is unknown: it may carry anything (Box<dyn Fn() + 'a>)
    return !target->isVoidType() && carrier(target);
  }
  if (const auto *at = llvm::dyn_cast<ArrayType>(t.getTypePtr()))
    return ownedCarrier(at->getElementType());
  if (const CXXRecordDecl *rd = t->getAsCXXRecordDecl()) {
    if (stdKind(rd) != StdKind::none)
      return carrier(t); // what the standard class carries, as stated
    const CXXRecordDecl *def = rd->getDefinition();
    if (!def)
      return true;
    for (const FieldDecl *f : def->fields())
      if (ownedCarrier(f->getType()))
        return true;
    return false;
  }
  return carrier(t);
}

bool Facts::paramBound(const FunctionDecl *fd, unsigned i) {
  for (const FunctionDecl *r : fd->redecls())
    if (i < r->getNumParams() && r->getParamDecl(i)->hasAttr<LifetimeBoundAttr>())
      return true;
  return false;
}

bool Facts::paramCapturedByThis(const FunctionDecl *fd, unsigned i) {
  for (const FunctionDecl *r : fd->redecls()) {
    if (i >= r->getNumParams())
      continue;
    if (const auto *a = r->getParamDecl(i)->getAttr<LifetimeCaptureByAttr>()) {
      if (a->isThis())
        return true;
      for (int p : a->params())
        if (p == LifetimeCaptureByAttr::This)
          return true;
    }
  }
  return false;
}

// `[[clang::lifetimebound]]` after the parameter list: an attribute on the function's type.
bool Facts::thisBound(const FunctionDecl *fd) {
  for (const FunctionDecl *r : fd->redecls()) {
    if (r->hasAttr<LifetimeBoundAttr>())
      return true;
    const TypeSourceInfo *ts = r->getTypeSourceInfo();
    if (!ts)
      continue;
    for (TypeLoc tl = ts->getTypeLoc();;) {
      if (auto atl = tl.getAs<AttributedTypeLoc>()) {
        if (atl.getAttrAs<LifetimeBoundAttr>())
          return true;
        tl = atl.getModifiedLoc();
      } else if (auto mtl = tl.getAs<MacroQualifiedTypeLoc>()) {
        tl = mtl.getInnerLoc();
      } else {
        break;
      }
    }
  }
  return false;
}

llvm::SmallVector<llvm::StringRef, 2> Facts::lifetimes(const Decl *d, llvm::StringRef prefix) {
  llvm::SmallVector<llvm::StringRef, 2> out;
  for (const auto *a : d->specific_attrs<AnnotateAttr>())
    if (a->getAnnotation().starts_with(prefix) &&
        !llvm::is_contained(out, a->getAnnotation().drop_front(prefix.size())))
      out.push_back(a->getAnnotation().drop_front(prefix.size()));
  return out;
}

namespace {
void lifetimesOf(const Decl *d, llvm::StringRef prefix, llvm::SmallVectorImpl<llvm::StringRef> &out) {
  for (const auto *a : d->specific_attrs<AnnotateAttr>())
    if (a->getAnnotation().starts_with(prefix) &&
        !llvm::is_contained(out, a->getAnnotation().drop_front(prefix.size())))
      out.push_back(a->getAnnotation().drop_front(prefix.size()));
}
const FunctionDecl *lifetimeSource(const FunctionDecl *fd) {
  const FunctionDecl *pattern = fd->getTemplateInstantiationPattern();
  return pattern ? pattern : fd;
}
} // namespace

llvm::SmallVector<llvm::StringRef, 2> Facts::returnLifetimes(const FunctionDecl *fd) {
  llvm::SmallVector<llvm::StringRef, 2> out;
  for (const FunctionDecl *r : lifetimeSource(fd)->redecls())
    lifetimesOf(r, "reloco_lt_return:", out);
  return out;
}

bool Facts::thisLifetime(const FunctionDecl *fd, llvm::StringRef name) {
  llvm::SmallVector<llvm::StringRef, 2> out;
  for (const FunctionDecl *r : lifetimeSource(fd)->redecls())
    lifetimesOf(r, "reloco_lt_this:", out);
  return llvm::is_contained(out, name);
}

bool Facts::paramLifetime(const FunctionDecl *fd, unsigned i, llvm::StringRef name) {
  llvm::SmallVector<llvm::StringRef, 2> out;
  for (const FunctionDecl *r : lifetimeSource(fd)->redecls())
    if (i < r->getNumParams())
      lifetimesOf(r->getParamDecl(i), "reloco_lt:", out);
  return llvm::is_contained(out, name);
}

bool Facts::fieldLifetime(const CXXRecordDecl *rd, llvm::StringRef name, int depth) {
  if (!rd || depth > 8)
    return false;
  if (const CXXRecordDecl *pattern = rd->getTemplateInstantiationPattern())
    rd = pattern;
  if (!(rd = rd->getDefinition()))
    return false;
  for (const FieldDecl *f : rd->fields()) {
    llvm::SmallVector<llvm::StringRef, 2> out;
    lifetimesOf(f, "reloco_lt:", out);
    if (llvm::is_contained(out, name))
      return true;
  }
  for (const CXXBaseSpecifier &b : rd->bases())
    if (fieldLifetime(b.getType()->getAsCXXRecordDecl(), name, depth + 1))
      return true;
  return false;
}

std::optional<Facts::ResultFrom> Facts::namedMemberResult(const CXXMethodDecl *md) {
  const auto names = returnLifetimes(md);
  if (names.empty())
    return std::nullopt;
  int from = 0;
  for (llvm::StringRef n : names) {
    if (thisLifetime(md, n))
      from |= static_cast<int>(ResultFrom::object);
    if (fieldLifetime(md->getParent(), n))
      from |= static_cast<int>(ResultFrom::objectsBorrows);
  }
  return static_cast<ResultFrom>(from);
}

bool Facts::namedParamFlows(const FunctionDecl *fd, unsigned i) {
  for (llvm::StringRef n : returnLifetimes(fd))
    if (paramLifetime(fd, i, n))
      return true;
  return false;
}

bool Facts::hinted(const FunctionDecl *fd) {
  if (thisBound(fd) || !returnLifetimes(fd).empty())
    return true;
  for (unsigned i = 0; i < fd->getNumParams(); ++i)
    if (paramBound(fd, i) || paramCapturedByThis(fd, i))
      return true;
  return false;
}

bool Facts::paramRequires(const FunctionDecl *fd, unsigned i, Requires what) {
  if (!fd || i >= fd->getNumParams())
    return false;
  // std::thread, std::jthread and std::async run what they are given on another thread, which may outlive the
  // caller: Send and 'static, as Rust's std::thread::spawn.
  if (what != Requires::sync) {
    if (const auto *ctor = llvm::dyn_cast<CXXConstructorDecl>(fd)) {
      const CXXRecordDecl *rd = ctor->getParent();
      if (rd->isInStdNamespace() && rd->getIdentifier() && (rd->getName() == "thread" || rd->getName() == "jthread") &&
          !ctor->isCopyOrMoveConstructor() && ctor->getNumParams() > 0)
        return true;
    } else if (fd->isInStdNamespace() && fd->getIdentifier() && fd->getName() == "async") {
      return true;
    } else if (const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd);
               md && md->getIdentifier() && md->getName().starts_with("emplace") && md->getParent()->isInStdNamespace()) {
      // A std container of threads constructs a thread from what emplace is given (vector<thread>::emplace_back).
      if (const auto *spec = llvm::dyn_cast<ClassTemplateSpecializationDecl>(md->getParent());
          spec && spec->getTemplateArgs().size() > 0 && spec->getTemplateArgs()[0].getKind() == TemplateArgument::Type)
        if (const CXXRecordDecl *el = spec->getTemplateArgs()[0].getAsType()->getAsCXXRecordDecl();
            el && el->isInStdNamespace() && el->getIdentifier() &&
            (el->getName() == "thread" || el->getName() == "jthread"))
          return true;
    }
  }
  const char *tag = what == Requires::send   ? "reloco_require_send"
                    : what == Requires::sync ? "reloco_require_sync"
                                             : "reloco_require_static";
  const FunctionDecl *pattern = fd->getTemplateInstantiationPattern();
  for (const FunctionDecl *f : {fd, pattern})
    if (f && i < f->getNumParams())
      for (const FunctionDecl *r : f->redecls())
        if (i < r->getNumParams())
          for (const auto *a : r->getParamDecl(i)->specific_attrs<AnnotateAttr>())
            if (a->getAnnotation() == tag)
              return true;
  return false;
}

std::optional<bool> Facts::declaredFrees(const FunctionDecl *fd, unsigned i) {
  std::optional<bool> result;
  auto read = [&](const FunctionDecl *d) {
    for (const FunctionDecl *r : d->redecls())
      for (const auto *a : r->specific_attrs<AnnotateAttr>()) {
        if (a->getAnnotation() != "reloco_frees")
          continue;
        if (!result)
          result = false;
        for (const Expr *e : a->args())
          if (auto v = e->getIntegerConstantExpr(fd->getASTContext()); v && *v == i)
            result = true;
      }
  };
  read(fd);
  if (const FunctionDecl *pattern = fd->getTemplateInstantiationPattern())
    read(pattern);
  return result;
}

bool Facts::sharedOwner(const CXXRecordDecl *rd) {
  if (!rd)
    return false;
  auto marked = [](const CXXRecordDecl *r) {
    for (const auto *a : r->specific_attrs<AnnotateAttr>())
      if (a->getAnnotation() == "reloco_shared_owner")
        return true;
    return false;
  };
  if (marked(rd))
    return true;
  const CXXRecordDecl *pattern = rd->getTemplateInstantiationPattern();
  return pattern && marked(pattern);
}

bool Facts::ownedField(const FieldDecl *fd) {
  const auto *rd = llvm::dyn_cast<CXXRecordDecl>(fd->getParent());
  if (!rd || rd->isLambda())
    return false;
  if (sharedOwner(rd) && fd->getType()->isPointerType())
    return true; // declared: what it points to is shared among its owners
  ownedFields(rd);
  auto it = owned_.find(fd);
  return it != owned_.end() && it->second;
}

// Finds, once per class, the members its member functions release.
void Facts::ownedFields(const CXXRecordDecl *rd) {
  rd = rd->getDefinition();
  if (!rd || !ownedScanned_.try_emplace(rd, true).second)
    return;
  for (const FieldDecl *f : rd->fields())
    owned_[f] = false; // while scanning: a member is not owned until a release is found
  llvm::SmallVector<const FieldDecl *, 8> candidates;
  for (const FieldDecl *f : rd->fields()) {
    const QualType t = f->getType().getCanonicalType();
    if (t->isPointerType() || t->isRecordType() || t->isArrayType())
      candidates.push_back(f);
  }
  // Code the analyzer cannot see: no body, or a virtual call that may reach any override.
  auto opaque = [](const FunctionDecl *fd, const Expr *call) {
    if (!fd || !definitionOf(fd))
      return true;
    const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd);
    if (!md || !md->isVirtual() || md->hasAttr<FinalAttr>() || md->getParent()->hasAttr<FinalAttr>())
      return false;
    if (const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(call))
      if (const auto *me = llvm::dyn_cast<MemberExpr>(mc->getCallee()->IgnoreParens()))
        return !me->hasQualifier(); // `Base::f()` is not dispatched
    return true;
  };
  struct Opaque : RecursiveASTVisitor<Opaque> {
    Facts *facts;
    decltype(opaque) *isOpaque;
    llvm::ArrayRef<const FieldDecl *> candidates;
    llvm::DenseMap<const FieldDecl *, bool> *released;
    bool onThis = false;
    bool TraverseLambdaExpr(LambdaExpr *) { return true; }
    bool VisitCallExpr(CallExpr *c) {
      const FunctionDecl *fd = c->getDirectCallee();
      if (!(*isOpaque)(fd, c))
        return true;
      llvm::ArrayRef<const Expr *> args(c->getArgs(), c->getNumArgs());
      if (const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(c)) {
        const Expr *obj = strip(mc->getImplicitObjectArgument());
        if (obj && (llvm::isa<CXXThisExpr>(obj) || rootedAtThis(obj)) && fd &&
            !llvm::cast<CXXMethodDecl>(fd)->isConst())
          onThis = true;
      } else if (llvm::isa<CXXOperatorCallExpr>(c) && llvm::isa_and_nonnull<CXXMethodDecl>(fd)) {
        args = args.drop_front();
      }
      for (const Expr *a : args)
        for (const FieldDecl *f : candidates) {
          Origin o;
          o.field = f;
          if (!(*released)[f] && facts->flowsFrom(a, o))
            (*released)[f] = true;
        }
      return true;
    }
  };
  if (const CXXDestructorDecl *dtor = rd->getDestructor(); dtor && dtor->isUserProvided() && !definitionOf(dtor))
    opaque_[rd] = true;
  if (candidates.empty())
    return;
  for (const Decl *d : rd->decls()) {
    const auto *m = llvm::dyn_cast<CXXMethodDecl>(d);
    if (const auto *ft = llvm::dyn_cast<FunctionTemplateDecl>(d))
      m = llvm::dyn_cast<CXXMethodDecl>(ft->getTemplatedDecl());
    const Stmt *body = m ? bodyOf(m) : nullptr;
    if (!body)
      continue;
    Opaque v;
    v.facts = this;
    v.isOpaque = &opaque;
    v.candidates = candidates;
    v.released = &maybeReleased_;
    v.TraverseStmt(const_cast<Stmt *>(body));
    if (v.onThis)
      opaque_[rd] = true;
    for (const FieldDecl *f : candidates)
      if (!owned_[f]) {
        Origin o;
        o.field = f;
        if (releases(body, o))
          owned_[f] = true;
      }
  }
}

namespace {
bool isDeallocation(const FunctionDecl *fd) {
  const OverloadedOperatorKind op = fd->getOverloadedOperator();
  if (op == OO_Delete || op == OO_Array_Delete)
    return true;
  // The C library's release (the language has no other primitive below `operator delete`).
  return fd->getIdentifier() && fd->getName() == "free" && fd->isExternC();
}
} // namespace

// Whether `body` releases a value that flows from `o`.
bool Facts::releases(const Stmt *body, const Origin &o) {
  struct V : RecursiveASTVisitor<V> {
    Facts *facts;
    const Origin *o;
    bool found = false;
    bool TraverseLambdaExpr(LambdaExpr *) { return true; }
    // An object that frees itself (`delete this`, `alloc.deallocate(this, ...)`) releases its own storage, not what
    // its members point to.
    bool self(const Expr *e) const { return o->field && llvm::isa_and_nonnull<CXXThisExpr>(strip(e)); }
    bool VisitCXXDeleteExpr(CXXDeleteExpr *d) {
      found |= !self(d->getArgument()) && facts->flowsFrom(d->getArgument(), *o);
      return !found;
    }
    void call(const FunctionDecl *fd, llvm::ArrayRef<const Expr *> args) {
      if (!fd)
        return;
      for (unsigned i = 0; i < args.size() && !found; ++i)
        if (!self(args[i]) && facts->releasesParam(fd, i) && facts->flowsFrom(args[i], *o))
          found = true;
    }
    bool VisitCallExpr(CallExpr *c) {
      llvm::ArrayRef<const Expr *> args(c->getArgs(), c->getNumArgs());
      if (llvm::isa<CXXOperatorCallExpr>(c) && llvm::isa_and_nonnull<CXXMethodDecl>(c->getDirectCallee()))
        args = args.drop_front();
      call(c->getDirectCallee(), args);
      return !found;
    }
  } v;
  v.facts = this;
  v.o = &o;
  v.TraverseStmt(const_cast<Stmt *>(body));
  return v.found;
}

bool Facts::reachesOpaque(const Stmt *body, const Origin &o) {
  struct V : RecursiveASTVisitor<V> {
    Facts *facts;
    const Origin *o;
    bool found = false;
    bool TraverseLambdaExpr(LambdaExpr *) { return true; }
    bool VisitCallExpr(CallExpr *c) {
      const FunctionDecl *fd = c->getDirectCallee();
      if (fd && definitionOf(fd))
        return true;
      for (const Expr *a : c->arguments())
        if (facts->flowsFrom(a, *o)) {
          found = true;
          return false;
        }
      return true;
    }
  } v;
  v.facts = this;
  v.o = &o;
  v.TraverseStmt(const_cast<Stmt *>(body));
  return v.found;
}

bool Facts::releasesParam(const FunctionDecl *fd, unsigned i) {
  if (!fd || i >= fd->getNumParams())
    return false;
  if (auto stated = stdReleasesParam(fd, i))
    return *stated;
  const QualType pt = fd->getParamDecl(i)->getType().getNonReferenceType().getCanonicalType();
  if (!pt->isPointerType() && !pt->isRecordType())
    return false;
  if (isDeallocation(fd))
    return i == 0;
  const FunctionDecl *def = definitionOf(fd);
  if (!def) {
    // No body: what the declaration says (RELOCO_FREES), or the C library's model.
    if (auto declared = declaredFrees(fd, i))
      return *declared;
    if (auto stated = cReleasesParam(fd, i))
      return *stated;
    return false; // nothing shows it frees
  }
  if (depth_ > maxDepth)
    return false;
  const auto key = std::make_pair(def, i);
  if (auto it = releases_.find(key); it != releases_.end())
    return it->second;
  releases_[key] = false;
  ++depth_;
  Origin o;
  o.param = def->getParamDecl(i);
  bool result = releases(def->getBody(), o);
  // The body hands the pointer to code the analyzer cannot see (a function pointer, a declaration without a body):
  // there, what the declaration states (RELOCO_FREES) is what that code does, as a Rust signature over an extern
  // call is.
  if (!result && declaredFrees(fd, i).value_or(false) && reachesOpaque(def->getBody(), o))
    result = true;
  --depth_;
  releases_[key] = result;
  return result;
}

bool Facts::writesObject(const CXXMethodDecl *md) {
  if (!md || md->isStatic())
    return false;
  if (auto stated = stdWritesObject(md))
    return *stated;
  if (llvm::isa<CXXDestructorDecl>(md))
    return true;
  if (md->isConst())
    return false; // `mutable` state aside, a const member cannot change the object
  const CXXMethodDecl *key = md->getCanonicalDecl();
  if (auto it = writes_.find(key); it != writes_.end())
    return it->second;
  const Stmt *body = bodyOf(md);
  if (!body || depth_ > maxDepth)
    return true;
  writes_[key] = false; // recursion through itself adds nothing
  ++depth_;
  const bool result = exprWritesObject(body, depth_);
  --depth_;
  writes_[key] = result;
  return result;
}

bool Facts::exprWritesObject(const Stmt *s, int) {
  struct V : RecursiveASTVisitor<V> {
    Facts *facts;
    bool found = false;
    static bool atThis(const Expr *e) {
      e = strip(e);
      if (const auto *u = llvm::dyn_cast<UnaryOperator>(e); u && u->getOpcode() == UO_Deref) // `*this = ...`
        e = strip(u->getSubExpr());
      return llvm::isa<CXXThisExpr>(e) || rootedAtThis(e);
    }
    bool TraverseLambdaExpr(LambdaExpr *) { return true; }
    bool VisitBinaryOperator(BinaryOperator *b) {
      found |= b->isAssignmentOp() && rootedAtThis(b->getLHS());
      return !found;
    }
    bool VisitUnaryOperator(UnaryOperator *u) {
      found |= u->isIncrementDecrementOp() && rootedAtThis(u->getSubExpr());
      return !found;
    }
    bool VisitCXXDeleteExpr(CXXDeleteExpr *d) {
      found |= rootedAtThis(d->getArgument());
      return !found;
    }
    bool VisitCXXMemberCallExpr(CXXMemberCallExpr *c) {
      const Expr *obj = c->getImplicitObjectArgument();
      if (obj && atThis(obj))
        found |= facts->writesObject(c->getMethodDecl());
      return !found ? args(c->getDirectCallee(), llvm::ArrayRef<const Expr *>(c->getArgs(), c->getNumArgs())) : false;
    }
    bool VisitCXXOperatorCallExpr(CXXOperatorCallExpr *c) {
      const auto *md = llvm::dyn_cast_or_null<CXXMethodDecl>(c->getDirectCallee());
      if (md && c->getNumArgs() > 0 && atThis(c->getArg(0)))
        found |= md->isCopyAssignmentOperator() || md->isMoveAssignmentOperator() || facts->writesObject(md);
      if (found)
        return false;
      if (md)
        return true;
      return args(c->getDirectCallee(), llvm::ArrayRef<const Expr *>(c->getArgs(), c->getNumArgs()));
    }
    bool VisitCallExpr(CallExpr *c) {
      if (llvm::isa<CXXMemberCallExpr>(c) || llvm::isa<CXXOperatorCallExpr>(c))
        return true;
      return args(c->getDirectCallee(), llvm::ArrayRef<const Expr *>(c->getArgs(), c->getNumArgs()));
    }
    bool VisitCXXConstructExpr(CXXConstructExpr *c) {
      return args(c->getConstructor(), llvm::ArrayRef<const Expr *>(c->getArgs(), c->getNumArgs()));
    }
    bool args(const FunctionDecl *fd, llvm::ArrayRef<const Expr *> range) {
      unsigned i = 0;
      for (const Expr *a : range) {
        const unsigned p = i++;
        if (!fd || p >= fd->getNumParams())
          continue;
        if (nonConstLvalueRef(fd->getParamDecl(p)->getType()) && rootedAtThis(a) && facts->writesParam(fd, p))
          found = true;
      }
      return !found;
    }
  } v;
  v.facts = this;
  v.TraverseStmt(const_cast<Stmt *>(s));
  return v.found;
}

bool Facts::writesParam(const FunctionDecl *fd, unsigned i) {
  if (!fd || i >= fd->getNumParams() || !nonConstLvalueRef(fd->getParamDecl(i)->getType()))
    return false;
  if (auto stated = stdWritesParam(fd, i))
    return *stated;
  const FunctionDecl *def = definitionOf(fd);
  if (!def || depth_ > maxDepth)
    return true;
  ++depth_;
  bool result = writesVia(def->getBody(), def->getParamDecl(i), depth_);
  if (const auto *ctor = llvm::dyn_cast<CXXConstructorDecl>(def)) // the member initialisers are its code too
    for (const CXXCtorInitializer *init : ctor->inits())
      if (!result && init->isWritten() && init->getInit())
        result = writesVia(init->getInit(), def->getParamDecl(i), depth_);
  --depth_;
  return result;
}

bool Facts::writesVia(const Stmt *body, const ValueDecl *root, int) {
  struct V : RecursiveASTVisitor<V> {
    Facts *facts;
    const ValueDecl *root;
    bool found = false;
    // std::forward and std::move hand on the argument itself: what happens to their result happens to it.
    static const Expr *passedOn(const Expr *e) {
      for (;;) {
        const auto *c = llvm::dyn_cast<CallExpr>(e->IgnoreParenImpCasts());
        if (!c || c->getNumArgs() != 1 ||
            !(isStd(c->getDirectCallee(), "forward") || isStd(c->getDirectCallee(), "move")))
          return e;
        e = c->getArg(0);
      }
    }
    bool at(const Expr *e) const { return rootDecl(passedOn(e)) == root; }
    bool VisitCXXConstructExpr(CXXConstructExpr *c) {
      const CXXConstructorDecl *ctor = c->getConstructor();
      for (unsigned i = 0; i < c->getNumArgs() && i < ctor->getNumParams() && !found; ++i)
        if (at(c->getArg(i)) && nonConstLvalueRef(ctor->getParamDecl(i)->getType()))
          found = facts->writesParam(ctor, i);
      return !found;
    }
    bool VisitBinaryOperator(BinaryOperator *b) {
      found |= b->isAssignmentOp() && at(b->getLHS());
      return !found;
    }
    bool VisitUnaryOperator(UnaryOperator *u) {
      found |= u->isIncrementDecrementOp() && at(u->getSubExpr());
      return !found;
    }
    bool VisitCXXMemberCallExpr(CXXMemberCallExpr *c) {
      if (const Expr *obj = c->getImplicitObjectArgument(); obj && at(obj))
        found |= facts->writesObject(c->getMethodDecl());
      return !found;
    }
    bool VisitCXXOperatorCallExpr(CXXOperatorCallExpr *c) {
      const auto *md = llvm::dyn_cast_or_null<CXXMethodDecl>(c->getDirectCallee());
      if (md && c->getNumArgs() > 0 && at(c->getArg(0)))
        found |= md->isCopyAssignmentOperator() || md->isMoveAssignmentOperator() || facts->writesObject(md);
      return !found;
    }
    bool VisitCallExpr(CallExpr *c) {
      if (llvm::isa<CXXOperatorCallExpr>(c) && llvm::isa_and_nonnull<CXXMethodDecl>(c->getDirectCallee()))
        return true;
      if (llvm::isa<CXXMemberCallExpr>(c))
        return true;
      const FunctionDecl *fd = c->getDirectCallee();
      if (c->getNumArgs() == 1 && (isStd(fd, "forward") || isStd(fd, "move")))
        return true; // passedOn: judged where the result goes
      for (unsigned i = 0; i < c->getNumArgs(); ++i)
        if (at(c->getArg(i)) && (!fd || facts->writesParam(fd, i)))
          found = true;
      return !found;
    }
  } v;
  v.facts = this;
  v.root = root;
  v.TraverseStmt(const_cast<Stmt *>(body));
  return v.found;
}

Facts::ResultFrom Facts::memberResult(const CXXMethodDecl *md) {
  if (auto stated = stdMemberResult(md))
    return *stated;
  const QualType ret = md->getReturnType();
  if (!carrier(ret))
    return ResultFrom::nothing;
  const CXXMethodDecl *key = md->getCanonicalDecl();
  if (auto it = result_.find(key); it != result_.end())
    return it->second;
  const Stmt *body = bodyOf(md);
  if (!body) // its hints are its signature; without any, Rust's elision: a member's result borrows its object
  {
    if (auto named = namedMemberResult(md)) // RELOCO_LT_RETURN: Rust's named lifetimes
      return thisBound(md) ? static_cast<ResultFrom>(static_cast<int>(*named) | 1) : *named;
    return !hinted(md) || thisBound(md) ? ResultFrom::object : ResultFrom::nothing;
  }
  if (depth_ > maxDepth)
    return ResultFrom::object;
  result_[key] = ResultFrom::nothing;
  ++depth_;
  struct V : RecursiveASTVisitor<V> {
    Facts *facts;
    const CXXMethodDecl *md = nullptr;
    bool reference;
    ResultFrom result = ResultFrom::nothing;
    void raise(ResultFrom r) { result = static_cast<ResultFrom>(static_cast<int>(result) | static_cast<int>(r)); }
    bool TraverseLambdaExpr(LambdaExpr *) { return true; }
    void classify(const Expr *e) {
      e = strip(e);
      if (!e)
        return;
      if (llvm::isa<CXXThisExpr>(e)) {
        raise(ResultFrom::object);
        return;
      }
      if (const auto *u = llvm::dyn_cast<UnaryOperator>(e)) {
        if (u->getOpcode() == UO_AddrOf && rootedAtThis(u->getSubExpr())) {
          raise(ResultFrom::object);
          return;
        }
        classify(u->getSubExpr());
        return;
      }
      if (const auto *me = llvm::dyn_cast<MemberExpr>(e); me && rootedAtThis(me)) {
        const auto *fd = llvm::dyn_cast<FieldDecl>(me->getMemberDecl());
        if (fd && fd->getType()->isPointerType())
          raise(facts->ownedField(fd)    ? ResultFrom::object
                : facts->mayOwnField(fd) ? ResultFrom::both
                                         : ResultFrom::objectsBorrows);
        else if (reference || (fd && !facts->carrier(fd->getType())))
          raise(ResultFrom::object);
        else
          raise(ResultFrom::objectsBorrows);
        return;
      }
      if (const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(e)) {
        const Expr *obj = strip(mc->getImplicitObjectArgument());
        if (obj && (llvm::isa<CXXThisExpr>(obj) || rootedAtThis(obj)))
          raise(facts->memberResult(mc->getMethodDecl()));
        else if (obj && (static_cast<int>(facts->memberResult(mc->getMethodDecl())) &
                         static_cast<int>(ResultFrom::object)) != 0)
          classify(obj); // a reference into an object reached otherwise (through a pointer member): trace that
        return;
      }
      if (const auto *as = llvm::dyn_cast<ArraySubscriptExpr>(e)) {
        classify(as->getBase());
        return;
      }
      if (const auto *bo = llvm::dyn_cast<BinaryOperator>(e)) {
        if (bo->isAdditiveOp()) {
          classify(bo->getLHS());
          classify(bo->getRHS());
        }
        return;
      }
      if (const auto *co = llvm::dyn_cast<ConditionalOperator>(e)) {
        classify(co->getTrueExpr());
        classify(co->getFalseExpr());
        return;
      }
      if (const auto *oc = llvm::dyn_cast<CXXOperatorCallExpr>(e); oc && oc->getNumArgs() > 0)
        if (const auto *om = llvm::dyn_cast_or_null<CXXMethodDecl>(oc->getDirectCallee())) {
          const Expr *obj = strip(oc->getArg(0));
          if (llvm::isa<CXXThisExpr>(obj) || rootedAtThis(obj))
            raise(facts->memberResult(om));
          else if ((static_cast<int>(facts->memberResult(om)) & static_cast<int>(ResultFrom::object)) != 0)
            classify(obj);
          return;
        }
      // Anything else (free functions, locals, adaptors): a reference into the object, or a copy of it that
      // carries what it borrows.
      Origin any;
      any.anyThis = true;
      any.throughCopies = false;
      any.opaqueFlows = false;
      if (facts->flowsFrom(e, any)) {
        raise(ResultFrom::object);
        return;
      }
      any.throughCopies = true;
      if (!facts->flowsFrom(e, any)) {
        // Only through code the analyzer cannot see (`vtbl_->allocate(ctx_, ...)`): the declaration says, as a
        // Rust signature over an extern call does. lifetimebound: the object; none: nothing (a fresh block).
        any.opaqueFlows = true;
        if (md && Facts::thisBound(md) && facts->flowsFrom(e, any))
          raise(ResultFrom::object);
        return;
      }
      {
        // What an owned member points to or links (a Vec's buffer, the nodes of an intrusive queue the class frees)
        // is the object's own memory, not something the object borrows, also when a copy carries it (an iterator).
        if (md)
          if (const CXXRecordDecl *rd = md->getParent()->getDefinition())
            for (const FieldDecl *f : rd->fields())
              if (facts->ownedField(f)) {
                Origin owned;
                owned.field = f;
                if (facts->flowsFrom(e, owned)) {
                  raise(ResultFrom::object);
                  return;
                }
              }
        raise(ResultFrom::objectsBorrows);
      }
    }
    bool VisitReturnStmt(ReturnStmt *r) {
      classify(r->getRetValue());
      return true;
    }
  } v;
  v.facts = this;
  v.md = md;
  v.reference = ret->isReferenceType();
  v.TraverseStmt(const_cast<Stmt *>(body));
  --depth_;
  result_[key] = v.result;
  return v.result;
}

bool Facts::flowsFrom(const Expr *e, const Origin &o) { return flows(e, o, 0); }

// The local variable's value: its initialiser and every assignment to it in its function.
static void localValues(const VarDecl *vd, llvm::SmallVectorImpl<const Expr *> &out) {
  if (const Expr *init = vd->getInit())
    out.push_back(init);
  const auto *fn = llvm::dyn_cast<FunctionDecl>(vd->getDeclContext());
  if (!fn || !fn->getBody())
    return;
  struct V : RecursiveASTVisitor<V> {
    const VarDecl *vd;
    llvm::SmallVectorImpl<const Expr *> *out;
    bool target(const Expr *lhs) const {
      const auto *dre = llvm::dyn_cast<DeclRefExpr>(lhs->IgnoreParenImpCasts());
      return dre && dre->getDecl() == vd;
    }
    bool VisitBinaryOperator(BinaryOperator *b) {
      if (b->isAssignmentOp() && target(b->getLHS()))
        out->push_back(b->getRHS());
      return true;
    }
    bool VisitCXXOperatorCallExpr(CXXOperatorCallExpr *c) {
      if (c->getOperator() == OO_Equal && c->getNumArgs() == 2 && target(c->getArg(0)))
        out->push_back(c->getArg(1));
      return true;
    }
  } v;
  v.vd = vd;
  v.out = &out;
  v.TraverseStmt(fn->getBody());
}

// Parameter `i` takes a class by value: the callee gets a copy.
static bool byValueClass(const FunctionDecl *fd, unsigned i) {
  if (i >= fd->getNumParams())
    return false;
  const QualType t = fd->getParamDecl(i)->getType();
  return !t->isReferenceType() && t->isRecordType();
}

bool Facts::takenFrom(const ParmVarDecl *param, const FieldDecl *field) {
  const auto key = std::make_pair(param, field);
  if (auto it = taken_.find(key); it != taken_.end())
    return it->second;
  const auto *fn = llvm::dyn_cast<FunctionDecl>(param->getDeclContext());
  struct V : RecursiveASTVisitor<V> {
    const ParmVarDecl *param;
    const FieldDecl *field;
    bool found = false;
    bool TraverseLambdaExpr(LambdaExpr *) { return true; }
    bool target(const Expr *lhs) const {
      const auto *me = llvm::dyn_cast<MemberExpr>(lhs->IgnoreParenImpCasts());
      if (!me || me->getMemberDecl() != field)
        return false;
      const auto *dre = llvm::dyn_cast<DeclRefExpr>(strip(me->getBase()));
      return dre && dre->getDecl() == param;
    }
    bool VisitBinaryOperator(BinaryOperator *b) {
      found |= b->getOpcode() == BO_Assign && target(b->getLHS());
      return !found;
    }
  } v;
  v.param = param;
  v.field = field;
  if (fn && fn->getBody())
    v.TraverseStmt(fn->getBody());
  taken_[key] = v.found;
  return v.found;
}

bool Facts::flows(const Expr *e, const Origin &o, int depth) {
  if (!e || depth > 16)
    return false;
  if (!o.throughCopies) {
    // Conversions of the read value (a derived pointer to its base) keep it a read.
    const Expr *v = e->IgnoreParens();
    while (const auto *ic = llvm::dyn_cast<ImplicitCastExpr>(v)) {
      if (ic->getCastKind() == CK_LValueToRValue)
        break;
      v = ic->getSubExpr()->IgnoreParens();
    }
    if (const auto *ic = llvm::dyn_cast<ImplicitCastExpr>(v); ic && ic->getCastKind() == CK_LValueToRValue) {
      // Reading a value stored in the origin (a member, an element) copies what the origin carries; only an
      // owned pointer read this way still points into the origin itself.
      const Expr *read = strip(ic->getSubExpr());
      if (const auto *me = llvm::dyn_cast<MemberExpr>(read)) {
        const auto *fd = llvm::dyn_cast<FieldDecl>(me->getMemberDecl());
        if (!fd || !fd->getType()->isPointerType() || !mayOwnField(fd))
          return false;
        // Taken out of the argument (Rust's mem::take): the function also overwrites that member of it, so the
        // owned memory moves to the reader instead of being borrowed from the argument.
        if (const auto *dre = llvm::dyn_cast<DeclRefExpr>(strip(me->getBase()));
            dre && o.param && dre->getDecl() == o.param && takenFrom(o.param, fd))
          return false;
      } else if (llvm::isa<ArraySubscriptExpr>(read) ||
                 (llvm::isa<UnaryOperator>(read) && llvm::cast<UnaryOperator>(read)->getOpcode() == UO_Deref)) {
        return false;
      } else if (llvm::isa<CallExpr>(read)) {
        return false; // the value a returned reference refers to (std::forward(v))
      } else if (const auto *dre = llvm::dyn_cast<DeclRefExpr>(read);
                 dre && dre->getDecl()->getType()->isReferenceType()) {
        return false; // the value a reference refers to: a copy of the argument, not the argument
      }
    }
  }
  e = strip(e);
  if (const auto *ce = llvm::dyn_cast<CastExpr>(e))
    return flows(ce->getSubExpr(), o, depth + 1);
  if (const auto *dre = llvm::dyn_cast<DeclRefExpr>(e)) {
    if (o.param && dre->getDecl() == o.param)
      return true;
    const auto *vd = llvm::dyn_cast<VarDecl>(dre->getDecl());
    if (!vd || llvm::isa<ParmVarDecl>(vd) || !vd->hasLocalStorage())
      return false;
    llvm::SmallVector<const Expr *, 4> values;
    localValues(vd, values);
    for (const Expr *v : values)
      if (flows(v, o, depth + 1))
        return true;
    return false;
  }
  if (llvm::isa<CXXThisExpr>(e))
    return o.anyThis || o.field;
  if (const auto *me = llvm::dyn_cast<MemberExpr>(e)) {
    const Expr *base = strip(me->getBase());
    if (llvm::isa<CXXThisExpr>(base))
      return o.anyThis || (o.field && me->getMemberDecl() == o.field);
    return flows(base, o, depth + 1);
  }
  if (const auto *u = llvm::dyn_cast<UnaryOperator>(e))
    return flows(u->getSubExpr(), o, depth + 1);
  if (const auto *as = llvm::dyn_cast<ArraySubscriptExpr>(e))
    return flows(as->getBase(), o, depth + 1);
  if (const auto *bo = llvm::dyn_cast<BinaryOperator>(e)) {
    if (bo->getOpcode() == BO_Comma || bo->isAssignmentOp())
      return flows(bo->getRHS(), o, depth + 1);
    if (bo->isAdditiveOp())
      return flows(bo->getLHS(), o, depth + 1) || flows(bo->getRHS(), o, depth + 1);
    return false;
  }
  if (const auto *co = llvm::dyn_cast<AbstractConditionalOperator>(e))
    return flows(co->getTrueExpr(), o, depth + 1) || flows(co->getFalseExpr(), o, depth + 1);
  if (const auto *da = llvm::dyn_cast<CXXDefaultArgExpr>(e))
    return flows(da->getExpr(), o, depth + 1);
  if (const auto *il = llvm::dyn_cast<InitListExpr>(e)) {
    for (const Expr *i : il->inits())
      if (flows(i, o, depth + 1))
        return true;
    return false;
  }
  if (const auto *ne = llvm::dyn_cast<CXXNewExpr>(e))
    return ne->getInitializer() && flows(ne->getInitializer(), o, depth + 1);
  if (const auto *le = llvm::dyn_cast<LambdaExpr>(e)) {
    auto init = le->capture_init_begin();
    for (const LambdaCapture &c : le->captures()) {
      const Expr *ie = init != le->capture_init_end() ? *init : nullptr;
      ++init;
      if (c.capturesThis() && (o.anyThis || o.field))
        return true;
      if (ie && flows(ie, o, depth + 1))
        return true;
    }
    return false;
  }
  if (const auto *ce = llvm::dyn_cast<CXXConstructExpr>(e)) {
    const CXXConstructorDecl *ctor = ce->getConstructor();
    if (!carrier(ce->getType()))
      return false;
    for (unsigned i = 0; i < ce->getNumArgs(); ++i) {
      // A copy of the origin is not the origin; a value that points into it (`value_ptr(this)`) still is, also
      // when a by-value class parameter takes it: such a parameter passes on what its value carries.
      if (!o.throughCopies && ctor->isCopyOrMoveConstructor())
        continue;
      if ((ctor->isCopyOrMoveConstructor() || paramFlows(ctor, i, !o.throughCopies && !byValueClass(ctor, i))) &&
          flows(ce->getArg(i), o, depth + 1))
        return true;
    }
    return false;
  }
  if (const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(e)) {
    const CXXMethodDecl *md = mc->getMethodDecl();
    if (!md)
      return false;
    const Expr *obj = mc->getImplicitObjectArgument();
    if (obj && llvm::isa<CXXThisExpr>(strip(obj)) && o.field && !o.anyThis) {
      // A member function of the same object: what it returns from that member.
      const auto key = std::make_pair(static_cast<const FunctionDecl *>(md), o.field);
      auto it = memberFlows_.find(key);
      bool r = false;
      if (it != memberFlows_.end()) {
        r = it->second;
      } else if (const FunctionDecl *def = definitionOf(md); def && carrier(md->getReturnType())) {
        memberFlows_[key] = false;
        struct V : RecursiveASTVisitor<V> {
          Facts *facts;
          const Origin *o;
          bool found = false;
          bool TraverseLambdaExpr(LambdaExpr *) { return true; }
          bool VisitReturnStmt(ReturnStmt *r) {
            found |= facts->flowsFrom(r->getRetValue(), *o);
            return !found;
          }
        } v;
        v.facts = this;
        v.o = &o;
        v.TraverseStmt(def->getBody());
        r = v.found;
        memberFlows_[key] = r;
      }
      if (r)
        return true;
    } else if (obj && flows(obj, o, depth + 1)) {
      // Not through copies: only a result that borrows the object itself refers to the origin.
      const auto from = static_cast<int>(memberResult(md));
      if (o.throughCopies ? from != 0 : (from & static_cast<int>(ResultFrom::object)) != 0)
        return true;
    }
    for (unsigned i = 0; i < mc->getNumArgs(); ++i)
      if (paramFlows(md, i, !o.throughCopies && !byValueClass(md, i)) && flows(mc->getArg(i), o, depth + 1))
        return true;
    return false;
  }
  if (const auto *c = llvm::dyn_cast<CallExpr>(e)) {
    const FunctionDecl *fd = c->getDirectCallee();
    llvm::ArrayRef<const Expr *> args(c->getArgs(), c->getNumArgs());
    if (const auto *md = llvm::dyn_cast_or_null<CXXMethodDecl>(fd); md && llvm::isa<CXXOperatorCallExpr>(c)) {
      if (!args.empty() && memberResult(md) != ResultFrom::nothing && flows(args[0], o, depth + 1))
        return true;
      args = args.drop_front();
    }
    if (isStd(fd, "move") || isStd(fd, "forward"))
      return !args.empty() && flows(args[0], o, depth + 1);
    if (!o.opaqueFlows && (!fd || (!definitionOf(fd) && !hinted(fd))))
      return false;
    for (unsigned i = 0; i < args.size(); ++i)
      if ((!fd || paramFlows(fd, i, !o.throughCopies && !byValueClass(fd, i))) && flows(args[i], o, depth + 1))
        return true;
    return false;
  }
  return false;
}

// Whether `body` stores a borrow flowing from `o` into its object: assigns it to a member, or passes it to a
// member's function that stores it.
bool Facts::storesInto(const Stmt *body, const Origin &o, int) {
  struct V : RecursiveASTVisitor<V> {
    Facts *facts;
    const Origin *o;
    bool found = false;
    bool TraverseLambdaExpr(LambdaExpr *) { return true; }
    static bool atThis(const Expr *e) {
      e = strip(e);
      if (const auto *u = llvm::dyn_cast<UnaryOperator>(e); u && u->getOpcode() == UO_Deref) // `*this = ...`
        e = strip(u->getSubExpr());
      return llvm::isa<CXXThisExpr>(e) || rootedAtThis(e);
    }
    // The object's own memory: its members, and what an owned pointer member points to (a Vec's buffer).
    bool ownPlace(const Expr *e) const {
      e = strip(e);
      const Expr *through = nullptr;
      if (const auto *as = llvm::dyn_cast<ArraySubscriptExpr>(e)) {
        const Expr *base = as->getBase()->IgnoreParens();
        const auto *decay = llvm::dyn_cast<ImplicitCastExpr>(base);
        if (!decay || decay->getCastKind() != CK_ArrayToPointerDecay)
          through = base;
      } else if (const auto *u = llvm::dyn_cast<UnaryOperator>(e); u && u->getOpcode() == UO_Deref) {
        through = u->getSubExpr();
      }
      if (through) {
        const auto *me = llvm::dyn_cast<MemberExpr>(strip(through));
        const auto *f = me ? llvm::dyn_cast<FieldDecl>(me->getMemberDecl()) : nullptr;
        return f && rootedAtThis(me) && facts->ownedField(f);
      }
      return rootedAtThis(e);
    }
    bool VisitBinaryOperator(BinaryOperator *b) {
      found |= b->getOpcode() == BO_Assign && ownPlace(b->getLHS()) && facts->carrier(b->getLHS()->getType()) &&
               facts->flowsFrom(b->getRHS(), *o);
      return !found;
    }
    bool VisitCXXOperatorCallExpr(CXXOperatorCallExpr *c) {
      if (c->getOperator() != OO_Equal || c->getNumArgs() != 2 || !ownPlace(c->getArg(0)) ||
          !facts->carrier(c->getArg(0)->getType()))
        return true;
      // A copy or move assignment copies the value, as a copy constructor does; another assignment operator
      // stores what its own body stores.
      const auto *md = llvm::dyn_cast_or_null<CXXMethodDecl>(c->getDirectCallee());
      if (!o->throughCopies && md &&
          (md->isCopyAssignmentOperator() || md->isMoveAssignmentOperator() || !facts->storesParam(md, 0, true)))
        return true;
      found |= facts->flowsFrom(c->getArg(1), *o);
      return !found;
    }
    // Construction in place, as optional and expected build their value: `new (&member) T(...)`.
    bool VisitCXXNewExpr(CXXNewExpr *n) {
      if (n->getNumPlacementArgs() != 1 || !n->getInitializer())
        return true;
      const Expr *at = n->getPlacementArg(0)->IgnoreParenCasts();
      if (const auto *u = llvm::dyn_cast<UnaryOperator>(at); u && u->getOpcode() == UO_AddrOf)
        at = u->getSubExpr();
      else if (const auto *c = llvm::dyn_cast<CallExpr>(at);
               c && isStd(c->getDirectCallee(), "addressof") && c->getNumArgs() == 1)
        at = c->getArg(0);
      else
        return true;
      found |= rootedAtThis(at) && facts->carrier(n->getAllocatedType()) && facts->flowsFrom(n->getInitializer(), *o);
      return !found;
    }
    bool VisitCXXMemberCallExpr(CXXMemberCallExpr *c) {
      const Expr *obj = c->getImplicitObjectArgument();
      const CXXMethodDecl *md = c->getMethodDecl();
      if (obj && md && atThis(obj))
        for (unsigned i = 0; i < c->getNumArgs() && !found; ++i) {
          // A parameter taken by value is the callee's own copy: nothing outside can refer to it, so what matters
          // is whether the callee stores what the copy carries.
          const bool byValue = i < md->getNumParams() && !md->getParamDecl(i)->getType()->isReferenceType();
          found = facts->storesParam(md, i, !o->throughCopies && !byValue) && facts->flowsFrom(c->getArg(i), *o);
        }
      return !found;
    }
  } v;
  v.facts = this;
  v.o = &o;
  v.TraverseStmt(const_cast<Stmt *>(body));
  return v.found;
}

bool Facts::storesParam(const FunctionDecl *fd, unsigned i, bool itself) {
  const auto *md = llvm::dyn_cast_or_null<CXXMethodDecl>(fd);
  if (!md || md->isStatic() || i >= fd->getNumParams() || !carrier(fd->getParamDecl(i)->getType()))
    return false;
  if (auto stated = stdStoresParam(fd, i, itself))
    return *stated;
  // A shared owner built or assigned from another one co-owns what it shares; it does not borrow the other.
  if (itself && sharedOwner(md->getParent()))
    if (const CXXRecordDecl *from = fd->getParamDecl(i)->getType().getNonReferenceType()->getAsCXXRecordDecl();
        from && sharedOwner(from))
      return false;
  if (md->getParent()->isLambda())
    return false;
  // Declared RELOCO_KEEPS_BORROWS: the object keeps what the argument borrows (handed to a thread the object waits
  // for, as a scope's). A declaration that adds a borrow can only make the analysis stricter.
  if (!itself)
    for (const FunctionDecl *f : {fd, static_cast<const FunctionDecl *>(fd->getTemplateInstantiationPattern())})
      if (f && i < f->getNumParams())
        for (const auto *a : f->getParamDecl(i)->specific_attrs<AnnotateAttr>())
          if (a->getAnnotation() == "reloco_keeps_borrows")
            return true;
  const FunctionDecl *def = definitionOf(fd);
  if (!def) // its hints are its signature, as an extern declaration's are in Rust; without any, assume the worst
    return hinted(fd) ? paramCapturedByThis(fd, i) : !md->isConst();
  if (depth_ > maxDepth)
    return false;
  const auto key = std::make_pair(def, i * 2 + (itself ? 1 : 0));
  if (auto it = stores_.find(key); it != stores_.end())
    return it->second;
  stores_[key] = false;
  ++depth_;
  Origin o;
  o.param = def->getParamDecl(i);
  o.throughCopies = !itself;
  bool result = storesInto(def->getBody(), o, depth_);
  if (const auto *ctor = llvm::dyn_cast<CXXConstructorDecl>(def))
    for (const CXXCtorInitializer *init : ctor->inits()) {
      if (result)
        break;
      if (!init->isWritten() || !init->getInit())
        continue;
      const FieldDecl *member = init->getAnyMember(); // a member of an anonymous union included
      const bool keeps = member ? (ownedField(member) ? ownedCarrier(member->getType()) : carrier(member->getType()))
                                : init->isBaseInitializer() || init->isDelegatingInitializer();
      result = keeps && flowsFrom(init->getInit(), o);
    }
  --depth_;
  stores_[key] = result;
  return result;
}

bool Facts::paramFlows(const FunctionDecl *fd, unsigned i, bool itself) {
  if (!fd || i >= fd->getNumParams() || !carrier(fd->getParamDecl(i)->getType()))
    return false;
  if (llvm::isa<CXXConstructorDecl>(fd))
    return storesParam(fd, i, itself);
  if (!carrier(fd->getReturnType()))
    return false;
  if (auto stated = stdParamFlows(fd, i, itself))
    return *stated;
  const FunctionDecl *def = definitionOf(fd);
  if (!def) // its hints are its signature; without any, assume the worst
    return hinted(fd) ? paramBound(fd, i) || namedParamFlows(fd, i) : true;
  if (depth_ > maxDepth)
    return true;
  const auto key = std::make_pair(def, i * 2 + (itself ? 1 : 0));
  if (auto it = flows_.find(key); it != flows_.end())
    return it->second;
  flows_[key] = false; // recursion through itself adds nothing
  ++depth_;
  struct V : RecursiveASTVisitor<V> {
    Facts *facts;
    Origin o;
    bool found = false;
    bool TraverseLambdaExpr(LambdaExpr *) { return true; }
    bool VisitReturnStmt(ReturnStmt *r) {
      found |= r->getRetValue() && facts->flowsFrom(r->getRetValue(), o);
      return !found;
    }
  } v;
  v.facts = this;
  v.o.param = def->getParamDecl(i);
  v.o.throughCopies = !itself;
  v.TraverseStmt(def->getBody());
  --depth_;
  flows_[key] = v.found;
  return v.found;
}

bool Facts::lambdaWritesCapture(const LambdaExpr *le, const ValueDecl *captured) {
  return writesVia(le->getBody(), captured, 0);
}

} // namespace reloco::tidy
