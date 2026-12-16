// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include "Checks.h"
#include "LifetimeNames.h"

#include "clang/Lex/Lexer.h"

#include "clang/AST/Attr.h"
#include "clang/AST/RecursiveASTVisitor.h"

namespace reloco::tidy {

namespace {

bool refersToOwnClass(QualType t, const CXXRecordDecl *rd) {
  const QualType pointee = t->isPointerType() ? t->getPointeeType() : t.getNonReferenceType();
  return pointee.getCanonicalType()->getAsCXXRecordDecl() == rd;
}

// `T &f() const & noexcept RELOCO_LIFETIMEBOUND` is a type attribute on the method's function type.
bool thisIsLifetimeBound(const CXXMethodDecl *md, const ASTContext &ctx) {
  if (md->hasAttr<LifetimeBoundAttr>() || sharesLifetime(declThisLifetimes(md), declReturnLifetimes(md)))
    return true;
  // Walk every sugar layer: other type attributes (RELOCO_CALLABLE_WHEN) can wrap the lifetimebound one.
  for (QualType t = md->getType();;) {
    if (const auto *at = llvm::dyn_cast<AttributedType>(t.getTypePtr()); at && at->getAttrKind() == attr::LifetimeBound)
      return true;
    const QualType next = t.getSingleStepDesugaredType(ctx);
    if (next == t)
      return false;
    t = next;
  }
}

bool hasCopiesAnnotation(const ParmVarDecl *p) {
  for (const auto *an : p->specific_attrs<AnnotateAttr>())
    if (an->getAnnotation() == "reloco_copies")
      return true;
  return false;
}

bool hasBorrowAnnotation(const ParmVarDecl *p) {
  if (!paramLifetimes(p).empty())
    return true;
#if RELOCO_TIDY_LLVM_MAJOR >= 20
  return p->hasAttr<LifetimeBoundAttr>() || p->hasAttr<LifetimeCaptureByAttr>();
#else
  return p->hasAttr<LifetimeBoundAttr>();
#endif
}

bool aliasesStorage(QualType t) {
  if (t.isNull() || t->isDependentType())
    return false;
  if (t->isReferenceType() || t->isPointerType())
    return true;
  const CXXRecordDecl *rd = t.getCanonicalType()->getAsCXXRecordDecl();
  return rd && rd->hasDefinition() && rd->hasAttr<PointerAttr>();
}

bool mentions(const Stmt *s, const ParmVarDecl *p) {
  struct V : RecursiveASTVisitor<V> {
    const ParmVarDecl *p;
    bool found = false;
    bool VisitDeclRefExpr(DeclRefExpr *e) {
      found |= e->getDecl() == p;
      return !found;
    }
  } v;
  v.p = p;
  v.TraverseStmt(const_cast<Stmt *>(s));
  return v.found;
}

// Whether the value of `e` can carry a borrow of `p`: scalars read out of the pointee and copy/move constructions
// are copies; a glvalue bound to a reference, an address or a view built from it keeps the pointee alive.
bool flows(const Expr *e, const ParmVarDecl *p) {
  if (!e)
    return false;
  e = e->IgnoreParens();
  if (const auto *ic = llvm::dyn_cast<ImplicitCastExpr>(e)) {
    // Reading a pointer parameter copies the pointer, which still points where the caller's did.
    if (ic->getCastKind() == CK_LValueToRValue) {
      const auto *dre = llvm::dyn_cast<DeclRefExpr>(ic->getSubExpr()->IgnoreParens());
      return dre && dre->getDecl() == p && p->getType()->isPointerType();
    }
    return flows(ic->getSubExpr(), p);
  }
  if (const auto *mt = llvm::dyn_cast<MaterializeTemporaryExpr>(e))
    return flows(mt->getSubExpr(), p);
  if (const auto *bt = llvm::dyn_cast<CXXBindTemporaryExpr>(e))
    return flows(bt->getSubExpr(), p);
  if (const auto *ce = llvm::dyn_cast<CXXConstructExpr>(e)) {
    if (ce->getConstructor()->isCopyOrMoveConstructor())
      return false;
    for (const Expr *a : ce->arguments())
      if (flows(a, p))
        return true;
    return false;
  }
  if (const auto *call = llvm::dyn_cast<CallExpr>(e)) {
    for (const Expr *a : call->arguments())
      if (flows(a, p))
        return true;
    return false;
  }
  if (const auto *pl = llvm::dyn_cast<ParenListExpr>(e)) {
    for (unsigned i = 0; i < pl->getNumExprs(); ++i) // exprs() is non-const before LLVM 23
      if (flows(pl->getExpr(i), p))
        return true;
    return false;
  }
  return (e->isGLValue() || aliasesStorage(e->getType())) && mentions(e, p);
}

// Whether the constructor stores something derived from `p` into a member that aliases (pointer, reference, view):
// `dev_(dev)` with a by-value member copies the pointee and borrows nothing. Declarations without a body, delegating
// and base initialisers are answered conservatively with `true`.
// Whether the function takes the address of parameter `p` (`&p`): a reference to a handle is then borrowed itself,
// not copied as the view it is.
bool takesAddressOf(const FunctionDecl *fd, const ParmVarDecl *p) {
  struct V : RecursiveASTVisitor<V> {
    const ParmVarDecl *p;
    bool found = false;
    bool VisitUnaryOperator(UnaryOperator *u) {
      if (u->getOpcode() == UO_AddrOf)
        if (const auto *dre = llvm::dyn_cast<DeclRefExpr>(u->getSubExpr()->IgnoreParenImpCasts());
            dre && dre->getDecl() == p)
          found = true;
      return !found;
    }
  } v;
  v.p = p;
  if (const auto *ctor = llvm::dyn_cast<CXXConstructorDecl>(fd))
    for (const CXXCtorInitializer *init : ctor->inits())
      v.TraverseStmt(init->getInit());
  if (fd->hasBody())
    v.TraverseStmt(fd->getBody());
  return v.found;
}

// Whether `e` designates a member of `*this` (possibly nested in by-value members): `m_`, `this->m_`, `m_.ptr`.
bool isOwnMember(const Expr *e) {
  e = e->IgnoreParenImpCasts();
  const auto *me = llvm::dyn_cast<MemberExpr>(e);
  if (!me || !llvm::isa<FieldDecl>(me->getMemberDecl()))
    return false;
  for (;;) {
    const Expr *base = me->getBase()->IgnoreParenImpCasts();
    if (llvm::isa<CXXThisExpr>(base))
      return true;
    const auto *inner = llvm::dyn_cast<MemberExpr>(base);
    if (!inner || me->isArrow() || !llvm::isa<FieldDecl>(inner->getMemberDecl()))
      return false;
    me = inner;
  }
}

// Whether the member function stores something derived from `p` into an aliasing member of `*this`.
bool methodStoresIntoAliasingMember(const CXXMethodDecl *md, const ParmVarDecl *p) {
  struct V : RecursiveASTVisitor<V> {
    const ParmVarDecl *p;
    bool found = false;
    bool TraverseLambdaExpr(LambdaExpr *) { return true; }
    bool VisitBinaryOperator(BinaryOperator *b) {
      if (b->isAssignmentOp() && aliasesStorage(b->getLHS()->getType()) && isOwnMember(b->getLHS()) &&
          flows(b->getRHS(), p))
        found = true;
      return !found;
    }
    bool VisitCXXOperatorCallExpr(CXXOperatorCallExpr *c) {
      if (c->isAssignmentOp() && c->getNumArgs() == 2 && aliasesStorage(c->getArg(0)->getType()) &&
          isOwnMember(c->getArg(0)) && flows(c->getArg(1), p))
        found = true;
      return !found;
    }
  } v;
  v.p = p;
  v.TraverseStmt(md->getBody());
  return v.found;
}

bool storesIntoAliasingMember(const CXXConstructorDecl *ctor, const ParmVarDecl *p) {
  if (!ctor->hasBody())
    return true;
  for (const CXXCtorInitializer *init : ctor->inits()) {
    if (init->isDelegatingInitializer()) {
      // The target constructor is checked on its own: the argument borrows only when it feeds an annotated parameter.
      if (const auto *ce = llvm::dyn_cast<CXXConstructExpr>(init->getInit()->IgnoreImplicit())) {
        const CXXConstructorDecl *target = ce->getConstructor();
        for (unsigned i = 0; i < ce->getNumArgs() && i < target->getNumParams(); ++i)
          if (hasBorrowAnnotation(target->getParamDecl(i)) && flows(ce->getArg(i), p))
            return true;
        continue;
      }
    }
    if (!init->isMemberInitializer()) {
      if (mentions(init->getInit(), p))
        return true;
      continue;
    }
    if (aliasesStorage(init->getMember()->getType()) && flows(init->getInit(), p))
      return true;
  }
  struct V : RecursiveASTVisitor<V> {
    const ParmVarDecl *p;
    bool found = false;
    bool VisitBinaryOperator(BinaryOperator *b) {
      if (b->isAssignmentOp() && aliasesStorage(b->getLHS()->getType()) && flows(b->getRHS(), p))
        found = true;
      return !found;
    }
    bool VisitCXXOperatorCallExpr(CXXOperatorCallExpr *c) {
      if (c->isAssignmentOp() && c->getNumArgs() == 2 && aliasesStorage(c->getArg(0)->getType()) &&
          flows(c->getArg(1), p))
        found = true;
      return !found;
    }
  } v;
  v.p = p;
  v.TraverseStmt(ctor->getBody());
  return v.found;
}

// A wrapper of a borrow, as Rust's Option<&T>: std::reference_wrapper, or a class template over a reference,
// reference_wrapper or view (`result<reference_wrapper<T>>`, `optional<T &>`). A raw pointer argument is a link.
bool isStdName(const NamedDecl *d, llvm::StringRef name) {
  return d && d->getIdentifier() && d->getName() == name && d->isInStdNamespace();
}

bool wrapsBorrow(QualType t, unsigned depth = 0) {
  if (t.isNull() || depth > 3)
    return false;
  // As written, which also covers a template's own declarations (`result<std::reference_wrapper<T>>`).
  if (const auto *tst = t->getAs<TemplateSpecializationType>()) {
    const TemplateDecl *td = tst->getTemplateName().getAsTemplateDecl();
    if (isStdName(td, "reference_wrapper"))
      return true;
    // std::enable_if_t<C, T &> and friends spell a type out, they do not wrap one.
    if (td && llvm::isa<TypeAliasTemplateDecl>(td) && td->isInStdNamespace())
      return false;
    if (td && td->getTemplatedDecl() && td->getTemplatedDecl()->hasAttr<PointerAttr>())
      return false; // a view: the plain alias rule covers it
    for (const TemplateArgument &a : tst->template_arguments()) {
      if (a.getKind() != TemplateArgument::Type || a.getAsType()->isPointerType())
        continue;
      const QualType at = a.getAsType();
      if (at->isReferenceType() || wrapsBorrow(at, depth + 1))
        return true;
      if (const auto *inner = at->getAs<TemplateSpecializationType>())
        if (const TemplateDecl *itd = inner->getTemplateName().getAsTemplateDecl();
            itd && itd->getTemplatedDecl() && itd->getTemplatedDecl()->hasAttr<PointerAttr>())
          return true;
    }
    if (t->isDependentType())
      return false;
  }
  if (t->isDependentType())
    return false;
  const CXXRecordDecl *rd = t.getCanonicalType()->getAsCXXRecordDecl();
  if (!rd || !rd->hasDefinition() || rd->isLambda() || rd->hasAttr<PointerAttr>())
    return false;
  if (isStdName(rd, "reference_wrapper"))
    return true;
  const auto *spec = llvm::dyn_cast<ClassTemplateSpecializationDecl>(rd);
  if (!spec)
    return false;
  for (const TemplateArgument &a : spec->getTemplateArgs().asArray()) {
    if (a.getKind() != TemplateArgument::Type || a.getAsType()->isPointerType())
      continue;
    const QualType at = a.getAsType();
    if (at->isReferenceType() || aliasesStorage(at) || wrapsBorrow(at, depth + 1))
      return true;
  }
  return false;
}

// A reference, pointer or gsl::Pointer type, dependent ones included (`T &` in a template).
bool aliasingShape(QualType t) {
  if (t.isNull())
    return false;
  if (t->isReferenceType() || t->isPointerType())
    return !t->isFunctionPointerType();
  return aliasesStorage(t);
}

// The return statements of a function body (lambdas in it return for themselves).
std::vector<const Expr *> returnedValues(const FunctionDecl *fd) {
  struct V : RecursiveASTVisitor<V> {
    std::vector<const Expr *> out;
    bool TraverseLambdaExpr(LambdaExpr *) { return true; }
    bool VisitReturnStmt(ReturnStmt *r) {
      if (r->getRetValue())
        out.push_back(r->getRetValue());
      return true;
    }
  } v;
  v.TraverseStmt(fd->getBody());
  return v.out;
}

bool annotatedAnywhere(const FunctionDecl *fd, unsigned i);

// Whether a call's result borrows its argument `i`: the callee says so (RELOCO_LIFETIMEBOUND, RELOCO_LT), or Rust's
// elision rule gives it the only reference/pointer/view parameter of an unannotated free function (std::move,
// std::forward, std::addressof).
bool callBorrowsArg(const FunctionDecl *fd, unsigned i) {
  if (!fd || i >= fd->getNumParams())
    return false;
  if (annotatedAnywhere(fd, i) || paramFlowsToReturn(fd, i))
    return true;
  if (const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd); md && md->isInstance())
    return false;
  if (!declReturnLifetimes(fd).empty())
    return false;
  unsigned aliasing = 0;
  for (unsigned p = 0; p < fd->getNumParams(); ++p) {
    if (annotatedAnywhere(fd, p))
      return false;
    aliasing += aliasingShape(fd->getParamDecl(p)->getType()) ? 1u : 0u;
  }
  return aliasing == 1 && aliasingShape(fd->getParamDecl(i)->getType());
}

// Whether the value returned as `e` borrows the storage parameter `p` designates. Stricter than `flows`: a raw pointer
// parameter is a link to another object, so only a sub-object reached through it (`&p->a`, `p->a` returned by
// reference) borrows, never the pointer itself, a pointer read out of its pointee or `p + n`; and a call passes a
// borrow through only for arguments its callee annotates (or elision gives), plus its receiver.
bool returnFlows(const Expr *e, const ParmVarDecl *p, bool subObject = false) {
  if (!e)
    return false;
  e = e->IgnoreParens();
  const bool pointerParam = p->getType()->isPointerType();
  if (const auto *ic = llvm::dyn_cast<ImplicitCastExpr>(e)) {
    if (ic->getCastKind() == CK_LValueToRValue) {
      // Copying a reference/view parameter's value out copies a scalar or a pointer: a borrow only if it is a view.
      // Reading a pointer parameter to reach a member of its pointee (`&p->a`) borrows that member.
      const auto *dre = llvm::dyn_cast<DeclRefExpr>(ic->getSubExpr()->IgnoreParens());
      return dre && dre->getDecl() == p && (pointerParam ? subObject : aliasesStorage(ic->getType()));
    }
    return returnFlows(ic->getSubExpr(), p, subObject);
  }
  if (const auto *mt = llvm::dyn_cast<MaterializeTemporaryExpr>(e))
    return returnFlows(mt->getSubExpr(), p, subObject);
  if (const auto *bt = llvm::dyn_cast<CXXBindTemporaryExpr>(e))
    return returnFlows(bt->getSubExpr(), p, subObject);
  if (const auto *ew = llvm::dyn_cast<ExprWithCleanups>(e))
    return returnFlows(ew->getSubExpr(), p, subObject);
  if (const auto *dre = llvm::dyn_cast<DeclRefExpr>(e))
    return dre->getDecl() == p && (!pointerParam || subObject);
  if (const auto *uo = llvm::dyn_cast<UnaryOperator>(e)) {
    if (uo->getOpcode() == UO_AddrOf)
      return returnFlows(uo->getSubExpr(), p, subObject);
    if (uo->getOpcode() == UO_Deref) // `*p` is the pointee itself: a link unless a member of it is reached
      return subObject && returnFlows(uo->getSubExpr(), p, true);
    return false;
  }
  if (const auto *me = llvm::dyn_cast<MemberExpr>(e)) {
    if (!llvm::isa<FieldDecl>(me->getMemberDecl()))
      return false;
    return returnFlows(me->getBase(), p, true);
  }
  if (const auto *as = llvm::dyn_cast<ArraySubscriptExpr>(e))
    return returnFlows(as->getBase(), p, true);
  if (const auto *co = llvm::dyn_cast<AbstractConditionalOperator>(e))
    return returnFlows(co->getTrueExpr(), p, subObject) || returnFlows(co->getFalseExpr(), p, subObject);
  if (const auto *ce = llvm::dyn_cast<CXXConstructExpr>(e)) {
    // A view built from (or copied out of) a parameter keeps viewing what the parameter designates.
    if (!aliasesStorage(ce->getType()))
      return false;
    for (const Expr *a : ce->arguments())
      if (returnFlows(a, p, subObject))
        return true;
    return false;
  }
  if (const auto *call = llvm::dyn_cast<CallExpr>(e)) {
    if (!aliasingShape(call->getType()) && !call->isGLValue())
      return false;
    const FunctionDecl *fd = call->getDirectCallee();
    unsigned skip = 0;
    if (const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(call)) {
      if (returnFlows(mc->getImplicitObjectArgument(), p, true))
        return true;
    } else if (const auto *oc = llvm::dyn_cast<CXXOperatorCallExpr>(call);
               oc && llvm::isa_and_nonnull<CXXMethodDecl>(fd)) {
      skip = 1;
      if (oc->getNumArgs() > 0 && returnFlows(oc->getArg(0), p, true))
        return true;
    }
    for (unsigned i = skip; i < call->getNumArgs(); ++i)
      if (callBorrowsArg(fd, i - skip) && returnFlows(call->getArg(i), p, subObject))
        return true;
    return false;
  }
  return false;
}

// Whether `s` refers to the object (`this`, explicitly or through an implicit member access).
bool mentionsThis(const Stmt *s) {
  struct V : RecursiveASTVisitor<V> {
    bool found = false;
    bool VisitCXXThisExpr(CXXThisExpr *) {
      found = true;
      return false;
    }
  } v;
  v.TraverseStmt(const_cast<Stmt *>(s));
  return v.found;
}

// A member whose every returned value comes from a parameter and never from the object returns no alias of the object
// (checkReturnedParameters asks for the parameter's annotation instead).
bool returnsOnlyParameters(const CXXMethodDecl *md) {
  const FunctionDecl *def = md->getDefinition();
  if (!def || !def->hasBody())
    return false;
  const std::vector<const Expr *> returns = returnedValues(def);
  if (returns.empty())
    return false;
  for (const Expr *e : returns) {
    if (mentionsThis(e))
      return false;
    if (std::none_of(def->param_begin(), def->param_end(), [&](const ParmVarDecl *p) { return returnFlows(e, p); }))
      return false;
  }
  return true;
}

// Whether parameter `i` carries a borrow annotation on any redeclaration of `fd`.
bool annotatedAnywhere(const FunctionDecl *fd, unsigned i) {
  for (const FunctionDecl *rd : fd->redecls())
    if (i < rd->getNumParams() && hasBorrowAnnotation(rd->getParamDecl(i)))
      return true;
  return false;
}

} // namespace

void LifetimeAnnotationsCheck::registerMatchers(MatchFinder *finder) {
  // Any function definition returning an alias of one of its parameters.
  finder->addMatcher(functionDecl(isDefinition(), unless(isImplicit()), unless(cxxConstructorDecl()),
                                  unless(cxxDestructorDecl()), unless(isDeleted()))
                         .bind("fn"),
                     this);
  finder->addMatcher(cxxMethodDecl(unless(isImplicit()), unless(isStaticStorageClass()), unless(cxxConstructorDecl()),
                                   unless(cxxDestructorDecl()), unless(isDeleted()))
                         .bind("method"),
                     this);
  finder->addMatcher(
      cxxConstructorDecl(unless(isImplicit()), unless(isCopyConstructor()), unless(isMoveConstructor())).bind("ctor"),
      this);
}

void LifetimeAnnotationsCheck::check(const MatchFinder::MatchResult &result) {
  if (const auto *fd = result.Nodes.getNodeAs<FunctionDecl>("fn")) {
    checkReturnedParameters(fd, result);
    return;
  }
  if (const auto *md = result.Nodes.getNodeAs<CXXMethodDecl>("method")) {
    const CXXRecordDecl *rd = md->getParent();
    if (md->getCanonicalDecl() != md || md->isTemplateInstantiation() || rd->isLambda() ||
        rd->getTemplateSpecializationKind() == TSK_ImplicitInstantiation ||
        exempt(*result.SourceManager, md->getLocation()))
      return;
    // A handle's member function that stores a parameter into the handle must say so, as its constructors must: callers
    // then know the argument has to outlive the handle, and reloco-borrow-check holds them to it.
    if (recordIsPointer(rd) && !md->isCopyAssignmentOperator() && !md->isMoveAssignmentOperator() &&
        !inUnsafeTier(md)) {
      const CXXMethodDecl *def = llvm::dyn_cast_or_null<CXXMethodDecl>(md->getDefinition());
      for (unsigned i = 0; def && i < md->getNumParams(); ++i) {
        const ParmVarDecl *p = md->getParamDecl(i);
        const QualType t = p->getType();
        if (t.isNull() || t->isDependentType() || !(t->isPointerType() || t->isLValueReferenceType()) ||
            t->isFunctionPointerType() || hasCopiesAnnotation(p))
          continue;
        // Annotations may sit on any redeclaration; the definition's parameter is the one the body uses.
        const ParmVarDecl *dp = def->getParamDecl(i);
        if (isPointerLike(t) && !(t->isLValueReferenceType() && takesAddressOf(def, dp)))
          continue;
        if (hasBorrowAnnotation(p) || hasBorrowAnnotation(dp) || !methodStoresIntoAliasingMember(def, dp))
          continue;
        diag(p->getLocation(), "member function %0 stores parameter %1 into the handle; annotate it with "
                               "RELOCO_LIFETIME_CAPTURE_BY_THIS")
            << md << p;
        howToFix(p->getLocation(), "'void attach(widget &w RELOCO_LIFETIME_CAPTURE_BY_THIS)'; if the two objects "
                                   "unlink each other when either is destroyed, say so with NOLINT and a reason");
      }
    }
    if (md->isVirtual())
      return;
    // Handles (gsl::pointer) hand out what they point to, not their own storage.
    if (recordIsPointer(rd) || md->isCopyAssignmentOperator() || md->isMoveAssignmentOperator() || inUnsafeTier(md))
      return;
    const QualType ret = md->getReturnType();
    if (!(isAliasing(ret) || wrapsBorrow(ret)) || isStaticStrType(ret, *result.Context) || refersToOwnClass(ret, rd) ||
        thisIsLifetimeBound(md, *result.Context) || returnsOnlyParameters(md))
      return;
    // Scoped: LLVM 19 allows only one live DiagnosticBuilder, so the note is emitted after it is destroyed.
    {
      auto d =
          diag(md->getLocation(), "member %0 returns an alias of its object; annotate it with RELOCO_LIFETIMEBOUND")
          << md;
      // Insert after the cv/ref/noexcept qualifiers; a trailing return type or requires-clause is left to the user.
      const SourceManager &sm = *result.SourceManager;
      const LangOptions &lo = result.Context->getLangOpts();
      if (const SourceLocation at = functionQualifierEnd(md, sm, lo, true, true); at.isValid() && !at.isMacroID()) {
        const auto next = Lexer::findNextToken(at.getLocWithOffset(-1), sm, lo);
        const bool plain = next && !next->is(tok::arrow) &&
                           !(next->is(tok::raw_identifier) &&
                             (next->getRawIdentifier() == "requires" || next->getRawIdentifier() == "try"));
        if (plain)
          d << FixItHint::CreateInsertion(at, " RELOCO_LIFETIMEBOUND");
      }
    }
    howToFix(md->getLocation(),
             "append the macro after the qualifiers: 'int &first() & noexcept RELOCO_LIFETIMEBOUND;' so Clang "
             "rejects 'auto &r = make().first();'");
    return;
  }

  if (const auto *ctor = result.Nodes.getNodeAs<CXXConstructorDecl>("ctor")) {
    const CXXRecordDecl *rd = ctor->getParent();
    if (ctor->getCanonicalDecl() != ctor || !recordIsPointer(rd) ||
        rd->getTemplateSpecializationKind() == TSK_ImplicitInstantiation ||
        exempt(*result.SourceManager, ctor->getLocation()))
      return;
    for (const ParmVarDecl *p : ctor->parameters()) {
      const QualType t = p->getType();
      if (t.isNull() || t->isDependentType() || !(t->isPointerType() || t->isLValueReferenceType()))
        continue;
      if (isPointerLike(t) && !(t->isLValueReferenceType() && takesAddressOf(ctor, p)))
        continue;
      if (t->isFunctionPointerType() || hasBorrowAnnotation(p) || hasCopiesAnnotation(p) ||
          !storesIntoAliasingMember(ctor, p))
        continue;
      diag(p->getLocation(), "handle constructor borrows parameter %0; annotate it with RELOCO_LIFETIMEBOUND or "
                             "RELOCO_LIFETIME_CAPTURE_BY_THIS")
          << p;
      howToFix(p->getLocation(), "'view(const buf &b RELOCO_LIFETIMEBOUND)' for a handle that borrows the argument, or "
                                 "'RELOCO_LIFETIME_CAPTURE_BY_THIS' when the parameter is stored into *this");
    }
  }
}

// Rust's lifetime elision decides what an unannotated result borrows, and reloco-borrow-check holds callers to it: the
// only reference/pointer/view parameter of a free function, or the receiver of a member. A function whose result
// borrows a parameter elision would not pick (one of several such parameters, or a parameter of a member function)
// must say which: Rust rejects it without a lifetime, and here callers would otherwise be unchecked.
void LifetimeAnnotationsCheck::checkReturnedParameters(const FunctionDecl *fd, const MatchFinder::MatchResult &result) {
  if (fd->isTemplateInstantiation() || !fd->hasBody() || inUnsafeTier(fd) ||
      exempt(*result.SourceManager, fd->getLocation()))
    return;
  const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd);
  if (md) {
    const CXXRecordDecl *rd = md->getParent();
    if (rd->isLambda() || rd->getTemplateSpecializationKind() == TSK_ImplicitInstantiation ||
        md->isCopyAssignmentOperator() || md->isMoveAssignmentOperator())
      return;
  }
  const QualType ret = fd->getReturnType();
  if (!aliasingShape(ret) || isStaticStrType(ret, *result.Context))
    return;
  // Named lifetimes say exactly what the result borrows; reloco-lifetime-names checks them.
  for (const FunctionDecl *rd : fd->redecls())
    if (!declReturnLifetimes(rd).empty())
      return;
  unsigned aliasingParams = 0;
  for (const ParmVarDecl *p : fd->parameters())
    aliasingParams += aliasingShape(p->getType()) ? 1u : 0u;
  // Elision covers it: the only such parameter of a free (or static) function.
  if ((!md || md->isStatic()) && aliasingParams < 2)
    return;
  const std::vector<const Expr *> returns = returnedValues(fd);
  const FunctionDecl *first = fd->getFirstDecl();
  for (unsigned i = 0; i < fd->getNumParams() && i < first->getNumParams(); ++i) {
    const ParmVarDecl *p = fd->getParamDecl(i);
    if (!aliasingShape(p->getType()) || hasCopiesAnnotation(p) || annotatedAnywhere(fd, i))
      continue;
    if (std::none_of(returns.begin(), returns.end(), [&](const Expr *e) { return returnFlows(e, p); }))
      continue;
    const ParmVarDecl *declared = first->getParamDecl(i);
    {
      auto d = diag(declared->getLocation(), "%0 returns an alias of parameter %1, which lifetime elision does not "
                                             "assume (%select{it has several reference, pointer or view "
                                             "parameters|it is a member function, whose result is assumed to borrow "
                                             "its object}2); annotate the parameter with RELOCO_LIFETIMEBOUND")
               << fd << declared << (md && md->isInstance() ? 1 : 0);
      const SourceManager &sm = *result.SourceManager;
      const LangOptions &lo = result.Context->getLangOpts();
      if (declared->getIdentifier() && declared->getLocation().isValid() && !declared->getLocation().isMacroID())
        d << FixItHint::CreateInsertion(Lexer::getLocForEndOfToken(declared->getLocation(), 0, sm, lo),
                                        " RELOCO_LIFETIMEBOUND");
    }
    howToFix(declared->getLocation(), "'const item &pick(const item &a RELOCO_LIFETIMEBOUND, const item &b "
                                      "RELOCO_LIFETIMEBOUND, bool first)', or RELOCO_LT/RELOCO_LT_RETURN to say "
                                      "exactly which parameters the result comes from");
  }
}

} // namespace reloco::tidy
