// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "UnsafeCheck.h"

#include "clang/ASTMatchers/ASTMatchFinder.h"
#include "clang/Lex/Preprocessor.h"

#include "llvm/ADT/StringSwitch.h"

using namespace clang;
using namespace clang::ast_matchers;

namespace reloco::tidy {

namespace {

const internal::VariadicDynCastAllOfMatcher<Stmt, AttributedStmt> attributedStmt; // NOLINT(readability-identifier-naming)

// The C allocator, by its C names.
bool cAllocator(const FunctionDecl *fd) {
  if (!fd->isExternC() || !fd->getIdentifier())
    return false;
  const llvm::StringRef n = fd->getName();
  return n == "malloc" || n == "calloc" || n == "realloc" || n == "free" || n == "aligned_alloc" ||
         n == "posix_memalign";
}

// The C library's raw memory and string functions: they trust a pointer and a length (Rust: `ptr::copy`).
bool rawMemoryFunction(const FunctionDecl *fd) {
  if (!fd->getIdentifier() || !(fd->isExternC() || fd->isInStdNamespace()))
    return false;
  return llvm::StringSwitch<bool>(fd->getName())
      .Cases({"memcpy", "memmove", "memset", "memcmp", "memchr", "strcpy", "strncpy", "strcat", "strncat"}, true)
      .Cases({"strlen", "strnlen", "strcmp", "strncmp", "strchr", "strrchr", "strstr", "sprintf", "vsprintf"}, true)
      .Cases({"snprintf", "vsnprintf", "wmemcpy", "wmemmove", "wmemset", "wcslen", "wcscpy"}, true)
      .Default(false);
}

// A subscript the language does not bound: through a pointer, or into an array with an index not known to fit.
bool uncheckedSubscript(const ArraySubscriptExpr *as, const ASTContext &ctx) {
  // In a template, `c[i]` on a dependent class type is an operator[] call in every instantiation.
  const QualType bt = as->getBase()->IgnoreParenImpCasts()->getType();
  if (bt->isDependentType() && !bt->isPointerType() && !bt->isArrayType())
    return false;
  // An array, decayed to a pointer, or still an array where a template does not spell the decay.
  const Expr *base = as->getBase()->IgnoreParens();
  const auto *decay = llvm::dyn_cast<ImplicitCastExpr>(base);
  if (decay && decay->getCastKind() == CK_ArrayToPointerDecay)
    base = decay->getSubExpr();
  else if (!base->getType()->isArrayType())
    return true;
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
  while (!parents.empty()) {
    const DynTypedNode &p = parents[0];
    if (const auto *ps = p.get<Stmt>()) {
      if (llvm::isa<UnaryExprOrTypeTraitExpr, CXXNoexceptExpr, ArrayInitLoopExpr>(ps))
        return true;
      if (const auto *ti = llvm::dyn_cast<CXXTypeidExpr>(ps); ti && !ti->isPotentiallyEvaluated())
        return true;
      parents = ctx.getParents(*ps);
      continue;
    }
    if (const auto *d = p.get<Decl>()) {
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

// A C function (extern "C", Rust's FFI) that takes a raw pointer.
bool foreignPointerFunction(const FunctionDecl *fd) {
  if (!fd->isExternC())
    return false;
  for (const ParmVarDecl *p : fd->parameters())
    if (p->getType()->isPointerType() && !p->getType()->isFunctionPointerType())
      return true;
  return false;
}

bool allocationFunction(const FunctionDecl *fd) {
  switch (fd->getOverloadedOperator()) {
  case OO_New:
  case OO_Array_New:
  case OO_Delete:
  case OO_Array_Delete:
    return true;
  default:
    return cAllocator(fd);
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

void UnsafeCheck::registerPPCallbacks(const SourceManager &sm, Preprocessor *pp, Preprocessor *) {
  pp->addPPCallbacks(UnsafeRegions::callbacks(sm, regions_));
}

void UnsafeCheck::registerMatchers(MatchFinder *finder) {
  // Templates are checked where they are written, once.
  finder->addMatcher(cxxNewExpr(unless(isInTemplateInstantiation())).bind("op"), this);
  finder->addMatcher(cxxDeleteExpr(unless(isInTemplateInstantiation())).bind("op"), this);
  finder->addMatcher(callExpr(unless(isInTemplateInstantiation()), callee(functionDecl())).bind("call"), this);
  finder->addMatcher(cxxConstructExpr(unless(isInTemplateInstantiation())).bind("ctor"), this);
  // Buffer use the language does not bound (what clang's -Wunsafe-buffer-usage reports).
  finder->addMatcher(binaryOperator(unless(isInTemplateInstantiation()), hasAnyOperatorName("+", "-", "+=", "-="),
                                    hasType(pointerType()))
                         .bind("arith"),
                     this);
  finder->addMatcher(
      unaryOperator(unless(isInTemplateInstantiation()), hasAnyOperatorName("++", "--"), hasType(pointerType()))
          .bind("arith"),
      this);
  finder->addMatcher(arraySubscriptExpr(unless(isInTemplateInstantiation())).bind("subscript"), this);
  // Reading or writing through a raw pointer (Rust: dereferencing *const T / *mut T).
  finder->addMatcher(unaryOperator(unless(isInTemplateInstantiation()), hasOperatorName("*")).bind("deref"), this);
  finder->addMatcher(memberExpr(unless(isInTemplateInstantiation()), isArrow()).bind("arrow"), this);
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
    return;
  }
  const Stmt *s = result.Nodes.getNodeAs<Stmt>("op");
  llvm::StringRef what;
  if (const auto *a = result.Nodes.getNodeAs<Stmt>("arith")) {
    if (notRunAsWritten(a, *result.Context) || rangeForStep(a, *result.Context))
      return;
    s = a;
    what = "pointer arithmetic";
  } else if (const auto *as = result.Nodes.getNodeAs<ArraySubscriptExpr>("subscript")) {
    if (!uncheckedSubscript(as, *result.Context) || notRunAsWritten(as, *result.Context))
      return;
    s = as;
    what = "an unchecked subscript";
  } else if (const auto *u = result.Nodes.getNodeAs<UnaryOperator>("deref")) {
    if (!rawObjectPointer(u->getSubExpr()) || notRunAsWritten(u, *result.Context) ||
        rangeForStep(u, *result.Context))
      return;
    s = u;
    what = "a raw pointer dereference";
  } else if (const auto *m = result.Nodes.getNodeAs<MemberExpr>("arrow")) {
    if (!rawObjectPointer(m->getBase()) || notRunAsWritten(m, *result.Context))
      return;
    s = m;
    what = "a raw pointer dereference";
  } else if (s) {
    what = llvm::isa<CXXNewExpr>(s) ? "'new'" : "'delete'";
  } else if (const auto *c = result.Nodes.getNodeAs<CallExpr>("call")) {
    const FunctionDecl *fd = c->getDirectCallee();
    if (!fd)
      return;
    if (allocationFunction(fd))
      what = "a raw allocation function";
    else if (rawMemoryFunction(fd))
      what = "a raw memory function";
    else if (inUnsafeTier(fd))
      what = "a call into the unsafe tier";
    else if (foreignPointerFunction(fd))
      what = "a C function taking a raw pointer";
    else
      return;
    s = c;
  }
  if (const auto *ce = result.Nodes.getNodeAs<CXXConstructExpr>("ctor")) {
    if (!inUnsafeTier(ce->getConstructor()))
      return;
    s = ce;
    what = "a call into the unsafe tier";
  }
  if (!s)
    return;
  const SourceLocation loc = s->getBeginLoc();
  if (sm.isInSystemHeader(sm.getExpansionLoc(loc)) || regions_->contains(sm, loc))
    return;
  if (const Decl *d = enclosing(result, s); d && inUnsafeTier(d))
    return;
  diag(loc, "%0 outside unsafe code: go through an owner type, a span or a container, or mark the code "
            "RELOCO_UNSAFE(\"why it is sound\")")
      << what;
}

} // namespace reloco::tidy
