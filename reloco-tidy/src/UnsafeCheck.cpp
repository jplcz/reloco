// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "UnsafeCheck.h"

#include "clang/ASTMatchers/ASTMatchFinder.h"
#include "clang/Lex/Preprocessor.h"

using namespace clang;
using namespace clang::ast_matchers;

namespace reloco::tidy {

namespace {

// The C allocator, by its C names.
bool cAllocator(const FunctionDecl *fd) {
  if (!fd->isExternC() || !fd->getIdentifier())
    return false;
  const llvm::StringRef n = fd->getName();
  return n == "malloc" || n == "calloc" || n == "realloc" || n == "free" || n == "aligned_alloc" ||
         n == "posix_memalign";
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
}

void UnsafeCheck::check(const MatchFinder::MatchResult &result) {
  const SourceManager &sm = *result.SourceManager;
  const Stmt *s = result.Nodes.getNodeAs<Stmt>("op");
  llvm::StringRef what;
  if (s) {
    what = llvm::isa<CXXNewExpr>(s) ? "'new'" : "'delete'";
  } else if (const auto *c = result.Nodes.getNodeAs<CallExpr>("call")) {
    const FunctionDecl *fd = c->getDirectCallee();
    if (!fd)
      return;
    if (allocationFunction(fd))
      what = "a raw allocation function";
    else if (inUnsafeTier(fd))
      what = "a call into the unsafe tier";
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
  diag(loc, "%0 outside unsafe code: allocate and release through an owner type, or mark this code unsafe "
            "(RELOCO_BEGIN_UNSAFE_CODE, an unsafe_* function) and say why it is sound")
      << what;
}

} // namespace reloco::tidy
