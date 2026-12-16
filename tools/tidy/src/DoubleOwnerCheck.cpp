// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// reloco-double-owner: an owning pointer takes over a raw pointer that another owner still owns. Both owners free the
// object, and whichever runs second frees it again (or the survivor dangles):
//
//   std::unique_ptr<T> b(a.get());   // a and b both delete the object
//   b.reset(&*a);
//
// Ownership moves with release() (`b.reset(a.release())`) or by moving the owner itself; shared ownership comes from
// copying a shared_ptr, not from wrapping its get() again.

#include "Checks.h"

#include "clang/Lex/Lexer.h"

#include <algorithm>

namespace reloco::tidy {

namespace {

const char *const default_owners = "::std::unique_ptr;::std::shared_ptr;::reloco::unique_ptr;"
                                   "::reloco::unique_polymorphic_ptr;::reloco::shared_ptr";
const char *const default_adopters = "::reloco::try_adopt_shared";

const Expr *strip(const Expr *e) { return e ? e->IgnoreParenImpCasts() : nullptr; }

std::vector<std::string> splitNames(llvm::StringRef s) {
  llvm::SmallVector<llvm::StringRef, 8> parts;
  s.split(parts, ';', -1, false);
  std::vector<std::string> out;
  for (llvm::StringRef p : parts)
    if (!p.trim().empty())
      out.push_back(p.trim().ltrim(':').str());
  return out;
}

} // namespace

DoubleOwnerCheck::DoubleOwnerCheck(llvm::StringRef name, clang::tidy::ClangTidyContext *ctx)
    : RelocoCheck(name, ctx), ownersOpt_(Options.get("Owners", default_owners).str()),
      adoptersOpt_(Options.get("AdoptFunctions", default_adopters).str()), owners_(splitNames(ownersOpt_)),
      adopters_(splitNames(adoptersOpt_)) {}

void DoubleOwnerCheck::storeOptions(clang::tidy::ClangTidyOptions::OptionMap &opts) {
  RelocoCheck::storeOptions(opts);
  Options.store(opts, "Owners", ownersOpt_);
  Options.store(opts, "AdoptFunctions", adoptersOpt_);
}

bool DoubleOwnerCheck::isOwner(QualType t) const {
  const CXXRecordDecl *rd = t.isNull() ? nullptr : t.getNonReferenceType().getCanonicalType()->getAsCXXRecordDecl();
  if (const auto *spec = llvm::dyn_cast_or_null<ClassTemplateSpecializationDecl>(rd))
    rd = spec->getSpecializedTemplate()->getTemplatedDecl();
  if (!rd)
    return false;
  const std::string name = rd->getQualifiedNameAsString();
  // libstdc++/libc++ keep std types in an inline namespace (std::__1::unique_ptr).
  std::string plain = name;
  for (const char *inl : {"std::__1::", "std::__cxx11::"})
    if (llvm::StringRef(name).starts_with(inl))
      plain = "std::" + name.substr(std::string(inl).size());
  return std::find(owners_.begin(), owners_.end(), plain) != owners_.end();
}

// The owner whose pointer `e` reads while it keeps owning it: `a.get()`, `&*a`, `a.operator->()`.
const Expr *DoubleOwnerCheck::stillOwnedBy(const Expr *e) const {
  e = strip(e);
  if (const auto *mc = llvm::dyn_cast_or_null<CXXMemberCallExpr>(e)) {
    const CXXMethodDecl *md = mc->getMethodDecl();
    const Expr *obj = strip(mc->getImplicitObjectArgument()); // through the cast to a base (`__shared_ptr::get`)
    const bool reads = md && ((md->getIdentifier() && md->getName() == "get") || md->getOverloadedOperator() == OO_Arrow);
    if (reads && obj && isOwner(obj->getType()))
      return obj;
    return nullptr;
  }
  if (const auto *uo = llvm::dyn_cast_or_null<UnaryOperator>(e); uo && uo->getOpcode() == UO_AddrOf) {
    const auto *star = llvm::dyn_cast<CXXOperatorCallExpr>(strip(uo->getSubExpr()));
    if (star && star->getOperator() == OO_Star && star->getNumArgs() == 1 && isOwner(star->getArg(0)->getType()))
      return star->getArg(0);
  }
  if (const auto *oc = llvm::dyn_cast_or_null<CXXOperatorCallExpr>(e);
      oc && oc->getOperator() == OO_Arrow && oc->getNumArgs() == 1 && isOwner(oc->getArg(0)->getType()))
    return oc->getArg(0);
  return nullptr;
}

void DoubleOwnerCheck::registerMatchers(MatchFinder *finder) {
  finder->addMatcher(cxxConstructExpr().bind("ctor"), this);
  finder->addMatcher(cxxMemberCallExpr(callee(cxxMethodDecl(hasName("reset")))).bind("reset"), this);
  finder->addMatcher(callExpr(callee(functionDecl())).bind("call"), this);
}

void DoubleOwnerCheck::report(const Expr *arg, const Expr *source, const Expr *newOwner, const SourceManager &sm) {
  if (exempt(sm, arg->getBeginLoc()) || !reported_.insert(arg->getBeginLoc().getRawEncoding()).second)
    return;
  const std::string src = clang::Lexer::getSourceText(CharSourceRange::getTokenRange(source->getSourceRange()), sm,
                                                      LangOptions())
                              .str();
  diag(arg->getBeginLoc(), "the new owner takes a pointer that '%0' still owns; both will free it")
      << (src.empty() ? std::string("its owner") : src);
  if (newOwner)
    diag(newOwner->getBeginLoc(), "new owner created here", DiagnosticIDs::Note);
  howToFix(arg->getBeginLoc(), "transfer ownership with release() ('b.reset(a.release())') or by moving the owner "
                               "('auto b = std::move(a);'); to share it, copy a shared_ptr instead of wrapping get()");
}

void DoubleOwnerCheck::check(const MatchFinder::MatchResult &result) {
  const SourceManager &sm = *result.SourceManager;
  if (const auto *ce = result.Nodes.getNodeAs<CXXConstructExpr>("ctor")) {
    const CXXConstructorDecl *ctor = ce->getConstructor();
    if (!ctor || ctor->isCopyOrMoveConstructor() || !isOwner(ce->getType()))
      return;
    for (unsigned i = 0; i < ce->getNumArgs(); ++i)
      if (ce->getArg(i)->getType()->isPointerType())
        if (const Expr *src = stillOwnedBy(ce->getArg(i)))
          report(ce->getArg(i), src, ce, sm);
    return;
  }
  if (const auto *mc = result.Nodes.getNodeAs<CXXMemberCallExpr>("reset")) {
    const Expr *obj = strip(mc->getImplicitObjectArgument());
    if (!obj || !isOwner(obj->getType()) || mc->getNumArgs() == 0 || !mc->getArg(0)->getType()->isPointerType())
      return;
    if (const Expr *src = stillOwnedBy(mc->getArg(0)))
      report(mc->getArg(0), src, nullptr, sm);
    return;
  }
  if (const auto *call = result.Nodes.getNodeAs<CallExpr>("call")) {
    const FunctionDecl *fd = call->getDirectCallee();
    if (!fd || llvm::isa<CXXMethodDecl>(fd) ||
        std::find(adopters_.begin(), adopters_.end(), fd->getQualifiedNameAsString()) == adopters_.end())
      return;
    for (unsigned i = 0; i < call->getNumArgs(); ++i)
      if (call->getArg(i)->getType()->isPointerType())
        if (const Expr *src = stillOwnedBy(call->getArg(i)))
          report(call->getArg(i), src, nullptr, sm);
  }
}

} // namespace reloco::tidy
