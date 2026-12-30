// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "AnnotationCheck.h"

#include "FactDb.h"

#include "clang/AST/Attr.h"
#include "clang/AST/RecursiveASTVisitor.h"
#include "clang/AST/StmtCXX.h"
#include "clang/AST/TypeLoc.h"
#include "clang/ASTMatchers/ASTMatchFinder.h"
#include "clang/Lex/Preprocessor.h"

using namespace clang;
using namespace clang::ast_matchers;

namespace reloco::tidy {

namespace {

// `T &operator=(...)`, the compound assignments and `++`/`--` return the object for chaining; clang needs no hint for
// that. They are Rust's `Assign`/`AddAssign`, which return `()`: nothing borrows their result. Any other member
// returning the object (a builder's `set_x(..) -> &mut Self`) ties its result to the object, as Rust's elision does.
bool returnsSelf(const CXXMethodDecl *md) {
  switch (md->getOverloadedOperator()) {
  case OO_Equal:
  case OO_PlusEqual:
  case OO_MinusEqual:
  case OO_StarEqual:
  case OO_SlashEqual:
  case OO_PercentEqual:
  case OO_CaretEqual:
  case OO_AmpEqual:
  case OO_PipeEqual:
  case OO_LessLessEqual:
  case OO_GreaterGreaterEqual:
  case OO_PlusPlus: // `++x` is `x += 1`
  case OO_MinusMinus:
    break;
  default:
    return false;
  }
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

// Whether a parameter of the template pattern carries its borrows in a template argument: a `T`, or a class built
// from one that is not itself a view (`optional<T>`, `Upstream`). Rust's `Skip<I>` borrows whatever `I` borrows with
// no annotation; clang's lifetimebound cannot say "borrows if T does", so no hint is asked for. A view of `T`
// (`span<T>`, a [[gsl::Pointer]] template) and a pointer always borrow, whatever `T` is.
bool genericCarrier(QualType t) {
  t = t.getNonReferenceType();
  if (!t->isDependentType() || t->isPointerType())
    return false;
  if (const auto *ts = t->getAs<TemplateSpecializationType>())
    if (const auto *ct = llvm::dyn_cast_or_null<ClassTemplateDecl>(ts->getTemplateName().getAsTemplateDecl()))
      if (const CXXRecordDecl *rd = ct->getTemplatedDecl();
          rd && (rd->getDefinition() ? rd->getDefinition() : rd)->hasAttr<PointerAttr>())
        return false;
  return true;
}

// An instantiation of a template whose body picks its statements by template argument (`if constexpr`): what it
// keeps differs between instantiations, so one that keeps nothing does not refute a written mark (Rust checks a
// generic function's signature once, against the generic body).
bool branchesByArgument(const FunctionDecl *fd) {
  const FunctionDecl *pattern = fd ? fd->getTemplateInstantiationPattern() : nullptr;
  if (!pattern || !pattern->getBody())
    return false;
  struct V : RecursiveASTVisitor<V> {
    bool found = false;
    bool VisitIfStmt(IfStmt *s) {
      found |= s->isConstexpr();
      return !found;
    }
  } v;
  v.TraverseStmt(pattern->getBody());
  return v.found;
}

// A forwarding reference (`U &&` of a function template's own parameter): what it keeps is decided by the type an
// instantiation deduces, as `P: Pattern<'a>` in Rust; it takes a hint only where the result is the reference itself.
bool forwardingParam(QualType t) {
  if (const auto *pe = t->getAs<PackExpansionType>())
    t = pe->getPattern();
  const auto *r = t->getAs<RValueReferenceType>();
  if (!r)
    return false;
  QualType pointee = r->getPointeeTypeAsWritten();
  if (const auto *pe = pointee->getAs<PackExpansionType>())
    pointee = pe->getPattern();
  return !pointee.hasQualifiers() && pointee->getAs<TemplateTypeParmType>() != nullptr;
}

// The pattern's declared type of parameter @p i of @p fd; past a pack's expansion, the pack's own (dependent) type.
QualType patternParamType(const FunctionDecl *fd, unsigned i) {
  const FunctionDecl *p = patternOf(fd);
  const unsigned n = p->getNumParams();
  if (n == 0)
    return fd->getParamDecl(i)->getType();
  for (unsigned k = 0; k < n; ++k)
    if (p->getParamDecl(k)->isParameterPack())
      return i >= k ? p->getParamDecl(k)->getType() : p->getParamDecl(i)->getType();
  return i < n ? p->getParamDecl(i)->getType() : fd->getParamDecl(i)->getType();
}

bool ownsMemory(Facts &facts, const CXXRecordDecl *rd, bool maybe, int depth = 0, bool ownOnly = false);
bool linksThroughCall(Facts &facts, const CXXMethodDecl *md, unsigned i, int depth = 0);
bool addressEscapes(const FunctionDecl *fd, unsigned i);
// A member's body, or its template's where this translation unit never instantiates it (an unused copy constructor).
const Stmt *bodyOrPattern(const FunctionDecl *fd) {
  if (fd->hasBody())
    return fd->getBody();
  if (const FunctionDecl *pattern = fd->getTemplateInstantiationPattern(); pattern && pattern->hasBody())
    return pattern->getBody();
  if (const FunctionDecl *member = fd->getInstantiatedFromMemberFunction(); member && member->hasBody())
    return member->getBody();
  return nullptr;
}

// A function marked `[[clang::annotate("reloco_raw_address")]]` (reloco::ptr::from_mut, from_ref), or its template.
bool rawAddressFn(const FunctionDecl *fd) {
  for (const FunctionDecl *f : {fd, static_cast<const FunctionDecl *>(fd->getTemplateInstantiationPattern())})
    if (f)
      for (const auto *an : f->specific_attrs<AnnotateAttr>())
        if (an->getAnnotation() == "reloco_raw_address")
          return true;
  return false;
}

// An unsafe function whose result is a raw handle (a pointer, `mem_block`), or one inside a result or optional
// (`result<mem_block>`): Rust's `unsafe fn alloc(..) -> *mut u8`, whose result carries no lifetime.
bool rawUnsafeResult(const FunctionDecl *fd) {
  if (!inUnsafeTier(fd))
    return false;
  QualType t = fd->getReturnType();
  if (const auto *ts = llvm::dyn_cast_or_null<ClassTemplateSpecializationDecl>(t->getAsCXXRecordDecl());
      ts && ts->getTemplateArgs().size() >= 1 && ts->getTemplateArgs()[0].getKind() == TemplateArgument::Type &&
      ts->getIdentifier() && (ts->getName() == "expected" || ts->getName() == "optional") && !ts->isInStdNamespace())
    t = ts->getTemplateArgs()[0].getAsType();
  return rawHandle(t);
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
  finder->addMatcher(functionDecl(unless(isImplicit()), hasAttr(attr::Annotate)).bind("declared"), this);
  finder->addMatcher(cxxRecordDecl(isDefinition(), unless(isImplicit())).bind("class"), this);
}

void AnnotationCheck::check(const MatchFinder::MatchResult &result) {
  regions_->collect(*result.Context);
  const SourceManager &sm = *result.SourceManager;
  auto skip = [&](const Decl *d) {
    return d->isInStdNamespace() || sm.isInSystemHeader(sm.getExpansionLoc(d->getLocation()));
  };
  if (const auto *fd = result.Nodes.getNodeAs<FunctionDecl>("declared"); fd && !fd->isTemplateInstantiation())
    releaseIndexes(fd);
  if (const auto *fd = result.Nodes.getNodeAs<FunctionDecl>("fn")) {
    if (!fd->isDependentContext() && !fd->isDefaulted() && !fd->isDeleted() && !skip(patternOf(fd)))
      function(fd, true); // an unsafe function's signature states its lifetimes too, as in Rust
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


// Where parameter @p i is stored: into the object (lifetime_capture_by(this)) or into what another parameter refers
// to (lifetime_capture_by(j)).
void AnnotationCheck::storeHints(const FunctionDecl *fd, const CXXMethodDecl *md, unsigned i, bool member, bool ctor,
                                 FunctionHints &h) {
  const QualType pt = fd->getParamDecl(i)->getType();
  const bool ref = pt->isReferenceType();
  const bool flows =
      ctor && facts_.carrier(pt) && ((ref && facts_.paramFlows(fd, i, true)) || facts_.paramFlows(fd, i, false));
  if (member) {
    const bool storesItself = ref && facts_.storesParam(fd, i, true);
    const bool storesFlow = facts_.storesParam(fd, i, false);
    const bool storesCarried = storesFlow && !genericCarrier(patternParamType(fd, i));
    Hint &c = h.capture[i];
    // A pinned link's address linked in unsafe code keeps no borrow: it unlinks itself.
    const bool linked = !Facts::pinLinked(pt) &&
                        (linksThroughCall(facts_, md, i) || (inUnsafeTier(fd) && addressEscapes(fd, i)));
    // A forwarding reference (`emplace(Args &&...args)`) is stored, or not, by the type an instantiation builds from
    // it, as Rust's `fn emplace<A>(a: A) where T: From<A>`: the lifetime is in the type, no hint is asked for.
    const bool forwarded = forwardingParam(patternParamType(fd, i));
    // An instantiation for a pinned link keeps nothing (it unlinks itself), which does not refute a template's
    // mark: other element types are kept.
    const bool pinnedInstance = Facts::pinLinked(pt) && patternParamType(fd, i)->isDependentType();
    note(ref ? storesItself && !forwarded : storesCarried, storesItself || storesFlow || linked || pinnedInstance,
         Facts::paramCapturedByThis(fd, i), c.needed, c.justified, c.written, c.seen);
  } else if (ctor && Facts::paramCapturedByThis(fd, i)) {
    // A constructor's lifetimebound says it all; capture_by(this) there is allowed when it is true.
    Hint &c = h.capture[i];
    note(false, flows, true, c.needed, c.justified, c.written, c.seen);
  }
  // Stored into what another parameter refers to (`attach(owner, holder)` setting the holder's backref):
  // lifetime_capture_by(j), Rust's `fn attach(owner: &'a O, holder: &mut H<'a>)`.
  for (unsigned j = 0; j < fd->getNumParams(); ++j) {
    if (j == i)
      continue;
    const QualType jt = fd->getParamDecl(j)->getType();
    if (!jt->isReferenceType() && !jt->isPointerType())
      continue;
    const bool intoItself = ref && facts_.storesParamInto(fd, i, j, true);
    const bool intoFlow = facts_.storesParamInto(fd, i, j, false);
    const bool intoCarried = intoFlow && !genericCarrier(patternParamType(fd, i));
    const bool written = Facts::paramCapturedByParam(fd, i, j);
    if (!intoItself && !intoFlow && !written)
      continue;
    // Into a `T &`: what it keeps depends on what T is (Rust's `v: &mut T` with `T: Deserialize<'de>`), so an
    // instantiation that keeps nothing does not refute the mark.
    const bool generic = genericCarrier(patternParamType(fd, j));
    Hint &c = h.captureParam[{i, j}];
    note(ref ? intoItself : intoCarried, intoItself || intoFlow || (written && (generic || branchesByArgument(fd))),
         written, c.needed,
         c.justified, c.written, c.seen);
  }
}

void AnnotationCheck::function(const FunctionDecl *fd, bool hints) {
  if (Facts::markedUnbound(fd)) {
    // Detaching a result from every borrow is Rust's lifetime transmute: only an unsafe function may do it, and its
    // signature then states no lifetimes.
    if (!inUnsafeTier(fd) && unboundRefused_.insert(fd->getCanonicalDecl()).second)
      diag(fd->getLocation(), "RELOCO_UNBOUND_RESULT on %0, which is not unsafe: only an unsafe function (Rust's "
                              "lifetime transmute) may give a result that borrows nothing; mark it "
                              "RELOCO_UNSAFE(\"what callers ensure\")")
          << fd;
    if (inUnsafeTier(fd))
      return;
  }
  const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd);
  if (md && md->getParent()->isLambda()) {
    // A closure's signature is not inferred from its body where it would need `'static` (Rust: `|x: &i32|
    // keep_static(x)` is E0521): a parameter handed on where it must live as long as the program says so, and the
    // closure's callers are held to it.
    if (hints)
      for (unsigned i = 0; i < fd->getNumParams(); ++i)
        if (facts_.paramReachesStatic(fd, i) && !Facts::paramRequires(fd, i, Facts::Requires::staticLifetime))
          diag(fd->getParamDecl(i)->getLocation(),
               "what %0 carries is handed on where it must live as long as the program: mark it "
               "RELOCO_REQUIRE_STATIC (Rust's `'static` bound) so callers are held to it")
              << fd->getParamDecl(i);
    return;
  }
  // Copies and moves make an independent value by the language's rules; they take no hint.
  if (const auto *c = llvm::dyn_cast<CXXConstructorDecl>(fd); c && c->isCopyOrMoveConstructor())
    return;
  if (md && (md->isCopyAssignmentOperator() || md->isMoveAssignmentOperator()))
    return;
  // A coroutine returning a [[clang::coro_lifetimebound]] type: clang takes every parameter (and the object) as
  // lifetimebound, which is what the frame does (it keeps them all). The type is the hint for what the result
  // borrows; what the body stores into the object or another argument outlives the frame, and takes its hint as an
  // async fn's signature names it (`self: &mut Holder<'a>, d: &'a Dev`).
  bool frameKeeps = false;
  if (const FunctionDecl *def = fd->getDefinition(); def && llvm::isa_and_nonnull<CoroutineBodyStmt>(def->getBody()))
    if (const CXXRecordDecl *rd = fd->getReturnType()->getAsCXXRecordDecl(); rd && rd->hasAttr<CoroLifetimeBoundAttr>())
      frameKeeps = true;
  const bool ctor = llvm::isa<CXXConstructorDecl>(fd);
  const bool member = md && !md->isStatic() && !ctor && !llvm::isa<CXXDestructorDecl>(md);
  const bool result = facts_.carrier(fd->getReturnType());
  FunctionHints &h = functions_[patternOf(fd)];
  h.bound.resize(std::max<size_t>(h.bound.size(), fd->getNumParams()));
  h.capture.resize(h.bound.size());
  h.releases.resize(h.bound.size());
  h.statik.resize(h.bound.size());
  // RELOCO_FREES is what callers that see only a declaration know: it is required where the definition is apart
  // from the first declaration (a header declares, a source file defines), and must be true wherever it is written.
  const FunctionDecl *first = patternOf(fd)->getFirstDecl();
  const bool apart = first != patternOf(fd)->getDefinition();
  // For what a result borrows, apart means in another file than the declaration (a library's source), which some
  // callers do not see: a template's or an inline function's definition later in the same header is seen by every
  // caller, as the body itself.
  const FunctionDecl *definition = patternOf(fd)->getDefinition();
  const SourceManager &sm = fd->getASTContext().getSourceManager();
  const bool unseen = apart && (!definition || sm.getFileID(sm.getExpansionLoc(first->getLocation())) !=
                                                   sm.getFileID(sm.getExpansionLoc(definition->getLocation())));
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
    // A copy of a generic value keeps only what its type borrows: no hint (see genericCarrier).
    const bool flows = itself || carried;
    const QualType declared = patternParamType(fd, i);
    if (genericCarrier(declared))
      carried = false;
    if (forwardingParam(declared) && !fd->getReturnType()->isReferenceType())
      itself = false;
    // A class value that owns memory (a Vec, an Rc, a json) is the callee's own after the move: clang's
    // lifetimebound there would bind the argument object, which dies with the call. What such a value borrows (its
    // allocator) is in its type, as `Vec<T, &'a A>` in Rust; a view by value ([[gsl::Pointer]]) takes the hint.
    if (!ref)
      if (const CXXRecordDecl *rd = pt->getAsCXXRecordDecl();
          rd && !rd->hasAttr<PointerAttr>() &&
          (rd->hasAttr<OwnerAttr>() || Facts::sharedOwner(rd) || ownsMemory(facts_, rd, true)))
        carried = false;
    const bool frees = facts_.releasesParam(fd, i);
    Hint &r = h.releases[i];
    // Operator delete is the language's release, declared implicitly: every caller knows what it frees.
    const OverloadedOperatorKind op = fd->getOverloadedOperator();
    const bool known = op == OO_Delete || op == OO_Array_Delete;
    note(frees && apart && !known, frees, Facts::declaredFrees(fd, i).value_or(false), r.needed, r.justified, r.written,
         r.seen);
    // A raw pointer in an unsafe function's signature carries no lifetime, as in Rust (Box::from_raw): what the
    // function does with it (adopting it) is its callers' duty. What it frees is its interface, checked above.
    if (!hints || (rawHandle(pt) && inUnsafeTier(fd)))
      continue;
    if (frameKeeps) {
      storeHints(fd, md, i, member, ctor, h);
      continue;
    }
    // Handed on where it must live as long as the program (an any, a thread): the parameter says so, as Rust's
    // `T: 'static` bound. A value that owns its memory has what it borrows in its type, as above.
    {
      bool reaches = facts_.paramReachesStatic(fd, i);
      if (!ref)
        if (const CXXRecordDecl *rd = pt->getAsCXXRecordDecl();
            rd && !rd->hasAttr<PointerAttr>() &&
            (rd->hasAttr<OwnerAttr>() || Facts::sharedOwner(rd) || ownsMemory(facts_, rd, true)))
          reaches = false;
      Hint &s = h.statik[i];
      note(reaches, reaches, Facts::paramRequires(fd, i, Facts::Requires::staticLifetime), s.needed, s.justified,
           s.written, s.seen);
    }
    Hint &b = h.bound[i];
    // A raw address (`reloco::ptr::from_mut`, Rust's `ptr::from_mut(&mut x) -> *mut T`): the pointer has no lifetime.
    // So has a raw block an unsafe function hands out (`allocate`, Rust's `GlobalAlloc::alloc -> *mut u8`).
    if (rawAddressFn(fd) || rawUnsafeResult(fd))
      continue;
    const bool inner = flows && !itself && !ctor && facts_.paramFlowsInner(fd, i);
    b.inner |= inner;
    b.unseen |= unseen;
    b.flows |= flows;
    const bool written = Facts::paramBound(fd, i);
    const bool needed = (ref ? itself : carried) && !inner && (written || ctor || proven_.paramFlows(fd, i, ref));
    const bool justified = flows ? !inner : written && !ctor && declared_.bodyFlows(fd, i);
    note(needed, justified, written, b.needed, b.justified, b.written, b.seen);
    storeHints(fd, md, i, member, ctor, h);
  }
  if (!frameKeeps)
    namedLifetimes(fd, unseen, hints);
  // The object lent to what a parameter refers to (`cmds.lend_to(shell)`): lifetime_capture_by(j) after the
  // parameter list, Rust's `fn lend_to(&'a mut self, holder: &mut H<'a>)`.
  if (member && hints && md->isInstance()) {
    for (unsigned j = 0; j < fd->getNumParams(); ++j) {
      const QualType jt = fd->getParamDecl(j)->getType();
      if (!jt->isReferenceType() && !jt->isPointerType())
        continue;
      const bool itself = facts_.storesThisInto(fd, j, true);
      const bool flow = facts_.storesThisInto(fd, j, false);
      const bool written = Facts::thisCapturedByParam(fd, j);
      if (!itself && !flow && !written)
        continue;
      Hint &c = h.thisInto[j];
      note(itself, itself || flow, written, c.needed, c.justified, c.written, c.seen);
    }
  }
  if (member && hints && !frameKeeps) {
    const auto from = static_cast<int>(facts_.memberResult(md));
    const bool object = (from & static_cast<int>(Facts::ResultFrom::object)) != 0;
    // An unsafe raw getter (`unsafe_data()`) carries no lifetime, as Vec::as_ptr's; lifetimebound there is allowed,
    // not required: clang then still catches a pointer taken from a temporary.
    const bool rawUnsafe = rawUnsafeResult(md);
    const bool written = Facts::thisBound(fd);
    note(object && !returnsSelf(md), from != 0 || rawUnsafe || (written && declared_.bodyFlowsFromObject(md)), written,
         h.boundThis.needed, h.boundThis.justified, h.boundThis.written, h.boundThis.seen);
  }
}

namespace {
// The class owns memory reached through it: a member it releases (proven, or `maybe`: one reaching code that may
// release it), or a member of an owning class.
// Whether @p e names parameter @p p, through member accesses, derefs and casts (`w.x`, `*p`, `std::addressof(p)`).
bool namesParam(const Expr *e, const ParmVarDecl *p) {
  for (int depth = 0; e && depth < 12; ++depth) {
    e = e->IgnoreParenImpCasts();
    if (const auto *d = llvm::dyn_cast<DeclRefExpr>(e))
      return d->getDecl() == p;
    if (const auto *me = llvm::dyn_cast<MemberExpr>(e))
      e = me->getBase();
    else if (const auto *dme = llvm::dyn_cast<CXXDependentScopeMemberExpr>(e)) // in a template's pattern
      e = dme->isImplicitAccess() ? nullptr : dme->getBase();
    else if (const auto *u = llvm::dyn_cast<UnaryOperator>(e))
      e = u->getSubExpr();
    else if (const auto *c = llvm::dyn_cast<CallExpr>(e); c && c->getNumArgs() == 1 && !llvm::isa<CXXMemberCallExpr>(c))
      e = c->getArg(0); // std::addressof(p), a hook accessor `get(&p)`
    else if (const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(e))
      e = mc->getImplicitObjectArgument(); // `p.template mut_as<U>()`
    else if (const auto *oc = llvm::dyn_cast<CXXOperatorCallExpr>(e); oc && oc->getNumArgs() == 1)
      e = oc->getArg(0); // `*cancel` of a pointer class
    else if (const auto *ce = llvm::dyn_cast<CXXConstructExpr>(e); ce && ce->getNumArgs() == 1)
      e = ce->getArg(0); // copied into a by-value pointer class parameter
    else if (const auto *m = llvm::dyn_cast<MaterializeTemporaryExpr>(e))
      e = m->getSubExpr();
    else if (const auto *bt = llvm::dyn_cast<CXXBindTemporaryExpr>(e))
      e = bt->getSubExpr();
    else
      return false;
  }
  return false;
}

// A pointer, possibly wrapped on the way into a pointer class (`value_ptr<R>(this)`, `std::addressof(core_)`).
bool pointerSource(const Expr *e, ASTContext &ctx) {
  for (int depth = 0; e && depth < 6; ++depth) {
    e = e->IgnoreParenImpCasts();
    if (const auto *m = llvm::dyn_cast<MaterializeTemporaryExpr>(e))
      e = m->getSubExpr();
    else if (const auto *b = llvm::dyn_cast<CXXBindTemporaryExpr>(e))
      e = b->getSubExpr();
    else if (const auto *f = llvm::dyn_cast<CXXFunctionalCastExpr>(e))
      e = f->getSubExpr();
    else if (const auto *c = llvm::dyn_cast<CXXConstructExpr>(e); c && c->getNumArgs() >= 1)
      e = c->getArg(0);
    else
      return !e->isNullPointerConstant(ctx, Expr::NPC_ValueDependentIsNotNull) &&
             (e->getType()->isPointerType() || llvm::isa<CXXThisExpr>(e));
  }
  return false;
}

// The callee stores into the members of its parameter @p k (`w.reactor_ = this`): it links that argument.
bool storesIntoParam(const FunctionDecl *callee, unsigned k) {
  if (!callee)
    return false;
  if (!callee->hasBody()) // not instantiated here: its template's body
    if (const FunctionDecl *pattern = callee->getTemplateInstantiationPattern())
      callee = pattern;
  if (k >= callee->getNumParams() || !callee->getBody())
    return false;
  struct V : RecursiveASTVisitor<V> {
    const ParmVarDecl *p;
    bool found = false;
    bool VisitBinaryOperator(BinaryOperator *b) {
      if (b->getOpcode() != BO_Assign)
        return true;
      const Expr *lhs = b->getLHS()->IgnoreParenImpCasts();
      const Expr *base = nullptr;
      if (const auto *me = llvm::dyn_cast<MemberExpr>(lhs))
        base = me->getBase();
      else if (const auto *dme = llvm::dyn_cast<CXXDependentScopeMemberExpr>(lhs); dme && !dme->isImplicitAccess())
        base = dme->getBase(); // `w.reactor_ = this` in a template's pattern
      found |= base && namesParam(base, p) && pointerSource(b->getRHS(), p->getASTContext());
      return !found;
    }
    bool VisitCXXOperatorCallExpr(CXXOperatorCallExpr *o) { // `w.reactor_ = this` through a pointer wrapper
      if (o->getOperator() != OO_Equal || o->getNumArgs() != 2)
        return true;
      const auto *lhs = llvm::dyn_cast<MemberExpr>(o->getArg(0)->IgnoreParenImpCasts());
      found |= lhs && namesParam(lhs->getBase(), p) && pointerSource(o->getArg(1), p->getASTContext());
      return !found;
    }
  } v;
  v.p = callee->getParamDecl(k);
  v.TraverseStmt(callee->getBody());
  return v.found;
}

// The object itself: `*this`, `this`, or an accessor of it (`mut_as<U>()`, `derived()`).
bool selfArgument(const Expr *e) {
  for (int depth = 0; e && depth < 6; ++depth) {
    e = e->IgnoreParenImpCasts();
    if (llvm::isa<CXXThisExpr>(e))
      return true;
    if (const auto *u = llvm::dyn_cast<UnaryOperator>(e); u && u->getOpcode() == UO_Deref)
      e = u->getSubExpr();
    else if (const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(e); mc && mc->getNumArgs() == 0)
      e = mc->getImplicitObjectArgument();
    else
      return false;
  }
  return false;
}

// A member function hands its object and parameter @p i to a call that links them (`reactor.arm_watch(*this, ...)`
// stores the reactor into the watch): the object keeps the parameter, as a Rust `fn arm(&'r self, r: &'r R)`.
bool linksThroughCall(Facts &facts, const CXXMethodDecl *md, unsigned i, int depth) {
  const FunctionDecl *pattern = patternOf(md);
  if (!pattern || i >= pattern->getNumParams() || !pattern->getBody() || depth > 5)
    return false;
  const FunctionDecl *body = md->hasBody() ? md : pattern;
  struct V : RecursiveASTVisitor<V> {
    Facts *facts;
    const ParmVarDecl *p;
    int depth;
    bool found = false;
    bool VisitCallExpr(CallExpr *c) {
      const FunctionDecl *callee = c->getDirectCallee();
      if (!callee)
        return true;
      const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(c);
      bool involves = mc && namesParam(mc->getImplicitObjectArgument(), p);
      for (const Expr *a : c->arguments())
        involves |= namesParam(a, p);
      if (!involves)
        return true;
      for (unsigned k = 0; k < c->getNumArgs() && k < callee->getNumParams() && !found; ++k)
        found = selfArgument(c->getArg(k)) && storesIntoParam(callee, k);
      // Handed to a function of this object or of one of its members (`outer_slot_.connect(outer)`,
      // `start(h, std::addressof(cancel))`) that keeps it: the object keeps it through that member.
      const auto *cm = llvm::dyn_cast<CXXMethodDecl>(callee);
      const Expr *obj = mc ? mc->getImplicitObjectArgument() : nullptr;
      if (!found && cm && !cm->isStatic() && obj &&
          (llvm::isa<CXXThisExpr>(obj->IgnoreParenImpCasts()) || rootedAtThis(obj->IgnoreParenImpCasts())))
        for (unsigned k = 0; k < c->getNumArgs() && k < callee->getNumParams() && !found; ++k)
          found = namesParam(c->getArg(k), p) &&
                  (facts->storesParam(callee, k, true) || facts->storesParam(callee, k, false) ||
                   linksThroughCall(*facts, cm, k, depth + 1) ||
                   (inUnsafeTier(callee) && addressEscapes(callee->hasBody() ? callee : patternOf(callee), k)));
      return !found;
    }
  } v;
  v.facts = &facts;
  v.depth = depth;
  v.p = body->getParamDecl(i);
  v.TraverseStmt(body->getBody());
  return v.found;
}

// An unsafe function's parameter whose address is stored or handed on (`*last_ptr_ = &node`, a link helper's
// `get(&node)`): what keeps it is the function's stated contract, as an unsafe Rust fn linking a raw node.
bool addressEscapes(const FunctionDecl *fd, unsigned i) {
  if (!fd->getBody() || i >= fd->getNumParams())
    return false;
  struct V : RecursiveASTVisitor<V> {
    const ParmVarDecl *p;
    bool found = false;
    bool VisitUnaryOperator(UnaryOperator *u) {
      found |= u->getOpcode() == UO_AddrOf && namesParam(u->getSubExpr(), p);
      return !found;
    }
    bool VisitCallExpr(CallExpr *c) {
      if (const FunctionDecl *callee = c->getDirectCallee(); callee && isStd(callee, "addressof"))
        found |= c->getNumArgs() == 1 && namesParam(c->getArg(0), p);
      return !found;
    }
  } v;
  v.p = fd->getParamDecl(i);
  v.TraverseStmt(fd->getBody());
  return v.found;
}

// std's inline value wrappers (std.rfacts: `inline_values`): what they own is what their type arguments own.
bool stdValueWrapper(const CXXRecordDecl *rd) { return FactDb::get().hasTrait(rd, "inline_values"); }

bool ownsMemory(Facts &facts, const CXXRecordDecl *rd, bool maybe, int depth, bool ownOnly) {
  rd = rd->getDefinition();
  if (!rd || depth > 8)
    return false;
  for (const FieldDecl *f : rd->fields()) {
    // ownOnly: what the class itself owns. A value of its type argument (`E m_error`, an optional's payload) owns
    // what that type does, as Rust's `Err(E)`: the type argument's own hints say so.
    if (ownOnly && genericValueField(f))
      continue;
    if (maybe ? facts.mayOwnField(f) : facts.ownedField(f))
      return true;
    if (const CXXRecordDecl *frd = f->getType()->getAsCXXRecordDecl()) {
      const Facts::StdKind k = Facts::stdKind(frd);
      // A standard value wrapper (`std::pair<span<T>, span<T>>`, an optional) holds its values inline: it owns
      // what they own.
      if (k == Facts::StdKind::owner && stdValueWrapper(frd)) {
        if (const auto *spec = llvm::dyn_cast<ClassTemplateSpecializationDecl>(frd))
          for (const TemplateArgument &arg : spec->getTemplateArgs().asArray())
            if (arg.getKind() == TemplateArgument::Type)
              if (const CXXRecordDecl *ard = arg.getAsType()->getAsCXXRecordDecl()) {
                const Facts::StdKind ak = Facts::stdKind(ard);
                if (((ak == Facts::StdKind::owner && !stdValueWrapper(ard)) || ak == Facts::StdKind::shared ||
                     ak == Facts::StdKind::erased) ||
                    (ak == Facts::StdKind::none && ownsMemory(facts, ard, maybe, depth + 1, ownOnly)))
                  return true;
              }
        continue;
      }
      if (k == Facts::StdKind::owner || k == Facts::StdKind::shared || k == Facts::StdKind::erased)
        return true;
      if (k == Facts::StdKind::none && ownsMemory(facts, frd, maybe, depth + 1, ownOnly))
        return true;
    }
  }
  for (const CXXBaseSpecifier &b : rd->bases())
    if (const CXXRecordDecl *brd = b.getType()->getAsCXXRecordDecl();
        brd && ownsMemory(facts, brd, maybe, depth + 1, ownOnly))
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
  for (unsigned i = 0; i < fd->getNumParams(); ++i) {
    bool innerName = false;
    for (const FunctionDecl *r : pattern->redecls())
      if (i < r->getNumParams())
        for (llvm::StringRef n : Facts::lifetimes(r->getParamDecl(i), "reloco_lt_inner:")) {
          innerName = true;
          if (!llvm::is_contained(names, n))
            diag(r->getParamDecl(i)->getLocation(), "RELOCO_LT_INNER(%0) on %1 is named by no RELOCO_LT_RETURN of %2")
                << n << r->getParamDecl(i) << fd;
        }
    // The name claims only the referents' borrows; a body that hands out the argument's own contradicts it.
    if (innerName && pattern->getDefinition() && facts_.paramFlows(fd, i) &&
        facts_.paramLevel(fd, i) < Facts::innerLevel(fd, i))
      diag(fd->getParamDecl(i)->getLocation(), "%0 is tagged RELOCO_LT_INNER, but the result of %1 refers to %0 "
                                               "itself or to what it refers to: name it with RELOCO_LT or mark it "
                                               "lifetimebound")
          << fd->getParamDecl(i) << fd;
  }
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
      for (unsigned i = 0; i < fd->getNumParams(); ++i) {
        param |= Facts::paramLifetime(fd, i, n);
        for (const FunctionDecl *r : pattern->redecls())
          if (i < r->getNumParams())
            param |= llvm::is_contained(Facts::lifetimes(r->getParamDecl(i), "reloco_lt_inner:"), n);
      }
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
      else if (const FieldDecl *other = facts_.unnamedInResult(md))
        diag(first->getLocation(), "the result of %0 refers to what %1 borrows, which its RELOCO_LT_RETURN does not "
                                   "name: tag the field with that lifetime, or name its own")
            << first << other;
    }
    return;
  }
  // Lifetimebound written instead (Rust's elision, borrowing the object) overstates the borrow, which is allowed: an
  // allocator's blocks come from its own regions and from pools it borrows alike.
  // An override cannot narrow what its base declares, as a Rust trait impl keeps the trait's signature: returning
  // something that lives longer than the base's elision allows is fine there.
  if (apart && member && hints && !Facts::thisBound(fd) && md->size_overridden_methods() == 0 &&
      facts_.memberResult(md) == Facts::ResultFrom::objectsBorrows)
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
  // A member of a class template this translation unit never instantiates: what it hands out is unknown here.
  bool unknownHandsOut = false;
  for (const CXXMethodDecl *m : rd->methods()) {
    if (!m->hasBody() && !m->isStatic() && m->getTemplateInstantiationPattern() && facts_.carrier(m->getReturnType()))
      unknownHandsOut = true;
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
  // What a base hands out (a CRTP string base's view of the derived class's buffer) is the object's too: it
  // justifies a written Owner, and requires none (the base is where the reference is made).
  bool baseHandsOut = false;
  rd->forallBases([&](const CXXRecordDecl *base) {
    for (const CXXMethodDecl *m : base->methods())
      if (m->hasBody() && !m->isStatic() && !llvm::isa<CXXConstructorDecl>(m) && !llvm::isa<CXXDestructorDecl>(m) &&
          !returnsSelf(m) &&
          (static_cast<int>(facts_.memberResult(m)) & static_cast<int>(Facts::ResultFrom::object)) != 0)
        baseHandsOut = true;
    return !baseHandsOut;
  });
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
      const Stmt *body = bodyOrPattern(c);
      retains |= body && actsThroughMember(body, 0);
    }
    const CXXDestructorDecl *dtor = rd->getDestructor();
    const Stmt *dtorBody = dtor ? bodyOrPattern(dtor) : nullptr;
    const bool releases = dtorBody && actsThroughMember(dtorBody, 0);
    h.sharedSeen = true;
    h.sharedCopies |= copyable;
    h.sharedRetains |= retains;
    h.sharedReleases |= releases;
  }
  if (Facts::pinLink(rd)) {
    // The declaration is a promise; its shape is checked: no copy or move, and a destructor that unlinks.
    bool movable = false;
    for (const CXXConstructorDecl *c : rd->ctors())
      movable |= (c->isCopyConstructor() || c->isMoveConstructor()) && !c->isDeleted();
    for (const CXXMethodDecl *m : rd->methods())
      movable |= (m->isCopyAssignmentOperator() || m->isMoveAssignmentOperator()) && !m->isDeleted();
    movable |= rd->needsImplicitCopyConstructor() || rd->needsImplicitMoveConstructor() ||
               rd->needsImplicitCopyAssignment() || rd->needsImplicitMoveAssignment();
    const CXXDestructorDecl *dtor = rd->getDestructor();
    const auto *dtorBody = llvm::dyn_cast_or_null<CompoundStmt>(dtor ? bodyOrPattern(dtor) : nullptr);
    h.pinSeen = true;
    h.pinMovable |= movable;
    // A destructor declared here and defined in another file (a shared library's): its own file is held to this.
    const bool unseen = dtor && dtor->isUserProvided() && !dtorBody;
    h.pinUnlinks |= unseen || (dtorBody && !dtorBody->body_empty());
  }
  // Owner tells clang that references handed out die with the object: true of inline storage (an array member)
  // as well; it is required only where the memory is reached indirectly.
  note(built && ownsMemory(facts_, rd, false, 0, true) && handsOut,
       mayOwn || handsOut || baseHandsOut || unknownHandsOut, rd->hasAttr<OwnerAttr>(), h.owner.needed,
       h.owner.justified, h.owner.written, h.owner.seen);
  note(built && carries && !mayOwn && builtFromBorrow, carries && !owns, rd->hasAttr<PointerAttr>(), h.pointer.needed,
       h.pointer.justified, h.pointer.written, h.pointer.seen);
  h.carriesButOwns |= carries && owns;
}

namespace {
// A result that hands out a reference: `T &`, `T *`, a view (`gsl::Pointer`, std's views, `reference_wrapper`), or a
// wrapper of one (`result<reference_wrapper<T>>`, `optional<span<T>>`).
bool handsOutReference(QualType t, int depth = 0) {
  if (t->isReferenceType() || t->isPointerType())
    return true;
  if (depth > 3)
    return false;
  // In a template's pattern: `result<std::reference_wrapper<T>>`, `iterator_of<T>`.
  if (const auto *ts = t->getAs<TemplateSpecializationType>()) {
    if (const TemplateDecl *td = ts->getTemplateName().getAsTemplateDecl())
      if (const auto *trd = llvm::dyn_cast_or_null<CXXRecordDecl>(td->getTemplatedDecl()))
        if (trd->hasAttr<PointerAttr>() ||
            (Facts::stdKind(trd) == Facts::StdKind::view || Facts::stdKind(trd) == Facts::StdKind::writer))
          return true;
    for (const TemplateArgument &arg : ts->template_arguments())
      if (arg.getKind() == TemplateArgument::Type && handsOutReference(arg.getAsType(), depth + 1))
        return true;
  }
  const CXXRecordDecl *rd = t->getAsCXXRecordDecl();
  if (!rd)
    return false;
  if (rd->hasAttr<PointerAttr>() || Facts::stdKind(rd) == Facts::StdKind::view ||
      Facts::stdKind(rd) == Facts::StdKind::writer)
    return true;
  if (const auto *spec = llvm::dyn_cast<ClassTemplateSpecializationDecl>(rd))
    for (const TemplateArgument &arg : spec->getTemplateArgs().asArray())
      if (arg.getKind() == TemplateArgument::Type && handsOutReference(arg.getAsType(), depth + 1))
        return true;
  return false;
}

// Rust's elision: a method taking `&self` that returns a reference is tied to `self` by its signature, whatever its
// body does (`[T; 0]::get` still returns `Option<&T>` borrowing the array). An object lifetimebound on such a result
// is that elided signature written out, never a false claim.
bool elidedToObject(const FunctionDecl *fd) {
  const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd);
  if (!md || md->isStatic() || llvm::isa<CXXConstructorDecl>(md))
    return false;
  if (handsOutReference(md->getReturnType()))
    return true;
  // A generic result (`template <typename T> result<T> get() const &`): some instantiation may be a view of the
  // object (`get<string_view>()`), as a Rust generic's signature holds for every type.
  const FunctionDecl *pattern = patternOf(fd);
  return pattern && pattern->getReturnType()->isDependentType();
}
} // namespace

namespace {
// The template's pattern passes parameter @p i to a call it cannot resolve (`data_.try_clone(alloc)` with `data_` of
// a parameter type): some instantiation may keep it, as a Rust generic's signature holds for every type. Its hint is
// the generic signature's.
bool passedToDependentCall(const FunctionDecl *fd, unsigned i) {
  const FunctionDecl *pattern = patternOf(fd);
  if (!pattern || i >= pattern->getNumParams() || !pattern->getBody())
    return false;
  struct V : RecursiveASTVisitor<V> {
    const ParmVarDecl *param;
    bool found = false;
    bool uses(const Expr *e) {
      struct R : RecursiveASTVisitor<R> {
        const ParmVarDecl *p;
        bool hit = false;
        int depth = 0;
        bool VisitDeclRefExpr(DeclRefExpr *d) {
          hit |= d->getDecl() == p;
          // A local made from it (`const allocator_ref a = c.alloc ? c.alloc : fallback;`).
          if (const auto *vd = llvm::dyn_cast<VarDecl>(d->getDecl());
              !hit && vd && vd->isLocalVarDecl() && vd->getInit() && depth < 3) {
            R inner;
            inner.p = p;
            inner.depth = depth + 1;
            inner.TraverseStmt(const_cast<Expr *>(vd->getInit()));
            hit = inner.hit;
          }
          return !hit;
        }
      } r;
      r.p = param;
      r.TraverseStmt(const_cast<Expr *>(e));
      return r.hit;
    }
    bool VisitCallExpr(CallExpr *c) {
      if (!c->isTypeDependent() && c->getDirectCallee())
        return true;
      for (const Expr *a : c->arguments())
        found |= uses(a);
      return !found;
    }
    bool VisitCXXUnresolvedConstructExpr(CXXUnresolvedConstructExpr *c) {
      for (const Expr *a : c->arguments())
        found |= uses(a);
      return !found;
    }
  } v;
  v.param = pattern->getParamDecl(i);
  v.TraverseStmt(pattern->getBody());
  // A member or base of a parameter type (`operation_(r, with)`): its constructor is such a call too.
  if (const auto *ctor = llvm::dyn_cast<CXXConstructorDecl>(pattern))
    for (const CXXCtorInitializer *init : ctor->inits()) {
      const QualType to = init->isAnyMemberInitializer() ? init->getAnyMember()->getType()
                          : init->isBaseInitializer()    ? QualType(init->getBaseClass(), 0)
                                                         : QualType();
      if (!v.found && init->isWritten() && init->getInit() && !to.isNull() && to->isDependentType())
        v.found = v.uses(init->getInit());
    }
  return v.found;
}
} // namespace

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
      else if (b.seen && b.inner && b.unseen && !b.written && !Facts::namedParamInner(fd, i))
        diag(p->getLocation(), "the result carries what %0's referents borrow, and callers that see only this "
                               "declaration cannot tell: tag it RELOCO_LT_INNER(name) and the function "
                               "RELOCO_LT_RETURN(name)")
            << p;
      else if (b.seen && b.written && !b.justified && b.inner)
        diag(p->getLocation(), "%0 is marked lifetimebound, but the result carries only what its referents borrow "
                               "(an element copied out of it), not %0 itself: drop the mark (Rust: "
                               "`&'t [T<'s>] -> R<'s>`)")
            << p;
      else if (b.seen && b.written && !b.justified && !passedToDependentCall(fd, i))
        diag(p->getLocation(), ctor ? "%0 is marked lifetimebound, but the object never keeps it"
                                    : "%0 is marked lifetimebound, but the result never refers to it")
            << p;
      // An override is held to the pure virtual it implements: callers through the base, as through a Rust trait,
      // take its result to borrow only what that declaration marks (with none, only the object: elision).
      if (b.seen && b.flows)
        if (const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd))
          for (const CXXMethodDecl *base : md->overridden_methods())
            if (base->isPureVirtual() && i < base->getNumParams() && !Facts::paramBound(base, i) &&
                !Facts::namedParamFlows(base, i))
              diag(p->getLocation(), "the result may refer to %0, but %1, which this overrides, does not say so: "
                                     "callers through it take the result to borrow only the object; mark that "
                                     "declaration's parameter lifetimebound (RELOCO_LIFETIMEBOUND)")
                  << p << base;
      if (const Hint &s = h.statik[i]; s.seen && s.needed && !s.written)
        diag(p->getLocation(), "what %0 carries is handed on where it must live as long as the program: mark it "
                               "RELOCO_REQUIRE_STATIC (Rust's `'static` bound) so callers are held to it")
            << p;
      const Hint &c = h.capture[i];
      if (c.seen && c.needed && !c.written)
        diag(p->getLocation(), "%0 is stored in the object: mark it lifetime_capture_by(this) "
                               "(RELOCO_LIFETIME_CAPTURE_BY_THIS) so clang sees the borrow")
            << p;
      else if (c.seen && c.written && !c.justified && !passedToDependentCall(fd, i))
        diag(p->getLocation(), "%0 is marked lifetime_capture_by(this), but the object never keeps it") << p;
      // An override is held to the pure virtual it implements, as a Rust impl to its trait's signature: callers
      // through the base see only what that declaration lets the object keep.
      if (c.seen && c.needed)
        if (const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd))
          for (const CXXMethodDecl *base : md->overridden_methods())
            if (base->isPureVirtual() && i < base->getNumParams() && !Facts::paramCapturedByThis(base, i))
              diag(p->getLocation(), "%0 is stored in the object, but %1, which this overrides, does not let it keep "
                                     "it: mark that declaration's parameter lifetime_capture_by(this) "
                                     "(RELOCO_LIFETIME_CAPTURE_BY_THIS)")
                  << p << base;
      for (const auto &[ij, cp] : h.captureParam) {
        if (ij.first != i || ij.second >= first->getNumParams())
          continue;
        const ParmVarDecl *into = first->getParamDecl(ij.second);
        if (cp.seen && cp.needed && !cp.written)
          diag(p->getLocation(), "%0 is stored into what %1 refers to: mark it lifetime_capture_by(%2) "
                                 "(RELOCO_LIFETIME_CAPTURE_BY(%2)) so clang sees the borrow")
              << p << into << into->getName();
        else if (cp.seen && cp.written && !cp.justified && !passedToDependentCall(fd, i))
          diag(p->getLocation(), "%0 is marked lifetime_capture_by(%2), but %1 never keeps it")
              << p << into << into->getName();
      }
      const Hint &r = h.releases[i];
      if (r.seen && r.needed && !r.written)
        diag(first->getLocation(), "%0 frees what %1 points to: declare it RELOCO_FREES(%2) so callers that see "
                                   "only this declaration know")
            << first << p << i;
      else if (r.seen && r.written && !r.justified)
        diag(first->getLocation(), "%0 is declared RELOCO_FREES(%2), but it never frees what %1 points to")
            << first << p << i;
    }
    for (const auto &[j, c] : h.thisInto) {
      if (j >= first->getNumParams())
        continue;
      const ParmVarDecl *into = first->getParamDecl(j);
      if (c.seen && c.needed && !c.written)
        diag(first->getLocation(), "%0 lends the object to what %1 refers to: mark it lifetime_capture_by(%2) "
                                   "(RELOCO_LIFETIME_CAPTURE_BY(%2) after the parameter list) so clang sees the borrow")
            << first << into << into->getName();
      else if (c.seen && c.written && !c.justified)
        diag(first->getLocation(), "%0 is marked lifetime_capture_by(%2), but %1 never keeps the object")
            << first << into << into->getName();
    }
    const Hint &t = h.boundThis;
    // The compiler alone calls a promise's get_return_object, and hands its result to the caller while the promise
    // lives on in the frame: with the hint, clang takes that for the address of a local.
    const bool ofPromise = first->getDeclName().isIdentifier() && first->getName() == "get_return_object";
    if (t.seen && t.needed && !t.written && !ofPromise)
      diag(first->getLocation(), "the result refers to the object: mark %0 lifetimebound (RELOCO_LIFETIMEBOUND "
                                 "after the parameter list) so clang sees the borrow")
          << first;
    else if (t.seen && t.written && !t.justified && !elidedToObject(fd))
      diag(first->getLocation(), "%0 is marked lifetimebound, but its result never refers to the object") << first;
  }
  for (auto &[rd, h] : classes_) {
    if (h.sharedSeen && !(h.sharedCopies && h.sharedRetains))
      diag(rd->getLocation(), "%0 is declared a shared owner (RELOCO_SHARED_OWNER), but no copy of it retains what it "
                              "shares: a copy would borrow the original")
          << rd;
    if (h.pinSeen && h.pinMovable)
      diag(rd->getLocation(), "%0 is declared a pinned link (RELOCO_PIN_LINK), but it can be copied or moved: delete "
                              "its copy and move, or its links would point at the old place")
          << rd;
    if (h.pinSeen && !h.pinUnlinks)
      diag(rd->getLocation(), "%0 is declared a pinned link (RELOCO_PIN_LINK), but its destructor does nothing: it "
                              "must unlink, or its links would outlive it")
          << rd;
    if (h.sharedSeen && !h.sharedReleases)
      diag(rd->getLocation(), "%0 is declared a shared owner (RELOCO_SHARED_OWNER), but its destructor releases "
                              "nothing")
          << rd;
    // A Pointer template one of whose instantiations holds an owning value inline (`Ref<'b, Box<T>>` made by a map) is
    // still a Pointer: Owner would contradict it, and its accessors say what they lend.
    if (h.owner.needed && !h.owner.written && !(h.pointer.written && h.pointer.justified))
      diag(rd->getLocation(), "%0 owns memory it hands out references to: mark it [[gsl::Owner]] (RELOCO_OWNER) "
                              "so clang sees borrows of it")
          << rd;
    else if (h.owner.written && !h.owner.justified)
      diag(rd->getLocation(), "%0 is marked [[gsl::Owner]], but it owns no memory") << rd;
    if (h.pointer.needed && !h.pointer.written)
      diag(rd->getLocation(), "%0 borrows what it is built from: mark it [[gsl::Pointer]] (RELOCO_POINTER) so clang "
                              "sees the borrow")
          << rd;
    else if (h.pointer.written && !h.pointer.justified && h.carriesButOwns)
      diag(rd->getLocation(), "%0 is marked [[gsl::Pointer]], but it owns memory as well as borrowing: mark it "
                              "[[gsl::Owner]] (RELOCO_OWNER), and tie it to what it borrows with lifetimebound where "
                              "it is made (Rust: a struct with a lifetime that owns a Vec)")
          << rd;
    else if (h.pointer.written && !h.pointer.justified)
      diag(rd->getLocation(), "%0 is marked [[gsl::Pointer]], but it borrows nothing") << rd;
  }
  functions_.clear();
  classes_.clear();
}

} // namespace reloco::tidy
