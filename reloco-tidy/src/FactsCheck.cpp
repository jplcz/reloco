// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "FactsCheck.h"

#include "BodyFacts.h"
#include "FactDb.h"

#include "clang/AST/ASTContext.h"
#include "clang/ASTMatchers/ASTMatchFinder.h"
#include "clang/ASTMatchers/ASTMatchers.h"

#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Process.h"
#include "llvm/Support/Regex.h"

using namespace clang;
using namespace clang::ast_matchers;

namespace reloco::tidy {

FactsCheck::FactsCheck(llvm::StringRef name, clang::tidy::ClangTidyContext *context)
    : ClangTidyCheck(name, context), context_(context), files_(Options.getLocalOrGlobal("reloco.FactFiles", "")),
      trace_(llvm::sys::Process::GetEnv("RELOCO_TIDY_TRACE_FACTS").has_value()),
      validateStd_(llvm::sys::Process::GetEnv("RELOCO_TIDY_VALIDATE_STD_FACTS").has_value()) {
  FactDb::get().configure(files_, validateStd_);
}

void FactsCheck::storeOptions(clang::tidy::ClangTidyOptions::OptionMap &) {}

void FactsCheck::registerMatchers(MatchFinder *finder) {
  finder->addMatcher(translationUnitDecl().bind("tu"), this);
  if (!trace_)
    return;
  finder->addMatcher(callExpr(isExpansionInMainFile()).bind("call"), this);
  finder->addMatcher(cxxConstructExpr(isExpansionInMainFile()).bind("construct"), this);
  finder->addMatcher(varDecl(isExpansionInMainFile(), hasType(hasUnqualifiedDesugaredType(recordType()))).bind("var"),
                     this);
}

SourceLocation FactsCheck::at(SourceManager &sm, llvm::StringRef path, unsigned line, unsigned column) {
  if (sm_ != &sm) {
    sm_ = &sm;
    buffers_.clear();
  }
  auto it = buffers_.find(path);
  if (it == buffers_.end()) {
    // A real file entry, so the diagnostic names the facts file (clang-tidy reports a buffer's by no file).
    llvm::Expected<FileEntryRef> file = sm.getFileManager().getFileRef(path);
    if (!file) {
      llvm::consumeError(file.takeError());
      return {};
    }
    const FileID fid = sm.createFileID(*file, SourceLocation(), SrcMgr::C_User);
    it = buffers_.try_emplace(path, fid).first;
  }
  if (line == 0)
    return sm.getLocForStartOfFile(it->second);
  return sm.translateLineCol(it->second, line, column ? column : 1);
}

void FactsCheck::check(const MatchFinder::MatchResult &result) {
  FactDb &db = FactDb::get();
  db.configure(files_, validateStd_);
  SourceManager &sm = *result.SourceManager;
  if (result.Nodes.getNodeAs<TranslationUnitDecl>("tu")) {
    // The headers clang-tidy reports in are the ones it checks: those its header filter selects.
    const clang::tidy::ClangTidyOptions &opts = context_->getOptions();
    const llvm::Regex include(opts.HeaderFilterRegex.value_or(""));
    const llvm::Regex exclude(opts.ExcludeHeaderFilterRegex.value_or(""));
    auto checked = [&](llvm::StringRef file) {
      return opts.HeaderFilterRegex && !opts.HeaderFilterRegex->empty() && include.match(file) &&
             !(opts.ExcludeHeaderFilterRegex && !opts.ExcludeHeaderFilterRegex->empty() && exclude.match(file));
    };
    db.validate(
        *result.Context, checked,
        [&](const FactDb::Problem &p) {
          const SourceLocation loc = at(sm, p.path, p.pos.line, p.pos.column);
          if (loc.isValid())
            diag(loc, "%0") << p.message;
          else
            diag(p.path + ": " + p.message);
        },
        [&](const facts::Fn &f, const clang::FunctionDecl *fd,
            llvm::function_ref<void(facts::Pos, const std::string &)> report) { contradictions(f, fd, report); });
    return;
  }
  auto where = [&](const FactFile *f, facts::Pos pos) {
    return llvm::sys::path::filename(f->path).str() + ":" + std::to_string(pos.line);
  };
  auto fn = [&](const FunctionDecl *fd, SourceLocation loc) {
    if (!fd)
      return;
    const FnEntry *e = db.fnOf(fd);
    if (!e)
      return;
    const char *from = e->from == FnEntry::From::declared ? "its entry"
                       : e->from == FnEntry::From::kind   ? "a rule of its kind"
                                                          : "a blanket rule";
    diag(loc, "facts: %0 follows %1 at %2") << fd->getQualifiedNameAsString() << from << where(e->file, e->entry->pos);
  };
  if (const auto *call = result.Nodes.getNodeAs<CallExpr>("call"))
    fn(call->getDirectCallee(), call->getBeginLoc());
  else if (const auto *ce = result.Nodes.getNodeAs<CXXConstructExpr>("construct"))
    fn(ce->getConstructor(), ce->getBeginLoc());
  else if (const auto *var = result.Nodes.getNodeAs<VarDecl>("var"))
    if (const CXXRecordDecl *rd = var->getType()->getAsCXXRecordDecl())
      if (const ClassEntry *e = db.classOf(rd))
        diag(var->getLocation(), "facts: %0 is the class %1 at %2")
            << var->getName() << e->name << where(e->file, e->entry->name.pos);
}

} // namespace reloco::tidy
