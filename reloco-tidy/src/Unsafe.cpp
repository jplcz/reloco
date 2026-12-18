// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "Unsafe.h"
#include <cstdlib>

#include "clang/AST/Attr.h"
#include "clang/AST/DeclCXX.h"
#include "clang/AST/RecursiveASTVisitor.h"
#include "clang/AST/StmtCXX.h"

#include <algorithm>

using namespace clang;

namespace reloco::tidy {

bool UnsafeRegions::contains(const SourceManager &sm, SourceLocation loc) const {
  loc = sm.getExpansionLoc(loc);
  auto [fid, offset] = sm.getDecomposedLoc(loc);
  static const bool ignoreBlocks = std::getenv("RELOCO_TIDY_IGNORE_BLOCKS") != nullptr; // TEMPORARY
  if (auto b = blocks_.find(fid); !ignoreBlocks && b != blocks_.end())
    for (const Range &r : b->second)
      if (r.begin <= offset && offset <= r.end)
        return true;
  return false;
}

void UnsafeRegions::collect(ASTContext &ctx) {
  if (collected_)
    return;
  collected_ = true;
  struct V : RecursiveASTVisitor<V> {
    const SourceManager *sm;
    UnsafeRegions *self;
    bool VisitAttributedStmt(AttributedStmt *s) {
      if (!unsafeMark(s->getAttrs()))
        return true;
      const SourceLocation b = sm->getExpansionLoc(s->getBeginLoc());
      const SourceLocation e = sm->getExpansionLoc(s->getEndLoc());
      auto [fid, begin] = sm->getDecomposedLoc(b);
      auto [efid, end] = sm->getDecomposedLoc(e);
      if (fid == efid)
        self->blocks_[fid].push_back({begin, end});
      return true;
    }
    // RELOCO_UNSAFE on a declaration with an initializer (a member's default, a variable's): the initializer is
    // unsafe code, as an unsafe block around the statement would make it.
    bool VisitDeclaratorDecl(DeclaratorDecl *d) {
      const Expr *init = nullptr;
      if (const auto *f = llvm::dyn_cast<FieldDecl>(d))
        init = f->getInClassInitializer();
      else if (const auto *v = llvm::dyn_cast<VarDecl>(d))
        init = v->getInit();
      if (!init || !unsafeMark(d))
        return true;
      const SourceLocation b = sm->getExpansionLoc(d->getBeginLoc());
      const SourceLocation e = sm->getExpansionLoc(init->getEndLoc());
      auto [fid, begin] = sm->getDecomposedLoc(b);
      auto [efid, end] = sm->getDecomposedLoc(e);
      if (fid == efid)
        self->blocks_[fid].push_back({begin, end});
      return true;
    }
  } v;
  v.sm = &ctx.getSourceManager();
  v.self = this;
  v.TraverseDecl(ctx.getTranslationUnitDecl());
}

const AnnotateAttr *unsafeMark(llvm::ArrayRef<const Attr *> attrs) {
  for (const Attr *a : attrs)
    if (const auto *an = llvm::dyn_cast<AnnotateAttr>(a); an && an->getAnnotation() == "reloco_unsafe")
      return an;
  return nullptr;
}

const AnnotateAttr *unsafeMark(const Decl *d) {
  for (const auto *an : d->specific_attrs<AnnotateAttr>())
    if (an->getAnnotation() == "reloco_unsafe")
      return an;
  return nullptr;
}

llvm::StringRef unsafeReason(const AnnotateAttr *a) {
  if (!a || a->args_size() == 0)
    return {};
  const auto *lit = llvm::dyn_cast<StringLiteral>((*a->args_begin())->IgnoreParenImpCasts());
  if (!lit || lit->getCharByteWidth() != 1)
    return {};
  return lit->getString().trim();
}

bool inUnsafeTier(const Decl *d) {
  for (const Decl *c = d; c && !llvm::isa<TranslationUnitDecl>(c);) {
    // RELOCO_UNSAFE on any declaration of the function (Rust's `unsafe fn`); its body, lambdas included, is unsafe
    // code. Nothing else makes a function unsafe: not its name, not its namespace.
    const FunctionDecl *fd = llvm::dyn_cast<FunctionDecl>(c);
    if (const auto *ft = llvm::dyn_cast<FunctionTemplateDecl>(c))
      fd = ft->getTemplatedDecl();
    if (fd) {
      for (const FunctionDecl *r : fd->redecls())
        if (unsafeMark(r))
          return true;
      if (const FunctionDecl *pattern = fd->getTemplateInstantiationPattern())
        for (const FunctionDecl *r : pattern->redecls())
          if (unsafeMark(r))
            return true;
    }
    // A member of a class template specialization: its pattern says where it was written.
    const DeclContext *dc = c->getLexicalDeclContext();
    c = dc ? Decl::castFromDeclContext(dc) : nullptr;
  }
  return false;
}

bool rawHandle(clang::QualType t) {
  if (t->isPointerType())
    return true;
  const clang::CXXRecordDecl *rd = t->getAsCXXRecordDecl();
  return rd && rd->hasDefinition() && rd->isCLike() && !rd->hasAttr<clang::PointerAttr>() &&
         !rd->hasAttr<clang::OwnerAttr>();
}

} // namespace reloco::tidy
