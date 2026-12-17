// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "Unsafe.h"
#include <cstdlib>

#include "clang/AST/Attr.h"
#include "clang/AST/DeclCXX.h"
#include "clang/AST/RecursiveASTVisitor.h"
#include "clang/AST/StmtCXX.h"
#include "clang/Lex/MacroArgs.h"

#include <algorithm>

using namespace clang;

namespace reloco::tidy {

namespace {

class Callbacks : public PPCallbacks {
public:
  Callbacks(const SourceManager &sm, std::shared_ptr<UnsafeRegions> regions) : sm_(sm), regions_(std::move(regions)) {}

  void PragmaDirective(SourceLocation loc, PragmaIntroducerKind) override {
    const SourceLocation at = sm_.getExpansionLoc(loc);
    // The pragma's text, written directly or in the body of a macro that holds _Pragma("...").
    for (const llvm::StringRef text : {line(sm_.getSpellingLoc(loc)), line(at)})
      if (marker(text, at))
        return;
  }

  // `RELOCO_PRAGMA(region reloco_unsafe_begin)` with `#define RELOCO_PRAGMA(x) _Pragma(#x)`: the text exists only
  // as the macro's argument.
  void MacroExpands(const Token &, const MacroDefinition &, SourceRange range, const MacroArgs *args) override {
    if (!args)
      return;
    for (unsigned i = 0; i < args->getNumMacroArguments(); ++i)
      for (const Token *t = args->getUnexpArgument(i); t->isNot(tok::eof); ++t)
        if (const IdentifierInfo *id = t->getIdentifierInfo();
            id && marker(id->getName(), sm_.getExpansionLoc(range.getBegin())))
          return;
  }

private:
  bool marker(llvm::StringRef text, SourceLocation at) {
    if (text.contains("reloco_unsafe_begin"))
      regions_->mark(sm_, at, true);
    else if (text.contains("reloco_unsafe_end"))
      regions_->mark(sm_, at, false);
    else
      return false;
    return true;
  }

  llvm::StringRef line(SourceLocation l) const {
    bool invalid = false;
    const llvm::StringRef buf = sm_.getBufferData(sm_.getFileID(l), &invalid);
    if (invalid)
      return {};
    return buf.substr(sm_.getFileOffset(l)).take_until([](char c) { return c == '\n'; });
  }

  const SourceManager &sm_;
  std::shared_ptr<UnsafeRegions> regions_;
};

} // namespace

void UnsafeRegions::mark(const SourceManager &sm, SourceLocation loc, bool open) {
  auto [fid, offset] = sm.getDecomposedLoc(loc);
  marks_[fid].push_back({offset, open});
}

bool UnsafeRegions::contains(const SourceManager &sm, SourceLocation loc) const {
  loc = sm.getExpansionLoc(loc);
  auto [fid, offset] = sm.getDecomposedLoc(loc);
  static const bool ignoreBlocks = std::getenv("RELOCO_TIDY_IGNORE_BLOCKS") != nullptr; // TEMPORARY
  if (auto b = blocks_.find(fid); !ignoreBlocks && b != blocks_.end())
    for (const Range &r : b->second)
      if (r.begin <= offset && offset <= r.end)
        return true;
  auto it = marks_.find(fid);
  if (it == marks_.end())
    return false;
  bool inside = false;
  for (const Mark &m : it->second) { // in source order: the preprocessor sees them that way
    if (m.offset > offset)
      break;
    inside = m.open;
  }
  return inside;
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

std::unique_ptr<PPCallbacks> UnsafeRegions::callbacks(const SourceManager &sm, std::shared_ptr<UnsafeRegions> regions) {
  return std::make_unique<Callbacks>(sm, std::move(regions));
}

bool inUnsafeTier(const Decl *d) {
  for (const Decl *c = d; c && !llvm::isa<TranslationUnitDecl>(c);) {
    if (c->hasAttr<UnsafeBufferUsageAttr>() || unsafeMark(c))
      return true;
    if (const auto *fd = llvm::dyn_cast<FunctionDecl>(c)) // the mark may sit on another declaration of it
      for (const FunctionDecl *r : fd->redecls())
        if (unsafeMark(r))
          return true;
    if (const auto *nd = llvm::dyn_cast<NamedDecl>(c))
      if (nd->getIdentifier() &&
          (nd->getName().starts_with("unsafe_") || (llvm::isa<NamespaceDecl>(nd) && nd->getName() == "unsafe")))
        return true;
    // A member of a class template specialization: its pattern says where it was written.
    const DeclContext *dc = c->getLexicalDeclContext();
    c = dc ? Decl::castFromDeclContext(dc) : nullptr;
  }
  return false;
}

} // namespace reloco::tidy
