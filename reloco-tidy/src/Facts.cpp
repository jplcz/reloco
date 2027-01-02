// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "Facts.h"

#include "FactDb.h"
#include "ReceiverUse.h"
#include "SendSync.h"
#include "StaticValue.h"
#include "Unsafe.h"

#include "clang/AST/ParentMap.h"
#include "clang/AST/RecursiveASTVisitor.h"
#include "clang/AST/StmtCXX.h"
#include "llvm/Support/SaveAndRestore.h"

using namespace clang;

namespace reloco::tidy {

namespace {

// How deep a derivation follows calls before it answers from the signature alone (conservatively). A std range
// pipeline reaches its view's constructor through `operator|`, the adaptor closure, its bound-arguments call,
// `__invoke` and the adaptor: past 6 levels, `sv | views::split(',')` was taken to borrow the view itself.
constexpr int maxDepth = 12;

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

const Expr *boundExpr(const Expr *e) {
  const auto *dre = llvm::dyn_cast_or_null<DeclRefExpr>(e);
  const auto *bd = dre ? llvm::dyn_cast<BindingDecl>(dre->getDecl()) : nullptr;
  return bd ? bd->getBinding() : nullptr;
}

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
    else if (const Expr *bound = boundExpr(next))
      next = bound;
    if (next == e)
      return e;
    e = next;
  }
}

// The conditional that decides which object the lvalue @p e names or is a member of: `(c ? a : b).f`.
const ConditionalOperator *choiceBelow(const Expr *e) {
  for (e = strip(e); e;) {
    const auto *me = llvm::dyn_cast<MemberExpr>(e);
    if (!me || me->isArrow())
      break;
    e = strip(me->getBase());
  }
  return llvm::dyn_cast_or_null<ConditionalOperator>(e);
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

// A place inside what reference (or pointer) parameter `p` refers to: `p.x`, `p.*field`, `p->x`, `p.arr[i]`.
static bool rootedAtParam(const Expr *e, const ParmVarDecl *p) {
  const bool byPointer = p->getType()->isPointerType();
  e = strip(e);
  for (;;) {
    if (const auto *dre = llvm::dyn_cast<DeclRefExpr>(e)) {
      // A reference local bound to a place in `p` (`auto &v = p.first;`), Rust's reborrow `let v = &mut p.0;`: a
      // reference is never rebound, so what it names stays inside `p`.
      if (const auto *vd = llvm::dyn_cast<VarDecl>(dre->getDecl());
          vd && vd != p && vd->isLocalVarDecl() && vd->getType()->isLValueReferenceType() && vd->getInit()) {
        e = strip(vd->getInit());
        continue;
      }
      return dre->getDecl() == p && p->getType()->isReferenceType();
    }
    if (const auto *as = llvm::dyn_cast<ArraySubscriptExpr>(e)) {
      const Expr *base = as->getBase()->IgnoreParens();
      const auto *decay = llvm::dyn_cast<ImplicitCastExpr>(base);
      if (!decay || decay->getCastKind() != CK_ArrayToPointerDecay)
        return false;
      e = strip(decay->getSubExpr());
      continue;
    }
    if (const auto *bo = llvm::dyn_cast<BinaryOperator>(e)) {
      if (bo->getOpcode() == BO_PtrMemD) {
        e = strip(bo->getLHS());
        continue;
      }
      if (bo->getOpcode() == BO_PtrMemI) {
        const auto *dre = llvm::dyn_cast<DeclRefExpr>(strip(bo->getLHS()));
        return byPointer && dre && dre->getDecl() == p;
      }
      return false;
    }
    if (const auto *u = llvm::dyn_cast<UnaryOperator>(e); u && u->getOpcode() == UO_Deref) {
      const auto *dre = llvm::dyn_cast<DeclRefExpr>(strip(u->getSubExpr()));
      return byPointer && dre && dre->getDecl() == p;
    }
    const auto *me = llvm::dyn_cast<MemberExpr>(e);
    if (!me)
      return false;
    const Expr *base = strip(me->getBase());
    if (me->isArrow()) {
      const auto *dre = llvm::dyn_cast<DeclRefExpr>(base);
      return byPointer && dre && dre->getDecl() == p;
    }
    e = base;
  }
}

// Whether every constructor of @p rd that builds base @p b builds it over the object itself, and from no constructor
// parameter (`base_t(inline_slots(*this), Capacity)`).
bool Facts::baseBuiltFromItself(const CXXRecordDecl *rd, const CXXBaseSpecifier &b) {
  const QualType bt = b.getType().getCanonicalType();
  bool seen = false;
  for (const CXXConstructorDecl *c : rd->ctors()) {
    if (c->isDeleted())
      continue;
    const CXXConstructorDecl *def = llvm::dyn_cast_or_null<CXXConstructorDecl>(c->getDefinition());
    if (!def) {
      // A template's constructor this translation unit never instantiates builds nothing here; another class's
      // undefined one may build the base from anything.
      if (c->getTemplateInstantiationPattern() || c->getInstantiatedFromMemberFunction())
        continue;
      return false;
    }
    for (const CXXCtorInitializer *init : def->inits()) {
      if (!init->isBaseInitializer() || init->getBaseClass()->getCanonicalTypeInternal() != bt)
        continue;
      const auto *ce = llvm::dyn_cast<CXXConstructExpr>(init->getInit()->IgnoreImplicit());
      if (!ce)
        return false;
      bool self = false;
      for (const Expr *arg : ce->arguments()) {
        for (const ParmVarDecl *p : def->parameters()) {
          Origin o;
          o.param = p;
          if (flowsFrom(arg, o))
            return false;
        }
        Origin me;
        me.anyThis = true;
        self = self || flowsFrom(arg, me);
      }
      if (!self)
        return false; // built from nothing at all: what the base carries, it may take later
      seen = true;
    }
  }
  return seen;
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
  const clang::Type *key = t.getTypePtr();
  if (auto known = recall(carrier_, key))
    return *known;
  const unsigned before = enter(carrier_, key, false); // a recursive type holds what its other members hold
  if (stdKind(rd) != StdKind::none)
    return settle(carrier_, key, *stdCarrier(rd), before);
  if (phantomBorrow(rd)) // PhantomData<&'a T>: no field, but a borrow all the same
    return settle(carrier_, key, true, before);
  const CXXRecordDecl *def = rd->getDefinition();
  bool result = !def; // an incomplete type may hold anything
  if (def) {
    for (const FieldDecl *f : def->fields())
      if (ownedField(f) ? ownedCarrier(f->getType()) : carrier(f->getType())) {
        result = true;
        break;
      }
    // A base built over the object's own storage (`inline_vector` handing its inline slots to the vector base) borrows
    // the object itself, as a pinned self-reference: not something it carries. What its elements carry it still does:
    // an owner template carries what its type arguments carry (Rust's `ArrayVec<T>` borrows what `T` borrows).
    bool selfBorrowed = false;
    if (!result)
      for (const CXXBaseSpecifier &b : def->bases())
        if (carrier(b.getType())) {
          if (baseBuiltFromItself(def, b)) {
            selfBorrowed = true;
            continue;
          }
          result = true;
          break;
        }
    if (!result && selfBorrowed)
      if (const auto *spec = llvm::dyn_cast<ClassTemplateSpecializationDecl>(def))
        for (const TemplateArgument &arg : spec->getTemplateArgs().asArray())
          if (arg.getKind() == TemplateArgument::Type && carrier(arg.getAsType())) {
            result = true;
            break;
          }
    // Built from a borrow it keeps (an outline vector over a caller's span, whose engine also frees heap blocks
    // for other containers): what the constructor keeps, the object carries.
    if (!result && (depth_ <= maxDepth || cutoff(false)))
      for (const CXXConstructorDecl *c : def->ctors()) {
        if (result)
          break;
        if (c->isCopyOrMoveConstructor() || c->isDeleted() || c->isImplicit())
          continue;
        for (unsigned i = 0; i < c->getNumParams() && !result; ++i) {
          const QualType pt = c->getParamDecl(i)->getType();
          const CXXRecordDecl *prd = pt.getNonReferenceType()->getAsCXXRecordDecl();
          // A view or a pointer: what it points to is borrowed. A reference parameter's referent is copied or
          // kept in a field of its own type, which the fields above already account for.
          const bool borrowed =
              !pt->isReferenceType() &&
              (pt->isPointerType() || (prd && (prd->hasAttr<PointerAttr>() || stdKind(prd) == StdKind::view ||
                                               stdKind(prd) == StdKind::writer)));
          result = borrowed && storesParam(c, i, false);
        }
      }
  }
  return settle(carrier_, key, result, before);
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
    // Members of anonymous unions and structs (`union { T m_value; E m_error; }`) are the class's own.
    llvm::SmallVector<const FieldDecl *, 8> fields;
    for (const FieldDecl *f : def->fields()) {
      if (const CXXRecordDecl *anon = f->getType()->getAsCXXRecordDecl(); anon && anon->isAnonymousStructOrUnion())
        fields.append(anon->field_begin(), anon->field_end());
      else
        fields.push_back(f);
    }
    const CXXDestructorDecl *dd = def->getDestructor();
    if (dd && dd->isUserProvided()) {
      // Rust's drop check: an `impl Drop` may use every borrow its type holds, whatever its body does. Only what a
      // container holds as its generic elements, or through a pointer to storage it owns, is exempt (Rust's
      // `#[may_dangle] T` on Vec and Box): there the body says what destroying them uses.
      for (const FieldDecl *f : fields) {
        const QualType ft = f->getType();
        if (!result && !ft->isPointerType() && !genericValueField(f) && (ft->isReferenceType() || carrier(ft)))
          result = true;
      }
      const FunctionDecl *body = nullptr;
      if (!result)
        result = !dd->hasBody(body) || bodyUsesBorrows(body->getBody(), 0);
    }
    for (const FieldDecl *f : fields)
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
  // `&value_`, `std::addressof(value_)`: the member's address, which reads nothing of it (Rust's
  // `&raw const self.value`), as an optional poisoning its emptied storage does.
  // A member of the object, reached through anonymous unions and structs (`union { T value_; }`).
  auto ofThis = [](const MemberExpr *me) {
    for (const Expr *base = me->getBase()->IgnoreParenImpCasts();;) {
      if (llvm::isa<CXXThisExpr>(base))
        return true;
      const auto *outer = llvm::dyn_cast<MemberExpr>(base);
      const auto *f = outer ? llvm::dyn_cast<FieldDecl>(outer->getMemberDecl()) : nullptr;
      if (!f || !f->isAnonymousStructOrUnion())
        return false;
      base = outer->getBase()->IgnoreParenImpCasts();
    }
  };
  auto addressOfMember = [&](const Expr *e) {
    const auto *me = llvm::dyn_cast<MemberExpr>(e->IgnoreParenImpCasts());
    return me && ofThis(me);
  };
  if (const auto *u = llvm::dyn_cast<UnaryOperator>(s);
      u && u->getOpcode() == UO_AddrOf && addressOfMember(u->getSubExpr()))
    return false;
  if (const auto *c = llvm::dyn_cast<CallExpr>(s);
      c && c->getNumArgs() == 1 && isStd(c->getDirectCallee(), "addressof") && addressOfMember(c->getArg(0)))
    return false;
  if (const auto *me = llvm::dyn_cast<MemberExpr>(s)) {
    if (ofThis(me)) {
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
    for (const auto *a : r->getParamDecl(i)->specific_attrs<LifetimeCaptureByAttr>()) {
      if (a->isThis())
        return true;
      const auto *md = llvm::dyn_cast<CXXMethodDecl>(r);
      if (md && md->isInstance())
        for (int p : a->params())
          if (p == LifetimeCaptureByAttr::This)
            return true;
    }
  }
  return false;
}

// Clang numbers what lifetime_capture_by names from the implicit object: in a member function 0 is `this` and
// parameter k is k + 1; elsewhere parameter k is k.
static int captureIndexOf(const FunctionDecl *fd, unsigned param) {
  const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd);
  return static_cast<int>(param) + (md && md->isInstance() ? 1 : 0);
}

bool Facts::paramCapturedByParam(const FunctionDecl *fd, unsigned i, unsigned j) {
  for (const FunctionDecl *r : fd->redecls()) {
    if (i >= r->getNumParams())
      continue;
    for (const auto *a : r->getParamDecl(i)->specific_attrs<LifetimeCaptureByAttr>())
      for (int p : a->params())
        if (p >= 0 && p == captureIndexOf(r, j))
          return true;
  }
  return false;
}

llvm::SmallVector<const ParmVarDecl *, 8> Facts::indirectParams(const CallExpr *c) {
  llvm::SmallVector<const ParmVarDecl *, 8> out;
  if (!c || c->getDirectCallee())
    return out;
  const Expr *callee = c->getCallee()->IgnoreParenImpCasts();
  if (const auto *u = llvm::dyn_cast<UnaryOperator>(callee); u && u->getOpcode() == UO_Deref)
    callee = u->getSubExpr()->IgnoreParenImpCasts();
  const DeclaratorDecl *d = nullptr;
  if (const auto *me = llvm::dyn_cast<MemberExpr>(callee))
    d = llvm::dyn_cast<DeclaratorDecl>(me->getMemberDecl());
  else if (const auto *dre = llvm::dyn_cast<DeclRefExpr>(callee))
    d = llvm::dyn_cast<DeclaratorDecl>(dre->getDecl());
  const TypeSourceInfo *tsi = d ? d->getTypeSourceInfo() : nullptr;
  if (!tsi)
    return out;
  // Through the declarator's pointer, parentheses and attributes to the function type it names.
  for (TypeLoc tl = tsi->getTypeLoc(); !tl.isNull();) {
    if (auto fp = tl.getAs<FunctionProtoTypeLoc>()) {
      for (const ParmVarDecl *p : fp.getParams())
        out.push_back(p);
      return out;
    }
    if (auto p = tl.getAs<PointerTypeLoc>())
      tl = p.getPointeeLoc();
    else if (auto r = tl.getAs<ReferenceTypeLoc>())
      tl = r.getPointeeLoc();
    else if (auto pa = tl.getAs<ParenTypeLoc>())
      tl = pa.getInnerLoc();
    else if (auto at = tl.getAs<AttributedTypeLoc>())
      tl = at.getModifiedLoc();
    else if (auto mq = tl.getAs<MacroQualifiedTypeLoc>())
      tl = mq.getInnerLoc();
    else if (auto q = tl.getAs<QualifiedTypeLoc>())
      tl = q.getUnqualifiedLoc();
    else
      break;
  }
  return out;
}

bool Facts::declaratorCapturedByParam(llvm::ArrayRef<const ParmVarDecl *> ps, unsigned i, unsigned j) {
  if (i >= ps.size() || j >= ps.size() || !ps[i])
    return false;
  // Clang resolves the names only for a function's own parameters; in a declarator they stay as written.
  for (const auto *a : ps[i]->specific_attrs<LifetimeCaptureByAttr>()) {
    for (int p : a->params())
      if (p >= 0 && static_cast<unsigned>(p) == j) // no implicit object: parameter k is k
        return true;
    for (const IdentifierInfo *id : a->getArgIdents())
      if (id && ps[j] && ps[j]->getIdentifier() == id)
        return true;
  }
  return false;
}

// `[[clang::lifetime_capture_by(j)]]` after the parameter list: an attribute on the function's type.
bool Facts::thisCapturedByParam(const FunctionDecl *fd, unsigned j) {
  const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd);
  if (!md || !md->isInstance())
    return false;
  for (const FunctionDecl *r : fd->redecls()) {
    QualType t = r->getType();
    while (const auto *at = t->getAs<AttributedType>()) {
      if (const auto *a = llvm::dyn_cast_or_null<LifetimeCaptureByAttr>(at->getAttr()))
        for (int p : a->params())
          if (p >= 0 && p == captureIndexOf(r, j))
            return true;
      t = at->getModifiedType();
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
  // An instantiation states what its template's declarations state (an in-class declaration, a definition apart).
  if (const FunctionDecl *pattern = fd->getTemplateInstantiationPattern(); pattern && pattern != fd)
    return thisBound(pattern);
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
  return namedParamOuter(fd, i) || namedParamInner(fd, i);
}

bool Facts::namedParamOuter(const FunctionDecl *fd, unsigned i) {
  for (llvm::StringRef n : returnLifetimes(fd))
    if (paramLifetime(fd, i, n))
      return true;
  return false;
}

int Facts::innerLevel(const FunctionDecl *fd, unsigned i) {
  return i < fd->getNumParams() && fd->getParamDecl(i)->getType()->isReferenceType() ? 1 : 2;
}

bool Facts::namedParamInner(const FunctionDecl *fd, unsigned i) {
  const auto names = returnLifetimes(fd);
  for (const FunctionDecl *r : lifetimeSource(fd)->redecls())
    if (i < r->getNumParams())
      for (llvm::StringRef n : lifetimes(r->getParamDecl(i), "reloco_lt_inner:"))
        if (llvm::is_contained(names, n))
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

bool Facts::requiresStatic(const FunctionDecl *fd, unsigned i) {
  if (paramRequires(fd, i, Requires::staticLifetime))
    return true;
  if (!fd || fd->isInStdNamespace())
    return false; // the std model states what the standard library keeps
  const SourceManager &sm = fd->getASTContext().getSourceManager();
  return sm.isInSystemHeader(sm.getExpansionLoc(fd->getLocation())) && paramReachesStatic(fd, i);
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
    } else if (const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd); md && md->getIdentifier() &&
                                                                   md->getName().starts_with("emplace") &&
                                                                   md->getParent()->isInStdNamespace()) {
      // A std container of threads constructs a thread from what emplace is given (vector<thread>::emplace_back).
      if (const auto *spec = llvm::dyn_cast<ClassTemplateSpecializationDecl>(md->getParent());
          spec && spec->getTemplateArgs().size() > 0 && spec->getTemplateArgs()[0].getKind() == TemplateArgument::Type)
        if (const CXXRecordDecl *el = spec->getTemplateArgs()[0].getAsType()->getAsCXXRecordDecl();
            el && el->isInStdNamespace() && el->getIdentifier() &&
            (el->getName() == "thread" || el->getName() == "jthread"))
          return true;
    }
  }
  // A facts entry's `x: &'static T`, for code that cannot carry the attribute.
  if (what == Requires::staticLifetime && FactDb::get().staticParam(fd, i))
    return true;
  const char *tag = what == Requires::send   ? "reloco_require_send"
                    : what == Requires::sync ? "reloco_require_sync"
                                             : "reloco_require_static";
  const FunctionDecl *pattern = fd->getTemplateInstantiationPattern();
  for (const FunctionDecl *f : {fd, pattern})
    if (f && i < f->getNumParams())
      for (const FunctionDecl *r : f->redecls())
        if (i < r->getNumParams())
          for (const auto *a : r->getParamDecl(i)->specific_attrs<AnnotateAttr>()) {
            if (a->getAnnotation() != tag)
              continue;
            // RELOCO_REQUIRE_SEND_IF(cond): required where the instantiated condition holds. In the template
            // pattern the condition is still dependent and decides nothing.
            if (a->args_size() == 0)
              return true;
            const Expr *cond = *a->args_begin();
            if (cond->isValueDependent())
              continue;
            if (auto v = cond->getIntegerConstantExpr(fd->getASTContext()); v && v->getBoolValue())
              return true;
          }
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

bool Facts::reinitializes(const CXXMethodDecl *md) {
  if (!md || md->isConst() || md->isStatic())
    return false;
  if (md->hasAttr<ReinitializesAttr>())
    return true;
  if (const FunctionDecl *pattern = md->getTemplateInstantiationPattern();
      pattern && pattern->hasAttr<ReinitializesAttr>())
    return true;
  // Code that cannot carry the attribute: std.rfacts (`reset` of the smart pointers and optional, `clear` and
  // `assign` of the growable containers).
  return FactDb::get().modified(md, "reinitializes");
}

bool Facts::pinLinked(QualType t) {
  t = t.getNonReferenceType();
  if (t->isPointerType())
    t = t->getPointeeType();
  const CXXRecordDecl *rd = t->getAsCXXRecordDecl();
  if (!rd || !rd->hasDefinition())
    return false;
  if (pinLink(rd))
    return true;
  bool found = false;
  rd->getDefinition()->forallBases([&](const CXXRecordDecl *base) {
    found |= pinLink(base);
    return true;
  });
  return found;
}

bool Facts::pinLink(const CXXRecordDecl *rd) {
  if (!rd)
    return false;
  auto marked = [](const CXXRecordDecl *r) {
    for (const auto *a : r->specific_attrs<AnnotateAttr>())
      if (a->getAnnotation() == "reloco_pin_link")
        return true;
    return false;
  };
  if (marked(rd))
    return true;
  const CXXRecordDecl *pattern = rd->getTemplateInstantiationPattern();
  return pattern && marked(pattern);
}

bool Facts::phantomBorrow(const CXXRecordDecl *rd) {
  if (!rd)
    return false;
  auto marked = [](const CXXRecordDecl *r) {
    for (const auto *a : r->specific_attrs<AnnotateAttr>())
      if (a->getAnnotation() == "reloco_phantom_borrow")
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
  if (auto it = owned_.find(fd); it != owned_.end() && it->second)
    return true;
  // A class template's member functions this translation unit never instantiates (`vec<vec<int>>::~vec` when the
  // vector is only ever reached through a reference) still release the member, in the template.
  if (const CXXRecordDecl *pattern = rd->getTemplateInstantiationPattern(); pattern && pattern != rd)
    if (const CXXRecordDecl *def = pattern->getDefinition())
      for (const FieldDecl *f : def->fields())
        if (f->getFieldIndex() == fd->getFieldIndex())
          return ownedField(f);
  return false;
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
      for (const Expr *a : args) {
        // The object itself handed over (`mark_ready(*this)`, `mut_as<U>()`): as an extern `fn f(&T)` in Rust, the
        // callee sees the members through a reference and cannot take what they point to.
        if (wholeObject(a))
          continue;
        for (const FieldDecl *f : candidates) {
          Origin o;
          o.field = f;
          if (!(*released)[f] && facts->flowsFrom(a, o))
            (*released)[f] = true;
        }
      }
      return true;
    }
    static bool wholeObject(const Expr *e) {
      for (int depth = 0; e && depth < 6; ++depth) {
        e = strip(e);
        if (llvm::isa<CXXThisExpr>(e))
          return true;
        if (const auto *u = llvm::dyn_cast<UnaryOperator>(e); u && u->getOpcode() == UO_Deref)
          e = u->getSubExpr();
        else if (const auto *c = llvm::dyn_cast<CastExpr>(e))
          e = c->getSubExpr();
        else if (const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(e);
                 mc && mc->getNumArgs() == 0 && (mc->getType()->isReferenceType() || mc->isLValue()))
          e = mc->getImplicitObjectArgument(); // `mut_as<U>()`, `derived()`
        else
          return false;
      }
      return false;
    }
  };
  // A class template's destructor this translation unit never instantiates is still seen, in its template.
  if (const CXXDestructorDecl *dtor = rd->getDestructor();
      dtor && dtor->isUserProvided() && !definitionOf(dtor) &&
      !(dtor->getInstantiatedFromMemberFunction() && dtor->getInstantiatedFromMemberFunction()->hasBody()))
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
// The language's own release; the libraries' (free, deallocate, fclose, ...) are `Owned` parameters in std.rfacts.
bool isDeallocation(const FunctionDecl *fd) {
  const OverloadedOperatorKind op = fd->getOverloadedOperator();
  return op == OO_Delete || op == OO_Array_Delete;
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
  if (!asideFrom(fd) && FactDb::get().releasesParam(fd, i)) // stated: an `Owned` parameter
    return true;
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
    return false; // nothing shows it frees
  }
  const auto key = std::make_pair(def, i);
  if (auto known = recall(releases_, key))
    return *known;
  if (depth_ > maxDepth)
    return cutoff(false);
  const unsigned before = enter(releases_, key, false);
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
  return settle(releases_, key, result, before);
}

bool Facts::writesObject(const CXXMethodDecl *md) {
  if (!md || md->isStatic())
    return false;
  if (auto stated = stdWritesObject(md))
    return *stated;
  if (llvm::isa<CXXDestructorDecl>(md))
    return true;
  // Rust's receivers: a const member is `&self` (`mutable` state aside, it cannot change the object), any other is
  // `&mut self`, whatever its body does: its signature lends the object mutably. An atomic or a lock synchronizes
  // itself: its members are `&self` (Rust's `AtomicUsize::fetch_add`, `Mutex::lock`).
  if (md->isConst() || SendSync::selfSynchronizing(getRecordType(md->getParent())))
    return false;
  return true;
}

// A member through which the object borrows mutably (Rust: a `&mut T` field).
static bool mutableBorrowMember(const FieldDecl *f) {
  const QualType t = f->getType();
  if (t->isLValueReferenceType())
    return !t->getPointeeType().isConstQualified();
  if (mutableHandle(t))
    return true;
  const CXXRecordDecl *rd = t->getAsCXXRecordDecl();
  return rd && Facts::stdKind(rd) == Facts::StdKind::writer;
}

bool Facts::writesThroughBorrows(const CXXMethodDecl *md) {
  if (!md || md->isStatic() || md->isConst() || llvm::isa<CXXDestructorDecl>(md))
    return false;
  const CXXRecordDecl *rd = md->getParent();
  switch (stdKind(rd)) {
  case StdKind::writer:
    return true;
  case StdKind::none:
    break;
  default:
    return false;
  }
  if (rd->isLambda() || !rd->hasDefinition())
    return false;
  if (auto it = throughBorrows_.find(md); it != throughBorrows_.end())
    return it->second;
  throughBorrows_[md] = false; // a member calling itself adds nothing
  llvm::SmallVector<const FieldDecl *, 4> members;
  for (const FieldDecl *f : rd->getDefinition()->fields())
    if (mutableBorrowMember(f))
      members.push_back(f);
  bool result = false;
  if (!members.empty()) {
    const Stmt *body = bodyOf(md);
    if (!body) {
      result = true; // `&mut self` may write through any `&mut` field
    } else {
      for (const FieldDecl *f : members)
        if ((result = writesVia(body, f, 0)))
          break;
    }
  }
  // Or through another member it calls on the same object.
  if (!result)
    if (const Stmt *body = bodyOf(md)) {
      struct V : RecursiveASTVisitor<V> {
        Facts *facts;
        bool found = false;
        bool VisitCXXMemberCallExpr(CXXMemberCallExpr *c) {
          if (const Expr *obj = c->getImplicitObjectArgument(); obj && llvm::isa<CXXThisExpr>(strip(obj)))
            found |= facts->writesThroughBorrows(c->getMethodDecl());
          return !found;
        }
      } v;
      v.facts = this;
      v.TraverseStmt(const_cast<Stmt *>(body));
      result = v.found;
    }
  throughBorrows_[md] = result;
  return result;
}

// Whether a call through a pointer or reference to a function may write its argument @p i: what the type of that
// parameter says, as for a function that is only declared (Rust's `fn(&T)` against `fn(&mut T)`). Nothing where the
// type is not known, as in a template.
static std::optional<bool> indirectWrites(const CallExpr *c, unsigned i) {
  QualType t = c->getCallee()->IgnoreParenImpCasts()->getType();
  if (const auto *p = t->getAs<PointerType>())
    t = p->getPointeeType();
  const auto *proto = t->getAs<FunctionProtoType>();
  if (!proto || i >= proto->getNumParams())
    return std::nullopt;
  return nonConstLvalueRef(proto->getParamType(i));
}

bool Facts::exprWritesObject(const Stmt *s, ASTContext &ctx) {
  struct V : RecursiveASTVisitor<V> {
    Facts *facts;
    ASTContext *ctx = nullptr;
    const ParentMap *pm = nullptr;
    // A call on the object writes it when the overload its use needs does (ReceiverUse): `shown_[a].id` read
    // only needs the shared overload, though clang picks the mutable one where the object is not const.
    bool receiverWrites(const CXXMethodDecl *md, const Expr *call) const {
      return ReceiverUse(*ctx, *facts, *pm, QualType()).writes(md, call);
    }
    bool found = false;
    // Local references to a part of the object (`T &v = field_;`, `T &v = field_.get_mut();`): writing through one
    // writes the object, as Rust's `let v = &mut self.field;`.
    llvm::SmallPtrSet<const VarDecl *, 4> aliases;
    bool aliasRooted(const Expr *e) const {
      e = strip(e);
      for (;;) {
        if (const auto *dre = llvm::dyn_cast<DeclRefExpr>(e)) {
          const auto *vd = llvm::dyn_cast<VarDecl>(dre->getDecl());
          return vd && aliases.count(vd);
        }
        if (const auto *as = llvm::dyn_cast<ArraySubscriptExpr>(e)) {
          const auto *decay = llvm::dyn_cast<ImplicitCastExpr>(as->getBase()->IgnoreParens());
          if (!decay || decay->getCastKind() != CK_ArrayToPointerDecay)
            return false;
          e = strip(decay->getSubExpr());
          continue;
        }
        const auto *me = llvm::dyn_cast<MemberExpr>(e);
        if (!me || me->isArrow())
          return false;
        e = strip(me->getBase());
      }
    }
    bool rooted(const Expr *e) const { return rootedAtThis(e) || aliasRooted(e); }
    bool atThis(const Expr *e) const {
      e = strip(e);
      if (const auto *co = choiceBelow(e))
        return atThis(co->getTrueExpr()) || atThis(co->getFalseExpr());
      if (const auto *u = llvm::dyn_cast<UnaryOperator>(e); u && u->getOpcode() == UO_Deref) // `*this = ...`
        e = strip(u->getSubExpr());
      return llvm::isa<CXXThisExpr>(e) || rooted(e);
    }
    bool VisitVarDecl(VarDecl *vd) {
      if (!vd->hasLocalStorage() || !nonConstLvalueRef(vd->getType()) || !vd->getInit())
        return true;
      const Expr *init = strip(vd->getInit());
      bool part = atThis(init);
      if (const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(init); !part && mc)
        part = mc->getImplicitObjectArgument() && atThis(mc->getImplicitObjectArgument());
      if (const auto *oc = llvm::dyn_cast<CXXOperatorCallExpr>(init);
          !part && oc && oc->getNumArgs() > 0 && llvm::isa_and_nonnull<CXXMethodDecl>(oc->getDirectCallee()))
        part = atThis(oc->getArg(0));
      if (part)
        aliases.insert(vd);
      return true;
    }
    bool TraverseLambdaExpr(LambdaExpr *) { return true; }
    bool VisitBinaryOperator(BinaryOperator *b) {
      found |= b->isAssignmentOp() && rooted(b->getLHS());
      return !found;
    }
    bool VisitUnaryOperator(UnaryOperator *u) {
      found |= u->isIncrementDecrementOp() && rooted(u->getSubExpr());
      return !found;
    }
    bool VisitCXXDeleteExpr(CXXDeleteExpr *d) {
      found |= rooted(d->getArgument());
      return !found;
    }
    bool VisitCXXMemberCallExpr(CXXMemberCallExpr *c) {
      const Expr *obj = c->getImplicitObjectArgument();
      if (obj && atThis(obj))
        found |= receiverWrites(c->getMethodDecl(), c);
      return !found ? args(c->getDirectCallee(), llvm::ArrayRef<const Expr *>(c->getArgs(), c->getNumArgs())) : false;
    }
    bool VisitCXXOperatorCallExpr(CXXOperatorCallExpr *c) {
      const auto *md = llvm::dyn_cast_or_null<CXXMethodDecl>(c->getDirectCallee());
      if (md && c->getNumArgs() > 0 && atThis(c->getArg(0)))
        found |= md->isCopyAssignmentOperator() || md->isMoveAssignmentOperator() || receiverWrites(md, c);
      if (found)
        return false;
      if (md)
        return true;
      return args(c->getDirectCallee(), llvm::ArrayRef<const Expr *>(c->getArgs(), c->getNumArgs()));
    }
    bool VisitCallExpr(CallExpr *c) {
      if (llvm::isa<CXXMemberCallExpr>(c) || llvm::isa<CXXOperatorCallExpr>(c))
        return true;
      if (!c->getDirectCallee()) {
        for (unsigned i = 0; i < c->getNumArgs(); ++i)
          found |= indirectWrites(c, i).value_or(false) && rooted(c->getArg(i));
        return !found;
      }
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
        if (nonConstLvalueRef(fd->getParamDecl(p)->getType()) && rooted(a) && facts->writesParam(fd, p))
          found = true;
      }
      return !found;
    }
  } v;
  const ParentMap pm(const_cast<Stmt *>(s));
  v.facts = this;
  v.ctx = &ctx;
  v.pm = &pm;
  v.TraverseStmt(const_cast<Stmt *>(s));
  return v.found;
}

bool Facts::writesParam(const FunctionDecl *fd, unsigned i) {
  if (!fd || i >= fd->getNumParams() || !nonConstLvalueRef(fd->getParamDecl(i)->getType()))
    return false;
  if (auto stated = stdWritesParam(fd, i))
    return *stated;
  const FunctionDecl *def = definitionOf(fd);
  if (!def)
    return true;
  if (depth_ > maxDepth)
    return cutoff(true);
  ++depth_;
  bool result = writesVia(def->getBody(), def->getParamDecl(i), depth_);
  if (const auto *ctor = llvm::dyn_cast<CXXConstructorDecl>(def)) // the member initialisers are its code too
    for (const CXXCtorInitializer *init : ctor->inits())
      if (!result && init->isWritten() && init->getInit())
        result = writesVia(init->getInit(), def->getParamDecl(i), depth_);
  --depth_;
  return result;
}

bool Facts::ownerDeref(const CXXMethodDecl *md) {
  if (!md || md->getNumParams() != 0 || md->getParent()->isLambda())
    return false;
  const CXXMethodDecl *star = md;
  if (md->getOverloadedOperator() == OO_Arrow) {
    star = nullptr;
    for (const auto *d : md->getParent()->decls())
      if (const auto *m = llvm::dyn_cast<CXXMethodDecl>(d);
          m && m->getOverloadedOperator() == OO_Star && m->getNumParams() == 0 && m->isConst() == md->isConst())
        star = m;
  } else if (md->getOverloadedOperator() != OO_Star) {
    return false;
  }
  if (!star || memberResult(star) != ResultFrom::object)
    return false;
  const CXXRecordDecl *rd = md->getParent();
  // A pointer class (`value_ref`, `[[gsl::Pointer]]`) reaches what it points to, not a part of itself.
  if (rd->hasAttr<PointerAttr>())
    return false;
  for (const FieldDecl *f : rd->fields())
    if (f->getAccess() == AS_public)
      return false;
  return true;
}

// The fields by which @p e, a part of a variable (`v.a.b`, `v.a[i].b`), is reached from it: up to the first one that is
// a reference or a pointer, a member of a union, or not named directly.
static llvm::SmallVector<const FieldDecl *, 2> fieldsFromRoot(const Expr *e) {
  llvm::SmallVector<const FieldDecl *, 2> path;
  for (e = strip(e);;) {
    if (const auto *me = llvm::dyn_cast<MemberExpr>(e); me && !me->isArrow()) {
      const auto *fd = llvm::dyn_cast<FieldDecl>(me->getMemberDecl());
      if (!fd || fd->getParent()->isUnion() || fd->getType()->isReferenceType() || fd->getType()->isPointerType())
        path.clear();
      else
        path.push_back(fd);
      e = strip(me->getBase());
    } else {
      break;
    }
  }
  std::reverse(path.begin(), path.end());
  return path;
}

bool Facts::writesVia(const Stmt *body, const ValueDecl *root, int, llvm::ArrayRef<const FieldDecl *> part) {
  struct V : RecursiveASTVisitor<V> {
    Facts *facts;
    const ValueDecl *root;
    llvm::ArrayRef<const FieldDecl *> part;
    const ParentMap *pm = nullptr;
    bool found = false;
    // Whether @p e, which is rooted at `root`, and the part have storage in common.
    bool inPart(const Expr *e) const {
      if (part.empty())
        return true;
      const auto path = fieldsFromRoot(e);
      const size_t n = std::min(path.size(), part.size());
      return std::equal(path.begin(), path.begin() + n, part.begin());
    }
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
    // `p[0]`, `*b`, `v.front().x`: an element an owner hands out through a non-const member is written by writing
    // it (Rust's IndexMut, DerefMut borrow the owner mutably).
    bool at(const Expr *e, int depth = 0) const {
      e = passedOn(e);
      if (rootDecl(e) == root)
        return inPart(e);
      // A member of the object, when the root is a field: `this->v`, `v` in a member function.
      if (const auto *me = llvm::dyn_cast<MemberExpr>(strip(e)); me && llvm::isa<FieldDecl>(root) &&
                                                                 me->getMemberDecl() == root &&
                                                                 llvm::isa<CXXThisExpr>(strip(me->getBase())))
        return true;
      if (depth > 8)
        return false;
      e = e->IgnoreParenImpCasts();
      for (const auto *me = llvm::dyn_cast<MemberExpr>(e); me; me = llvm::dyn_cast<MemberExpr>(e)) {
        const Expr *base = me->getBase()->IgnoreParenImpCasts();
        // `box->f`: `(*box).f`, a part of the owner.
        if (me->isArrow()) {
          const auto *oc = llvm::dyn_cast<CXXOperatorCallExpr>(base);
          if (!oc || oc->getOperator() != OO_Arrow ||
              !facts->ownerDeref(llvm::dyn_cast_or_null<CXXMethodDecl>(oc->getDirectCallee())))
            break;
        }
        e = base;
      }
      const Expr *obj = nullptr;
      const CXXMethodDecl *md = nullptr;
      if (const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(e)) {
        obj = mc->getImplicitObjectArgument();
        md = mc->getMethodDecl();
      } else if (const auto *oc = llvm::dyn_cast<CXXOperatorCallExpr>(e); oc && oc->getNumArgs() > 0) {
        obj = oc->getArg(0);
        md = llvm::dyn_cast_or_null<CXXMethodDecl>(oc->getDirectCallee());
      }
      if (obj && facts->ownerDeref(md) && !obj->getType()->isPointerType())
        return at(obj, depth + 1); // `*box`, `box->`: what the owner holds (Rust's Box deref)
      if (!obj || !md || md->isConst() || !e->isLValue() || obj->getType()->isPointerType() ||
          !(static_cast<int>(facts->memberResult(md)) & static_cast<int>(ResultFrom::object)))
        return false;
      return at(obj, depth + 1);
    }
    // A generic lambda in the body: what its instantiations do, as its template leaves its calls unresolved.
    bool TraverseLambdaExpr(LambdaExpr *le) {
      if (!le->isGenericLambda())
        return RecursiveASTVisitor<V>::TraverseLambdaExpr(le);
      for (Expr *init : le->capture_inits())
        if (init && !TraverseStmt(init))
          return false;
      found |= facts->lambdaWritesCapture(le, root);
      return !found;
    }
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
    // Rust's receiver for the call, chosen by how its result is used (`Index` or `IndexMut`).
    bool receiverWrites(const CXXMethodDecl *md, const Expr *call) const {
      if (!pm)
        return facts->writesObject(md);
      return ReceiverUse(root->getASTContext(), *facts, *pm, QualType()).writes(md, call);
    }
    bool VisitCXXMemberCallExpr(CXXMemberCallExpr *c) {
      if (const Expr *obj = c->getImplicitObjectArgument(); obj && at(obj))
        found |= receiverWrites(c->getMethodDecl(), c);
      for (unsigned i = 0; i < c->getNumArgs() && !found; ++i)
        found = at(c->getArg(i)) && facts->writesParam(c->getMethodDecl(), i);
      return !found;
    }
    bool VisitCXXOperatorCallExpr(CXXOperatorCallExpr *c) {
      const auto *md = llvm::dyn_cast_or_null<CXXMethodDecl>(c->getDirectCallee());
      if (md && c->getNumArgs() > 0 && at(c->getArg(0)))
        found |= md->isCopyAssignmentOperator() || md->isMoveAssignmentOperator() || receiverWrites(md, c);
      for (unsigned i = 1; md && i < c->getNumArgs() && !found; ++i) // the first is the object
        found = at(c->getArg(i)) && facts->writesParam(md, i - 1);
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
        if (at(c->getArg(i)) && (fd ? facts->writesParam(fd, i) : indirectWrites(c, i).value_or(true)))
          found = true;
      return !found;
    }
  } v;
  v.facts = this;
  v.root = root;
  v.part = part;
  const ParentMap pm(const_cast<Stmt *>(body));
  v.pm = &pm;
  v.TraverseStmt(const_cast<Stmt *>(body));
  return v.found;
}

static void localValues(Facts *facts, const VarDecl *vd, llvm::SmallVectorImpl<const Expr *> &out);
static const VarDecl *throughReferenceLocals(const VarDecl *vd);
static void fieldValues(const VarDecl *vd, const FieldDecl *fd, llvm::SmallVectorImpl<const Expr *> &out);

// A member its template declares of a template parameter's type (`T m_value;`): a value the object holds, even where
// an instantiation makes it a pointer. A member declared a pointer (`T *ptr_`) is a link to what it points at.
bool genericValueField(const FieldDecl *f) {
  if (!f || !f->getDeclName())
    return false;
  // The class that declares it by name: past anonymous unions and structs (`union { T m_value; E m_error; }`).
  const auto *outer = llvm::dyn_cast<CXXRecordDecl>(f->getParent());
  while (outer && outer->isAnonymousStructOrUnion())
    outer = llvm::dyn_cast<CXXRecordDecl>(outer->getParent());
  const CXXRecordDecl *pattern = outer ? outer->getTemplateInstantiationPattern() : nullptr;
  if (!pattern)
    return false;
  for (const NamedDecl *d : pattern->lookup(f->getDeclName())) {
    const FieldDecl *g = llvm::dyn_cast<FieldDecl>(d);
    if (const auto *ind = llvm::dyn_cast<IndirectFieldDecl>(d))
      g = ind->getAnonField();
    if (g)
      return g->getType()->getAs<TemplateTypeParmType>() != nullptr ||
             g->getType()->getAs<SubstTemplateTypeParmType>() != nullptr;
  }
  return false;
}

// The value of @p e is, or holds, a pointer or reference to this object (`this`, `&member`, the result of a member
// function that refers to the object), through copies of that pointer: a `result<T *>` of `ptr()`, a local that
// keeps it, `*local`. A copy of the object itself is not: it carries what the object borrows.
static bool valueRefersToObject(Facts &facts, const Expr *e, int depth) {
  if (!e || depth > 8)
    return false;
  e = e->IgnoreParenImpCasts();
  if (const auto *c = llvm::dyn_cast<CXXBindTemporaryExpr>(e))
    return valueRefersToObject(facts, c->getSubExpr(), depth + 1);
  if (const auto *m = llvm::dyn_cast<MaterializeTemporaryExpr>(e))
    return valueRefersToObject(facts, m->getSubExpr(), depth + 1);
  if (const auto *c = llvm::dyn_cast<ExprWithCleanups>(e))
    return valueRefersToObject(facts, c->getSubExpr(), depth + 1);
  if (const auto *f = llvm::dyn_cast<CXXFunctionalCastExpr>(e))
    return valueRefersToObject(facts, f->getSubExpr(), depth + 1);
  if (llvm::isa<CXXThisExpr>(e))
    return true;
  if (const auto *u = llvm::dyn_cast<UnaryOperator>(e)) {
    if (u->getOpcode() == UO_AddrOf)
      return rootedAtThis(u->getSubExpr()) || valueRefersToObject(facts, u->getSubExpr(), depth + 1);
    return false; // `*p` is the object p points to: a copy of it is a copy, not a pointer
  }
  if (const auto *ce = llvm::dyn_cast<CXXConstructExpr>(e)) {
    for (const Expr *a : ce->arguments())
      if (valueRefersToObject(facts, a, depth + 1))
        return true;
    return false;
  }
  // A call whose result refers to the object: by value (a pointer, a `result<T *>`, a guard); a reference result is
  // the object or a part of it, and a copy of that is a copy.
  auto objectBit = [&](const CXXMethodDecl *md) {
    return md && !md->getReturnType()->isReferenceType() &&
           (static_cast<int>(facts.memberResult(md)) & static_cast<int>(Facts::ResultFrom::object)) != 0;
  };
  if (const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(e)) {
    const Expr *obj = mc->getImplicitObjectArgument();
    if (!obj || !objectBit(mc->getMethodDecl()))
      return false;
    const Expr *o = obj->IgnoreParenImpCasts();
    return llvm::isa<CXXThisExpr>(o) || rootedAtThis(o) || valueRefersToObject(facts, obj, depth + 1);
  }
  if (const auto *oc = llvm::dyn_cast<CXXOperatorCallExpr>(e); oc && oc->getNumArgs() > 0) {
    const auto *om = llvm::dyn_cast_or_null<CXXMethodDecl>(oc->getDirectCallee());
    return objectBit(om) && valueRefersToObject(facts, oc->getArg(0), depth + 1);
  }
  if (const auto *call = llvm::dyn_cast<CallExpr>(e)) {
    const FunctionDecl *fd = call->getDirectCallee();
    if (fd && call->getNumArgs() == 1 && (isStd(fd, "move") || isStd(fd, "forward")))
      return valueRefersToObject(facts, call->getArg(0), depth + 1);
    if (fd && call->getNumArgs() == 1 && (isStd(fd, "ref") || isStd(fd, "cref") || isStd(fd, "addressof")))
      return rootedAtThis(call->getArg(0)); // a pointer to a member
    return false;
  }
  if (const auto *dr = llvm::dyn_cast<DeclRefExpr>(e))
    if (const auto *vd = llvm::dyn_cast<VarDecl>(dr->getDecl()); vd && vd->isLocalVarDecl() && !vd->isStaticLocal()) {
      llvm::SmallVector<const Expr *, 4> values;
      localValues(&facts, vd, values);
      for (const Expr *v : values)
        if (valueRefersToObject(facts, v, depth + 1))
          return true;
    }
  return false;
}

namespace {
// The class a result is, or the value class a `result<X>`/`optional<X>`-like wrapper holds first.
const CXXRecordDecl *resultClass(QualType t) {
  t = t.getNonReferenceType();
  const CXXRecordDecl *rd = t->getAsCXXRecordDecl();
  if (const auto *sp = llvm::dyn_cast_or_null<ClassTemplateSpecializationDecl>(rd)) {
    const TemplateArgumentList &args = sp->getTemplateArgs();
    if (args.size() > 0 && args[0].getKind() == TemplateArgument::Type)
      if (const CXXRecordDecl *inner = args[0].getAsType()->getAsCXXRecordDecl(); inner && Facts::sharedOwner(inner))
        return inner;
  }
  return rd;
}
} // namespace

namespace {
// A copy or move constructor, or one from another specialization of the same class template
// (`expected(expected<U, G> &&)`, Rust's `From<Result<U, G>>`): the new object holds what the argument held.
bool copyOrConvertingMove(const CXXConstructorDecl *ctor) {
  if (ctor->isCopyOrMoveConstructor())
    return true;
  if (ctor->getNumParams() != 1)
    return false;
  const auto *self = llvm::dyn_cast<ClassTemplateSpecializationDecl>(ctor->getParent());
  const auto *from = llvm::dyn_cast_or_null<ClassTemplateSpecializationDecl>(
      ctor->getParamDecl(0)->getType().getNonReferenceType()->getAsCXXRecordDecl());
  return self && from &&
         self->getSpecializedTemplate()->getCanonicalDecl() == from->getSpecializedTemplate()->getCanonicalDecl();
}
// A call's own temporary: a result by value (a prvalue), not a reference (std::move's included).
bool temporaryCall(const Expr *e) { return llvm::isa<CallExpr>(e) && e->isPRValue(); }
// A result that hands out a reference: `T &`, `reference_wrapper<T>`, or a wrapper of one
// (`result<reference_wrapper<T>>`). A raw pointer or a memory block (an allocator's) is not one.
bool handsOutReference(QualType t, int depth = 0) {
  if (t->isReferenceType())
    return true;
  const auto *spec = llvm::dyn_cast_or_null<ClassTemplateSpecializationDecl>(t->getAsCXXRecordDecl());
  if (!spec || depth > 3)
    return false;
  if (spec->isInStdNamespace() && spec->getIdentifier() && spec->getName() == "reference_wrapper")
    return true;
  for (const TemplateArgument &arg : spec->getTemplateArgs().asArray())
    if (arg.getKind() == TemplateArgument::Type && handsOutReference(arg.getAsType(), depth + 1))
      return true;
  return false;
}
// A view: a standard one (string_view, span, reference_wrapper) or a class marked [[gsl::Pointer]].
bool viewType(Facts &facts, QualType t) {
  const CXXRecordDecl *rd = t->getAsCXXRecordDecl();
  (void)facts;
  return rd && Facts::copiesBorrow(rd);
}
} // namespace

bool Facts::copiesBorrow(const CXXRecordDecl *rd) {
  if (!rd)
    return false;
  const CXXRecordDecl *def = rd->getDefinition() ? rd->getDefinition() : rd;
  return (stdKind(def) == StdKind::view || stdKind(def) == StdKind::writer || def->hasAttr<PointerAttr>()) &&
         def->hasTrivialDestructor();
}

bool Facts::arrowIntoItself(const CXXMethodDecl *md) {
  if (!md || md->getOverloadedOperator() != OO_Arrow)
    return false;
  const FunctionDecl *def = nullptr;
  if (!md->hasBody(def) || !def->getBody())
    return false;
  bool any = false;
  bool all = true;
  llvm::SmallVector<const Stmt *, 16> work{def->getBody()};
  while (!work.empty()) {
    const Stmt *s = work.pop_back_val();
    if (!s)
      continue;
    if (const auto *rs = llvm::dyn_cast<ReturnStmt>(s)) {
      const auto *uo = llvm::dyn_cast_or_null<UnaryOperator>(rs->getRetValue() ? rs->getRetValue()->IgnoreParenImpCasts()
                                                                                 : nullptr);
      const auto *me = uo && uo->getOpcode() == UO_AddrOf
                           ? llvm::dyn_cast<MemberExpr>(uo->getSubExpr()->IgnoreParenImpCasts())
                           : nullptr;
      any = true;
      all = all && me && llvm::isa<FieldDecl>(me->getMemberDecl()) &&
            llvm::isa<CXXThisExpr>(me->getBase()->IgnoreParenImpCasts());
      continue;
    }
    if (llvm::isa<LambdaExpr>(s))
      continue; // a closure's returns are its own
    for (const Stmt *c : s->children())
      work.push_back(c);
  }
  return any && all;
}

bool Facts::guard(const CXXRecordDecl *rd) {
  if (!rd)
    return false;
  const CXXRecordDecl *def = rd->getDefinition() ? rd->getDefinition() : rd;
  return def->hasAttr<PointerAttr>() && !def->hasTrivialDestructor();
}

// A class whose own destructor does something, as a lock guard's releases its lease: what it hands out through a
// reference member borrows it (Rust's `MutexGuard::deref`). A defaulted or implicit one (drop glue) only destroys
// the members.
static bool endsLease(const CXXRecordDecl *rd) {
  const CXXDestructorDecl *d = rd->getDestructor();
  return d && d->isUserProvided();
}

static bool assignedAfterInit(const VarDecl *vd);

Facts::ResultFrom Facts::memberResult(const CXXMethodDecl *md) {
  if (auto stated = stdMemberResult(md))
    return *stated;
  const QualType ret = md->getReturnType();
  if (!carrier(ret))
    return ResultFrom::nothing;
  // A new co-owner (a weak pointer's lock, shared_from_this) shares; it borrows nothing, as Rc::upgrade's result.
  // A reference to a held co-owner (`result<rc<T>>::operator*`) refers to the object as any reference does.
  if (const CXXRecordDecl *rc = resultClass(ret); rc && sharedOwner(rc) && !ret->isReferenceType())
    return ResultFrom::nothing;
  // An unsafe function's raw result carries no lifetime, as Box::into_raw's: what is done with it is its callers'.
  if (inUnsafeTier(md) && !ret->isReferenceType()) {
    const CXXRecordDecl *rd = ret->getAsCXXRecordDecl();
    if (ret->isPointerType() || (rd && !rd->hasAttr<PointerAttr>() && !rd->hasAttr<OwnerAttr>()))
      return ResultFrom::nothing;
  }
  const CXXMethodDecl *key = md->getCanonicalDecl();
  if (auto known = recall(result_, key))
    return *known;
  const Stmt *body = bodyOf(md);
  if (auto closure = closureResult(md, body))
    return closure->first;
  // A coroutine's frame keeps `this` (a closure's captures live in the closure, not the frame): its result, the
  // handle to that frame, refers to the object and to what the object borrows, as an async method's future.
  if (llvm::isa_and_nonnull<CoroutineBodyStmt>(body) && !md->isStatic())
    return ResultFrom::both;
  if (!body) // its hints are its signature; without any, Rust's elision: a member's result borrows its object
  {
    if (auto named = namedMemberResult(md)) // RELOCO_LT_RETURN: Rust's named lifetimes
      return thisBound(md) ? static_cast<ResultFrom>(static_cast<int>(*named) | 1) : *named;
    return !hinted(md) || thisBound(md) ? ResultFrom::object : ResultFrom::nothing;
  }
  if (depth_ > maxDepth)
    return cutoff(ResultFrom::object);
  const unsigned before = enter(result_, key, ResultFrom::nothing);
  ++depth_;
  struct V : RecursiveASTVisitor<V> {
    Facts *facts;
    const CXXMethodDecl *md = nullptr;
    bool reference;
    ResultFrom result = ResultFrom::nothing;
    void raise(ResultFrom r) { result = static_cast<ResultFrom>(static_cast<int>(result) | static_cast<int>(r)); }
    bool TraverseLambdaExpr(LambdaExpr *) { return true; }
    // `p_->f()` with p_ a pointer field of this: f's object is what p_ points to, not this object.
    static const FieldDecl *borrowedPointerField(const Expr *callee, const Expr *obj) {
      const auto *me = llvm::dyn_cast_or_null<MemberExpr>(callee ? callee->IgnoreParens() : nullptr);
      if (!me || !me->isArrow() || !obj)
        return nullptr;
      const auto *field = llvm::dyn_cast<MemberExpr>(obj);
      if (!field || !rootedAtThis(field))
        return nullptr;
      const auto *fd = llvm::dyn_cast<FieldDecl>(field->getMemberDecl());
      return fd && fd->getType()->isPointerType() ? fd : nullptr;
    }
    // What a call on the target of pointer field @p via returns, seen from this object.
    void throughPointer(const FieldDecl *via, ResultFrom callee) {
      const int c = static_cast<int>(callee);
      if (c == 0)
        return;
      if ((c & static_cast<int>(ResultFrom::object)) == 0) {
        raise(ResultFrom::objectsBorrows); // what the target borrows, this borrows through it
        return;
      }
      raise(facts->ownedField(via)    ? ResultFrom::object
            : facts->mayOwnField(via) ? ResultFrom::both
                                      : ResultFrom::objectsBorrows);
      if ((c & static_cast<int>(ResultFrom::objectsBorrows)) != 0)
        raise(ResultFrom::objectsBorrows);
    }
    // The object itself reached through accessors that return a reference to it (`derived()`, `self()`).
    bool selfReference(const Expr *e, int depth = 0) const {
      e = strip(e);
      if (!e || depth > 4)
        return false;
      if (llvm::isa<CXXThisExpr>(e))
        return true;
      if (const auto *u = llvm::dyn_cast<UnaryOperator>(e); u && u->getOpcode() == UO_Deref)
        return selfReference(u->getSubExpr(), depth + 1);
      if (const auto *c = llvm::dyn_cast<CastExpr>(e))
        return selfReference(c->getSubExpr(), depth + 1);
      const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(e);
      if (!mc || !mc->getMethodDecl() || !mc->getType()->isRecordType() || mc->isPRValue())
        return false;
      const CXXRecordDecl *of = mc->getType()->getAsCXXRecordDecl();
      const CXXRecordDecl *self = md ? md->getParent() : nullptr;
      const bool related = of && self && (of == self || of->isDerivedFrom(self) || self->isDerivedFrom(of));
      return related && selfReference(mc->getImplicitObjectArgument(), depth + 1) &&
             (static_cast<int>(facts->memberResult(mc->getMethodDecl())) & static_cast<int>(ResultFrom::object));
    }
    // `std::move(x)` / `std::forward(x)` of a local variable, or the local itself.
    static bool movedLocal(const Expr *e) {
      e = e->IgnoreParenImpCasts();
      if (const auto *c = llvm::dyn_cast<CallExpr>(e);
          c && c->getNumArgs() == 1 && (isStd(c->getDirectCallee(), "move") || isStd(c->getDirectCallee(), "forward")))
        e = c->getArg(0)->IgnoreParenImpCasts();
      const auto *dre = llvm::dyn_cast<DeclRefExpr>(e);
      const auto *vd = dre ? llvm::dyn_cast<VarDecl>(dre->getDecl()) : nullptr;
      return vd && vd->isLocalVarDecl();
    }
    // Whether `e` reads a local that the body passes to a member of the object which keeps it (`queue_.push(*n)`).
    bool linkedIntoThis(const Expr *e) const {
      if (!md || !md->hasBody() || !handsOutReference(md->getReturnType()))
        return false;
      struct Locals : RecursiveASTVisitor<Locals> {
        llvm::SmallPtrSet<const VarDecl *, 4> vars;
        bool VisitDeclRefExpr(DeclRefExpr *d) {
          if (const auto *vd = llvm::dyn_cast<VarDecl>(d->getDecl()); vd && vd->isLocalVarDecl())
            vars.insert(vd);
          return true;
        }
      } locals;
      locals.TraverseStmt(const_cast<Expr *>(e));
      if (locals.vars.empty())
        return false;
      struct Links : RecursiveASTVisitor<Links> {
        Facts *facts;
        const llvm::SmallPtrSet<const VarDecl *, 4> *vars;
        bool found = false;
        bool VisitCXXMemberCallExpr(CXXMemberCallExpr *mc) {
          const Expr *obj = mc->getImplicitObjectArgument();
          if (found || !obj || !mc->getMethodDecl())
            return !found;
          obj = obj->IgnoreParenImpCasts();
          if (!llvm::isa<CXXThisExpr>(obj) && !rootedAtThis(obj))
            return true;
          for (unsigned i = 0; i < mc->getNumArgs() && !found; ++i) {
            Locals in;
            in.TraverseStmt(const_cast<Expr *>(mc->getArg(i)));
            bool reads = false;
            for (const VarDecl *v : in.vars)
              reads |= vars->count(v) > 0;
            found = reads && (facts->storesParam(mc->getMethodDecl(), i, true) ||
                              facts->storesParam(mc->getMethodDecl(), i, false));
          }
          return !found;
        }
      } links;
      links.facts = facts;
      links.vars = &locals.vars;
      links.TraverseStmt(md->getBody());
      return links.found;
    }
    // What a view hands out. A view held in a local value (`it = find_pos(k)`) refers to where that value came from.
    // A view stored in a place (`segments_[i].pages`, a `&'a mut [Page]` field of an element) hands out what it
    // borrows: wherever that place lies in the object, the object borrows it, as Rust's field of type `&'a T`.
    void viewHandsOut(const Expr *obj) {
      if (!llvm::isa<MemberExpr>(strip(obj))) {
        classify(obj);
        return;
      }
      const ResultFrom saved = result;
      result = ResultFrom::nothing;
      classify(obj);
      const bool reached = result != ResultFrom::nothing;
      result = saved;
      if (reached)
        raise(ResultFrom::objectsBorrows);
    }
    // The view that @p e converts to a view of another type, taking what it borrows and not its address.
    const Expr *ofView(const Expr *e) const {
      const auto *ce = llvm::dyn_cast<CXXConstructExpr>(e);
      if (!ce || ce->getNumArgs() == 0 || ce->getConstructor()->isCopyOrMoveConstructor() ||
          !viewType(*facts, ce->getType()))
        return nullptr;
      for (unsigned i = 1; i < ce->getNumArgs(); ++i)
        if (!llvm::isa<CXXDefaultArgExpr>(ce->getArg(i)))
          return nullptr;
      const Expr *from = strip(ce->getArg(0));
      return from && viewType(*facts, from->getType()) && facts->paramFlows(ce->getConstructor(), 0) &&
                     !facts->paramFlows(ce->getConstructor(), 0, true)
                 ? from
                 : nullptr;
    }
    void classify(const Expr *e, bool deref = false) {
      e = strip(e);
      if (!e)
        return;
      if (const auto *mv = llvm::dyn_cast<CallExpr>(e);
          mv && mv->getNumArgs() == 1 &&
          (isStd(mv->getDirectCallee(), "move") || isStd(mv->getDirectCallee(), "forward"))) {
        classify(mv->getArg(0), deref); // a cast: what is moved is classified as itself
        return;
      }
      // A pointer or reference cast, or std::launder, names the same memory: `*std::launder(reinterpret_cast<const
      // T *>(node_->storage) + i)` is classified as `node_->storage`.
      if (const auto *lc = llvm::dyn_cast<CallExpr>(e);
          lc && lc->getNumArgs() == 1 && isStd(lc->getDirectCallee(), "launder")) {
        classify(lc->getArg(0), deref);
        return;
      }
      if (const auto *cast = llvm::dyn_cast<ExplicitCastExpr>(e);
          cast && (llvm::isa<CXXNamedCastExpr>(cast) || llvm::isa<CStyleCastExpr>(cast)) &&
          (cast->getType()->isPointerType() || cast->getType()->isReferenceType() || cast->isGLValue())) {
        classify(cast->getSubExpr(), deref);
        return;
      }
      // `p_->m` with p_ a pointer field of a Copy handle (a ring iterator's `buf_->data_`, a tree iterator's
      // `node_->storage`): a member of what p_ points to, not of the handle. It is classified as `*p_`: the
      // object's own memory if it owns p_, else what the object borrows, as Rust's `Iter<'a, T>` yields `&'a T`.
      // A class with a destructor (a lock guard) ends a lease when it goes: what it hands out borrows it, as
      // MutexGuard's deref borrows the guard.
      const CXXRecordDecl *self = md ? md->getParent()->getDefinition() : nullptr;
      if (const auto *am = llvm::dyn_cast<MemberExpr>(e); am && am->isArrow() && self && self->hasTrivialDestructor()) {
        const auto *base = llvm::dyn_cast<MemberExpr>(strip(am->getBase()));
        const auto *field = base ? llvm::dyn_cast<FieldDecl>(base->getMemberDecl()) : nullptr;
        if (field && field->getType()->isPointerType() && rootedAtThis(base)) {
          classify(base, true);
          return;
        }
      }
      if (llvm::isa<CXXThisExpr>(e)) {
        raise(ResultFrom::object);
        return;
      }
      // A local carrier set once (`result<T &> made = arena_.try_alloc(..); return made;`): what its initializer
      // hands out, as Rust's `let made = self.arena.alloc(..);` keeps the arena's lifetime. Returned, it is copied
      // or moved: the copy holds what the local held.
      const Expr *local = e;
      if (const auto *ce = llvm::dyn_cast<CXXConstructExpr>(e);
          ce && ce->getConstructor()->isCopyOrMoveConstructor() && ce->getNumArgs() == 1)
        local = strip(ce->getArg(0));
      if (const auto *dre = llvm::dyn_cast<DeclRefExpr>(local))
        if (const auto *vd = llvm::dyn_cast<VarDecl>(dre->getDecl());
            vd && vd->isLocalVarDecl() && !vd->isStaticLocal() && vd->getInit() && !vd->getType()->isReferenceType() &&
            facts->carrier(vd->getType()) && !assignedAfterInit(vd) && !linkedIntoThis(local)) {
          const Expr *init = strip(vd->getInit());
          if (llvm::isa<CXXMemberCallExpr>(init) || llvm::isa<CXXOperatorCallExpr>(init) || ofView(init)) {
            classify(init, deref);
            return;
          }
        }
      // `string_view(buf_.as_span().first(n))`: a view made of a view borrows what that one does.
      if (const Expr *view = ofView(e)) {
        classify(view, deref);
        return;
      }
      // A member of a place reached through a local (`pair.second`, with `auto &pair = ...`): it lies in that place,
      // as `&mut p.1` of a `p: &mut (K, V)` borrows what `p` borrows.
      if (const auto *me = llvm::dyn_cast<MemberExpr>(e); me && !me->isArrow() && !rootedAtThis(me)) {
        const auto *base = llvm::dyn_cast<DeclRefExpr>(strip(me->getBase()));
        const auto *bv = base ? llvm::dyn_cast<VarDecl>(base->getDecl()) : nullptr;
        if (bv && bv->isLocalVarDecl() && bv->getType()->isReferenceType()) {
          classify(me->getBase(), deref);
          return;
        }
        // A member of an element a call hands out (`segments_[i].pages`): it lies in that element, so it is what
        // the element is (Rust: `&self.segs[i].pages` borrows as `&self.segs[i]` does).
        if (const Expr *b = strip(me->getBase()); b->isGLValue() && llvm::isa<CallExpr>(b)) {
          classify(b, deref);
          return;
        }
      }
      // A reference local bound once (`auto &p = const_cast<T &>(found.value())`): what it refers to is what its
      // initializer names, as a Rust `let p = &mut *x;` reborrow.
      if (const auto *dre = llvm::dyn_cast<DeclRefExpr>(e))
        if (const auto *vd = llvm::dyn_cast<VarDecl>(dre->getDecl());
            vd && vd->isLocalVarDecl() && !vd->isStaticLocal() && vd->getType()->isReferenceType() && vd->getInit()) {
          classify(vd->getInit(), deref);
          return;
        }
      // A carrier that binds a reference to its one argument (`result<const T &>(*it)`, Rust's `Ok(&x)`): it refers
      // to what that argument names.
      if (const auto *ce = llvm::dyn_cast<CXXConstructExpr>(e);
          ce && ce->getNumArgs() == 1 && !ce->getConstructor()->isCopyOrMoveConstructor() &&
          ce->getConstructor()->getNumParams() >= 1 &&
          ce->getConstructor()->getParamDecl(0)->getType()->isReferenceType() && strip(ce->getArg(0))->isGLValue() &&
          !facts->carrier(strip(ce->getArg(0))->getType()) && facts->paramFlows(ce->getConstructor(), 0, true)) {
        classify(ce->getArg(0));
        return;
      }
      // A carrier made only from values that carry nothing (`result<T &>` from an error a member returned) refers
      // to nothing, as Rust's `Err(e)` of a `Result<&'a T, E>`.
      if (const auto *ce = llvm::dyn_cast<CXXConstructExpr>(e);
          ce && !ce->getConstructor()->isCopyOrMoveConstructor() && ce->getNumArgs() > 0) {
        bool carriesNothing = true;
        for (const Expr *arg : ce->arguments()) {
          const Expr *a = strip(arg);
          carriesNothing &= !a->isGLValue() && !facts->carrier(a->getType()) && !a->getType()->isPointerType();
        }
        if (carriesNothing)
          return;
      }
      // Placement new returns a pointer into the storage it was given (`new (&storage_) T(...)`).
      if (const auto *ne = llvm::dyn_cast<CXXNewExpr>(e); ne && ne->getNumPlacementArgs() > 0) {
        for (const Expr *arg : ne->placement_arguments())
          classify(arg);
        return;
      }
      if (const auto *u = llvm::dyn_cast<UnaryOperator>(e)) {
        if (u->getOpcode() == UO_AddrOf && rootedAtThis(u->getSubExpr())) {
          raise(ResultFrom::object);
          return;
        }
        classify(u->getSubExpr(), u->getOpcode() == UO_Deref);
        return;
      }
      if (const auto *me = llvm::dyn_cast<MemberExpr>(e); me && rootedAtThis(me)) {
        const auto *fd = llvm::dyn_cast<FieldDecl>(me->getMemberDecl());
        if (reference && !deref && genericValueField(fd)) // `T &value()` of an `expected<T *>`: the member itself
          raise(ResultFrom::object);
        else if (!reference && !deref && genericValueField(fd)) // `T value() &&`: the held value, moved out, keeps
          raise(ResultFrom::objectsBorrows);                    // only what it borrows (Rust's into_inner(self))
        else if (fd && fd->getType()->isPointerType())
          raise(facts->ownedField(fd)    ? ResultFrom::object
                : facts->mayOwnField(fd) ? ResultFrom::both
                                         : ResultFrom::objectsBorrows);
        else if (fd && fd->getType()->isReferenceType() && self && !endsLease(self))
          // A reference member refers to what the object borrows (Rust's `&'s T` field, handed out as `&'s T`);
          // a class whose destructor does something (a guard's) ends a lease when it goes, so what it hands out
          // borrows it, as above. Destroying members only (a defaulted destructor, Rust's drop glue) ends none.
          raise(ResultFrom::objectsBorrows);
        else if (reference || (fd && !facts->carrier(fd->getType())))
          raise(ResultFrom::object);
        else
          raise(ResultFrom::objectsBorrows);
        return;
      }
      if (const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(e)) {
        const Expr *obj = strip(mc->getImplicitObjectArgument());
        if (const FieldDecl *via = borrowedPointerField(mc->getCallee(), obj)) {
          throughPointer(via, facts->memberResult(mc->getMethodDecl()));
          return;
        }
        const int from = static_cast<int>(facts->memberResult(mc->getMethodDecl()));
        // `ref_.f()` with ref_ a reference field: f's object is what ref_ refers to, which the object borrows (Rust's
        // `self.arena.alloc(..)` with `arena: &'s Arena` hands out `&'s T`). A class with a destructor ends a lease
        // when it goes, so what it hands out borrows it, as for a reference field read directly.
        if (const auto *field = llvm::dyn_cast_or_null<MemberExpr>(obj);
            field && rootedAtThis(field) && self && !endsLease(self))
          if (const auto *fd = llvm::dyn_cast<FieldDecl>(field->getMemberDecl());
              fd && fd->getType()->isReferenceType()) {
            if (from != 0)
              raise(ResultFrom::objectsBorrows);
            return;
          }
        if (obj && (llvm::isa<CXXThisExpr>(obj) || rootedAtThis(obj) || selfReference(obj)))
          raise(facts->memberResult(mc->getMethodDecl()));
        else if (obj && (from & static_cast<int>(ResultFrom::object)) != 0)
          classify(obj); // a reference into an object reached otherwise (through a pointer member): trace that
        else if (obj && (from & static_cast<int>(ResultFrom::objectsBorrows)) != 0 &&
                 (viewType(*facts, obj->getType()) || temporaryCall(obj) || movedLocal(obj)))
          classify(obj); // what a view hands out (`reference_wrapper::get`), or a value moved out of a call's
                         // temporary (`r().value()`) or of a local (`std::move(r).value()`, Rust's `r.unwrap()`),
                         // is what that view, temporary or local refers to
        return;
      }
      if (const auto *as = llvm::dyn_cast<ArraySubscriptExpr>(e)) {
        classify(as->getBase(), true);
        return;
      }
      if (const auto *bo = llvm::dyn_cast<BinaryOperator>(e)) {
        if (bo->isAdditiveOp()) {
          // Pointer arithmetic (`base + index_`): the pointer carries the borrow, the offset is a number.
          const bool lhsPointer = bo->getLHS()->getType()->isPointerType();
          const bool rhsPointer = bo->getRHS()->getType()->isPointerType();
          if (lhsPointer || !rhsPointer)
            classify(bo->getLHS());
          if (rhsPointer || !lhsPointer)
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
          const int from = static_cast<int>(facts->memberResult(om));
          // `*this + n`, `(*this)[i]`: the object itself, as for a member call on it.
          if (llvm::isa<CXXThisExpr>(obj) || rootedAtThis(obj) || selfReference(obj))
            raise(facts->memberResult(om));
          else if ((from & static_cast<int>(ResultFrom::object)) != 0)
            classify(obj);
          else if ((from & static_cast<int>(ResultFrom::objectsBorrows)) != 0 &&
                   (viewType(*facts, obj->getType()) || temporaryCall(obj) || movedLocal(obj)))
            viewHandsOut(obj); // what a view hands out (`*it`, Rust's `Iter<'a, T>` yielding `&'a T`)
          return;
        }
      // Anything else (free functions, locals, adaptors): a reference into the object, or a copy of it that
      // carries what it borrows. A view's own pointers name what it borrows: a subview of a view is a copy of
      // that borrow, as `&s[1..]` of a `&str` borrows the string, not the `&str`.
      if (md && md->getParent()->hasAttr<PointerAttr>() && !reference) {
        // A value built from `this` itself, the object's address (an index naming its model), refers to the
        // object, as `Handle<'s>` from `&'s self` does, whatever the object borrows.
        Origin self;
        self.thisValue = true;
        self.opaqueFlows = false;
        if (facts->flowsFrom(e, self)) {
          raise(ResultFrom::object);
          return;
        }
        // A pointer into the object's own storage (`string_view(text_.data(), n)` of an inline buffer) refers to
        // the object, as `&self.buf[..n]` borrows `self`, also in a view.
        Origin own;
        own.anyThis = true;
        own.throughCopies = false;
        own.opaqueFlows = false;
        own.declaredOwnersOnly = true;
        if (facts->flowsFrom(e, own)) {
          raise(ResultFrom::object);
          return;
        }
        Origin view;
        view.anyThis = true;
        view.throughCopies = true;
        view.opaqueFlows = false;
        if (facts->flowsFrom(e, view)) {
          raise(ResultFrom::objectsBorrows);
          return;
        }
      }
      Origin any;
      any.anyThis = true;
      any.throughCopies = false;
      any.opaqueFlows = false;
      if (facts->flowsFrom(e, any)) {
        raise(ResultFrom::object);
        return;
      }
      // A copy of a pointer to the object (a `result<T *>` of a member's address) still refers to the object.
      if (valueRefersToObject(*facts, e, 0)) {
        raise(ResultFrom::object);
        return;
      }
      // A reference through a local whose referent the body links into a member of the object (a node pushed
      // onto an owned list): the object owns that memory now.
      if (linkedIntoThis(e)) {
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
  // A view's lifetimebound names what the view borrows, as a method of `&'a [T]` returns `'a`: the view object itself
  // is a copy of that borrow. What the body derives about the object (a reference to a member) still stands.
  // A guard is no copy of its borrow: it ends the borrow as it is destroyed (Rust's `Ref`, which is Drop), so its
  // lifetimebound names the guard itself, as `Ref<str>` derefs to a `&str` borrowing the `Ref`.
  const bool honored = honorHints && judged_ != key;
  if (honored && thisBound(md)) {
    v.raise(copiesBorrow(md->getParent()) ? ResultFrom::objectsBorrows : ResultFrom::object);
  }
  if (honored)
    if (auto named = namedMemberResult(md)) // RELOCO_LT_RETURN binds callers as a Rust signature does
      v.raise(*named);
  // `T get() &&` consumes the object, as Rust's `fn into_inner(self) -> T`: a value it returns cannot refer to the
  // object, only to what the object borrowed.
  // As declared: `element_t<I> get() &&` of a `tuple<int &>` hands on the reference the tuple held.
  const FunctionDecl *declared = md->getTemplateInstantiationPattern() ? md->getTemplateInstantiationPattern() : md;
  const QualType declaredRet = declared->getReturnType();
  if (md->getRefQualifier() == RQ_RValue && !declaredRet->isReferenceType() && !declaredRet->isPointerType() &&
      (static_cast<int>(v.result) & static_cast<int>(ResultFrom::object)) != 0)
    v.result = ResultFrom::objectsBorrows;
  return settle(result_, key, v.result, before);
}

// The value of a GNU statement expression (`({ ...; x; })`, as RELOCO_TRY expands to): its last expression.
static const Expr *stmtExprValue(const StmtExpr *se) {
  const CompoundStmt *cs = se->getSubStmt();
  if (!cs || cs->body_empty())
    return nullptr;
  return llvm::dyn_cast<Expr>(cs->body_back());
}

bool Facts::flowsFrom(const Expr *e, const Origin &o) {
  const llvm::SaveAndRestore<Locals> fresh(locals_, Locals{&o, {}});
  return flows(e, o, 0);
}

// A view (std's, or a [[gsl::Pointer]] class) built from the origin itself: its constructor keeps the argument
// itself, as `std::reference_wrapper<T>(x)` does. What the view hands out then refers to the origin itself.
bool Facts::viewOfItself(const Expr *obj, const Origin &o, int depth) {
  obj = strip(obj);
  if (!obj || depth > 16 || !obj->getType()->getAsCXXRecordDecl())
    return false;
  // Any class that carries a borrow: the constructor below must keep a reference to that very argument, which is
  // what makes it a view (derived, as for an unannotated `struct ref { const T *p_; }`).
  const CXXRecordDecl *rd = obj->getType()->getAsCXXRecordDecl();
  if (stdKind(rd) != StdKind::view && stdKind(rd) != StdKind::writer && !rd->hasAttr<PointerAttr>() &&
      !carrier(obj->getType()))
    return false;
  if (const auto *se = llvm::dyn_cast<StmtExpr>(obj))
    return viewOfItself(stmtExprValue(se), o, depth + 1);
  if (const auto *dre = llvm::dyn_cast<DeclRefExpr>(obj)) {
    const auto *vd = llvm::dyn_cast<VarDecl>(dre->getDecl());
    if (!vd || llvm::isa<ParmVarDecl>(vd) || !vd->hasLocalStorage())
      return false;
    llvm::SmallVector<const Expr *, 4> values;
    localValues(this, vd, values);
    for (const Expr *v : values)
      if (viewOfItself(v, o, depth + 1))
        return true;
    return false;
  }
  // A view held in a field of a local (`out.head`, with `H out{y}` or `out.head = y`): what that field was set to.
  if (const auto *me = llvm::dyn_cast<MemberExpr>(obj); me && !me->isArrow())
    if (const auto *fd = llvm::dyn_cast<FieldDecl>(me->getMemberDecl()))
      if (const auto *dre = llvm::dyn_cast<DeclRefExpr>(strip(me->getBase())))
        if (const VarDecl *vd = throughReferenceLocals(llvm::dyn_cast<VarDecl>(dre->getDecl()));
            vd && !llvm::isa<ParmVarDecl>(vd) && vd->hasLocalStorage() && !vd->getType()->isReferenceType()) {
          llvm::SmallVector<const Expr *, 4> values;
          fieldValues(vd, fd, values);
          for (const Expr *v : values)
            if (viewOfItself(v, o, depth + 1))
              return true;
          return false;
        }
  const auto *ce = llvm::dyn_cast<CXXConstructExpr>(obj);
  if (!ce || copyOrConvertingMove(ce->getConstructor()))
    return false;
  for (unsigned i = 0; i < ce->getNumArgs(); ++i)
    if (storesParam(ce->getConstructor(), i, true) && flows(ce->getArg(i), o, depth + 1))
      return true;
  return false;
}

// The variable a reference local stands for (`auto &dst = out;`, Rust's reborrow `let dst = &mut out;`): a reference
// is never rebound, so writes through it are writes to `out`.
static const VarDecl *throughReferenceLocals(const VarDecl *vd) {
  for (int depth = 0; vd && depth < 8; ++depth) {
    if (!vd->isLocalVarDecl() || !vd->getType()->isLValueReferenceType() || !vd->getInit())
      return vd;
    const auto *dre = llvm::dyn_cast<DeclRefExpr>(vd->getInit()->IgnoreParenImpCasts());
    const auto *next = dre ? llvm::dyn_cast<VarDecl>(dre->getDecl()) : nullptr;
    if (!next)
      return vd;
    vd = next;
  }
  return vd;
}

// What field @p fd of local @p vd holds: its initializer's element (`H out{y}`) and every assignment to it, also
// through a reference to the local (`H &dst = out; dst.head = y`).
static void fieldValues(const VarDecl *vd, const FieldDecl *fd, llvm::SmallVectorImpl<const Expr *> &out) {
  if (const auto *il = llvm::dyn_cast_or_null<InitListExpr>(vd->getInit() ? vd->getInit()->IgnoreImplicit() : nullptr))
    if (const InitListExpr *syn = il->isSemanticForm() ? il : il->getSemanticForm();
        syn && fd->getFieldIndex() < syn->getNumInits())
      out.push_back(syn->getInit(fd->getFieldIndex()));
  const auto *fn = llvm::dyn_cast<FunctionDecl>(vd->getDeclContext());
  if (!fn || !fn->getBody())
    return;
  struct V : RecursiveASTVisitor<V> {
    const VarDecl *vd;
    const FieldDecl *fd;
    llvm::SmallVectorImpl<const Expr *> *out;
    bool target(const Expr *lhs) const {
      const auto *me = llvm::dyn_cast<MemberExpr>(lhs->IgnoreParenImpCasts());
      if (!me || me->isArrow() || me->getMemberDecl() != fd)
        return false;
      const auto *dre = llvm::dyn_cast<DeclRefExpr>(me->getBase()->IgnoreParenImpCasts());
      const auto *v = dre ? llvm::dyn_cast<VarDecl>(dre->getDecl()) : nullptr;
      return v && throughReferenceLocals(v) == vd;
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
  v.fd = fd;
  v.out = &out;
  v.TraverseStmt(fn->getBody());
}

// The object whose own memory the accessor call @p e names a part of (`*opt`, `opt->`, `vec[i]`, `res.value()`), or
// null: a view's accessor names what the view refers to, not the view.
static const Expr *accessedObject(Facts &facts, const Expr *e) {
  const CXXMethodDecl *md = nullptr;
  const Expr *object = nullptr;
  if (const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(e)) {
    md = mc->getMethodDecl();
    object = mc->getImplicitObjectArgument();
  } else if (const auto *oc = llvm::dyn_cast<CXXOperatorCallExpr>(e); oc && oc->getNumArgs() > 0) {
    md = llvm::dyn_cast_or_null<CXXMethodDecl>(oc->getDirectCallee());
    object = oc->getArg(0);
  }
  if (!md || !object || !md->isInstance() || object->getType()->isPointerType() ||
      !(md->getReturnType()->isReferenceType() || md->getReturnType()->isPointerType()))
    return nullptr;
  return static_cast<int>(facts.memberResult(md)) & static_cast<int>(Facts::ResultFrom::object) ? object : nullptr;
}

// Whether @p e is the local @p vd or a part of its own memory: past members, and with @p facts past accessors to what
// it holds (`opt->key`, `(*opt).key`), also through a reference to that (`auto &h = *opt; h.key`), and in either branch
// of a choice (`(c ? out.a : out.b) = k`).
static bool partOfLocal(Facts *facts, const Expr *e, const VarDecl *vd) {
  for (int depth = 0; e && depth < 12; ++depth) {
    e = e->IgnoreParenImpCasts();
    if (const auto *me = llvm::dyn_cast<MemberExpr>(e)) {
      const Expr *base = me->getBase()->IgnoreParenImpCasts();
      if (me->isArrow() && !llvm::isa<CXXOperatorCallExpr>(base))
        return false; // through a pointer: not the local's own memory
      e = base;
      continue;
    }
    if (const auto *choice = llvm::dyn_cast<ConditionalOperator>(e))
      return partOfLocal(facts, choice->getTrueExpr(), vd) || partOfLocal(facts, choice->getFalseExpr(), vd);
    if (const auto *dre = llvm::dyn_cast<DeclRefExpr>(e)) {
      const auto *v = llvm::dyn_cast<VarDecl>(dre->getDecl());
      if (v == vd)
        return true;
      if (!v || !v->isLocalVarDecl() || !v->getType()->isLValueReferenceType() || !v->getInit())
        return false;
      e = v->getInit();
      continue;
    }
    e = facts && llvm::isa<CallExpr>(e) ? accessedObject(*facts, e) : nullptr;
  }
  return false;
}

// The local variable's value: its initialiser and every assignment to it, or to a member of it (`e.key = k`: the
// local then carries what `k` borrows), in its function. With @p facts, also what is stored through its accessors.
static void localValues(Facts *facts, const VarDecl *vd, llvm::SmallVectorImpl<const Expr *> &out) {
  if (const Expr *init = vd->getInit())
    out.push_back(init);
  const auto *fn = llvm::dyn_cast<FunctionDecl>(vd->getDeclContext());
  if (!fn || !fn->getBody())
    return;
  struct V : RecursiveASTVisitor<V> {
    Facts *facts;
    const VarDecl *vd;
    llvm::SmallVectorImpl<const Expr *> *out;
    bool target(const Expr *lhs) const {
      const Expr *e = lhs->IgnoreParenImpCasts();
      // A member that holds a number, a flag, or a class of such (`optional<int>`) carries no borrow, whatever its
      // value was computed from.
      if (llvm::isa<MemberExpr>(e)) {
        const QualType t = e->getType().getCanonicalType();
        if (t->isArithmeticType() || t->isEnumeralType() || (facts && t->isRecordType() && !facts->carrier(t)))
          return false;
      }
      return partOfLocal(facts, e, vd);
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
  v.facts = facts;
  v.vd = vd;
  v.out = &out;
  v.TraverseStmt(fn->getBody());
}

// What calls store into the local through an argument that refers to it: `init(&local.ctx, page)`, where `init`
// keeps `page` in what its first parameter points at (the out-parameter form of `local.ctx.page = page`), and
// `local.set(page)`, where the method does.
void Facts::localStores(const VarDecl *vd, llvm::SmallVectorImpl<const Expr *> &out) {
  const auto *fn = llvm::dyn_cast<FunctionDecl>(vd->getDeclContext());
  if (!fn || !fn->getBody())
    return;
  struct V : RecursiveASTVisitor<V> {
    Facts *facts;
    const VarDecl *vd;
    llvm::SmallVectorImpl<const Expr *> *out;
    bool local(const Expr *e) const { return partOfLocal(facts, e, vd); }
    // The argument refers to the local: its address for a pointer parameter, itself for a reference one. Through
    // const as well: interior mutability stores there (the callee's body tells).
    bool refersToLocal(const QualType param, const Expr *arg) const {
      if (param->isReferenceType())
        return local(arg);
      const auto *u = llvm::dyn_cast<UnaryOperator>(arg->IgnoreParenImpCasts());
      return param->isPointerType() && u && u->getOpcode() == UO_AddrOf && local(u->getSubExpr());
    }
    bool VisitCallExpr(CallExpr *c) {
      const FunctionDecl *fd = c->getDirectCallee();
      if (!fd || llvm::isa<CXXOperatorCallExpr>(c))
        return true;
      // A method that keeps its argument in the local: `out.read(in)` (Rust's `fn read(&mut self, in: &'a [u8])`).
      // Through a local reference it is kept in what that refers to, which that thing's own hints tell.
      if (const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(c)) {
        if (vd->getType()->isReferenceType())
          return true;
        const Expr *object = mc->getImplicitObjectArgument();
        // (An arrow of a class, `opt->set(in)`, gives a pointer to what the local holds.)
        if (!object ||
            (object->getType()->isPointerType() && !llvm::isa<CXXOperatorCallExpr>(object->IgnoreParenImpCasts())) ||
            !local(object))
          return true;
        for (unsigned i = 0; i < std::min<unsigned>(c->getNumArgs(), fd->getNumParams()); ++i)
          if (facts->storesParam(fd, i, false))
            out->push_back(c->getArg(i));
        return true;
      }
      const unsigned n = std::min<unsigned>(c->getNumArgs(), fd->getNumParams());
      for (unsigned j = 0; j < n; ++j) {
        if (!refersToLocal(fd->getParamDecl(j)->getType(), c->getArg(j)))
          continue;
        for (unsigned i = 0; i < n; ++i)
          if (i != j && facts->storesParamInto(fd, i, j, false))
            out->push_back(c->getArg(i));
      }
      return true;
    }
  } v;
  v.facts = this;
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

// `*this` bound to a reference parameter the callee keeps or returns: the object itself, lent by address (Rust's
// `Handle::new(self)` with `self: &'s Model`), not a copy of it.
static bool objectLent(Facts &facts, const FunctionDecl *fd, unsigned i, const Expr *arg, const Origin &o) {
  if (!o.thisValue || !fd || i >= fd->getNumParams() || !fd->getParamDecl(i)->getType()->isReferenceType())
    return false;
  const auto *u = llvm::dyn_cast<UnaryOperator>(arg->IgnoreParenImpCasts());
  return u && u->getOpcode() == UO_Deref && llvm::isa<CXXThisExpr>(u->getSubExpr()->IgnoreParenImpCasts()) &&
         facts.paramFlows(fd, i, true);
}

// Whether a copy of the class value @p e can still refer to the origin itself, not only carry what the origin borrows:
// a computed value (`view(x)`), or a local or a part of one, which holds borrows of its own. A copy made from anything
// else (the parameter, what a reference refers to) is only a copy.
static bool copyKeepsBorrow(const Expr *e) {
  for (int depth = 0; e && depth < 12; ++depth) {
    e = strip(e);
    if (const auto *c = llvm::dyn_cast<CallExpr>(e);
        c && c->isGLValue() && c->getNumArgs() == 1 && isStd(c->getDirectCallee(), "move")) {
      e = c->getArg(0);
      continue;
    }
    if (const auto *me = llvm::dyn_cast<MemberExpr>(e); me && !me->isArrow() && e->isGLValue()) {
      if (me->getMemberDecl()->getType()->isReferenceType())
        return false;
      e = me->getBase();
      continue;
    }
    if (const auto *dre = llvm::dyn_cast<DeclRefExpr>(e)) {
      const auto *vd = llvm::dyn_cast<VarDecl>(dre->getDecl());
      return vd && vd->isLocalVarDecl() && vd->hasLocalStorage() && !vd->getType()->isReferenceType();
    }
    return e->isPRValue();
  }
  return false;
}

// Whether what a local variable was made from, or assigned, flows from the origin. Each local is looked at once for a
// question, or the ways through many that are made from one another would multiply.
bool Facts::localFlows(const VarDecl *vd, const Origin &o, int depth) {
  if (locals_.origin != &o) {
    const llvm::SaveAndRestore<Locals> fresh(locals_, Locals{&o, {}});
    return localFlows(vd, o, depth);
  }
  // Known from this question already, or being asked further out. A no from deeper down may be the depth limit's.
  for (const Locals::Known &k : locals_.known)
    if (k.local == vd && (k.flows || k.depth <= depth))
      return k.flows;
  const size_t first = locals_.known.size();
  locals_.known.push_back({vd, depth, false});
  llvm::SmallVector<const Expr *, 4> values;
  localValues(this, vd, values);
  localStores(vd, values);
  // What is assigned to a variable is copied into it.
  const bool copied = !o.throughCopies && !vd->getType()->isReferenceType();
  for (const Expr *v : values)
    if ((!copied || !v->isGLValue() || !v->getType()->isRecordType() || copyKeepsBorrow(v)) && flows(v, o, depth + 1)) {
      // Those that led back to this one were told no.
      locals_.known.truncate(first);
      locals_.known.push_back({vd, depth, true});
      return true;
    }
  return false;
}

bool Facts::flows(const Expr *e, const Origin &o, int depth) {
  if (!e || depth > 32)
    return false;
  // A null pointer made from a value (`void *p = std::forward<U>(u)` with `u` a `nullptr_t`) refers to nothing,
  // as Rust's `ptr::null()`.
  for (const Expr *v = e->IgnoreParens(); const auto *ic = llvm::dyn_cast<ImplicitCastExpr>(v);
       v = ic->getSubExpr()->IgnoreParens())
    if (ic->getCastKind() == CK_NullToPointer || ic->getCastKind() == CK_NullToMemberPointer)
      return false;
  if (!o.throughCopies) {
    // Conversions of the read value (a derived pointer to its base) keep it a read.
    const Expr *v = e->IgnoreParens();
    while (const auto *ic = llvm::dyn_cast<ImplicitCastExpr>(v)) {
      if (ic->getCastKind() == CK_LValueToRValue)
        break;
      v = ic->getSubExpr()->IgnoreParens();
    }
    // std::bit_cast's read of its argument's value is a read as well.
    if (const auto *ic = llvm::dyn_cast<CastExpr>(v);
        ic && (ic->getCastKind() == CK_LValueToRValue || ic->getCastKind() == CK_LValueToRValueBitCast)) {
      // Reading a value stored in the origin (a member, an element) copies what the origin carries; only an
      // owned pointer read this way still points into the origin itself.
      const Expr *read = strip(ic->getSubExpr());
      if (const auto *me = llvm::dyn_cast<MemberExpr>(read)) {
        const auto *fd = llvm::dyn_cast<FieldDecl>(me->getMemberDecl());
        if (!fd || !fd->getType()->isPointerType() || !(o.declaredOwnersOnly ? ownedField(fd) : mayOwnField(fd)))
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
  if (const auto *se = llvm::dyn_cast<StmtExpr>(e))
    return flows(stmtExprValue(se), o, depth + 1);
  if (const auto *ce = llvm::dyn_cast<CastExpr>(e))
    return flows(ce->getSubExpr(), o, depth);
  if (const auto *dre = llvm::dyn_cast<DeclRefExpr>(e)) {
    if ((o.param && dre->getDecl() == o.param) || (o.captured && dre->getDecl() == o.captured))
      return true;
    const auto *vd = llvm::dyn_cast<VarDecl>(dre->getDecl());
    if (!vd || llvm::isa<ParmVarDecl>(vd) || !vd->hasLocalStorage())
      return false;
    // A local holding a value that cannot carry a borrow (an integer address) refers to nothing it was made from.
    if (!vd->getType()->isReferenceType() && !carrier(vd->getType()))
      return false;
    return localFlows(vd, o, depth);
  }
  if (llvm::isa<CXXThisExpr>(e))
    return o.anyThis || o.field || o.thisValue;
  if (const auto *me = llvm::dyn_cast<MemberExpr>(e)) {
    // A link of a pinned-link class (RELOCO_PIN_LINK) carries no lifetime: what it reaches unlinks itself as it goes,
    // so reading it borrows neither the link nor what holds it (Rust's raw links under Pin and Drop).
    if (const auto *f = llvm::dyn_cast<FieldDecl>(me->getMemberDecl());
        f && f->getType()->isPointerType() && pinLink(llvm::dyn_cast<CXXRecordDecl>(f->getParent())))
      return false;
    // What a reference member refers to is not the object's storage (Rust's `&*self.app` has the field's lifetime,
    // not `self`'s): only a copy of the borrow carries it.
    if (!o.throughCopies && me->getMemberDecl()->getType()->isReferenceType() &&
        !(o.field && me->getMemberDecl() == o.field))
      return false;
    const Expr *base = strip(me->getBase());
    if (llvm::isa<CXXThisExpr>(base))
      return o.anyThis || (o.field && me->getMemberDecl() == o.field);
    return flows(base, o, depth + 1);
  }
  if (const auto *u = llvm::dyn_cast<UnaryOperator>(e)) {
    // `*this` is the object, not its address: a copy of it carries what it borrows.
    if (o.thisValue && !o.anyThis && !o.field && u->getOpcode() == UO_Deref &&
        llvm::isa<CXXThisExpr>(strip(u->getSubExpr())))
      return false;
    return flows(u->getSubExpr(), o, depth + 1);
  }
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
    for (const Expr *i : il->inits()) {
      // A value that cannot carry a borrow (an integer read out of a view) brings none along; a reference member
      // binds a glvalue, which still does.
      if (i->isPRValue() && !carrier(i->getType()))
        continue;
      if (flows(i, o, depth + 1))
        return true;
    }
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
    const bool copyLike = copyOrConvertingMove(ctor);
    for (unsigned i = 0; i < ce->getNumArgs(); ++i) {
      // A copy of the origin is not the origin; a value that points into it (`value_ptr(this)`) still is, also
      // when a by-value class parameter takes it: such a parameter passes on what its value carries.
      // So is a copy of a local that holds such a value (`view out; out.text = view(x); return out;`).
      if (!o.throughCopies && copyLike && !copyKeepsBorrow(ce->getArg(i)))
        continue;
      // A pointer or a view handed over refers to the origin by its value: a copy of it, kept, still does.
      const QualType at = ce->getArg(i)->getType().getNonReferenceType();
      const CXXRecordDecl *ard = at->getAsCXXRecordDecl();
      // Only a computed pointer (`ptr()`, `&member`): a named one (`value`) copied is a copy of the origin itself.
      // A forwarding constructor (`expected(U &&)`) binds it to a materialized temporary: still a computed value.
      const bool pointerValue =
          (at->isPointerType() || (ard && ard->hasAttr<PointerAttr>())) && strip(ce->getArg(i))->isPRValue();
      if (flows(ce->getArg(i), o, depth + 1) &&
          (copyLike || paramFlows(ctor, i, !o.throughCopies && !byValueClass(ctor, i) && !pointerValue)))
        return true;
      if (!copyLike && objectLent(*this, ctor, i, ce->getArg(i), o))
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
      bool r = false;
      if (auto known = recall(memberFlows_, key)) {
        r = *known;
      } else if (const FunctionDecl *def = definitionOf(md); def && carrier(md->getReturnType())) {
        const unsigned before = enter(memberFlows_, key, false);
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
        r = settle(memberFlows_, key, v.found, before);
      }
      if (r)
        return true;
    } else if (obj && flows(obj, o, depth + 1)) {
      // Not through copies: only a result that borrows the object itself refers to the origin, or a reference a
      // view built from the origin itself hands out (`std::reference_wrapper<T> w(x); return w.get();`). A value
      // such a view returns (a parser's result) carries only what the origin borrows.
      const auto from = static_cast<int>(memberResult(md));
      const bool apart = from == static_cast<int>(ResultFrom::objectsBorrows) && heldApart(md, obj, o, depth);
      if (apart)
        ;
      else if (o.throughCopies && !o.thisValue ? from != 0 : (from & static_cast<int>(ResultFrom::object)) != 0)
        return true;
      const QualType ret = md->getReturnType();
      if (!apart && !o.throughCopies && (ret->isReferenceType() || ret->isPointerType()) &&
          (from & static_cast<int>(ResultFrom::objectsBorrows)) != 0 && !memberResultInner(md) &&
          viewOfItself(obj, o, depth + 1))
        return true;
    }
    for (unsigned i = 0; i < mc->getNumArgs(); ++i) {
      if (objectLent(*this, md, i, mc->getArg(i), o))
        return true;
      // The argument first: what the function does with one that does not carry the origin is not asked, as each
      // such question leads through the functions it calls and may end at the depth limit.
      const bool closure = llvm::isa<LambdaExpr>(mc->getArg(i)->IgnoreImplicit());
      if (!closure && !flows(mc->getArg(i), o, depth + 1))
        continue;
      if (!paramFlows(md, i, !o.throughCopies && !byValueClass(md, i)))
        continue;
      if (!closure)
        return true;
      if (const std::optional<bool> called = closureCallFlows(md, i, mc->getArg(i), o, depth)) {
        if (*called)
          return true;
        continue;
      }
      if (flows(mc->getArg(i), o, depth + 1))
        return true;
    }
    return false;
  }
  if (const auto *c = llvm::dyn_cast<CallExpr>(e)) {
    const FunctionDecl *fd = c->getDirectCallee();
    llvm::ArrayRef<const Expr *> args(c->getArgs(), c->getNumArgs());
    if (const auto *md = llvm::dyn_cast_or_null<CXXMethodDecl>(fd); md && llvm::isa<CXXOperatorCallExpr>(c)) {
      // As for a member call: not through copies, only a result that borrows the object itself refers to it.
      const auto from = static_cast<int>(memberResult(md));
      if (!args.empty() &&
          (o.throughCopies && !o.thisValue ? from != 0 : (from & static_cast<int>(ResultFrom::object)) != 0) &&
          flows(args[0], o, depth + 1))
        return true;
      args = args.drop_front();
    }
    if (isStd(fd, "move") || isStd(fd, "forward") || isStd(fd, "addressof"))
      return !args.empty() && flows(args[0], o, depth + 1);
    if ((!fd && !indirectFlows) || (!o.opaqueFlows && (!fd || (!definitionOf(fd) && !hinted(fd)))))
      return false;
    for (unsigned i = 0; i < args.size(); ++i) {
      if (objectLent(*this, fd, i, args[i], o))
        return true;
      const bool closure = llvm::isa<LambdaExpr>(args[i]->IgnoreImplicit()); // the argument first, as above
      if (!closure && !flows(args[i], o, depth + 1))
        continue;
      if (fd && !paramFlows(fd, i, !o.throughCopies && !byValueClass(fd, i)))
        continue;
      if (!closure)
        return true;
      if (const std::optional<bool> called = fd ? closureCallFlows(fd, i, args[i], o, depth) : std::nullopt) {
        if (*called)
          return true;
        continue;
      }
      if (flows(args[i], o, depth + 1))
        return true;
    }
    return false;
  }
  return false;
}

std::optional<bool> Facts::closureCallFlows(const FunctionDecl *fd, unsigned i, const Expr *arg, const Origin &o,
                                            int depth) {
  const auto *le = llvm::dyn_cast<LambdaExpr>(arg->IgnoreImplicit());
  if (!le)
    return std::nullopt;
  const CXXMethodDecl *md = onlyCalled(fd, i);
  if (!md)
    return std::nullopt;
  const CXXMethodDecl *op = le->getCallOperator();
  const auto *pattern = md->getTemplateInstantiationPattern() ? md->getTemplateInstantiationPattern() : md;
  if (op->getCanonicalDecl() != md->getCanonicalDecl() && op->getCanonicalDecl() != pattern->getCanonicalDecl())
    return std::nullopt;
  auto init = le->capture_init_begin();
  for (const LambdaCapture &c : le->captures()) {
    const Expr *ie = init != le->capture_init_end() ? *init : nullptr;
    ++init;
    // `[this]`: what the result reaches through the enclosing object.
    if (c.capturesThis() && c.getCaptureKind() == LCK_This) {
      if ((o.anyThis || o.field) && captureLevel(md, nullptr) != noLevel)
        return true;
      continue;
    }
    if (c.capturesThis() || c.capturesVLAType())
      return std::nullopt;
    if (!c.capturesVariable() || !ie)
      continue;
    // A copy kept in the closure: what the result carries of it is not tracked per capture.
    if (c.getCaptureKind() != LCK_ByRef) {
      if (carrier(c.getCapturedVar()->getType().getNonReferenceType()) && flows(ie, o, depth + 1))
        return true;
      continue;
    }
    if (captureLevel(md, c.getCapturedVar()) != noLevel && flows(ie, o, depth + 1))
      return true;
  }
  return false;
}

// The body of a function, and of a constructor also what its initializers call (`ok_(open(key))`).
bool Facts::codeStoresInto(const FunctionDecl *def, const Origin &o, const ParmVarDecl *into) {
  if (def->getBody() && storesInto(def->getBody(), o, depth_, into))
    return true;
  if (const auto *ctor = llvm::dyn_cast<CXXConstructorDecl>(def))
    for (const CXXCtorInitializer *init : ctor->inits())
      if (init->isWritten() && init->getInit() && storesInto(init->getInit(), o, depth_, into))
        return true;
  return false;
}

// Whether `body` stores a borrow flowing from `o` into its object: assigns it to a member, or passes it to a
// member's function that stores it.
bool Facts::storesInto(const Stmt *body, const Origin &o, int, const ParmVarDecl *into, bool statics) {
  struct V : RecursiveASTVisitor<V> {
    Facts *facts;
    const Origin *o;
    const ParmVarDecl *into = nullptr;
    bool statics = false;
    bool found = false;
    // The place stored into: the object, what parameter `into` refers to, or a variable with static storage (not a
    // reference: what a global reference names is not its own).
    bool rootIs(const Expr *e) const {
      if (statics) {
        const auto *dre = llvm::dyn_cast<DeclRefExpr>(strip(e));
        const auto *vd = dre ? llvm::dyn_cast<VarDecl>(dre->getDecl()) : nullptr;
        return vd && vd->hasGlobalStorage() && !vd->getType()->isReferenceType();
      }
      if (into)
        return rootedAtParam(e, into);
      return llvm::isa<CXXThisExpr>(strip(e)) || rootedAtThis(e);
    }
    bool TraverseLambdaExpr(LambdaExpr *) { return true; }
    // A range-for's element variable and the range it walks (`for (auto &e : eps_)`): the element is a place of the
    // range, as Rust's `for e in &mut self.eps` lends `e` from `self.eps`.
    llvm::DenseMap<const VarDecl *, const Expr *> ranges;
    bool TraverseCXXForRangeStmt(CXXForRangeStmt *f) {
      if (const VarDecl *lv = f->getLoopVariable(); lv && f->getRangeInit())
        ranges[lv] = f->getRangeInit();
      return RecursiveASTVisitor::TraverseCXXForRangeStmt(f);
    }
    bool atThis(const Expr *e) const {
      e = strip(e);
      if (const auto *co = choiceBelow(e))
        return atThis(co->getTrueExpr()) || atThis(co->getFalseExpr());
      if (const auto *u = llvm::dyn_cast<UnaryOperator>(e); u && u->getOpcode() == UO_Deref) // `*this = ...`
        e = strip(u->getSubExpr());
      // An element of a member container the object owns (`slots_[i].coro`): an accessor whose result refers to the
      // container keeps the place inside the object. So does a borrow the object lends by value and what it leads
      // to: a lock guard and the value behind it (`m_.lock()->insert(x)`, or through a local guard), as Rust's
      // `self.m.lock().insert(x)` needs `x` to outlive the object's lifetime parameter.
      int locals = 0;
      for (int hops = 0; hops < 8; ++hops) {
        if (rootIs(e))
          return true;
        if (const auto *me = llvm::dyn_cast<MemberExpr>(e); me && !me->isArrow()) {
          e = strip(me->getBase());
          continue;
        }
        if (const auto *bo = llvm::dyn_cast<BinaryOperator>(e); bo && bo->getOpcode() == BO_PtrMemD) {
          e = strip(bo->getLHS()); // `(holder.*field)`
          continue;
        }
        // `*p`, `&x`: the place they lead to (a range-for's element is `*__begin`).
        if (const auto *u = llvm::dyn_cast<UnaryOperator>(e);
            u && (u->getOpcode() == UO_Deref || u->getOpcode() == UO_AddrOf)) {
          e = strip(u->getSubExpr());
          continue;
        }
        // A local that refers into the object: a guard or view made from it, a reference or pointer to one of its
        // places, a range-for's element, iterator and range (`for (auto &s : slots_) s.bind(t)`).
        if (const auto *dre = llvm::dyn_cast<DeclRefExpr>(e)) {
          const auto *vd = llvm::dyn_cast<VarDecl>(dre->getDecl());
          if (!vd || !vd->isLocalVarDecl() || !vd->getInit() || ++locals > 4)
            return false;
          const QualType t = vd->getType();
          if (!t->isReferenceType() && !t->isPointerType() && !facts->carrier(t))
            return false;
          e = strip(vd->getInit());
          continue;
        }
        const Expr *obj = nullptr;
        const CXXMethodDecl *md = nullptr;
        if (const auto *oc = llvm::dyn_cast<CXXOperatorCallExpr>(e); oc && oc->getNumArgs() > 0) {
          md = llvm::dyn_cast_or_null<CXXMethodDecl>(oc->getDirectCallee());
          obj = oc->getArg(0);
        } else if (const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(e)) {
          md = mc->getMethodDecl();
          obj = mc->getImplicitObjectArgument();
        }
        // Through a pointer only the object's own `this` is followed (`borrow_mut()` in a member of the cell).
        if (!md || !obj || (obj->getType()->isPointerType() && !llvm::isa<CXXThisExpr>(strip(obj))))
          return false;
        const QualType rt = md->getReturnType();
        // A reference into the object; a pointer into it (a guard's `operator->`, an array's `begin()`); or a
        // borrowing value it hands out (`lock()`, an iterator).
        const bool arrow = rt->isPointerType();
        const bool lent = !rt->isReferenceType() && !rt->isPointerType() && rt->isRecordType() && facts->carrier(rt) &&
                          (static_cast<int>(facts->memberResult(md)) & static_cast<int>(Facts::ResultFrom::object));
        // A pointer or lent value reaches what it borrows (the mutex the object lent a guard), not only itself.
        const Facts::ResultFrom from = facts->memberResult(md);
        // As memberElement: memory the object borrows (an iterator's element, a view's) is kept by it as well.
        if ((!rt->isReferenceType() && !arrow && !lent) || from == Facts::ResultFrom::nothing)
          return false;
        e = strip(obj);
      }
      return false;
    }
    // An element a member's accessor hands out (`storage_[i].x`, `slots_.at(i)`): an owner's element is the
    // object's own memory, a view's element memory the object borrows. Either way the object keeps what is stored
    // there, as Rust's `self.storage[i] = x` requires `x` to outlive the object's lifetime parameter.
    // So is the place behind a guard the object lends by value (`*slot_.borrow_mut() = x`, `box_.lock()->slot = x`),
    // as Rust's `*self.slot.borrow_mut() = x` needs `x` to outlive the object's lifetime parameter.
    bool memberElement(const Expr *e, int depth = 0) const {
      e = strip(e);
      while (const auto *me = llvm::dyn_cast<MemberExpr>(e)) {
        if (me->isArrow()) {
          // Only a class's `operator->` (a guard's): a raw pointer's target is not the object's.
          const auto *oc = llvm::dyn_cast<CXXOperatorCallExpr>(strip(me->getBase()));
          if (!oc || oc->getOperator() != OO_Arrow)
            return false;
          e = oc;
          break;
        }
        e = strip(me->getBase());
      }
      // A part of a local that refers to one of the object's places (`auto &s = slots_[i]; s.fn = f`).
      if (llvm::isa<DeclRefExpr>(e))
        return depth < 8 && localPlace(e, depth + 1);
      const Expr *obj = nullptr;
      const CXXMethodDecl *md = nullptr;
      bool arrow = false;
      if (const auto *oc = llvm::dyn_cast<CXXOperatorCallExpr>(e); oc && oc->getNumArgs() > 0) {
        md = llvm::dyn_cast_or_null<CXXMethodDecl>(oc->getDirectCallee());
        obj = oc->getArg(0);
        arrow = oc->getOperator() == OO_Arrow;
      } else if (const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(e)) {
        md = mc->getMethodDecl();
        obj = mc->getImplicitObjectArgument();
      }
      if (!md || !obj || depth > 8 || obj->getType()->isPointerType() ||
          !(md->getReturnType()->isReferenceType() || (arrow && md->getReturnType()->isPointerType())) ||
          facts->memberResult(md) == Facts::ResultFrom::nothing)
        return false;
      return rootIs(obj) || memberElement(obj, depth + 1) || (depth < 8 && memberHandle(obj)) ||
             (depth < 8 && handleLocal(obj));
    }
    // A local holding a borrowing value an accessor of the object gave (`auto it = slots_.begin(); it->fn = f`), as
    // Rust's `let e = self.slots.iter_mut().next().unwrap(); e.fn = f` lends `e` from `self.slots`.
    bool handleLocal(const Expr *e) const {
      const auto *dre = llvm::dyn_cast<DeclRefExpr>(strip(e));
      const auto *vd = dre ? llvm::dyn_cast<VarDecl>(dre->getDecl()) : nullptr;
      if (!vd || !vd->isLocalVarDecl() || !vd->getInit() || vd->getType()->isReferenceType() ||
          vd->getType()->isPointerType())
        return false;
      return memberHandle(vd->getInit());
    }
    // A borrowing value an accessor of the object hands out (`map_.try_at(k)`, a `result<T &>`): a handle on one of
    // its places.
    bool memberHandle(const Expr *e) const {
      e = strip(e);
      const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(e);
      const CXXMethodDecl *md = mc ? mc->getMethodDecl() : nullptr;
      if (!md)
        return false;
      const Expr *obj = mc->getImplicitObjectArgument();
      const QualType rt = md->getReturnType();
      if (!obj || obj->getType()->isPointerType() || rt->isReferenceType() || rt->isPointerType() ||
          !rt->isRecordType() || !facts->carrier(rt) ||
          !(static_cast<int>(facts->memberResult(md)) & static_cast<int>(Facts::ResultFrom::object)))
        return false;
      return rootIs(obj) || memberElement(obj);
    }
    // A place reached through a local: a reference bound to one of the object's places (`auto &s = slots_[i]`), or
    // a handle an accessor gave, dereferenced (`if (auto x = map_.try_at(k)) *x = v`), as Rust's
    // `if let Some(x) = self.map.get_mut(k) { *x = v }` needs `v` to outlive the object's lifetime parameter.
    bool localPlace(const Expr *e, int depth = 0) const {
      e = strip(e);
      bool deref = false;
      if (const auto *u = llvm::dyn_cast<UnaryOperator>(e); u && u->getOpcode() == UO_Deref) {
        e = strip(u->getSubExpr());
        deref = true;
      } else if (const auto *oc = llvm::dyn_cast<CXXOperatorCallExpr>(e);
                 oc && oc->getOperator() == OO_Star && oc->getNumArgs() == 1) {
        e = strip(oc->getArg(0));
        deref = true;
      }
      const auto *dre = llvm::dyn_cast<DeclRefExpr>(e);
      const auto *vd = dre ? llvm::dyn_cast<VarDecl>(dre->getDecl()) : nullptr;
      if (!vd || !vd->isLocalVarDecl() || !vd->getInit())
        return false;
      const QualType t = vd->getType();
      if (t->isPointerType())
        return false; // raw pointers: what they reach is not the object's, as with a raw member
      // A range-for's element: a place of its range when the range is one of the object's (an element of an owner
      // or of a view the object holds), never of a raw pointer's target.
      if (auto r = ranges.find(vd); r != ranges.end())
        return !deref && t->isReferenceType() && depth < 8 && rangePlace(r->second, depth + 1);
      if (t->isReferenceType())
        return !deref && depth < 8 && rangePlace(vd->getInit(), depth + 1);
      return deref && memberHandle(vd->getInit());
    }
    // One of the object's places, or a range whose elements are: a member (`eps_`, `slots_[i]`), an element an
    // accessor hands out, or a local referring to one.
    bool rangePlace(const Expr *range, int depth) const {
      range = strip(range);
      if (range->getType()->isPointerType())
        return false;
      return rootIs(range) || memberElement(range, depth) || localPlace(range, depth);
    }
    // The object's own memory: its members, and what an owned pointer member points to (a Vec's buffer).
    bool ownPlace(const Expr *e) const {
      e = strip(e);
      if (const auto *co = choiceBelow(e)) // `(c ? a_ : b_) = x`
        return ownPlace(co->getTrueExpr()) || ownPlace(co->getFalseExpr());
      if (memberElement(e) || localPlace(e))
        return true;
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
        return f && rootIs(me) && facts->ownedField(f);
      }
      return rootIs(e);
    }
    // A link of a pinned-link class (RELOCO_PIN_LINK): it unlinks itself as it goes, and what it links does too, so
    // the store keeps no borrow (Rust's intrusive list nodes under Pin and Drop). Only its raw links: any other member
    // (a bound callable, an `Option<&T>`) keeps what is stored in it as any object does.
    static bool pinLinkPlace(const Expr *e) {
      const auto *me = llvm::dyn_cast<MemberExpr>(e->IgnoreParenImpCasts());
      const auto *f = me ? llvm::dyn_cast<FieldDecl>(me->getMemberDecl()) : nullptr;
      return f && Facts::rawPointerType(f->getType()) && Facts::pinLink(llvm::dyn_cast<CXXRecordDecl>(f->getParent()));
    }
    // A raw pointer to a pinned link or into one (`&(n.*hook)`, an intrusive container's link to its node's hook):
    // it unlinks itself as it goes, so the store keeps no borrow of it.
    static bool pinLinkAddress(const Expr *e) {
      if (!e->getType()->isPointerType())
        return false;
      if (Facts::pinLinked(e->getType()))
        return true;
      e = e->IgnoreParenCasts();
      const auto *u = llvm::dyn_cast<UnaryOperator>(e);
      if (!u || u->getOpcode() != UO_AddrOf)
        return false;
      for (const Expr *at = u->getSubExpr()->IgnoreParens();;) {
        if (Facts::pinLinked(at->getType()))
          return true;
        if (const auto *me = llvm::dyn_cast<MemberExpr>(at))
          at = me->getBase()->IgnoreParenImpCasts();
        else if (const auto *pm = llvm::dyn_cast<BinaryOperator>(at); pm && pm->isPtrMemOp())
          at = pm->getLHS()->IgnoreParenImpCasts();
        else
          return false;
        if (at->getType()->isPointerType() && Facts::pinLinked(at->getType()))
          return true;
      }
    }
    // An argument that is a raw pointer to a pinned link, or a raw-pointer wrapper (`value_ptr`) built from one.
    static bool pinLinkArgument(const Expr *a) {
      for (int hops = 0; hops < 6; ++hops) {
        a = a->IgnoreParenImpCasts();
        if (const auto *m = llvm::dyn_cast<MaterializeTemporaryExpr>(a))
          a = m->getSubExpr();
        else if (const auto *bt = llvm::dyn_cast<CXXBindTemporaryExpr>(a))
          a = bt->getSubExpr();
        else if (const auto *ce = llvm::dyn_cast<CXXConstructExpr>(a);
                 ce && ce->getNumArgs() == 1 && !ce->getConstructor()->isCopyOrMoveConstructor() &&
                 Facts::rawPointerType(ce->getType()) && !ce->getType()->isPointerType())
          a = ce->getArg(0);
        else
          break;
      }
      return pinLinkAddress(a);
    }
    bool VisitBinaryOperator(BinaryOperator *b) {
      found |= b->getOpcode() == BO_Assign && ownPlace(b->getLHS()) && facts->carrier(b->getLHS()->getType()) &&
               !(o->skipRawStores && Facts::rawPointerType(b->getLHS()->getType())) && !pinLinkPlace(b->getLHS()) &&
               !pinLinkArgument(b->getRHS()) &&
               facts->flowsFrom(b->getRHS(), *o);
      return !found;
    }
    bool VisitCXXOperatorCallExpr(CXXOperatorCallExpr *c) {
      if (c->getOperator() != OO_Equal || c->getNumArgs() != 2 || !ownPlace(c->getArg(0)) ||
          !facts->carrier(c->getArg(0)->getType()) ||
          (o->skipRawStores && Facts::rawPointerType(c->getArg(0)->getType())) || pinLinkPlace(c->getArg(0)) ||
          pinLinkArgument(c->getArg(1)))
        return true;
      // A copy or move assignment copies the value, as a copy constructor does; another assignment operator
      // stores what its own body stores.
      const auto *md = llvm::dyn_cast_or_null<CXXMethodDecl>(c->getDirectCallee());
      if (!o->throughCopies && md &&
          (md->isCopyAssignmentOperator() || md->isMoveAssignmentOperator() || !facts->storesParam(md, 0, true))) {
        // Unless the value assigned is a borrow built from the parameter itself (`slot = x` converting `x` to an
        // `optional<T &>` that refers to it): then the copy carries that borrow into the object.
        found |= builtFromItself(c->getArg(1));
        return !found;
      }
      found |= facts->flowsFrom(c->getArg(1), *o);
      return !found;
    }
    // A temporary of a borrowing class whose constructor keeps the origin itself (`optional<T &>(x)`).
    bool builtFromItself(const Expr *e) const {
      e = e->IgnoreImplicit();
      if (const auto *fc = llvm::dyn_cast<CXXFunctionalCastExpr>(e))
        e = fc->getSubExpr()->IgnoreImplicit();
      const auto *ce = llvm::dyn_cast<CXXConstructExpr>(e);
      if (!ce || ce->getConstructor()->isCopyOrMoveConstructor() || !facts->carrier(ce->getType()))
        return false;
      const CXXConstructorDecl *ctor = ce->getConstructor();
      for (unsigned k = 0; k < ce->getNumArgs() && k < ctor->getNumParams(); ++k)
        if (ctor->getParamDecl(k)->getType()->isReferenceType() && facts->storesParam(ctor, k, true) &&
            facts->flowsFrom(ce->getArg(k), *o))
          return true;
      return false;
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
      else if (!llvm::isa<MemberExpr>(at) || !at->getType()->isArrayType())
        return true; // otherwise only a byte-array member, decayed: `new (storage_) T(...)`, as inplace_function
      found |= rootIs(at) && facts->carrier(n->getAllocatedType()) && facts->flowsFrom(n->getInitializer(), *o);
      return !found;
    }
    // The object's own buffer, as a pointer: `static_cast<T *>(data_) + n`, directly or through a local so made.
    bool ownBuffer(const Expr *e, int hops = 0) const {
      for (;;) {
        e = e->IgnoreParenCasts();
        if (const auto *b = llvm::dyn_cast<BinaryOperator>(e); b && b->isAdditiveOp()) {
          e = b->getLHS()->getType()->isPointerType() ? b->getLHS() : b->getRHS();
          continue;
        }
        if (const auto *u = llvm::dyn_cast<UnaryOperator>(e); u && u->getOpcode() == UO_AddrOf) {
          return ownPlace(u->getSubExpr());
        }
        if (const auto *dre = llvm::dyn_cast<DeclRefExpr>(e)) {
          const auto *vd = llvm::dyn_cast<VarDecl>(dre->getDecl());
          if (!vd || !vd->isLocalVarDecl() || !vd->getInit() || hops > 2)
            return false;
          return ownBuffer(vd->getInit(), hops + 1);
        }
        const auto *me = llvm::dyn_cast<MemberExpr>(e);
        const auto *f = me ? llvm::dyn_cast<FieldDecl>(me->getMemberDecl()) : nullptr;
        return f && f->getType()->isPointerType() && rootIs(me) && facts->ownedField(f);
      }
    }
    // A helper that constructs in the object's own buffer from the origin: `try_construct(alloc, ptr, args...)`.
    // A call that stores argument i into what argument j refers to, where j is the object itself
    // (`ev.reactor_->wait_event(ev, *this)`), or the place `into` (`keep(make, holder)`): it keeps argument i. The
    // callee's written capture_by(j) is its signature, as a Rust signature binds the caller.
    void intoThisArgument(const FunctionDecl *fd, llvm::ArrayRef<const Expr *> args) {
      if (!fd)
        return;
      const unsigned n = std::min<unsigned>(args.size(), fd->getNumParams());
      for (unsigned j = 0; j < n && !found; ++j) {
        const QualType jt = fd->getParamDecl(j)->getType();
        // `const_cast<waiter &>(*this)` in a const member (state behind the lock): still the object.
        const Expr *arg = strip(args[j]);
        if (const auto *cc = llvm::dyn_cast<CXXConstCastExpr>(arg))
          arg = cc->getSubExpr();
        // A const one included: interior mutability stores through it (Rust's `Cell::set(&self, v)`).
        if (!jt->isReferenceType() || !atThis(arg))
          continue;
        for (unsigned i = 0; i < n && !found; ++i) {
          if (i == j)
            continue;
          const bool byValue = !fd->getParamDecl(i)->getType()->isReferenceType();
          found = (facts->storesParamInto(fd, i, j, !o->throughCopies && !byValue) ||
                   (!byValue && !Facts::pinLinked(fd->getParamDecl(i)->getType()) &&
                    Facts::paramCapturedByParam(fd, i, j))) &&
                  facts->flowsFrom(args[i], *o);
        }
      }
    }
    // A call through a function pointer whose declarator marks argument i lifetime_capture_by(j), j the object or
    // the place `into` (a vtable's `setup(ctx, src, handler)`): its declared signature is all there is, as a Rust
    // `fn(&mut Src<'a>, Handler<'a>)` pointer's.
    void intoThisThroughPointer(const CallExpr *c) {
      const llvm::SmallVector<const ParmVarDecl *, 8> ps = Facts::indirectParams(c);
      const unsigned n = std::min<unsigned>(c->getNumArgs(), ps.size());
      for (unsigned j = 0; j < n && !found; ++j) {
        if (!ps[j] || !ps[j]->getType()->isReferenceType() || !atThis(c->getArg(j)))
          continue;
        for (unsigned i = 0; i < n && !found; ++i)
          found = i != j && Facts::declaratorCapturedByParam(ps, i, j) && facts->flowsFrom(c->getArg(i), *o);
      }
    }
    // The object lent onward by a call on it (`add_functions(sh)` with `add_functions` lending `*this` to what `sh`
    // refers to): what `into` refers to keeps the object, as Rust's `self.lend_to(holder)` with
    // `fn lend_to(&'a self, holder: &mut H<'a>)` does.
    void objectLentInto(const CXXMemberCallExpr *mc) {
      const CXXMethodDecl *md = mc->getMethodDecl();
      const Expr *obj = mc->getImplicitObjectArgument();
      if (!into || !o->anyThis || !md || !obj || (!llvm::isa<CXXThisExpr>(strip(obj)) && !rootedAtThis(obj)))
        return; // (atThis looks for `into` here, not the object)
      const unsigned n = std::min<unsigned>(mc->getNumArgs(), md->getNumParams());
      for (unsigned j = 0; j < n && !found; ++j)
        found = rootedAtParam(mc->getArg(j), into) &&
                (Facts::thisCapturedByParam(md, j) || facts->storesThisInto(md, j, !o->throughCopies));
    }
    bool VisitCallExpr(CallExpr *c) {
      if (const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(c)) {
        objectLentInto(mc);
        if (found)
          return false;
        intoThisArgument(mc->getMethodDecl(), {mc->getArgs(), mc->getNumArgs()});
      }
      if (llvm::isa<CXXMemberCallExpr>(c) || llvm::isa<CXXOperatorCallExpr>(c))
        return !found;
      const FunctionDecl *fd = c->getDirectCallee();
      if (!fd) {
        intoThisThroughPointer(c);
        return !found;
      }
      intoThisArgument(fd, {c->getArgs(), c->getNumArgs()});
      if (found)
        return false;
      const unsigned n = std::min<unsigned>(c->getNumArgs(), fd->getNumParams());
      for (unsigned k = 0; k < n && !found; ++k) {
        if (!fd->getParamDecl(k)->getType()->isPointerType() || !ownBuffer(c->getArg(k)))
          continue;
        for (unsigned j = 0; j < n && !found; ++j) {
          const bool byValue = !fd->getParamDecl(j)->getType()->isReferenceType();
          found = j != k && facts->constructsThrough(fd, j, k, !o->throughCopies && !byValue) &&
                  facts->flowsFrom(c->getArg(j), *o);
        }
      }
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
          // The callee's written capture_by(this) is its signature: it binds this caller whatever its body shows
          // (a store into a raw pointer member keeps no derivable borrow), as a Rust signature does. A pointer to a
          // pinned link keeps none (it unlinks itself).
          if (pinLinkArgument(c->getArg(i)))
            continue;
          found = (facts->storesParam(md, i, !o->throughCopies && !byValue, o->skipRawStores) ||
                   (!byValue && !Facts::pinLinked(md->getParamDecl(i)->getType()) &&
                    Facts::paramCapturedByThis(md, i))) &&
                  facts->flowsFrom(c->getArg(i), *o);
        }
      return !found;
    }
  } v;
  v.facts = this;
  v.o = &o;
  v.into = into;
  v.statics = statics;
  v.TraverseStmt(const_cast<Stmt *>(body));
  return v.found;
}

bool Facts::constructsThrough(const FunctionDecl *fd, unsigned j, unsigned k, bool itself) {
  if (!fd || j >= fd->getNumParams() || k >= fd->getNumParams() || !carrier(fd->getParamDecl(j)->getType()))
    return false;
  const FunctionDecl *def = definitionOf(fd);
  if (!def)
    return false;
  const auto key = std::make_pair(def, (j * 64 + k) * 2 + (itself ? 1 : 0));
  if (auto known = recall(constructs_, key))
    return *known;
  if (depth_ > maxDepth)
    return cutoff(false);
  const unsigned before = enter(constructs_, key, false);
  ++depth_;
  struct V : RecursiveASTVisitor<V> {
    Facts *facts;
    const ParmVarDecl *dst;
    Origin o;
    bool found = false;
    bool TraverseLambdaExpr(LambdaExpr *) { return true; }
    bool atDst(const Expr *e) const {
      const auto *dre = llvm::dyn_cast<DeclRefExpr>(e->IgnoreParenCasts());
      return dre && dre->getDecl() == dst;
    }
    bool VisitCXXNewExpr(CXXNewExpr *n) {
      found |= n->getNumPlacementArgs() == 1 && n->getInitializer() && atDst(n->getPlacementArg(0)) &&
               facts->carrier(n->getAllocatedType()) && facts->flowsFrom(n->getInitializer(), o);
      return !found;
    }
    // Passed on to another such helper, the storage and the value with it.
    bool VisitCallExpr(CallExpr *c) {
      const FunctionDecl *callee = c->getDirectCallee();
      if (!callee || llvm::isa<CXXMemberCallExpr>(c) || llvm::isa<CXXOperatorCallExpr>(c))
        return true;
      const unsigned n = std::min<unsigned>(c->getNumArgs(), callee->getNumParams());
      for (unsigned k = 0; k < n && !found; ++k) {
        if (!atDst(c->getArg(k)))
          continue;
        for (unsigned j = 0; j < n && !found; ++j)
          found =
              j != k && facts->constructsThrough(callee, j, k, !o.throughCopies) && facts->flowsFrom(c->getArg(j), o);
      }
      return !found;
    }
  } v;
  v.facts = this;
  v.dst = def->getParamDecl(k);
  v.o.param = def->getParamDecl(j);
  v.o.throughCopies = !itself;
  v.TraverseStmt(def->getBody());
  --depth_;
  return settle(constructs_, key, v.found, before);
}

// A raw pointer, or a class wrapping one whose dereference is unsafe (`value_ptr`, Rust's `*const T`).
bool Facts::rawPointerType(QualType t) {
  t = t.getNonReferenceType();
  if (t->isPointerType())
    return true;
  const auto *rd = t->getAsCXXRecordDecl();
  if (!rd || !rd->hasDefinition())
    return false;
  if (const auto *ct = llvm::dyn_cast<ClassTemplateSpecializationDecl>(rd)) {
    // The template's definition: a forward declaration seen first (`template <class T> class value_ptr;`) has no
    // members, and would make the answer depend on what the translation unit included first.
    rd = ct->getSpecializedTemplate()->getTemplatedDecl();
    if (const CXXRecordDecl *def = rd->getDefinition())
      rd = def;
  }
  bool deref = false;
  for (const auto *d : rd->decls()) {
    const auto *fd = d->getAsFunction();
    if (!fd || !fd->isOverloadedOperator())
      continue;
    const auto op = fd->getOverloadedOperator();
    if (op != OO_Star && op != OO_Arrow)
      continue;
    if (!unsafeMark(fd) && !(llvm::isa<FunctionTemplateDecl>(d) && unsafeMark(d)))
      return false;
    deref = true;
  }
  return deref;
}

bool Facts::paramReachesStatic(const FunctionDecl *fd, unsigned i) {
  if (!fd || i >= fd->getNumParams() || !carrier(fd->getParamDecl(i)->getType()))
    return false;
  const FunctionDecl *def = definitionOf(fd);
  if (!def || !def->getBody() || i >= def->getNumParams())
    return false;
  if (auto known = reachesStatic_.find({def, i}); known != reachesStatic_.end())
    return known->second;
  reachesStatic_[{def, i}] = false; // while scanning: a call back into fd adds nothing
  struct V : RecursiveASTVisitor<V> {
    Facts *facts = nullptr;
    const ParmVarDecl *param = nullptr;
    bool found = false;
    void arg(const FunctionDecl *callee, unsigned j, const Expr *a) {
      if (found || !callee || j >= callee->getNumParams() || !facts->requiresStatic(callee, j))
        return;
      // As the MIR does: a reference parameter declared so keeps the reference itself; a forwarding or by-value one
      // is decay-copied, keeping only what the argument's value carries (`keep(r.key)` with `T &&` takes a number).
      const FunctionDecl *declared =
          callee->getTemplateInstantiationPattern() ? callee->getTemplateInstantiationPattern() : callee;
      const bool itself = !callee->isInStdNamespace() && j < declared->getNumParams() &&
                          declared->getParamDecl(j)->getType()->isLValueReferenceType();
      if (!itself && !facts->carrier(a->getType().getNonReferenceType()))
        return;
      Origin o;
      o.param = param;
      found = facts->flowsFrom(a, o);
    }
    bool VisitCallExpr(CallExpr *c) {
      const FunctionDecl *callee = c->getDirectCallee();
      const unsigned skip = llvm::isa<CXXOperatorCallExpr>(c) && llvm::isa_and_nonnull<CXXMethodDecl>(callee) ? 1U : 0U;
      for (unsigned k = skip; k < c->getNumArgs(); ++k)
        arg(callee, k - skip, c->getArg(k));
      return !found;
    }
    bool VisitCXXConstructExpr(CXXConstructExpr *c) {
      for (unsigned k = 0; k < c->getNumArgs(); ++k)
        arg(c->getConstructor(), k, c->getArg(k));
      return !found;
    }
  } v;
  v.facts = this;
  v.param = def->getParamDecl(i);
  v.TraverseStmt(def->getBody());
  // Kept in a static (`last = std::cref(v)`, `registry.add(v)` on a global): Rust's `v: &'static T`. A raw pointer
  // kept there too: it keeps a borrow that must not dangle. A C contract that keeps it valid for less than the
  // program (a debugger's image list) detaches the lifetime by name (reloco::mem::unbound, in unsafe code).
  if (!v.found) {
    Origin o;
    o.param = def->getParamDecl(i);
    v.found = storesInto(def->getBody(), o, depth_, nullptr, /*statics=*/true);
  }
  reachesStatic_[{def, i}] = v.found;
  return v.found;
}

// A by-value, rvalue or forwarding parameter (`Args &&...`, which builds an element whatever it binds) whose type is
// one of the class template's own type arguments (its element type).
bool Facts::elementArgument(const CXXMethodDecl *md, unsigned i) {
  const QualType t = md->getParamDecl(i)->getType();
  bool forwarding = false;
  if (const FunctionDecl *pattern = md->getTemplateInstantiationPattern(); pattern && pattern->getNumParams() > 0) {
    // The declared type; past a pack's expansion, the pack's own (`Args &&...`).
    QualType declared;
    for (unsigned k = 0; k < pattern->getNumParams() && declared.isNull(); ++k)
      if (pattern->getParamDecl(k)->isParameterPack())
        declared = pattern->getParamDecl(i >= k ? k : i)->getType();
    if (declared.isNull() && i < pattern->getNumParams())
      declared = pattern->getParamDecl(i)->getType();
    if (const auto *pe = declared.isNull() ? nullptr : declared->getAs<PackExpansionType>())
      declared = pe->getPattern();
    if (const auto *rr = declared.isNull() ? nullptr : declared->getAs<RValueReferenceType>()) {
      QualType pointee = rr->getPointeeTypeAsWritten();
      if (const auto *pe = pointee->getAs<PackExpansionType>())
        pointee = pe->getPattern();
      forwarding = !pointee.hasQualifiers() && pointee->getAs<TemplateTypeParmType>() != nullptr;
    }
    // Written without a template parameter (`read(span<u8> out)` in a `ring<Buffer>` whose Buffer is that span): the
    // same type only by chance, with lifetimes of its own, as in Rust. The body decides.
    if (!declared.isNull() && !declared->isDependentType())
      return false;
  }
  if (t->isLValueReferenceType() && !forwarding)
    return false; // `const T &` may only be read, a `T &` written (Rust's `&T`, `&mut T`): the body decides
  const auto *spec = llvm::dyn_cast<ClassTemplateSpecializationDecl>(md->getParent());
  if (!spec)
    return false;
  const QualType bare = t.getNonReferenceType().getCanonicalType().getUnqualifiedType();
  for (const TemplateArgument &a : spec->getTemplateArgs().asArray())
    if (a.getKind() == TemplateArgument::Type && a.getAsType().getCanonicalType().getUnqualifiedType() == bare)
      return true;
  return false;
}

bool Facts::storesParam(const FunctionDecl *fd, unsigned i, bool itself, bool safeOnly) {
  // A constructor inherited from a base (`using std::variant<Ts...>::variant;`) keeps what the base's does: the
  // derived object is built by it.
  if (const auto *c = llvm::dyn_cast_or_null<CXXConstructorDecl>(fd); c && c->isInheritingConstructor())
    if (const CXXConstructorDecl *base = c->getInheritedConstructor().getConstructor();
        base && i < base->getNumParams())
      return storesParam(base, i, itself, safeOnly);
  const auto *md = llvm::dyn_cast_or_null<CXXMethodDecl>(fd);
  if (!md || md->isStatic() || i >= fd->getNumParams() || !carrier(fd->getParamDecl(i)->getType()))
    return false;
  // A pinned link's own written capture_by (a generic intrusive container's) gives way to what the body stores: its
  // raw links to it keep no borrow (it unlinks itself), what it keeps as a safe borrow still does.
  const bool pinned = pinLinked(fd->getParamDecl(i)->getType());
  if (auto stated = stdStoresParam(fd, i, itself))
    return *stated;
  // A shared owner built or assigned from another one co-owns what it shares; it does not borrow the other.
  if (itself && sharedOwner(md->getParent()))
    if (const CXXRecordDecl *from = fd->getParamDecl(i)->getType().getNonReferenceType()->getAsCXXRecordDecl();
        from && sharedOwner(from))
      return false;
  if (md->getParent()->isLambda())
    return false;
  // A phantom borrow keeps what its constructor is given by reference, though it stores nothing: that is its
  // declaration, as PhantomData<&'a T> is a borrow by type alone.
  if (llvm::isa<CXXConstructorDecl>(fd) && phantomBorrow(md->getParent()))
    return fd->getParamDecl(i)->getType()->isReferenceType();
  if (honorHints && !pinned &&
      (paramCapturedByThis(fd, i) || (llvm::isa<CXXConstructorDecl>(fd) && paramBound(fd, i))))
    return true;
  // Declared RELOCO_KEEPS_BORROWS: the object keeps what the argument borrows (handed to a thread the object waits
  // for, as a scope's). A declaration that adds a borrow can only make the analysis stricter.
  if (!itself)
    for (const FunctionDecl *f : {fd, static_cast<const FunctionDecl *>(fd->getTemplateInstantiationPattern())})
      if (f && i < f->getNumParams())
        for (const auto *a : f->getParamDecl(i)->specific_attrs<AnnotateAttr>())
          if (a->getAnnotation() == "reloco_keeps_borrows")
            return true;
  // An argument of the class's own element type, taken by value or as an rvalue by a member that may change the
  // object (`vector<T>::try_insert_at(i, T &&)`), is kept by it: the T it carries is the object's T, as Rust's
  // `fn insert(&mut self, i: usize, e: T)` ties e's lifetimes to Self's. The body may hide the store (built off to
  // the side, placed by a type-erased callback in unsafe code); the type does not.
  // Only an element that carries a borrow keeps one: Rust's `insert(v: T)` ties no lifetime for a `T` without any,
  // and a raw pointer carries none (`AtomicPtr::store`, `Vec<*mut T>::push`).
  if (const QualType et = fd->getParamDecl(i)->getType().getNonReferenceType();
      !itself && !pinned && !md->isConst() && !llvm::isa<CXXConstructorDecl>(fd) && elementArgument(md, i) &&
      !et->isPointerType() && carrier(et))
    return true;
  const FunctionDecl *def = definitionOf(fd);
  // Its hints are its signature, as an extern declaration's are in Rust: a method keeps only what it declares (an
  // elided lifetime of `&mut self, p: &T` ties p to nothing), and reloco-annotation holds the body to it where it is
  // seen, a pure virtual's overrides included. A constructor without hints is `fn new(p: &T) -> S<'_>`: elision ties
  // the object to what it is given, except to a pinned link, which unlinks itself (`p: Pin<&Node>`).
  if (!def)
    return paramCapturedByThis(fd, i) || (llvm::isa<CXXConstructorDecl>(fd) && !hinted(fd) && !pinned);
  // Keys apart from storesParamInto's and storesThisInto's (top bits): bit 29 for safeOnly.
  const auto key = std::make_pair(def, (safeOnly ? 0x20000000u : 0u) | (i * 2 + (itself ? 1 : 0)));
  if (auto known = recall(stores_, key))
    return *known;
  if (depth_ > maxDepth)
    return cutoff(false);
  const unsigned before = enter(stores_, key, false);
  ++depth_;
  Origin o;
  o.param = def->getParamDecl(i);
  o.throughCopies = !itself;
  o.skipRawStores = safeOnly;
  bool result = codeStoresInto(def, o);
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
      // A pointer handed to a base constructor (`base_t(storage.data(), n)` of an outline vector over a borrowed
      // span): the base keeps it, whether or not the base's own code also frees such pointers for other derived
      // classes (a heap vector's engine).
      if (!result && init->isBaseInitializer())
        if (const auto *ce = llvm::dyn_cast<CXXConstructExpr>(strip(init->getInit())))
          for (unsigned k = 0; k < ce->getNumArgs() && k < ce->getConstructor()->getNumParams() && !result; ++k)
            result = ce->getConstructor()->getParamDecl(k)->getType().getNonReferenceType()->isPointerType() &&
                     !ce->getArg(k)->getType()->isNullPtrType() && flowsFrom(ce->getArg(k), o);
    }
  --depth_;
  return settle(stores_, key, result, before);
}

bool Facts::storesParamInto(const FunctionDecl *fd, unsigned i, unsigned j, bool itself) {
  if (!fd || i == j || i >= fd->getNumParams() || j >= fd->getNumParams() || !carrier(fd->getParamDecl(i)->getType()))
    return false;
  const bool pinned = pinLinked(fd->getParamDecl(i)->getType()); // see storesParam
  const QualType into = fd->getParamDecl(j)->getType();
  if (!into->isReferenceType() && !into->isPointerType())
    return false;
  // What cannot hold a borrow keeps none, whatever a generic declaration allows (Rust: `v: &mut T` with an owned
  // `T: DeserializeOwned` takes nothing from `e: Event<'de>`).
  if (const QualType held = into->getPointeeType(); !held->isVoidType() && !held->isDependentType() && !carrier(held))
    return false;
  // Through a const view only interior mutability stores (Rust's `Cell::set(&self, v)` keeps `v` in what `&self`
  // refers to): the body tells.
  if (honorHints && !pinned && paramCapturedByParam(fd, i, j))
    return true;
  const FunctionDecl *def = definitionOf(fd);
  if (!def) // its hints are its signature
    return paramCapturedByParam(fd, i, j);
  // Keys apart from storesParam's (which stay below 2^16): the top bit set.
  const auto key = std::make_pair(def, 0x80000000u | ((i * 64 + j) * 2 + (itself ? 1 : 0)));
  if (auto known = recall(stores_, key))
    return *known;
  if (depth_ > maxDepth)
    return cutoff(false);
  const unsigned before = enter(stores_, key, false);
  ++depth_;
  Origin o;
  o.param = def->getParamDecl(i);
  o.throughCopies = !itself;
  const bool result = codeStoresInto(def, o, def->getParamDecl(j));
  --depth_;
  return settle(stores_, key, result, before);
}

bool Facts::storesThisInto(const FunctionDecl *fd, unsigned j, bool itself) {
  const auto *md = llvm::dyn_cast_or_null<CXXMethodDecl>(fd);
  if (!md || !md->isInstance() || j >= fd->getNumParams())
    return false;
  const QualType into = fd->getParamDecl(j)->getType();
  if (!into->isReferenceType() && !into->isPointerType())
    return false; // through a const view, interior mutability may store: the body tells
  if (honorHints && thisCapturedByParam(fd, j))
    return true;
  const FunctionDecl *def = definitionOf(fd);
  if (!def)
    return thisCapturedByParam(fd, j);
  // Keys apart from storesParam's and storesParamInto's: the top two bits set.
  const auto key = std::make_pair(def, 0xC0000000u | (j * 2 + (itself ? 1 : 0)));
  if (auto known = recall(stores_, key))
    return *known;
  if (depth_ > maxDepth)
    return cutoff(false);
  const unsigned before = enter(stores_, key, false);
  ++depth_;
  Origin o;
  o.anyThis = true;
  o.throughCopies = !itself;
  o.skipRawStores = true;
  const bool result = codeStoresInto(def, o, def->getParamDecl(j));
  --depth_;
  return settle(stores_, key, result, before);
}

bool Facts::markedUnbound(const FunctionDecl *fd) {
  auto marked = [](const FunctionDecl *f) {
    for (const FunctionDecl *r : f->redecls())
      for (const auto *a : r->specific_attrs<AnnotateAttr>())
        if (a->getAnnotation() == "reloco_unbound")
          return true;
    return false;
  };
  if (!fd)
    return false;
  if (marked(fd))
    return true;
  const FunctionDecl *pattern = fd->getTemplateInstantiationPattern();
  return pattern && marked(pattern);
}

bool Facts::unboundResult(const FunctionDecl *fd) { return markedUnbound(fd) && inUnsafeTier(fd); }

bool Facts::paramFlows(const FunctionDecl *fd, unsigned i, bool itself) {
  if (!fd || i >= fd->getNumParams() || !carrier(fd->getParamDecl(i)->getType()))
    return false;
  if (unboundResult(fd)) // Rust's lifetime transmute: the caller vouches for what the result refers to
    return false;
  if (llvm::isa<CXXConstructorDecl>(fd))
    return storesParam(fd, i, itself);
  if (!carrier(fd->getReturnType()))
    return false;
  if (auto stated = stdParamFlows(fd, i, itself))
    return *stated;
  // An inner name claims only what the argument's referents carry, not the argument itself: whether that reaches the
  // result too, the body tells.
  if (honorHints && (paramBound(fd, i) || (itself ? namedParamOuter(fd, i) : namedParamFlows(fd, i))))
    return true;
  const FunctionDecl *def = definitionOf(fd);
  // A coroutine's frame keeps every parameter, as an async fn's future captures them: a reference parameter
  // refers to the argument itself, a value parameter carries what the argument carries.
  if (def && llvm::isa_and_nonnull<CoroutineBodyStmt>(def->getBody()))
    return !itself || fd->getParamDecl(i)->getType()->isReferenceType();
  // Its hints are its signature. A method's result borrows only what its declaration marks, and with no marks only
  // the object (Rust's elision with `&self`); reloco-annotation reports a body or an override whose result refers to
  // more. A free function has no such rule: Rust rejects the signature when several inputs could be meant, so
  // without a hint the result borrows them all.
  if (!def) {
    const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd);
    return hinted(fd) || (md && md->isInstance())
               ? paramBound(fd, i) || (itself ? namedParamOuter(fd, i) : namedParamFlows(fd, i))
               : true;
  }
  const auto key = std::make_pair(def, i * 2 + (itself ? 1 : 0));
  if (auto known = recall(flows_, key))
    return *known;
  if (depth_ > maxDepth)
    return cutoff(true);
  const unsigned before = enter(flows_, key, false); // recursion through itself adds nothing
  ++depth_;
  const bool found = returnsFrom(def, i, itself);
  --depth_;
  return settle(flows_, key, found, before);
}

bool Facts::returnsFrom(const FunctionDecl *def, unsigned i, bool itself) {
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
  return v.found;
}

const CXXRecordDecl *Facts::optionalClass(QualType t) {
  const CXXRecordDecl *rd = t.isNull() ? nullptr : t.getNonReferenceType()->getAsCXXRecordDecl();
  if (!rd || !rd->getDeclName().isIdentifier() || rd->getName() != "optional")
    return nullptr;
  for (const DeclContext *c = rd->getDeclContext(); c; c = c->getParent())
    if (const auto *ns = llvm::dyn_cast<NamespaceDecl>(c);
        ns && c->getRedeclContext()->getParent()->isTranslationUnit())
      return ns->getName() == "std" || ns->getName() == "reloco" ? rd : nullptr;
  return nullptr;
}

const CXXRecordDecl *Facts::optionalMoved(const Expr *e) {
  e = e->IgnoreParenImpCasts();
  if (const CXXRecordDecl *whole = optionalClass(e->getType()))
    return whole;
  if (const auto *star = llvm::dyn_cast<CXXOperatorCallExpr>(e); star && star->getNumArgs() == 1)
    return optionalClass(star->getArg(0)->IgnoreParenImpCasts()->getType());
  if (const auto *call = llvm::dyn_cast<CXXMemberCallExpr>(e))
    return optionalClass(call->getImplicitObjectArgument()->IgnoreParenImpCasts()->getType());
  return nullptr;
}

bool Facts::bodyFlows(const FunctionDecl *fd, unsigned i) {
  const FunctionDecl *def = definitionOf(fd);
  return def && def->getBody() && i < def->getNumParams() && carrier(fd->getReturnType()) &&
         (returnsFrom(def, i, true) || returnsFrom(def, i, false));
}

bool Facts::bodyFlowsFromObject(const CXXMethodDecl *md) {
  const CXXMethodDecl *key = md->getCanonicalDecl();
  const llvm::SaveAndRestore<const CXXMethodDecl *> judging(judged_, key);
  result_.forget(key);
  const bool found = memberResult(md) != ResultFrom::nothing;
  result_.forget(key); // for the callers of @p md its hints count
  return found;
}

// ---- levels: Rust's nested lifetimes ----
//
// A place's level is its depth below the origin (the parameter's own place is 0; the table a span parameter refers
// to is 1); a value's level is the depth of what it refers to (the span's value is 1, an element copied out of the
// table carries what sits at 2). Copying a value out of a place goes one level down; dereferencing a value at level
// l gives a place at depth l. Every rule errs shallow: a level is only ever deeper than the old answer where the
// code shows the copy.

namespace {
constexpr int unknownLevel = -100; // shallower than any real level: what cannot be told is taken as the origin
int addLevel(int a, int b) { return a == Facts::noLevel || b == Facts::noLevel ? Facts::noLevel : a + b; }
} // namespace

int Facts::levelOf(const Expr *e, const Origin &o, int depth) {
  if (!e)
    return noLevel;
  if (depth > 16)
    return unknownLevel;
  e = e->IgnoreParens();
  // Wrappers (full-expressions, temporaries, casts) only descend the tree: they do not count against the depth,
  // which bounds the hops through initializers and calls.
  if (const auto *fe = llvm::dyn_cast<FullExpr>(e))
    return levelOf(fe->getSubExpr(), o, depth);
  if (const auto *bt = llvm::dyn_cast<CXXBindTemporaryExpr>(e))
    return levelOf(bt->getSubExpr(), o, depth);
  if (const auto *se = llvm::dyn_cast<StmtExpr>(e))
    return levelOf(stmtExprValue(se), o, depth + 1);
  if (const auto *mt = llvm::dyn_cast<MaterializeTemporaryExpr>(e)) // a place holding the value
    return addLevel(levelOf(mt->getSubExpr(), o, depth), -1);
  if (const auto *ic = llvm::dyn_cast<ImplicitCastExpr>(e)) {
    if (ic->getCastKind() == CK_LValueToRValue) { // a copy of what the place holds
      // A pointer its class may own (a member, or an element of a member array, its tree's children) points at
      // the object's own memory: the copy refers to what the place's object does, as flows takes it.
      const Expr *read = ic->getSubExpr()->IgnoreParens();
      if (const auto *as = llvm::dyn_cast<ArraySubscriptExpr>(read))
        if (const auto *decay = llvm::dyn_cast<ImplicitCastExpr>(as->getBase()->IgnoreParens());
            decay && decay->getCastKind() == CK_ArrayToPointerDecay)
          read = decay->getSubExpr()->IgnoreParens();
      if (const auto *me = llvm::dyn_cast<MemberExpr>(read))
        if (const auto *fd = llvm::dyn_cast<FieldDecl>(me->getMemberDecl());
            fd && ic->getType()->isPointerType() &&
            (fd->getType()->isArrayType() || (fd->getType()->isPointerType() && mayOwnField(fd))))
          return levelOf(ic->getSubExpr(), o, depth);
      return addLevel(levelOf(ic->getSubExpr(), o, depth), 1);
    }
    return levelOf(ic->getSubExpr(), o, depth);
  }
  if (const auto *ce = llvm::dyn_cast<CastExpr>(e)) {
    // std::bit_cast reads the value and copies its bits (Rust's transmute_copy): the result carries what the value
    // does, never the place it was read from (`bit_cast<T *>(address)` borrows nothing).
    if (ce->getCastKind() == CK_LValueToRValueBitCast)
      return addLevel(levelOf(ce->getSubExpr(), o, depth), 1);
    return levelOf(ce->getSubExpr(), o, depth);
  }
  // What a pointer value read from a member refers to: the member's own place when its class may own it (an owned
  // pointer's target is the object's memory), else what the value refers to.
  auto behind = [&](const Expr *ptr) {
    const Expr *read = ptr->IgnoreParenImpCasts();
    if (const auto *me = llvm::dyn_cast<MemberExpr>(read))
      if (const auto *fd = llvm::dyn_cast<FieldDecl>(me->getMemberDecl());
          fd && fd->getType()->isPointerType() && mayOwnField(fd))
        return levelOf(me, o, depth + 1);
    return levelOf(ptr, o, depth + 1);
  };
  if (const auto *dre = llvm::dyn_cast<DeclRefExpr>(e)) {
    if ((o.param && dre->getDecl() == o.param) || (o.captured && dre->getDecl() == o.captured))
      return 0;
    const auto *vd = llvm::dyn_cast<VarDecl>(dre->getDecl());
    if (!vd || llvm::isa<ParmVarDecl>(vd) || !vd->hasLocalStorage())
      return noLevel;
    if (!vd->getType()->isReferenceType() && !carrier(vd->getType())) // see flows
      return noLevel;
    llvm::SmallVector<const Expr *, 4> values;
    localValues(this, vd, values);
    int best = noLevel;
    for (const Expr *v : values) {
      const int l = levelOf(v, o, depth + 1);
      // A reference names the place it was bound to; a variable holds a copy of its value, one level above
      // what that value refers to.
      best = std::min(best, vd->getType()->isReferenceType() || v->isGLValue() ? l : addLevel(l, -1));
    }
    return best;
  }
  if (llvm::isa<CXXThisExpr>(e))
    return o.anyThis || o.field ? 0 : noLevel;
  if (const auto *me = llvm::dyn_cast<MemberExpr>(e)) {
    const auto *fd = llvm::dyn_cast<FieldDecl>(me->getMemberDecl());
    // A reference member names what it refers to, which the object borrows: one level below the object.
    const int ref = fd && fd->getType()->isReferenceType() ? 1 : 0;
    const Expr *base = strip(me->getBase());
    if (llvm::isa<CXXThisExpr>(base)) {
      if (o.anyThis)
        return ref;
      if (o.field)
        return me->getMemberDecl() == o.field ? 0 : noLevel;
      return noLevel;
    }
    return addLevel(me->isArrow() ? behind(me->getBase()) : levelOf(me->getBase(), o, depth + 1), ref);
  }
  if (const auto *u = llvm::dyn_cast<UnaryOperator>(e))
    return u->getOpcode() == UO_Deref ? behind(u->getSubExpr()) : levelOf(u->getSubExpr(), o, depth + 1);
  if (const auto *as = llvm::dyn_cast<ArraySubscriptExpr>(e))
    return behind(as->getBase());
  if (const auto *bo = llvm::dyn_cast<BinaryOperator>(e)) {
    if (bo->getOpcode() == BO_Comma || bo->isAssignmentOp())
      return levelOf(bo->getRHS(), o, depth + 1);
    if (bo->isAdditiveOp())
      return std::min(levelOf(bo->getLHS(), o, depth + 1), levelOf(bo->getRHS(), o, depth + 1));
    return noLevel;
  }
  if (const auto *co = llvm::dyn_cast<AbstractConditionalOperator>(e))
    return std::min(levelOf(co->getTrueExpr(), o, depth + 1), levelOf(co->getFalseExpr(), o, depth + 1));
  if (const auto *da = llvm::dyn_cast<CXXDefaultArgExpr>(e))
    return levelOf(da->getExpr(), o, depth + 1);
  if (const auto *il = llvm::dyn_cast<InitListExpr>(e)) {
    int best = noLevel;
    for (const Expr *i : il->inits())
      best = std::min(best, levelOf(i, o, depth + 1));
    return best;
  }
  if (const auto *ne = llvm::dyn_cast<CXXNewExpr>(e)) // the pointer refers to an object holding the value
    return ne->getInitializer() ? addLevel(levelOf(ne->getInitializer(), o, depth + 1), -1) : noLevel;
  if (const auto *le = llvm::dyn_cast<LambdaExpr>(e)) {
    int best = noLevel;
    auto init = le->capture_init_begin();
    for (const LambdaCapture &c : le->captures()) {
      const Expr *ie = init != le->capture_init_end() ? *init : nullptr;
      ++init;
      if (c.capturesThis() && (o.anyThis || o.field))
        best = std::min(best, 0);
      if (ie)
        best = std::min(best, levelOf(ie, o, depth + 1));
    }
    return best;
  }
  if (const auto *ce = llvm::dyn_cast<CXXConstructExpr>(e)) {
    if (!carrier(ce->getType()))
      return noLevel;
    const CXXConstructorDecl *ctor = ce->getConstructor();
    const bool copyLike = copyOrConvertingMove(ctor);
    int best = noLevel;
    for (unsigned i = 0; i < ce->getNumArgs(); ++i) {
      const Expr *a = ce->getArg(i);
      if (copyLike) // the new object holds what the place it is copied from holds
        best = std::min(best, addLevel(levelOf(a, o, depth + 1), a->isGLValue() ? 1 : 0));
      else
        best = std::min(best, callLevel(ctor, i, a, o, depth));
    }
    return best;
  }
  // What a member function's result relates to through its object, at the object's level.
  auto objectLevel = [&](const CXXMethodDecl *md, const Expr *obj) {
    const int from = static_cast<int>(memberResult(md));
    if (!obj || from == 0)
      return noLevel;
    const int lo = levelOf(obj, o, depth + 1);
    int best = noLevel;
    if (from & static_cast<int>(ResultFrom::object))
      best = std::min(best, lo);
    if (from & static_cast<int>(ResultFrom::objectsBorrows))
      best = std::min(best, addLevel(lo, memberResultInner(md) ? 2 : 1));
    return best;
  };
  if (const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(e)) {
    const CXXMethodDecl *md = mc->getMethodDecl();
    if (!md)
      return noLevel;
    const Expr *obj = mc->getImplicitObjectArgument();
    if (obj && llvm::isa<CXXThisExpr>(strip(obj)) && o.field && !o.anyThis)
      return flows(e, o, depth) ? 0 : noLevel; // a member of the same object: as flows tells it, untold
    int best = objectLevel(md, obj);
    for (unsigned i = 0; i < mc->getNumArgs(); ++i)
      best = std::min(best, callLevel(md, i, mc->getArg(i), o, depth));
    return best;
  }
  if (const auto *c = llvm::dyn_cast<CallExpr>(e)) {
    const FunctionDecl *fd = c->getDirectCallee();
    llvm::ArrayRef<const Expr *> args(c->getArgs(), c->getNumArgs());
    int best = noLevel;
    if (const auto *md = llvm::dyn_cast_or_null<CXXMethodDecl>(fd); md && llvm::isa<CXXOperatorCallExpr>(c)) {
      if (!args.empty())
        best = objectLevel(md, args[0]);
      args = args.drop_front();
    }
    if (isStd(fd, "move") || isStd(fd, "forward"))
      return args.empty() ? noLevel : levelOf(args[0], o, depth + 1);
    if (!o.opaqueFlows && (!fd || (!definitionOf(fd) && !hinted(fd))))
      return noLevel;
    for (unsigned i = 0; i < args.size(); ++i)
      best = std::min(best, fd ? callLevel(fd, i, args[i], o, depth) : levelOf(args[i], o, depth + 1));
    return best;
  }
  return noLevel;
}

// The level a call's result relates to `o` at through argument `arg` bound to parameter `i`: the argument's level,
// seen from the parameter's place (a reference names the argument's place; a value parameter holds a copy of its
// value, one level above what it refers to), plus the callee's level for that parameter.
int Facts::callLevel(const FunctionDecl *fd, unsigned i, const Expr *arg, const Origin &o, int depth) {
  if (!fd || !paramFlows(fd, i))
    return noLevel;
  const int la = levelOf(arg, o, depth + 1);
  if (la == noLevel)
    return noLevel;
  const bool reference = fd->getParamDecl(i)->getType()->isReferenceType();
  return addLevel(reference ? la : la - 1, paramLevel(fd, i));
}

int Facts::paramLevel(const FunctionDecl *fd, unsigned i) {
  if (!fd || i >= fd->getNumParams() || !paramFlows(fd, i))
    return noLevel;
  const bool reference = fd->getParamDecl(i)->getType()->isReferenceType();
  // What the signature allows: the argument itself through a reference that reaches the result, else what it
  // carries.
  const int shallow = reference && paramFlows(fd, i, true) ? 0 : 1;
  if (shallow == 0 || llvm::isa<CXXConstructorDecl>(fd) || stdParamFlows(fd, i, false))
    return shallow;
  // A name binds callers and can only add a borrow: lifetimebound or an outer name keeps the argument's level; an
  // inner name alone states level 2 where no body says more.
  const bool outerNamed = paramBound(fd, i) || [&] {
    for (llvm::StringRef n : returnLifetimes(fd))
      if (paramLifetime(fd, i, n))
        return true;
    return false;
  }();
  if (honorHints && outerNamed)
    return shallow;
  const FunctionDecl *def = definitionOf(fd);
  if (!def)
    return namedParamInner(fd, i) ? innerLevel(fd, i) : shallow;
  if (llvm::isa_and_nonnull<CoroutineBodyStmt>(def->getBody()))
    return shallow;
  const auto key = std::make_pair(def, i);
  if (auto known = recall(levels_, key))
    return *known;
  if (depth_ > maxDepth)
    return cutoff(shallow);
  // A recursion through itself passes on what this call returns, so the other returns decide (as in flows()).
  const unsigned before = enter(levels_, key, noLevel);
  ++depth_;
  struct V : RecursiveASTVisitor<V> {
    Facts *facts;
    Origin o;
    int level = noLevel;
    bool TraverseLambdaExpr(LambdaExpr *) { return true; }
    bool untraced = false;
    bool VisitReturnStmt(ReturnStmt *r) {
      if (const Expr *rv = r->getRetValue()) {
        const unsigned seen = facts->approx_;
        const int l = facts->levelOf(rv, o, 0);
        level = std::min(level, l);
        // A flow the levels cannot trace; not one through a recursion still in progress, which passes on nothing
        // more than the other returns.
        if (l == noLevel && facts->approx_ == seen && facts->flowsFrom(rv, o))
          untraced = true;
      }
      return level > 0;
    }
  } v;
  v.facts = this;
  v.o.param = def->getParamDecl(i);
  v.TraverseStmt(def->getBody());
  --depth_;
  // A flow the levels could not trace keeps the signature's level.
  const int level = v.level != noLevel ? std::max(v.level, 0) : v.untraced ? shallow : noLevel;
  return settle(levels_, key, level, before);
}

int Facts::captureLevel(const CXXMethodDecl *md, const ValueDecl *var) {
  const Stmt *body = md ? bodyOf(md) : nullptr;
  if (!body || llvm::isa<CoroutineBodyStmt>(body))
    return 0; // nothing seen: the variable itself, as the closure's loan on it says
  const auto key = std::make_pair(md->getCanonicalDecl(), var);
  if (auto known = recall(captureLevels_, key))
    return *known;
  if (depth_ > maxDepth)
    return cutoff(0);
  // A recursion through itself passes on what this call returns, so the other returns decide (as in flows()).
  const unsigned before = enter(captureLevels_, key, noLevel);
  ++depth_;
  struct V : RecursiveASTVisitor<V> {
    Facts *facts;
    Origin o;
    int level = noLevel;
    bool untraced = false;
    bool TraverseLambdaExpr(LambdaExpr *) { return true; }
    bool VisitReturnStmt(ReturnStmt *r) {
      if (const Expr *rv = r->getRetValue()) {
        const int l = facts->levelOf(rv, o, 0);
        level = std::min(level, l);
        // A flow the levels cannot trace: the variable itself, as for a parameter whose level is untold.
        if (l == noLevel && facts->flowsFrom(rv, o))
          untraced = true;
      }
      return level > 0 && !untraced;
    }
  } v;
  v.facts = this;
  v.o.captured = var;
  v.o.anyThis = var == nullptr;
  v.TraverseStmt(const_cast<Stmt *>(body));
  --depth_;
  const int level = v.untraced ? 0 : (v.level == noLevel ? noLevel : std::max(v.level, 0));
  return settle(captureLevels_, key, level, before);
}

// A closure's call operator, from its captures (its body names them as variables, not as members of `this`): a
// by-reference capture the result reaches is something the closure borrows; only what it carries when the capture's
// level is 1 or more. A by-copy capture is part of the closure: its own level says object or object's borrows.
// Nothing (nullopt) for other functions, a coroutine, or a closure holding `this` (the visit below tells those).
std::optional<std::pair<Facts::ResultFrom, bool>> Facts::closureResult(const CXXMethodDecl *md, const Stmt *body) {
  const CXXRecordDecl *closure = md->getParent();
  if (!closure->isLambda() || !body || llvm::isa<CoroutineBodyStmt>(body) || md->isStatic())
    return std::nullopt;
  int from = 0;
  bool inner = true;
  for (const LambdaCapture &c : closure->captures()) {
    // `[this]` copies the pointer: what the result reaches through it is the enclosing object, which the closure
    // borrows (Rust's `move || self.x` with `self: &Self`), as with a by-reference capture. `[*this]` copies the
    // object into the closure: the visit below tells.
    // As a variable captured by reference: only when the result reaches it, and only what the object carries when
    // the result reaches no deeper than that (Rust: a closure returning a `Token<'src>` copied out of `self`).
    if (c.capturesThis() && c.getCaptureKind() == LCK_This) {
      const int level = captureLevel(md, nullptr);
      if (level != noLevel) {
        from |= static_cast<int>(ResultFrom::objectsBorrows);
        inner = inner && level >= 1;
      }
      continue;
    }
    if (c.capturesThis() || c.capturesVLAType())
      return std::nullopt;
    if (!c.capturesVariable())
      continue;
    const int level = captureLevel(md, c.getCapturedVar());
    if (level == noLevel)
      continue;
    if (c.getCaptureKind() == LCK_ByRef) {
      from |= static_cast<int>(ResultFrom::objectsBorrows);
      inner = inner && level >= 1;
    } else {
      from |= static_cast<int>(level == 0 ? ResultFrom::object : ResultFrom::objectsBorrows);
      inner = false;
    }
  }
  return std::make_pair(static_cast<ResultFrom>(from), inner && from == static_cast<int>(ResultFrom::objectsBorrows));
}

const CXXMethodDecl *Facts::onlyCalled(const FunctionDecl *fd, unsigned i) {
  const FunctionDecl *def = definitionOf(fd);
  if (!def || !def->getBody() || i >= def->getNumParams() || llvm::isa<CoroutineBodyStmt>(def->getBody()))
    return nullptr;
  struct V : RecursiveASTVisitor<V> {
    const ParmVarDecl *param = nullptr;
    unsigned uses = 0, calls = 0;
    const CXXMethodDecl *op = nullptr;
    // The parameter itself, or forwarded or moved (`std::forward<F>(f)`).
    bool names(const Expr *e) const {
      e = e->IgnoreParenImpCasts();
      if (const auto *c = llvm::dyn_cast<CallExpr>(e); c && c->getNumArgs() == 1 &&
                                                       (isStd(c->getDirectCallee(), "forward") ||
                                                        isStd(c->getDirectCallee(), "move")))
        e = c->getArg(0)->IgnoreParenImpCasts();
      const auto *dre = llvm::dyn_cast<DeclRefExpr>(e);
      return dre && dre->getDecl() == param;
    }
    bool VisitDeclRefExpr(DeclRefExpr *d) {
      uses += d->getDecl() == param ? 1U : 0U;
      return true;
    }
    bool VisitCXXOperatorCallExpr(CXXOperatorCallExpr *c) {
      if (c->getOperator() != OO_Call || c->getNumArgs() == 0 || !names(c->getArg(0)))
        return true;
      const auto *md = llvm::dyn_cast_or_null<CXXMethodDecl>(c->getDirectCallee());
      if (!md || (op && op->getCanonicalDecl() != md->getCanonicalDecl())) {
        calls = 0;
        uses = ~0U; // two call operators, or an unknown one: not told
        return false;
      }
      op = md;
      ++calls;
      return true;
    }
    // Handed on to a function that only calls it (`run_lending(rule, ts, lent)`): a call as well.
    bool VisitCallExpr(CallExpr *c) {
      if (llvm::isa<CXXOperatorCallExpr>(c))
        return true;
      const FunctionDecl *callee = c->getDirectCallee();
      if (!callee || isStd(callee, "forward") || isStd(callee, "move"))
        return true;
      for (unsigned k = 0; k < c->getNumArgs() && k < callee->getNumParams(); ++k) {
        if (!names(c->getArg(k)) || !callee->getParamDecl(k)->getType()->isReferenceType())
          continue;
        const CXXMethodDecl *md = facts->onlyCalled(callee, k);
        if (!md || (op && op->getCanonicalDecl() != md->getCanonicalDecl())) {
          calls = 0;
          uses = ~0U;
          return false;
        }
        op = md;
        ++calls;
      }
      return true;
    }
    Facts *facts = nullptr;
  } v;
  if (depth_ > maxDepth)
    return cutoff<const CXXMethodDecl *>(nullptr);
  ++depth_;
  v.facts = this;
  v.param = def->getParamDecl(i);
  v.TraverseStmt(def->getBody());
  --depth_;
  return v.calls > 0 && v.calls == v.uses ? v.op : nullptr;
}

bool Facts::memberResultInner(const CXXMethodDecl *md) {
  if (!md || memberResult(md) != ResultFrom::objectsBorrows || stdMemberResult(md) || md->isStatic())
    return false;
  if (auto closure = closureResult(md, bodyOf(md)))
    return closure->second;
  if (honorHints && (thisBound(md) || namedMemberResult(md)))
    return false;
  const Stmt *body = bodyOf(md);
  if (!body || llvm::isa<CoroutineBodyStmt>(body))
    return false;
  const CXXMethodDecl *key = md->getCanonicalDecl();
  if (auto known = recall(memberInner_, key))
    return *known;
  if (depth_ > maxDepth)
    return cutoff(false);
  // A recursion through itself assumes the deepest answer: its returns pass on what this call returns, so the
  // other returns decide (the fixpoint, as a recursive Rust function is checked against its own signature).
  const unsigned before = enter(memberInner_, key, true);
  ++depth_;
  struct V : RecursiveASTVisitor<V> {
    Facts *facts;
    Origin o;
    int level = noLevel;
    bool TraverseLambdaExpr(LambdaExpr *) { return true; }
    bool VisitReturnStmt(ReturnStmt *r) {
      if (r->getRetValue())
        level = std::min(level, facts->levelOf(r->getRetValue(), o, 0));
      return level >= 2;
    }
  } v;
  v.facts = this;
  v.o.anyThis = true;
  v.TraverseStmt(const_cast<Stmt *>(body));
  --depth_;
  return settle(memberInner_, key, v.level >= 2 && v.level != noLevel, before);
}

bool Facts::closureWritesCaptures(const CXXMethodDecl *op) {
  const CXXRecordDecl *rd = op ? op->getParent() : nullptr;
  const Stmt *body = op ? bodyOf(op) : nullptr;
  if (!rd || !rd->isLambda() || !body)
    return false;
  for (const LambdaCapture &c : rd->captures()) {
    if (c.capturesThis() && c.getCaptureKind() == LCK_This && exprWritesObject(body, op->getASTContext()))
      return true;
    if (c.capturesVariable() && c.getCaptureKind() == LCK_ByRef && writesVia(body, c.getCapturedVar(), 0))
      return true;
  }
  return false;
}

bool Facts::lambdaWritesCapture(const LambdaExpr *le, const ValueDecl *captured) {
  // A generic lambda's template body leaves its calls unresolved: what its instantiations write, when there are any.
  if (le->isGenericLambda())
    if (const CXXMethodDecl *op = le->getCallOperator())
      if (const FunctionTemplateDecl *ft = op->getDescribedFunctionTemplate()) {
        bool any = false;
        for (const FunctionDecl *spec : ft->specializations()) {
          if (!spec->getBody())
            continue;
          any = true;
          if (writesVia(spec->getBody(), captured, 0))
            return true;
        }
        if (any)
          return false;
      }
  return writesVia(le->getBody(), captured, 0);
}

llvm::SmallVector<Facts::CapturedPart, 2> Facts::capturedParts(const LambdaExpr *le, const ValueDecl *captured) {
  struct V : RecursiveASTVisitor<V> {
    const ValueDecl *root;
    llvm::SmallVector<CapturedPart, 2> parts;
    unsigned uses = 0;
    unsigned named = 0;
    bool whole = false;
    bool VisitDeclRefExpr(DeclRefExpr *d) {
      uses += d->getDecl() == root ? 1 : 0;
      return true;
    }
    // Each chain once, from its outermost member.
    bool TraverseMemberExpr(MemberExpr *me) {
      if (rootDecl(me) != root)
        return RecursiveASTVisitor<V>::TraverseMemberExpr(me);
      const auto path = fieldsFromRoot(me);
      if (path.empty()) { // a member function, a union, a reference
        whole = true;
        return true;
      }
      ++uses;
      ++named;
      if (llvm::none_of(parts, [&](const CapturedPart &p) { return p.path == path; }))
        parts.push_back({path, false});
      return true;
    }
    bool VisitLambdaExpr(LambdaExpr *inner) { // a copy of all of it
      for (const LambdaCapture &c : inner->captures())
        whole |= c.capturesVariable() && c.getCapturedVar() == root && c.getCaptureKind() != LCK_ByRef;
      return true;
    }
  } v;
  v.root = captured;
  if (!le->isGenericLambda()) // its template leaves the calls unresolved
    v.TraverseStmt(le->getBody());
  if (le->isGenericLambda() || v.whole || v.named == 0 || v.uses != v.named)
    return {{{}, lambdaWritesCapture(le, captured)}};
  for (CapturedPart &p : v.parts)
    p.writes = writesVia(le->getBody(), captured, 0, p.path);
  return v.parts;
}

// ---- slots: Rust's lifetime parameters of a struct ----

// A leaf: what holds a borrow directly. A class member with two or more slots of its own (a binding of several
// spans, even one that is itself a view) is looked into instead; one with a single slot (a span) is one leaf.
bool Facts::leafSlot(const FieldDecl *f) {
  const QualType t = f->getType();
  if (!carrier(t))
    return false;
  if (t->isReferenceType() || t->isPointerType())
    return true;
  const CXXRecordDecl *rd = t->getAsCXXRecordDecl();
  if (!rd || !rd->hasDefinition() || rd->isLambda() || rd->isUnion())
    return true;
  llvm::SmallVector<const FieldDecl *, 4> inner;
  leafSlots(rd, inner, 0);
  return inner.size() < 2;
}

void Facts::leafSlots(const CXXRecordDecl *rd, llvm::SmallVectorImpl<const FieldDecl *> &out, int depth) {
  if (!rd || !rd->hasDefinition() || depth > 8)
    return;
  rd = rd->getDefinition();
  for (const CXXBaseSpecifier &b : rd->bases())
    leafSlots(b.getType()->getAsCXXRecordDecl(), out, depth + 1);
  for (const FieldDecl *f : rd->fields()) {
    if (!carrier(f->getType()))
      continue;
    const QualType t = f->getType();
    const CXXRecordDecl *frd = t->getAsCXXRecordDecl();
    if (frd && frd->hasDefinition() && !frd->isLambda() && !frd->isUnion() && !t->isReferenceType()) {
      llvm::SmallVector<const FieldDecl *, 4> inner;
      leafSlots(frd, inner, depth + 1);
      if (inner.size() >= 2) {
        out.append(inner.begin(), inner.end());
        continue;
      }
    }
    if (const CXXRecordDecl *u = frd; u && u->isUnion()) {
      leafSlots(u, out, depth + 1); // a union's members: the value it holds
      continue;
    }
    out.push_back(f);
  }
}

bool Facts::slotOf(const CXXRecordDecl *rd, const FieldDecl *f) {
  if (!rd || !f)
    return false;
  llvm::SmallVector<const FieldDecl *, 4> all;
  leafSlots(rd, all, 0);
  return llvm::is_contained(all, f);
}

bool Facts::slotWithin(const FieldDecl *f, const FieldDecl *slot) {
  if (!f || !slot)
    return false;
  if (f == slot)
    return true;
  const CXXRecordDecl *frd = f->getType()->isReferenceType() ? nullptr : f->getType()->getAsCXXRecordDecl();
  llvm::SmallVector<const FieldDecl *, 4> inner;
  leafSlots(frd, inner, 0);
  return llvm::is_contained(inner, slot);
}

bool Facts::holdsSlotsOf(const CXXRecordDecl *rd, const FieldDecl *f) {
  if (!rd || !f)
    return false;
  llvm::SmallVector<const FieldDecl *, 4> all;
  leafSlots(rd, all, 0);
  return llvm::any_of(all, [&](const FieldDecl *s) { return slotWithin(f, s); });
}

static Facts::Slot joinSlots(std::optional<Facts::Slot> a, Facts::Slot b) {
  if (!a)
    return b;
  if (a->kind != b.kind)
    return {};
  for (const FieldDecl *f : b.members) // kept in several members: held in each of their slots
    if (!llvm::is_contained(a->members, f))
      a->members.push_back(f);
  return *a;
}

// Where the value of `e` keeps what parameter `p` carries; nullopt when `p` does not reach it.
std::optional<Facts::Slot> Facts::slotIn(const Expr *e, const ParmVarDecl *p, int depth) {
  e = strip(e);
  if (!e)
    return std::nullopt;
  Origin o;
  o.param = p;
  if (!flowsFrom(e, o))
    return std::nullopt;
  if (depth > 8)
    return Slot{};
  if (const auto *dre = llvm::dyn_cast<DeclRefExpr>(e))
    return dre->getDecl() == p ? Slot{Slot::keep, {}} : Slot{};
  auto through = [&](const FunctionDecl *fd, auto range) -> std::optional<Slot> {
    std::optional<Slot> found;
    unsigned i = 0;
    for (const Expr *a : range) {
      const unsigned idx = i++;
      if (!flowsFrom(a, o))
        continue;
      if (!fd || idx >= fd->getNumParams())
        return Slot{};
      Slot inner = paramSlot(fd, idx);
      if (inner.kind == Slot::keep) // the argument's own slots: where it keeps p
        inner = slotIn(a, p, depth + 1).value_or(Slot{});
      found = joinSlots(found, inner);
    }
    return found ? found : Slot{};
  };
  if (const auto *ce = llvm::dyn_cast<CXXConstructExpr>(e)) {
    if (ce->getConstructor()->isCopyOrMoveConstructor() && ce->getNumArgs() >= 1)
      return slotIn(ce->getArg(0), p, depth + 1).value_or(Slot{});
    return through(ce->getConstructor(), ce->arguments());
  }
  if (const auto *c = llvm::dyn_cast<CallExpr>(e)) {
    if ((isStd(c->getDirectCallee(), "move") || isStd(c->getDirectCallee(), "forward")) && c->getNumArgs() == 1)
      return slotIn(c->getArg(0), p, depth + 1).value_or(Slot{});
    if (llvm::isa<CXXMemberCallExpr>(c) || llvm::isa<CXXOperatorCallExpr>(c))
      return Slot{};
    return through(c->getDirectCallee(), c->arguments());
  }
  return Slot{};
}

Facts::Slot Facts::paramSlot(const FunctionDecl *fd, unsigned i) {
  if (!fd || i >= fd->getNumParams())
    return {};
  const FunctionDecl *def = definitionOf(fd);
  if (!def)
    return {};
  const auto key = std::make_pair(def, i);
  if (auto known = recall(paramSlot_, key))
    return *known;
  if (depth_ > maxDepth)
    return cutoff(Slot{});
  const unsigned before = enter(paramSlot_, key, Slot{}); // recursion through itself tells nothing
  ++depth_;
  const ParmVarDecl *p = def->getParamDecl(i);
  std::optional<Slot> found;
  if (const auto *ctor = llvm::dyn_cast<CXXConstructorDecl>(def)) {
    Origin o;
    o.param = p;
    for (const CXXCtorInitializer *init : ctor->inits()) {
      if (!init->getInit() || !flowsFrom(init->getInit(), o))
        continue;
      if (const FieldDecl *f = init->getAnyMember(); f && leafSlot(f)) {
        found = joinSlots(found, Slot{Slot::field, {f}});
        continue;
      }
      found = joinSlots(found, slotIn(init->getInit(), p, 0).value_or(Slot{})); // a base or member built from it
    }
    if (codeStoresInto(def, o))
      found = Slot{}; // kept by the body too: somewhere the analyzer does not follow
  } else {
    struct V : RecursiveASTVisitor<V> {
      Facts *facts;
      const ParmVarDecl *p;
      std::optional<Slot> found;
      bool TraverseLambdaExpr(LambdaExpr *) { return true; }
      bool VisitReturnStmt(ReturnStmt *r) {
        if (auto slot = r->getRetValue() ? facts->slotIn(r->getRetValue(), p, 0) : std::nullopt)
          found = joinSlots(found, *slot);
        return true;
      }
    } v;
    v.facts = this;
    v.p = p;
    v.TraverseStmt(def->getBody());
    found = v.found;
  }
  --depth_;
  return settle(paramSlot_, key, found ? *found : Slot{}, before);
}

// `this`, `*this`, or `*this` cast to one of its bases.
static bool isThisObject(const Expr *e) {
  for (int i = 0; e && i < 8; ++i) {
    e = e->IgnoreParenImpCasts();
    if (llvm::isa<CXXThisExpr>(e))
      return true;
    if (const auto *u = llvm::dyn_cast<UnaryOperator>(e); u && u->getOpcode() == UO_Deref)
      e = u->getSubExpr();
    else if (const auto *c = llvm::dyn_cast<ExplicitCastExpr>(e))
      e = c->getSubExpr();
    else
      return false;
  }
  return false;
}

// Whether the body assigns local @p vd after its initialization (`x = ...`, `x.operator=(...)`), or takes a
// non-const reference to it, through which it could be.
static bool assignedAfterInit(const VarDecl *vd) {
  const auto *fd = llvm::dyn_cast_or_null<FunctionDecl>(vd->getParentFunctionOrMethod());
  if (!fd || !fd->getBody())
    return true;
  struct V : RecursiveASTVisitor<V> {
    const VarDecl *vd;
    bool found = false;
    bool names(const Expr *e) const {
      const auto *d = llvm::dyn_cast<DeclRefExpr>(e->IgnoreParenImpCasts());
      return d && d->getDecl() == vd;
    }
    bool VisitBinaryOperator(BinaryOperator *b) {
      found |= b->isAssignmentOp() && names(b->getLHS());
      return !found;
    }
    bool VisitCXXOperatorCallExpr(CXXOperatorCallExpr *c) {
      found |= c->isAssignmentOp() && c->getNumArgs() > 0 && names(c->getArg(0));
      return !found;
    }
    bool VisitUnaryOperator(UnaryOperator *u) {
      found |= u->getOpcode() == UO_AddrOf && names(u->getSubExpr());
      return !found;
    }
    bool VisitVarDecl(VarDecl *other) {
      found |= other != vd && other->getType()->isReferenceType() &&
               !other->getType()->getPointeeType().isConstQualified() && other->getInit() && names(other->getInit());
      return !found;
    }
  } v;
  v.vd = vd;
  v.TraverseStmt(fd->getBody());
  return v.found;
}

bool Facts::slotsOf(const Expr *e, llvm::SmallPtrSetImpl<const FieldDecl *> &out, int depth) {
  e = strip(e);
  if (!e || depth > 8)
    return false;
  if (!carrier(e->getType()) && !e->isGLValue())
    return true; // carries nothing
  if (const auto *c = llvm::dyn_cast<ExplicitCastExpr>(e))
    return slotsOf(c->getSubExpr(), out, depth + 1);
  if (const auto *co = llvm::dyn_cast<ConditionalOperator>(e))
    return slotsOf(co->getTrueExpr(), out, depth + 1) && slotsOf(co->getFalseExpr(), out, depth + 1);
  // A local the body set once from a slot (`result<T &> made = arena_.try_alloc(); ... return made;`) carries what
  // its initializer carries, as Rust's `let made = self.arena.alloc(..);` keeps 's.
  if (const auto *dre = llvm::dyn_cast<DeclRefExpr>(e)) {
    const auto *vd = llvm::dyn_cast<VarDecl>(dre->getDecl());
    if (!vd || !vd->isLocalVarDecl() || vd->isStaticLocal() || !vd->getInit() || assignedAfterInit(vd))
      return false;
    return slotsOf(vd->getInit(), out, depth + 1);
  }
  // What a local carrier refers to (`kept->value`, `*made`): what the carrier carries.
  if (const auto *oc = llvm::dyn_cast<CXXOperatorCallExpr>(e);
      oc && oc->getNumArgs() == 1 && (oc->getOperator() == OO_Arrow || oc->getOperator() == OO_Star) &&
      !isThisObject(oc->getArg(0)))
    return slotsOf(oc->getArg(0), out, depth + 1);
  if (const auto *me = llvm::dyn_cast<MemberExpr>(e)) {
    const auto *f = llvm::dyn_cast<FieldDecl>(me->getMemberDecl());
    if (f && me->isArrow() && llvm::isa<CXXOperatorCallExpr>(strip(me->getBase())))
      return slotsOf(me->getBase(), out, depth + 1); // a member of what a local carrier refers to
    if (!f || !isThisObject(me->getBase()))
      return false;
    if (leafSlot(f)) {
      out.insert(f);
      return true;
    }
    llvm::SmallVector<const FieldDecl *, 4> inner;
    leafSlots(f->getType()->getAsCXXRecordDecl(), inner, 0);
    out.insert(inner.begin(), inner.end());
    return !inner.empty();
  }
  if (const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(e)) {
    const CXXMethodDecl *md = mc->getMethodDecl();
    // `ref_.f()` with ref_ a reference slot: what f hands out comes from what ref_ refers to, that slot's borrow
    // (Rust: `self.arena.alloc(..)` of a `Builder<'s, 'm>` carries only 's).
    if (const auto *fm = llvm::dyn_cast<MemberExpr>(strip(mc->getImplicitObjectArgument()));
        md && fm && isThisObject(fm->getBase()))
      if (const auto *f = llvm::dyn_cast<FieldDecl>(fm->getMemberDecl());
          f && f->getType()->isReferenceType() && leafSlot(f)) {
        out.insert(f);
        return true;
      }
    // What a local carrier's member hands out from what it refers to (`chars->data()`, `made.value()`): what
    // the carrier carries.
    if (md && mc->getImplicitObjectArgument() && !isThisObject(mc->getImplicitObjectArgument()) &&
        (static_cast<int>(memberResult(md)) & static_cast<int>(ResultFrom::object)))
      return slotsOf(mc->getImplicitObjectArgument(), out, depth + 1);
    if (!md || !isThisObject(mc->getImplicitObjectArgument()))
      return false;
    if (static_cast<int>(memberResult(md)) & static_cast<int>(ResultFrom::object))
      return false;
    const FunctionDecl *def = definitionOf(md);
    if (!def)
      return false;
    const auto inner = derivedSlots(md, depth + 1);
    if (!inner)
      return false;
    out.insert(inner->begin(), inner->end());
    return true;
  }
  auto through = [&](const FunctionDecl *fd, auto range) {
    unsigned i = 0;
    for (const Expr *a : range) {
      const unsigned idx = i++;
      if (!fd || idx >= fd->getNumParams())
        return false;
      if (paramFlows(fd, idx) && !slotsOf(a, out, depth + 1))
        return false;
    }
    return true;
  };
  if (const auto *ce = llvm::dyn_cast<CXXConstructExpr>(e)) {
    if (ce->getConstructor()->isCopyOrMoveConstructor() && ce->getNumArgs() >= 1)
      return slotsOf(ce->getArg(0), out, depth + 1);
    return through(ce->getConstructor(), ce->arguments());
  }
  if (const auto *c = llvm::dyn_cast<CallExpr>(e)) {
    if (llvm::isa<CXXOperatorCallExpr>(c))
      return false;
    if ((isStd(c->getDirectCallee(), "move") || isStd(c->getDirectCallee(), "forward")) && c->getNumArgs() == 1)
      return slotsOf(c->getArg(0), out, depth + 1);
    return through(c->getDirectCallee(), c->arguments());
  }
  return false;
}

// The slots that every `return` of the body reads; none known when one of them cannot be told.
std::optional<llvm::SmallPtrSet<const FieldDecl *, 4>> Facts::derivedSlots(const CXXMethodDecl *md, int depth) {
  if (auto it = resultSlots_.find(md); it != resultSlots_.end())
    return it->second;
  resultSlots_[md] = std::nullopt; // recursion through itself tells nothing
  const FunctionDecl *def = definitionOf(md);
  if (def) {
    llvm::SmallPtrSet<const FieldDecl *, 4> found;
    struct V : RecursiveASTVisitor<V> {
      Facts *facts;
      llvm::SmallPtrSetImpl<const FieldDecl *> *found;
      int depth;
      bool known = true;
      bool TraverseLambdaExpr(LambdaExpr *) { return true; }
      bool VisitReturnStmt(ReturnStmt *r) {
        if (r->getRetValue() && !facts->slotsOf(r->getRetValue(), *found, depth))
          known = false;
        return known;
      }
    } v;
    v.facts = this;
    v.found = &found;
    v.depth = depth;
    v.TraverseStmt(def->getBody());
    if (v.known)
      resultSlots_[md] = found;
  }
  return resultSlots_[md];
}

llvm::SmallVector<const FieldDecl *, 4> Facts::slotsIn(const FieldDecl *f) {
  llvm::SmallVector<const FieldDecl *, 4> out;
  if (!f || !carrier(f->getType()))
    return out;
  if (leafSlot(f))
    out.push_back(f);
  else
    leafSlots(f->getType()->getAsCXXRecordDecl(), out, 0);
  return out;
}

// Every field of the class and its bases.
static void allFields(const CXXRecordDecl *rd, llvm::SmallVectorImpl<const FieldDecl *> &out, int depth = 0) {
  if (!rd || !rd->hasDefinition() || depth > 8)
    return;
  rd = rd->getDefinition();
  for (const CXXBaseSpecifier &b : rd->bases())
    allFields(b.getType()->getAsCXXRecordDecl(), out, depth + 1);
  out.append(rd->field_begin(), rd->field_end());
}

// The field is marked RELOCO_LT(@p name), itself or in the template it was made from.
static bool fieldNamed(const FieldDecl *f, llvm::StringRef name) {
  if (llvm::is_contained(Facts::lifetimes(f, "reloco_lt:"), name))
    return true;
  const auto *rd = llvm::dyn_cast<CXXRecordDecl>(f->getParent());
  const CXXRecordDecl *pattern = rd ? rd->getTemplateInstantiationPattern() : nullptr;
  if (!pattern || !(pattern = pattern->getDefinition()))
    return false;
  for (const FieldDecl *p : pattern->fields())
    if (p->getFieldIndex() == f->getFieldIndex())
      return llvm::is_contained(Facts::lifetimes(p, "reloco_lt:"), name);
  return false;
}

llvm::SmallVector<const FieldDecl *, 2> Facts::namedSlots(const CXXMethodDecl *md) {
  llvm::SmallVector<const FieldDecl *, 2> out;
  const auto names = returnLifetimes(md);
  if (names.empty())
    return out;
  llvm::SmallVector<const FieldDecl *, 8> fields;
  allFields(md->getParent(), fields);
  for (const FieldDecl *f : fields)
    if (llvm::any_of(names, [&](llvm::StringRef n) { return fieldNamed(f, n); }))
      for (const FieldDecl *s : slotsIn(f))
        out.push_back(s);
  return out;
}

const FieldDecl *Facts::unnamedInResult(const CXXMethodDecl *md) {
  const auto named = namedSlots(md);
  const FunctionDecl *def = named.empty() ? nullptr : definitionOf(md);
  if (!def)
    return nullptr;
  if (const auto derived = derivedSlots(md, 0)) {
    for (const FieldDecl *f : *derived)
      if (!llvm::is_contained(named, f))
        return f;
    return nullptr;
  }
  // The body is seen, but not all it returns can be told: any other field that reaches the result.
  llvm::SmallVector<const FieldDecl *, 8> fields;
  allFields(md->getParent(), fields);
  struct V : RecursiveASTVisitor<V> {
    llvm::SmallVector<const Expr *, 4> returned;
    bool TraverseLambdaExpr(LambdaExpr *) { return true; }
    bool VisitReturnStmt(ReturnStmt *r) {
      if (r->getRetValue())
        returned.push_back(r->getRetValue());
      return true;
    }
  } v;
  v.TraverseStmt(def->getBody());
  for (const FieldDecl *f : fields) {
    const auto slots = slotsIn(f);
    if (slots.empty() || llvm::is_contained(named, slots.front()))
      continue;
    Origin o;
    o.field = f;
    o.opaqueFlows = false; // what no body shows, the declaration says
    for (const Expr *e : v.returned)
      if (flowsFrom(e, o))
        return f;
  }
  return nullptr;
}

llvm::SmallVector<const FieldDecl *, 2> Facts::resultSlots(const CXXMethodDecl *md) {
  llvm::SmallVector<const FieldDecl *, 2> out;
  if (!md || md->isStatic() || !carrier(md->getReturnType()))
    return out;
  llvm::SmallVector<const FieldDecl *, 4> all;
  leafSlots(md->getParent(), all, 0);
  if (all.size() < 2)
    return out; // one slot or none: nothing to tell apart
  const auto derived = derivedSlots(md, 0);
  const auto named = namedSlots(md);
  if (!derived && (named.empty() || unnamedInResult(md)))
    return out;
  if (derived)
    out.append(derived->begin(), derived->end());
  for (const FieldDecl *f : named)
    if (!llvm::is_contained(out, f))
      out.push_back(f);
  return out;
}

static const FieldDecl *groupOf(const llvm::DenseMap<const FieldDecl *, const FieldDecl *> &groups,
                                const FieldDecl *f) {
  for (auto it = groups.find(f); it != groups.end() && it->second != f; it = groups.find(f))
    f = it->second;
  return f;
}

// Joins the slots between which the member functions of the class, of its bases and of its members pass borrows.
void Facts::mixSlots(const CXXRecordDecl *rd, Groups &groups, int depth) {
  if (!rd || !rd->hasDefinition() || depth > 8 || rd->isLambda() || rd->isInStdNamespace())
    return;
  rd = rd->getDefinition();
  for (const CXXBaseSpecifier &b : rd->bases())
    mixSlots(b.getType()->getAsCXXRecordDecl(), groups, depth + 1);
  llvm::SmallVector<const FieldDecl *, 8> fields;
  allFields(rd, fields);
  llvm::erase_if(fields, [&](const FieldDecl *f) { return slotsIn(f).empty(); });
  for (const FieldDecl *f : rd->fields())
    if (!f->getType()->isReferenceType() && slotsIn(f).size() > 1)
      mixSlots(f->getType()->getAsCXXRecordDecl(), groups, depth + 1);
  if (fields.size() < 2)
    return;
  struct V : RecursiveASTVisitor<V> {
    Facts *facts;
    Groups *groups;
    llvm::ArrayRef<const FieldDecl *> fields;
    // The member of the object that @p e is in: the deepest that holds slots.
    void storedAt(const Expr *lhs, const Expr *rhs) {
      if (const auto *co = choiceBelow(lhs)) {
        storedAt(co->getTrueExpr(), rhs);
        storedAt(co->getFalseExpr(), rhs);
        return;
      }
      stored(memberOf(lhs), rhs);
    }
    const FieldDecl *memberOf(const Expr *e) const {
      e = strip(e);
      const FieldDecl *found = nullptr;
      while (const auto *me = llvm::dyn_cast_or_null<MemberExpr>(e)) {
        const auto *f = llvm::dyn_cast<FieldDecl>(me->getMemberDecl());
        if (!f)
          return nullptr;
        if (!found && !facts->slotsIn(f).empty())
          found = f;
        if (isThisObject(me->getBase()))
          return found;
        if (me->isArrow())
          return nullptr; // in another object
        e = strip(me->getBase());
      }
      return nullptr;
    }
    void join(const FieldDecl *a, const FieldDecl *b) {
      a = groupOf(*groups, a);
      b = groupOf(*groups, b);
      if (a != b)
        (*groups)[a] = b;
    }
    void stored(const FieldDecl *into, const Expr *value) {
      if (!into || !value)
        return;
      const auto slots = facts->slotsIn(into);
      if (slots.empty())
        return;
      for (const FieldDecl *f : fields) {
        if (f == into)
          continue;
        Origin o;
        o.field = f;
        o.opaqueFlows = false;
        if (!facts->flowsFrom(value, o))
          continue;
        for (const FieldDecl *from : facts->slotsIn(f))
          for (const FieldDecl *to : slots)
            join(from, to);
      }
    }
    void call(const FunctionDecl *fd, llvm::ArrayRef<const Expr *> args) {
      if (!fd)
        return;
      const unsigned n = std::min<unsigned>(args.size(), fd->getNumParams());
      const bool swaps = isStd(fd, "swap") || isStd(fd, "iter_swap");
      for (unsigned j = 0; j < n; ++j) {
        const QualType t = fd->getParamDecl(j)->getType();
        if (!t->isLValueReferenceType() || t->getPointeeType().isConstQualified())
          continue;
        const FieldDecl *into = memberOf(args[j]);
        for (unsigned i = 0; into && i < n; ++i)
          if (i != j && (swaps || facts->storesParamInto(fd, i, j)))
            stored(into, args[i]);
      }
    }
    bool VisitBinaryOperator(BinaryOperator *b) {
      if (b->getOpcode() == BO_Assign)
        storedAt(b->getLHS(), b->getRHS());
      return true;
    }
    bool VisitCXXOperatorCallExpr(CXXOperatorCallExpr *c) {
      if (c->getOperator() == OO_Equal && c->getNumArgs() == 2)
        storedAt(c->getArg(0), c->getArg(1));
      return true;
    }
    bool VisitCXXMemberCallExpr(CXXMemberCallExpr *c) {
      const CXXMethodDecl *md = c->getMethodDecl();
      const FieldDecl *into = md ? memberOf(c->getImplicitObjectArgument()) : nullptr;
      if (into)
        for (unsigned i = 0; i < c->getNumArgs() && i < md->getNumParams(); ++i)
          if (facts->storesParam(md, i) || md->getNameAsString() == "swap")
            stored(into, c->getArg(i));
      call(md, llvm::ArrayRef<const Expr *>(c->getArgs(), c->getNumArgs()));
      return true;
    }
    bool VisitCallExpr(CallExpr *c) {
      if (!llvm::isa<CXXMemberCallExpr>(c) && !llvm::isa<CXXOperatorCallExpr>(c))
        call(c->getDirectCallee(), llvm::ArrayRef<const Expr *>(c->getArgs(), c->getNumArgs()));
      return true;
    }
  } v;
  v.facts = this;
  v.groups = &groups;
  v.fields = fields;
  auto body = [&](const FunctionDecl *fd) {
    const FunctionDecl *def = fd ? definitionOf(fd) : nullptr;
    if (!def)
      return;
    if (const auto *ctor = llvm::dyn_cast<CXXConstructorDecl>(def); ctor && !ctor->isCopyOrMoveConstructor())
      for (const CXXCtorInitializer *init : ctor->inits())
        if (init->getInit() && init->getAnyMember())
          v.stored(init->getAnyMember(), init->getInit());
    v.TraverseStmt(def->getBody());
  };
  for (const Decl *d : rd->decls()) {
    if (const auto *t = llvm::dyn_cast<FunctionTemplateDecl>(d)) {
      for (const FunctionDecl *spec : t->specializations())
        body(spec);
    } else if (const auto *m = llvm::dyn_cast<CXXMethodDecl>(d); m && !m->isImplicit()) {
      body(m);
    }
  }
}

// A local or a temporary whose constructor put the origin into some slots (`Cutter cutter(parts, memory); return
// cutter.run();`): Rust's `Cutter<'p, 'm>`, of which `run` hands out `'m`.
bool Facts::heldApart(const CXXMethodDecl *md, const Expr *obj, const Origin &o, int depth) {
  const auto slots = resultSlots(md);
  if (slots.empty() || !obj)
    return false;
  llvm::SmallVector<const Expr *, 4> values;
  obj = strip(obj);
  if (const auto *dre = llvm::dyn_cast<DeclRefExpr>(obj)) {
    const auto *vd = llvm::dyn_cast<VarDecl>(dre->getDecl());
    if (!vd || !vd->isLocalVarDecl() || !vd->hasLocalStorage() || !vd->getType()->isRecordType())
      return false;
    localValues(this, vd, values);
    localStores(vd, values);
  } else {
    values.push_back(obj);
  }
  for (const Expr *v : values) {
    v = strip(v);
    const auto *ce = llvm::dyn_cast_or_null<CXXConstructExpr>(v);
    if (!ce || ce->getConstructor()->isCopyOrMoveConstructor()) {
      if (flows(v, o, depth + 1))
        return false;
      continue;
    }
    const CXXConstructorDecl *ctor = ce->getConstructor();
    for (unsigned i = 0; i < ce->getNumArgs() && i < ctor->getNumParams(); ++i) {
      if (objectLent(*this, ctor, i, ce->getArg(i), o))
        return false;
      if (!flows(ce->getArg(i), o, depth + 1) || !paramFlows(ctor, i))
        continue;
      const Slot kept = paramSlot(ctor, i);
      if (kept.kind != Slot::field || llvm::any_of(kept.members, [&](const FieldDecl *f) {
            return !slotOf(md->getParent(), f) || llvm::any_of(slots, [&](const FieldDecl *s) {
              return slotWithin(s, f) || slotsMix(md->getParent(), s, f);
            });
          }))
        return false;
    }
  }
  return true;
}

bool Facts::slotsMix(const CXXRecordDecl *rd, const FieldDecl *a, const FieldDecl *b) {
  if (!rd || !rd->hasDefinition())
    return false;
  rd = rd->getDefinition();
  auto it = mixed_.find(rd);
  if (it == mixed_.end()) {
    Groups groups;
    mixSlots(rd, groups, 0);
    it = mixed_.insert({rd, std::move(groups)}).first;
  }
  for (const FieldDecl *x : slotsIn(a))
    for (const FieldDecl *y : slotsIn(b))
      if (groupOf(it->second, x) == groupOf(it->second, y))
        return true;
  return false;
}

} // namespace reloco::tidy
