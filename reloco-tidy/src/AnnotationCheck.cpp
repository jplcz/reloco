// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "AnnotationCheck.h"

#include "clang/AST/Attr.h"
#include "clang/AST/RecursiveASTVisitor.h"
#include "clang/AST/TypeLoc.h"
#include "clang/ASTMatchers/ASTMatchFinder.h"
#include "clang/Lex/Preprocessor.h"

using namespace clang;
using namespace clang::ast_matchers;

namespace reloco::tidy {

namespace {

// `T &operator=(...)` and its kind return the object for chaining; clang needs no hint for that.
bool returnsSelf(const CXXMethodDecl *md) {
  const QualType r = md->getReturnType();
  if (!r->isReferenceType())
    return false;
  const CXXRecordDecl *rd = r.getNonReferenceType()->getAsCXXRecordDecl();
  return rd && rd->getCanonicalDecl() == md->getParent()->getCanonicalDecl();
}

const FunctionDecl *patternOf(const FunctionDecl *fd) {
  const FunctionDecl *p = fd->getTemplateInstantiationPattern();
  return p ? p : fd;
}

const CXXRecordDecl *patternOf(const CXXRecordDecl *rd) {
  const CXXRecordDecl *p = rd->getTemplateInstantiationPattern();
  return p ? p : rd;
}

void note(bool needed, bool justified, bool written, bool &n, bool &j, bool &w, bool &seen) {
  n |= needed;
  j |= justified;
  w |= written;
  seen = true;
}

} // namespace

void AnnotationCheck::registerPPCallbacks(const SourceManager &sm, Preprocessor *pp, Preprocessor *) {
  pp->addPPCallbacks(UnsafeRegions::callbacks(sm, regions_));
}

void AnnotationCheck::registerMatchers(MatchFinder *finder) {
  finder->addMatcher(functionDecl(isDefinition(), unless(isImplicit())).bind("fn"), this);
  finder->addMatcher(functionDecl(unless(isImplicit()), hasAttr(attr::Annotate)).bind("declared"), this);
  finder->addMatcher(cxxRecordDecl(isDefinition(), unless(isImplicit())).bind("class"), this);
}

void AnnotationCheck::check(const MatchFinder::MatchResult &result) {
  regions_->collect(*result.Context);
  const SourceManager &sm = *result.SourceManager;
  auto skip = [&](const Decl *d) {
    return d->isInStdNamespace() || sm.isInSystemHeader(sm.getExpansionLoc(d->getLocation()));
  };
  auto unsafe = [&](const Decl *d) { return inUnsafeTier(d) || regions_->contains(sm, d->getLocation()); };
  if (const auto *fd = result.Nodes.getNodeAs<FunctionDecl>("declared"); fd && !fd->isTemplateInstantiation())
    releaseIndexes(fd);
  if (const auto *fd = result.Nodes.getNodeAs<FunctionDecl>("fn")) {
    if (!fd->isDependentContext() && !fd->isDefaulted() && !fd->isDeleted() && !skip(patternOf(fd)))
      function(fd, !unsafe(patternOf(fd)));
  } else if (const auto *rd = result.Nodes.getNodeAs<CXXRecordDecl>("class")) {
    if (!rd->isDependentContext() && !rd->isLambda() && !rd->isUnion() && !skip(patternOf(rd)))
      record(rd);
  }
}

void AnnotationCheck::releaseIndexes(const FunctionDecl *fd) {
  for (const auto *a : fd->specific_attrs<AnnotateAttr>()) {
    if (a->getAnnotation() != "reloco_frees")
      continue;
    bool bad = a->args_size() == 0;
    for (const Expr *e : a->args()) {
      auto v = e->isValueDependent() ? std::nullopt : e->getIntegerConstantExpr(fd->getASTContext());
      bad |= !v || v->isNegative() || *v >= fd->getNumParams();
    }
    if (bad && badIndex_.insert(a).second)
      diag(a->getLocation(), "RELOCO_FREES names no parameter of %0 (its indexes count parameters from 0)") << fd;
  }
}

void AnnotationCheck::function(const FunctionDecl *fd, bool hints) {
  const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd);
  if (md && md->getParent()->isLambda())
    return;
  // Copies and moves make an independent value by the language's rules; they take no hint.
  if (const auto *c = llvm::dyn_cast<CXXConstructorDecl>(fd); c && c->isCopyOrMoveConstructor())
    return;
  if (md && (md->isCopyAssignmentOperator() || md->isMoveAssignmentOperator()))
    return;
  const bool ctor = llvm::isa<CXXConstructorDecl>(fd);
  const bool member = md && !md->isStatic() && !ctor && !llvm::isa<CXXDestructorDecl>(md);
  const bool result = facts_.carrier(fd->getReturnType());
  FunctionHints &h = functions_[patternOf(fd)];
  h.bound.resize(std::max<size_t>(h.bound.size(), fd->getNumParams()));
  h.capture.resize(h.bound.size());
  h.releases.resize(h.bound.size());
  // RELOCO_FREES is what callers that see only a declaration know: it is required where the definition is apart
  // from the first declaration (a header declares, a source file defines), and must be true wherever it is written.
  const FunctionDecl *first = patternOf(fd)->getFirstDecl();
  const bool apart = first != patternOf(fd)->getDefinition();
  for (unsigned i = 0; i < fd->getNumParams(); ++i) {
    const QualType pt = fd->getParamDecl(i)->getType();
    const bool ref = pt->isReferenceType();
    bool itself = false;
    bool carried = false;
    if (facts_.carrier(pt) && (ctor || result)) {
      itself = ref && facts_.paramFlows(fd, i, true); // a constructor: what the object keeps
      carried = facts_.paramFlows(fd, i, false);
    }
    // lifetimebound on a reference says the result refers to the argument itself; on a view by value, to what
    // the view refers to.
    const bool frees = facts_.releasesParam(fd, i);
    Hint &r = h.releases[i];
    note(frees && apart, frees, Facts::declaredFrees(fd, i).value_or(false), r.needed, r.justified, r.written, r.seen);
    if (!hints) // unsafe code does what the analysis cannot follow (adopting a raw pointer): its clang hints are its
      continue; // author's. What it frees is its interface, checked above.
    Hint &b = h.bound[i];
    note(ref ? itself : carried, itself || carried, Facts::paramBound(fd, i), b.needed, b.justified, b.written, b.seen);
    if (member) {
      const bool storesItself = ref && facts_.storesParam(fd, i, true);
      const bool storesCarried = facts_.storesParam(fd, i, false);
      Hint &c = h.capture[i];
      note(ref ? storesItself : storesCarried, storesItself || storesCarried, Facts::paramCapturedByThis(fd, i),
           c.needed, c.justified, c.written, c.seen);
    } else if (ctor && Facts::paramCapturedByThis(fd, i)) {
      // A constructor's lifetimebound says it all; capture_by(this) there is allowed when it is true.
      Hint &c = h.capture[i];
      note(false, itself || carried, true, c.needed, c.justified, c.written, c.seen);
    }
  }
  namedLifetimes(fd, apart, hints);
  if (member && hints) {
    const auto from = static_cast<int>(facts_.memberResult(md));
    const bool object = (from & static_cast<int>(Facts::ResultFrom::object)) != 0;
    note(object && !returnsSelf(md), from != 0, Facts::thisBound(fd), h.boundThis.needed, h.boundThis.justified,
         h.boundThis.written, h.boundThis.seen);
  }
}

namespace {
// The class owns memory reached through it: a member it releases (proven, or `maybe`: one reaching code that may
// release it), or a member of an owning class.
bool ownsMemory(Facts &facts, const CXXRecordDecl *rd, bool maybe, int depth = 0) {
  rd = rd->getDefinition();
  if (!rd || depth > 8)
    return false;
  for (const FieldDecl *f : rd->fields()) {
    if (maybe ? facts.mayOwnField(f) : facts.ownedField(f))
      return true;
    if (const CXXRecordDecl *frd = f->getType()->getAsCXXRecordDecl()) {
      const Facts::StdKind k = Facts::stdKind(frd);
      if (k == Facts::StdKind::owner || k == Facts::StdKind::shared || k == Facts::StdKind::erased)
        return true;
      if (k == Facts::StdKind::none && ownsMemory(facts, frd, maybe, depth + 1))
        return true;
    }
  }
  for (const CXXBaseSpecifier &b : rd->bases())
    if (const CXXRecordDecl *brd = b.getType()->getAsCXXRecordDecl(); brd && ownsMemory(facts, brd, maybe, depth + 1))
      return true;
  return false;
}
} // namespace

namespace {
// The expression reaches memory through a pointer member of `this`: `block_->count`, `*ptr_`, `ptr_->x.y`.
bool throughMember(const Expr *e) {
  for (e = strip(e); e;) {
    if (const auto *me = llvm::dyn_cast<MemberExpr>(e)) {
      const Expr *base = strip(me->getBase());
      if (me->isArrow() && !llvm::isa<CXXThisExpr>(base) && rootedAtThis(base))
        return true;
      if (llvm::isa<CXXThisExpr>(base))
        return false;
      e = base;
    } else if (const auto *u = llvm::dyn_cast<UnaryOperator>(e); u && u->getOpcode() == UO_Deref) {
      return rootedAtThis(strip(u->getSubExpr()));
    } else {
      return false;
    }
  }
  return false;
}

// The body, or a member function of the same object it calls, acts on what a pointer member points to: changes
// it (a count), calls a member of it, or hands it to a function (`traits::add_ref(*ptr_)`, `drop(ptr_)`).
bool actsThroughMember(const Stmt *body, int depth) {
  struct V : RecursiveASTVisitor<V> {
    int depth;
    bool found = false;
    bool TraverseLambdaExpr(LambdaExpr *) { return true; }
    bool VisitUnaryOperator(UnaryOperator *u) {
      found |= u->isIncrementDecrementOp() && throughMember(u->getSubExpr());
      return !found;
    }
    bool VisitCompoundAssignOperator(CompoundAssignOperator *c) {
      found |= throughMember(c->getLHS());
      return !found;
    }
    bool VisitCallExpr(CallExpr *c) {
      if (const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(c)) {
        const Expr *obj = mc->getImplicitObjectArgument();
        // `block_->release()`: the object argument is the pointer member itself.
        const auto *callee = llvm::dyn_cast<MemberExpr>(mc->getCallee()->IgnoreParens());
        const bool arrowOnMember =
            callee && callee->isArrow() && obj && !llvm::isa<CXXThisExpr>(strip(obj)) && rootedAtThis(strip(obj));
        if (obj && (arrowOnMember || throughMember(obj))) {
          found = true;
          return false;
        }
        if (obj && llvm::isa<CXXThisExpr>(strip(obj)) && depth < 3)
          if (const FunctionDecl *fd = mc->getDirectCallee(); fd && fd->hasBody())
            found = actsThroughMember(fd->getBody(), depth + 1);
        return !found;
      }
      for (const Expr *a : c->arguments()) {
        const Expr *x = strip(a);
        if (throughMember(x) || (rootedAtThis(x) && x->getType()->isPointerType())) {
          found = true;
          return false;
        }
      }
      return true;
    }
  } v;
  v.depth = depth;
  v.TraverseStmt(const_cast<Stmt *>(body));
  return v.found;
}
} // namespace

// Named lifetimes are a signature for callers that cannot see the body; where it is visible they must agree with it,
// and they are required where the declaration stands apart and Rust's elision (the result borrows the object) would
// be wrong. A name no RELOCO_LT_RETURN uses says nothing clang's hints do not.
void AnnotationCheck::namedLifetimes(const FunctionDecl *fd, bool apart, bool hints) {
  const FunctionDecl *pattern = patternOf(fd);
  if (!namedChecked_.insert(pattern).second)
    return;
  const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd);
  const bool member = md && !md->isStatic() && !llvm::isa<CXXConstructorDecl>(md) && !llvm::isa<CXXDestructorDecl>(md);
  const FunctionDecl *first = pattern->getFirstDecl();
  const auto names = Facts::returnLifetimes(fd);
  for (unsigned i = 0; i < fd->getNumParams(); ++i)
    for (const FunctionDecl *r : pattern->redecls())
      if (i < r->getNumParams())
        for (llvm::StringRef n : Facts::lifetimes(r->getParamDecl(i), "reloco_lt:"))
          if (!llvm::is_contained(names, n))
            diag(r->getParamDecl(i)->getLocation(), "RELOCO_LT(%0) on %1 is named by no RELOCO_LT_RETURN of %2: "
                                                    "lifetimebound and lifetime_capture_by say what it keeps")
                << n << r->getParamDecl(i) << fd;
  if (!facts_.carrier(fd->getReturnType())) {
    if (!names.empty())
      diag(first->getLocation(), "%0 is declared RELOCO_LT_RETURN, but its result carries no borrow") << first;
    return;
  }
  if (!names.empty()) {
    bool object = false;
    bool fields = false;
    for (llvm::StringRef n : names) {
      const bool self = member && Facts::thisLifetime(fd, n);
      const bool field = member && Facts::fieldLifetime(md->getParent(), n);
      bool param = false;
      for (unsigned i = 0; i < fd->getNumParams(); ++i)
        param |= Facts::paramLifetime(fd, i, n);
      if (!self && !field && !param)
        diag(first->getLocation(), "RELOCO_LT_RETURN(%0) on %1 names a lifetime no parameter, field or "
                                   "RELOCO_LT_THIS carries")
            << n << first;
      object |= self;
      fields |= field;
    }
    if (member) {
      const auto from = static_cast<int>(facts_.memberResult(md));
      if ((from & static_cast<int>(Facts::ResultFrom::object)) && !object && !Facts::thisBound(fd) && !returnsSelf(md))
        diag(first->getLocation(), "the result of %0 refers to the object, which its RELOCO_LT_RETURN does not "
                                   "name: tag it RELOCO_LT_THIS")
            << first;
      if ((from & static_cast<int>(Facts::ResultFrom::objectsBorrows)) && !fields)
        diag(first->getLocation(), "the result of %0 refers to what the object borrows, but no field its "
                                   "RELOCO_LT_RETURN names carries it: tag the field RELOCO_LT")
            << first;
    }
    return;
  }
  if (apart && member && hints && facts_.memberResult(md) == Facts::ResultFrom::objectsBorrows)
    diag(first->getLocation(), "the result of %0 borrows what the object borrows, not the object; callers that see "
                               "only this declaration take it to borrow the object (Rust's elision): tag the field "
                               "RELOCO_LT(name) and %0 RELOCO_LT_RETURN(name)")
        << first;
}

void AnnotationCheck::record(const CXXRecordDecl *rd) {
  if (const CXXRecordDecl *pattern = patternOf(rd); namedChecked_.insert(pattern).second) {
    // A field's name is for the RELOCO_LT_RETURN of a member function; with none, it says nothing.
    llvm::SmallVector<llvm::StringRef, 4> returned;
    for (const Decl *d : pattern->decls()) {
      const FunctionDecl *m = llvm::dyn_cast<FunctionDecl>(d);
      if (const auto *t = llvm::dyn_cast<FunctionTemplateDecl>(d))
        m = t->getTemplatedDecl();
      if (m)
        for (llvm::StringRef n : Facts::returnLifetimes(m))
          returned.push_back(n);
    }
    for (const FieldDecl *f : pattern->fields())
      for (llvm::StringRef n : Facts::lifetimes(f, "reloco_lt:"))
        if (!llvm::is_contained(returned, n))
          diag(f->getLocation(), "RELOCO_LT(%0) on %1 is named by no RELOCO_LT_RETURN in %2: what the field keeps "
                                 "is derived")
              << n << f << pattern;
  }
  const QualType type = rd->getASTContext().getCanonicalTagType(rd);
  const bool owns = ownsMemory(facts_, rd, false);
  const bool mayOwn = owns || ownsMemory(facts_, rd, true);
  // Only a class users build needs a class hint: one whose constructors are all protected or private is a base.
  bool built = !rd->hasUserDeclaredConstructor();
  for (const CXXConstructorDecl *c : rd->ctors())
    built |= !c->isImplicit() && !c->isDeleted() && c->getAccess() == AS_public;
  const bool carries = facts_.carrier(type);
  // Hands out references into itself (an owner), or is built from what it borrows (a pointer).
  bool handsOut = false;
  bool builtFromBorrow = false;
  for (const CXXMethodDecl *m : rd->methods()) {
    if (!m->hasBody() || m->isStatic())
      continue;
    if (const auto *c = llvm::dyn_cast<CXXConstructorDecl>(m)) {
      if (c->isCopyOrMoveConstructor())
        continue;
      for (unsigned i = 0; i < c->getNumParams() && !builtFromBorrow; ++i)
        builtFromBorrow = c->getParamDecl(i)->getType()->isReferenceType() && facts_.paramFlows(c, i, true);
    } else if (!llvm::isa<CXXDestructorDecl>(m) && !returnsSelf(m)) {
      handsOut |= (static_cast<int>(facts_.memberResult(m)) & static_cast<int>(Facts::ResultFrom::object)) != 0;
    }
  }
  ClassHints &h = classes_[patternOf(rd)];
  if (Facts::sharedOwner(rd)) {
    // The declaration is a promise; its shape is checked: copies retain, the destructor releases.
    bool retains = false;
    bool copyable = false;
    for (const CXXConstructorDecl *c : rd->ctors()) {
      if (c->isDeleted() || c->isMoveConstructor() || c->getNumParams() == 0)
        continue;
      const CXXRecordDecl *from = c->getParamDecl(0)->getType().getNonReferenceType()->getAsCXXRecordDecl();
      if (!from || !Facts::sharedOwner(from))
        continue;
      copyable = true;
      retains |= c->hasBody() && actsThroughMember(c->getBody(), 0);
    }
    const CXXDestructorDecl *dtor = rd->getDestructor();
    const bool releases = dtor && dtor->hasBody() && actsThroughMember(dtor->getBody(), 0);
    h.sharedSeen = true;
    h.sharedCopies |= copyable;
    h.sharedRetains |= retains;
    h.sharedReleases |= releases;
  }
  // Owner tells clang that references handed out die with the object: true of inline storage (an array member)
  // as well; it is required only where the memory is reached indirectly.
  note(built && owns && handsOut, mayOwn || handsOut, rd->hasAttr<OwnerAttr>(), h.owner.needed, h.owner.justified,
       h.owner.written, h.owner.seen);
  note(built && carries && !mayOwn && builtFromBorrow, carries && !owns, rd->hasAttr<PointerAttr>(), h.pointer.needed,
       h.pointer.justified, h.pointer.written, h.pointer.seen);
}

void AnnotationCheck::onEndOfTranslationUnit() {
  for (auto &[fd, h] : functions_) {
    const FunctionDecl *first = fd->getCanonicalDecl();
    const bool ctor = llvm::isa<CXXConstructorDecl>(fd);
    for (unsigned i = 0; i < h.bound.size() && i < first->getNumParams(); ++i) {
      const ParmVarDecl *p = first->getParamDecl(i);
      const Hint &b = h.bound[i];
      if (b.seen && b.needed && !b.written)
        diag(p->getLocation(), ctor ? "the object keeps %0: mark it lifetimebound (RELOCO_LIFETIMEBOUND) so clang "
                                      "sees the borrow"
                                    : "the result may refer to %0: mark it lifetimebound (RELOCO_LIFETIMEBOUND) so "
                                      "clang sees the borrow")
            << p;
      else if (b.seen && b.written && !b.justified)
        diag(p->getLocation(), ctor ? "%0 is marked lifetimebound, but the object never keeps it"
                                    : "%0 is marked lifetimebound, but the result never refers to it")
            << p;
      const Hint &c = h.capture[i];
      if (c.seen && c.needed && !c.written)
        diag(p->getLocation(), "%0 is stored in the object: mark it lifetime_capture_by(this) "
                               "(RELOCO_LIFETIME_CAPTURE_BY_THIS) so clang sees the borrow")
            << p;
      else if (c.seen && c.written && !c.justified)
        diag(p->getLocation(), "%0 is marked lifetime_capture_by(this), but the object never keeps it") << p;
      const Hint &r = h.releases[i];
      if (r.seen && r.needed && !r.written)
        diag(first->getLocation(), "%0 frees what %1 points to: declare it RELOCO_FREES(%2) so callers that see "
                                   "only this declaration know")
            << first << p << i;
      else if (r.seen && r.written && !r.justified)
        diag(first->getLocation(), "%0 is declared RELOCO_FREES(%2), but it never frees what %1 points to")
            << first << p << i;
    }
    const Hint &t = h.boundThis;
    if (t.seen && t.needed && !t.written)
      diag(first->getLocation(), "the result refers to the object: mark %0 lifetimebound (RELOCO_LIFETIMEBOUND "
                                 "after the parameter list) so clang sees the borrow")
          << first;
    else if (t.seen && t.written && !t.justified)
      diag(first->getLocation(), "%0 is marked lifetimebound, but its result never refers to the object") << first;
  }
  for (auto &[rd, h] : classes_) {
    if (h.sharedSeen && !(h.sharedCopies && h.sharedRetains))
      diag(rd->getLocation(), "%0 is declared a shared owner (RELOCO_SHARED_OWNER), but no copy of it retains what it "
                              "shares: a copy would borrow the original")
          << rd;
    if (h.sharedSeen && !h.sharedReleases)
      diag(rd->getLocation(), "%0 is declared a shared owner (RELOCO_SHARED_OWNER), but its destructor releases "
                              "nothing")
          << rd;
    if (h.owner.needed && !h.owner.written)
      diag(rd->getLocation(), "%0 owns memory it hands out references to: mark it [[gsl::Owner]] (RELOCO_OWNER) "
                              "so clang sees borrows of it")
          << rd;
    else if (h.owner.written && !h.owner.justified)
      diag(rd->getLocation(), "%0 is marked [[gsl::Owner]], but it owns no memory") << rd;
    if (h.pointer.needed && !h.pointer.written)
      diag(rd->getLocation(), "%0 borrows what it is built from: mark it [[gsl::Pointer]] (RELOCO_POINTER) so clang "
                              "sees the borrow")
          << rd;
    else if (h.pointer.written && !h.pointer.justified)
      diag(rd->getLocation(), "%0 is marked [[gsl::Pointer]], but it borrows nothing") << rd;
  }
  functions_.clear();
  classes_.clear();
}

} // namespace reloco::tidy
