// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "AnnotationCheck.h"

#include "clang/AST/Attr.h"
#include "clang/AST/TypeLoc.h"
#include "clang/ASTMatchers/ASTMatchFinder.h"

using namespace clang;
using namespace clang::ast_matchers;

namespace reloco::tidy {

namespace {

bool paramBound(const FunctionDecl *fd, unsigned i) {
  for (const FunctionDecl *r : fd->redecls())
    if (i < r->getNumParams() && r->getParamDecl(i)->hasAttr<LifetimeBoundAttr>())
      return true;
  return false;
}

bool paramCapturedByThis(const FunctionDecl *fd, unsigned i) {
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
bool thisBound(const FunctionDecl *fd) {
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

void AnnotationCheck::registerMatchers(MatchFinder *finder) {
  finder->addMatcher(functionDecl(isDefinition(), unless(isImplicit())).bind("fn"), this);
  finder->addMatcher(cxxRecordDecl(isDefinition(), unless(isImplicit())).bind("class"), this);
}

void AnnotationCheck::check(const MatchFinder::MatchResult &result) {
  const SourceManager &sm = *result.SourceManager;
  auto skip = [&](const Decl *d) {
    return d->isInStdNamespace() || sm.isInSystemHeader(sm.getExpansionLoc(d->getLocation()));
  };
  if (const auto *fd = result.Nodes.getNodeAs<FunctionDecl>("fn")) {
    if (!fd->isDependentContext() && !fd->isDefaulted() && !fd->isDeleted() && !skip(patternOf(fd)))
      function(fd);
  } else if (const auto *rd = result.Nodes.getNodeAs<CXXRecordDecl>("class")) {
    if (!rd->isDependentContext() && !rd->isLambda() && !rd->isUnion() && !skip(patternOf(rd)))
      record(rd);
  }
}

void AnnotationCheck::function(const FunctionDecl *fd) {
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
    Hint &b = h.bound[i];
    note(ref ? itself : carried, itself || carried, paramBound(fd, i), b.needed, b.justified, b.written, b.seen);
    if (member) {
      const bool storesItself = ref && facts_.storesParam(fd, i, true);
      const bool storesCarried = facts_.storesParam(fd, i, false);
      Hint &c = h.capture[i];
      note(ref ? storesItself : storesCarried, storesItself || storesCarried, paramCapturedByThis(fd, i), c.needed,
           c.justified, c.written, c.seen);
    } else if (ctor && paramCapturedByThis(fd, i)) {
      // A constructor's lifetimebound says it all; capture_by(this) there is allowed when it is true.
      Hint &c = h.capture[i];
      note(false, itself || carried, true, c.needed, c.justified, c.written, c.seen);
    }
  }
  if (member) {
    const auto from = static_cast<int>(facts_.memberResult(md));
    const bool object = (from & static_cast<int>(Facts::ResultFrom::object)) != 0;
    note(object && !returnsSelf(md), from != 0, thisBound(fd), h.boundThis.needed, h.boundThis.justified,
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

void AnnotationCheck::record(const CXXRecordDecl *rd) {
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
  // Owner tells clang that references handed out die with the object: true of inline storage (an array member)
  // as well; it is required only where the memory is reached indirectly.
  note(built && owns && handsOut, mayOwn || handsOut, rd->hasAttr<OwnerAttr>(), h.owner.needed, h.owner.justified, h.owner.written,
       h.owner.seen);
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
