// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "FactsDump.h"

#include "BodyFacts.h"
#include "FactDb.h"

#include "clang/AST/ASTContext.h"
#include "clang/AST/DeclTemplate.h"
#include "clang/AST/RecursiveASTVisitor.h"
#include "clang/Basic/SourceManager.h"
#include "clang/Lex/HeaderSearch.h"
#include "clang/Lex/Preprocessor.h"

#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Regex.h"

#include <algorithm>

using namespace clang;

namespace reloco::tidy::dump {

namespace {

// Words the DSL reserves: a C++ parameter named so is written with a trailing underscore.
bool reserved(llvm::StringRef n) {
  return llvm::is_contained({"self", "Self",    "fn",     "type",      "class", "impl",  "kind",
                             "set",  "use",     "safe",   "unsafe",    "mut",   "where", "for",
                             "in",   "borrows", "extern", "namespace", "const", "_"},
                            n);
}

// The DSL name of a sized integer typedef (`uint8_t` is `u8`), or empty.
llvm::StringRef sizedInteger(llvm::StringRef n) {
  return llvm::StringSwitch<llvm::StringRef>(n)
      .Cases({"size_t", "uintptr_t"}, "usize")
      .Cases({"ssize_t", "ptrdiff_t", "intptr_t"}, "isize")
      .Case("uint8_t", "u8")
      .Case("uint16_t", "u16")
      .Case("uint32_t", "u32")
      .Case("uint64_t", "u64")
      .Case("int8_t", "i8")
      .Case("int16_t", "i16")
      .Case("int32_t", "i32")
      .Case("int64_t", "i64")
      .Default("");
}

llvm::StringRef builtin(const BuiltinType *b) {
  switch (b->getKind()) {
  case BuiltinType::Bool:
    return "bool";
  case BuiltinType::Char_S:
  case BuiltinType::Char_U:
    return "c_char";
  case BuiltinType::SChar:
    return "c_schar";
  case BuiltinType::UChar:
    return "c_uchar";
  case BuiltinType::Short:
    return "c_short";
  case BuiltinType::UShort:
    return "c_ushort";
  case BuiltinType::Int:
    return "c_int";
  case BuiltinType::UInt:
    return "c_uint";
  case BuiltinType::Long:
    return "c_long";
  case BuiltinType::ULong:
    return "c_ulong";
  case BuiltinType::LongLong:
    return "c_longlong";
  case BuiltinType::ULongLong:
    return "c_ulonglong";
  case BuiltinType::Float:
    return "f32";
  case BuiltinType::Double:
    return "f64";
  default:
    return "";
  }
}

// The namespace a declaration is in, as facts blocks name it (inline namespaces are not part of it).
std::string namespaceOf(const Decl *d) {
  for (const DeclContext *dc = d->getDeclContext(); dc; dc = dc->getParent())
    if (const auto *ns = llvm::dyn_cast<NamespaceDecl>(dc); ns && !ns->isInline())
      return FactDb::qualifiedName(ns);
  return {};
}

// Whether a declaration is C's: written in an `extern "C"` block (`typedef struct conn conn;` there declares the
// struct at the translation unit's scope, so it is the lexical context that says so), or in a C translation unit.
bool cDeclared(const Decl *d) {
  return d->getLexicalDeclContext()->isExternCContext() || d->getDeclContext()->isExternCContext() ||
         !d->getASTContext().getLangOpts().CPlusPlus;
}

// The C++ type as the draft writes it; `_` where no DSL type says it.
std::string dslType(QualType t, const std::string &ns) {
  if (const auto *td = t->getAs<TypedefType>())
    if (llvm::StringRef s = sizedInteger(td->getDecl()->getName()); !s.empty())
      return s.str();
  if (const auto *b = llvm::dyn_cast<BuiltinType>(t.getCanonicalType().getTypePtr())) {
    const llvm::StringRef s = builtin(b);
    return s.empty() ? "_" : s.str();
  }
  if (t->isFunctionPointerType() || t->isMemberPointerType() || t->isRValueReferenceType())
    return "_";
  if (t->isPointerType()) {
    const QualType p = t->getPointeeType();
    return (p.isConstQualified() ? "*const " : "*mut ") + (p->isVoidType() ? std::string("u8") : dslType(p, ns));
  }
  if (t->isLValueReferenceType()) {
    const QualType p = t->getPointeeType();
    return (p.isConstQualified() ? "&" : "&mut ") + dslType(p, ns);
  }
  if (const auto *tp = t->getAs<TemplateTypeParmType>())
    if (const IdentifierInfo *id = tp->getIdentifier())
      return id->getName().str();
  // A C struct is named by its typedef where it has one (`z_stream`).
  if (const auto *td = t->getAs<TypedefType>(); td && t->getAsTagDecl() && cDeclared(t->getAsTagDecl()))
    return td->getDecl()->getName().str();
  if (const TagDecl *tag = t->getAsTagDecl()) {
    if (llvm::isa<ClassTemplateSpecializationDecl>(tag) || !tag->getIdentifier())
      return "_";
    const std::string q = FactDb::qualifiedName(tag);
    if (q.empty())
      return "_";
    if (!ns.empty() && llvm::StringRef(q).starts_with(ns + "::") &&
        llvm::StringRef(q).drop_front(ns.size() + 2).find("::") == llvm::StringRef::npos)
      return tag->getName().str();
    return q;
  }
  return "_";
}

bool lengthName(llvm::StringRef n) {
  const std::string l = n.lower();
  const llvm::StringRef s(l);
  return llvm::is_contained({"len", "length", "size", "n", "count", "nbytes"}, s) || s.ends_with("_len") ||
         s.ends_with("_size") || s.ends_with("_count") || s.ends_with("len");
}

bool creationName(llvm::StringRef n) {
  const std::string l = n.lower();
  return llvm::any_of(std::initializer_list<llvm::StringRef>{"create", "open", "new", "alloc", "init", "make"},
                      [&](llvm::StringRef w) { return llvm::StringRef(l).contains(w); });
}

bool destructionName(llvm::StringRef n) {
  const std::string l = n.lower();
  return llvm::any_of(
      std::initializer_list<llvm::StringRef>{"destroy", "close", "free", "delete", "release", "fini", "dispose"},
      [&](llvm::StringRef w) { return llvm::StringRef(l).contains(w); });
}

std::string location(const SourceManager &sm, SourceLocation loc, unsigned &line) {
  const PresumedLoc p = sm.getPresumedLoc(sm.getExpansionLoc(loc));
  if (p.isInvalid())
    return {};
  line = p.getLine();
  return p.getFilename();
}

std::string templateGenerics(const TemplateParameterList *tpl) {
  if (!tpl)
    return {};
  std::string out = "<";
  for (unsigned i = 0; i < tpl->size(); ++i) {
    const NamedDecl *p = tpl->getParam(i);
    out += (i ? ", " : "") + (p->getIdentifier() ? p->getName().str() : "P" + std::to_string(i));
  }
  return out + ">";
}

// The declarations the sources reach: functions they call, members they use, classes they name.
class Uses : public RecursiveASTVisitor<Uses> {
public:
  llvm::DenseSet<const Decl *> decls;

  static const FunctionDecl *pattern(const FunctionDecl *fd) {
    if (const FunctionDecl *p = fd->getTemplateInstantiationPattern())
      fd = p;
    return fd->getCanonicalDecl();
  }
  static const CXXRecordDecl *pattern(const CXXRecordDecl *rd) {
    if (const auto *cs = llvm::dyn_cast<ClassTemplateSpecializationDecl>(rd))
      rd = cs->getSpecializedTemplate()->getTemplatedDecl();
    return rd->getCanonicalDecl();
  }
  void function(const FunctionDecl *fd) {
    fd = pattern(fd);
    if (!decls.insert(fd).second)
      return;
    // What a call hands over and back: its types are used even where the source never spells them.
    type(fd->getReturnType());
    for (const ParmVarDecl *p : fd->parameters())
      type(p->getType());
    if (const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd))
      decls.insert(pattern(md->getParent()));
  }
  void type(QualType t) {
    for (int i = 0; i < 4 && !t.isNull(); ++i) {
      if (const CXXRecordDecl *rd = t->getAsCXXRecordDecl())
        decls.insert(pattern(rd));
      else if (const TagDecl *tag = t->getAsTagDecl())
        decls.insert(tag->getCanonicalDecl());
      if (!t->isPointerType() && !t->isReferenceType())
        break;
      t = t->getPointeeType();
    }
  }

  bool VisitDeclRefExpr(DeclRefExpr *e) {
    if (const auto *fd = llvm::dyn_cast<FunctionDecl>(e->getDecl()))
      function(fd);
    return true;
  }
  bool VisitMemberExpr(MemberExpr *e) {
    if (const auto *fd = llvm::dyn_cast<FunctionDecl>(e->getMemberDecl()))
      function(fd);
    return true;
  }
  bool VisitCXXConstructExpr(CXXConstructExpr *e) {
    function(e->getConstructor());
    return true;
  }
  bool VisitValueDecl(ValueDecl *d) {
    type(d->getType());
    return true;
  }
  bool VisitTypeLoc(TypeLoc tl) {
    type(tl.getType());
    return true;
  }
};

class Collector : public ASTConsumer {
public:
  Collector(Draft &draft, CompilerInstance &ci) : draft_(draft), ci_(ci), header_(draft.options().header) {}

  void HandleTranslationUnit(ASTContext &ctx) override {
    ctx_ = &ctx;
    sm_ = &ctx.getSourceManager();
    if (!draft_.options().all)
      reached(ctx.getTranslationUnitDecl());
    walk(ctx.getTranslationUnitDecl());
  }

private:
  // What the main file's own code reaches.
  void reached(const DeclContext *dc) {
    for (Decl *d : dc->decls()) {
      if (llvm::isa<NamespaceDecl>(d) || llvm::isa<LinkageSpecDecl>(d) || llvm::isa<ExportDecl>(d)) {
        reached(llvm::cast<DeclContext>(d));
        continue;
      }
      if (sm_->isInMainFile(sm_->getExpansionLoc(d->getLocation())))
        uses_.TraverseDecl(d);
    }
  }

  bool selected(const Decl *d) const {
    const SourceLocation loc = sm_->getExpansionLoc(d->getLocation());
    if (loc.isInvalid() || sm_->isInMainFile(loc))
      return false; // the code being checked: annotated in its source, not described in a facts file
    const Options &o = draft_.options();
    if (!o.header.empty()) {
      OptionalFileEntryRef f = sm_->getFileEntryRefForID(sm_->getFileID(loc));
      if (!f || !header_.match(f->getName()))
        return false;
    }
    if (!o.ns.empty()) {
      const std::string ns = namespaceOf(d);
      if (ns != o.ns && !llvm::StringRef(ns).starts_with(o.ns + "::"))
        return false;
    }
    if (!o.only.empty()) {
      const auto *fd = llvm::dyn_cast<FunctionDecl>(d);
      const BlockKey k = keyOf(d, fd ? fd->isExternC() : cDeclared(d));
      if (!llvm::any_of(o.only, [&](const BlockKey &b) { return sameBlock(b, k); }))
        return false;
    }
    return true;
  }

  int coverage(const Decl *d) const { return draft_.options().coverage ? draft_.options().coverage(d) : 0; }

  bool used(const Decl *d) const { return draft_.options().all || uses_.decls.count(d->getCanonicalDecl()); }

  BlockKey keyOf(const Decl *d, bool c) const {
    BlockKey k;
    k.abi = c ? "C" : "C++";
    k.ns = c ? std::string() : namespaceOf(d);
    const SourceLocation loc = sm_->getExpansionLoc(d->getLocation());
    // As an #include would name it: from the include paths, or from the main file's directory.
    if (OptionalFileEntryRef f = sm_->getFileEntryRefForID(sm_->getFileID(loc))) {
      llvm::StringRef main;
      if (OptionalFileEntryRef m = sm_->getFileEntryRefForID(sm_->getMainFileID()))
        main = m->getName();
      k.header = ci_.getPreprocessor().getHeaderSearchInfo().suggestPathToFileForDiagnostics(*f, main);
    }
    return k;
  }

  void walk(const DeclContext *dc) {
    for (const Decl *d : dc->decls()) {
      if (llvm::isa<NamespaceDecl>(d) || llvm::isa<LinkageSpecDecl>(d) || llvm::isa<ExportDecl>(d)) {
        walk(llvm::cast<DeclContext>(d));
        continue;
      }
      if (d->isImplicit() || !selected(d))
        continue;
      if (const auto *ft = llvm::dyn_cast<FunctionTemplateDecl>(d))
        d = ft->getTemplatedDecl();
      else if (const auto *ct = llvm::dyn_cast<ClassTemplateDecl>(d))
        d = ct->getTemplatedDecl();
      if (const auto *fd = llvm::dyn_cast<FunctionDecl>(d)) {
        if (!llvm::isa<CXXMethodDecl>(fd) && !fd->isDeleted() && fd == fd->getCanonicalDecl() && used(fd))
          freeFunction(fd, !coverage(fd));
      } else if (const auto *rd = llvm::dyn_cast<RecordDecl>(d)) {
        if (!llvm::isa<ClassTemplateSpecializationDecl>(rd))
          record(rd);
      } else if (const auto *td = llvm::dyn_cast<TypedefNameDecl>(d)) {
        // `typedef struct { ... } name;`: a C type known by its typedef only.
        const RecordDecl *rd = td->getUnderlyingType()->getAsRecordDecl();
        if (rd && !rd->getIdentifier() && cDeclared(rd) && used(rd) && !coverage(td))
          cType(td, td->getName().str());
      }
    }
  }

  void cType(const Decl *d, const std::string &name) {
    ClassDraft c;
    c.file = location(*sm_, d->getLocation(), c.line);
    c.head = "type " + name;
    draft_.blocks()[keyOf(d, true)].classes.emplace(name, std::move(c));
  }

  void record(const RecordDecl *rd) {
    if (!rd->getIdentifier())
      return;
    const RecordDecl *def = rd->getDefinition();
    if ((def && rd != def) || (!def && rd != rd->getCanonicalDecl()))
      return; // one entry for the class, at its definition
    if (cDeclared(rd)) {
      if (used(rd) && !coverage(rd))
        cType(rd, rd->getName().str());
      return;
    }
    const auto *crd = llvm::cast<CXXRecordDecl>(rd);
    const int covered = coverage(crd);
    if (covered == 2)
      return;
    std::vector<const FunctionDecl *> members;
    if (const CXXRecordDecl *cdef = crd->getDefinition())
      for (const Decl *m : cdef->decls()) {
        const FunctionDecl *fd = llvm::dyn_cast<FunctionDecl>(m);
        if (const auto *ft = llvm::dyn_cast<FunctionTemplateDecl>(m))
          fd = ft->getTemplatedDecl();
        if (!fd || fd->isImplicit() || fd->isDeleted() || fd->getAccess() != AS_public ||
            llvm::isa<CXXDestructorDecl>(fd) || llvm::isa<CXXConversionDecl>(fd) || !used(fd) || coverage(fd))
          continue;
        members.push_back(fd);
      }
    if ((!used(crd) || covered) && members.empty())
      return;
    const std::string q = FactDb::qualifiedName(crd);
    if (q.empty())
      return;
    BlockDraft &b = draft_.blocks()[keyOf(crd, false)];
    auto [it, fresh] = b.classes.try_emplace(q);
    ClassDraft &c = it->second;
    if (fresh) {
      c.file = location(*sm_, crd->getLocation(), c.line);
      const ClassTemplateDecl *ct = crd->getDescribedClassTemplate();
      c.head = "class " + crd->getName().str() + templateGenerics(ct ? ct->getTemplateParameters() : nullptr);
      c.suggestion = kindSuggestion(crd);
      c.existing = covered == 1;
    }
    const std::string ns = namespaceOf(crd);
    for (const FunctionDecl *fd : members) {
      FnDraft f = function(fd, ns, crd);
      c.members.try_emplace(f.selector, std::move(f));
    }
  }

  void freeFunction(const FunctionDecl *fd, bool entry) {
    const bool c = fd->isExternC();
    FnDraft f = function(fd, c ? std::string() : namespaceOf(fd), nullptr);
    draft_.pairing().try_emplace(FactDb::qualifiedName(fd) + " " + f.selector, f);
    if (entry)
      draft_.blocks()[keyOf(fd, c)].functions.try_emplace(f.selector, std::move(f));
  }

  // What the class's fields imply, for a person to decide: an entry with a kind changes what reloco-tidy does.
  std::string kindSuggestion(const CXXRecordDecl *rd) const {
    rd = rd->getDefinition();
    if (!rd)
      return {};
    if (const CXXDestructorDecl *d = rd->getDestructor(); d && d->isUserProvided())
      return "owner (it has a destructor)";
    bool syncField = false, viewField = false, writerField = false;
    for (const FieldDecl *f : rd->fields()) {
      const QualType t = f->getType();
      if (const CXXRecordDecl *frd = t->getAsCXXRecordDecl()) {
        if (FactDb::get().hasTrait(frd, "sync_primitive"))
          syncField = true;
        const llvm::StringRef k = FactDb::get().kindOf(frd);
        if (k == "owner" || k == "shared")
          return "owner (it holds a '" + f->getType().getAsString() + "')";
      }
      if (t->isPointerType() || t->isReferenceType())
        (t->getPointeeType().isConstQualified() ? viewField : writerField) = true;
    }
    if (syncField)
      return "sync_primitive (it holds a synchronization primitive)";
    if (writerField)
      return "writer (it holds a pointer or reference it does not free)";
    if (viewField)
      return "view (it holds a pointer or reference to const it does not free)";
    return {};
  }

  FnDraft function(const FunctionDecl *fd, const std::string &ns, const CXXRecordDecl *cls) {
    FnDraft f;
    f.file = location(*sm_, fd->getLocation(), f.line);
    const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd);
    f.name = llvm::isa<CXXConstructorDecl>(fd) && cls ? cls->getName().str() : fd->getNameAsString();
    f.isConst = md && md->isConst();
    // A pattern where the name is overloaded: the resolver matches it exactly (FactDb::patternText).
    unsigned overloads = 0;
    const DeclContext *dc = cls ? static_cast<const DeclContext *>(cls) : fd->getDeclContext();
    // Implicit members count: the name selects them too (a constructor's name, the copy and move constructors).
    for (const NamedDecl *n : dc->lookup(fd->getDeclName())) {
      (void)n;
      ++overloads;
    }
    if (const auto *ctor = llvm::dyn_cast<CXXConstructorDecl>(fd); ctor && cls) {
      overloads = 0;
      if (const CXXRecordDecl *def = cls->getDefinition()) {
        for (const CXXConstructorDecl *c : def->ctors()) {
          (void)c;
          ++overloads;
        }
        // Constructors clang declares only when used: a class that can be copied or moved has them.
        if (def->needsImplicitCopyConstructor() || def->needsImplicitMoveConstructor())
          ++overloads;
      }
    }
    const bool plain = fd->getDeclName().isIdentifier() || llvm::isa<CXXConstructorDecl>(fd);
    f.selector = overloads > 1 ? "\"" + FactDb::patternText(fd, f.name) + "\"" : plain ? f.name : "\"" + f.name + "\"";
    if (const FunctionTemplateDecl *ft = fd->getDescribedFunctionTemplate())
      f.generics = templateGenerics(ft->getTemplateParameters());
    if (md && !md->isStatic() && !llvm::isa<CXXConstructorDecl>(md))
      f.receiver = md->getRefQualifier() == RQ_RValue ? "self" : md->isConst() ? "&self" : "&mut self";
    for (unsigned i = 0; i < fd->getNumParams(); ++i) {
      const ParmVarDecl *p = fd->getParamDecl(i);
      ParamDraft pd;
      pd.name = p->getName().empty() ? "_" : p->getName().str();
      if (pd.name != "_" && reserved(pd.name))
        pd.name += "_";
      const QualType t = p->getOriginalType();
      pd.type = dslType(t, ns);
      pd.integer = t->isIntegerType() && !t->isBooleanType();
      if (t->isPointerType() && !t->isFunctionPointerType()) {
        pd.raw = true;
        const QualType pt = t->getPointeeType();
        pd.constPointee = pt.isConstQualified();
        pd.pointee = pt->isVoidType() ? "u8" : dslType(pt, ns);
        pd.pointeeKey = pt.getCanonicalType().getUnqualifiedType().getAsString();
        pd.cString = pd.constPointee && pt->isCharType();
        pd.record = pt->isRecordType();
      }
      f.params.push_back(std::move(pd));
    }
    f.variadic = fd->isVariadic();
    f.member = cls != nullptr;
    if (const std::optional<BodyFacts> b = deriveBody(analysis_, fd)) {
      f.body = true;
      f.fromObject = b->fromObject;
      f.fromObjectsBorrows = b->fromObjectsBorrows;
      for (size_t i = 0; i < f.params.size() && i < b->kept.size(); ++i) {
        f.params[i].kept = b->kept[i];
        f.params[i].flows = b->flows[i];
        f.params[i].onlyWritten = b->onlyWritten[i];
        f.params[i].nullTested = b->nullTested[i];
        f.params[i].released = b->released[i];
      }
      f.returnsOwnField = b->returnsOwnField;
    }
    const QualType r = fd->getReturnType();
    if (!r->isVoidType() && !llvm::isa<CXXConstructorDecl>(fd)) {
      f.result = dslType(r, ns);
      if (r->isPointerType() && r->getPointeeType()->isRecordType()) {
        f.resultKey = r->getPointeeType().getCanonicalType().getUnqualifiedType().getAsString();
        f.resultPointee = dslType(r->getPointeeType().getUnqualifiedType(), ns);
      }
    }
    return f;
  }

  Draft &draft_;
  CompilerInstance &ci_;
  llvm::Regex header_;
  const ASTContext *ctx_ = nullptr;
  const SourceManager *sm_ = nullptr;
  Uses uses_;
  Facts analysis_; // what visible bodies do (no entry is set aside: drafts are for declarations without one)
};

// The signature, with the parameter types given (the declared ones, or the suggested ones).
std::string signature(const FnDraft &f, const std::vector<std::string> &types, const std::string &result) {
  std::string out = "fn " + f.selector + f.generics + "(";
  bool first = true;
  auto sep = [&] {
    if (!first)
      out += ", ";
    first = false;
  };
  if (!f.receiver.empty()) {
    sep();
    out += f.receiver;
  }
  for (size_t i = 0; i < f.params.size(); ++i) {
    sep();
    out += f.params[i].name + ": " + types[i];
  }
  if (f.variadic) {
    sep();
    out += "..";
  }
  out += ")";
  if (!result.empty())
    out += " -> " + result;
  return out + ";";
}

std::string safety(const FnDraft &f, const std::vector<std::string> &types) {
  std::vector<std::string> trusted;
  for (size_t i = 0; i < f.params.size(); ++i)
    if (llvm::StringRef(types[i]).starts_with("*"))
      trusted.push_back(f.params[i].name);
  if (trusted.empty() && !f.variadic)
    return "safe ";
  std::string why = "review: ";
  if (!trusted.empty())
    why += "trusts " + llvm::join(trusted, ", ");
  if (f.variadic)
    why += std::string(trusted.empty() ? "" : "; ") + "takes C variadic arguments";
  return "unsafe(\"" + why + "\") ";
}

// The suggested parameter types and result: a pointer and its length as a slice, a C string, ownership handed
// over by a creation function and taken back by its destroying one.
void suggest(const FnDraft &f, const std::map<std::string, std::string> &destroyers,
             const std::map<std::string, bool> &owned, std::vector<std::string> &types, std::string &result) {
  for (size_t i = 0; i < f.params.size(); ++i) {
    const ParamDraft &p = f.params[i];
    // Written before it is read, and only so: the call initializes it.
    if (p.onlyWritten && !p.kept) {
      const llvm::StringRef t = p.type;
      types[i] = "Out<" + (p.raw ? p.pointee : t.drop_front(t.starts_with("&mut ") ? 5 : 1).str()) + ">";
      continue;
    }
    if (!p.raw)
      continue;
    // Released by the visible body: the call takes it, whatever the function is named.
    if (p.released && !p.constPointee) {
      types[i] = "Owned<" + p.pointee + ">";
      continue;
    }
    // The length right after the pointer is its length; another length only of a pointer to plain data, and only
    // where no other such pointer could own it. A handle (a pointer to a class) is not a slice.
    size_t len = f.params.size();
    if (i + 1 < f.params.size() && f.params[i + 1].integer && lengthName(f.params[i + 1].name))
      len = i + 1;
    if (len == f.params.size() && !p.record) {
      size_t data = 0;
      for (const ParamDraft &q : f.params)
        data += q.raw && !q.record;
      for (size_t j = 0; data == 1 && len == f.params.size() && j < f.params.size(); ++j)
        if (f.params[j].integer && lengthName(f.params[j].name))
          len = j;
    }
    if (len < f.params.size() && p.record && len != i + 1)
      len = f.params.size();
    if (len < f.params.size()) {
      types[i] = (p.constPointee ? "&[" : "&mut [") + p.pointee + "; " + f.params[len].name + "]";
    } else if (p.cString) {
      types[i] = "&CStr";
    } else if (owned.count(p.pointeeKey)) {
      // A handle a creation function hands out: its destroying function takes it back, the others borrow it.
      if (f.params.size() == 1 && !p.constPointee && (destructionName(f.name) || p.released))
        types[i] = "Owned<" + p.pointee + ">";
      else
        types[i] = (p.constPointee ? "&" : "&mut ") + p.pointee;
    } else if (p.nullTested && !p.kept) {
      types[i] = std::string(p.constPointee ? "&" : "&mut ") + p.pointee;
    }
    // Tested for null before it is used: the borrow may be absent.
    if (p.nullTested && !p.kept && llvm::StringRef(types[i]).starts_with("&") &&
        !llvm::StringRef(types[i]).starts_with("&["))
      types[i] = "Option<" + types[i] + ">";
  }
  // A getter for one of its own fields: never null, and borrowing the object (elided from `&self`). A non-const
  // field from a const member would be interior mutability, which only a review can state.
  if (f.returnsOwnField && llvm::StringRef(f.result).starts_with("*") &&
      (f.result.rfind("*const ", 0) == 0 || f.receiver == "&mut self"))
    result = (f.result.rfind("*const ", 0) == 0 ? "&" : "&mut ") + f.result.substr(f.result.find(' ') + 1);
  if (!f.resultKey.empty() && creationName(f.name))
    if (auto it = destroyers.find(f.resultKey); it != destroyers.end())
      result = "Option<Owned<" + f.resultPointee + ", free = " + it->second + ">>";
}

// `&T` / `&mut T` with a lifetime: `&'a T`.
std::string withLifetime(const std::string &type, const std::string &lt) {
  return type.empty() || type[0] != '&' ? type : "&'" + lt + " " + type.substr(1);
}

// A member that keeps a reference parameter: the class takes a lifetime, which the parameter gets.
bool keepsInObject(const FnDraft &f) {
  return f.member && llvm::any_of(f.params, [](const ParamDraft &p) { return p.kept && p.type[0] == '&'; });
}

// The entry as the visible body needs it, never laxer: a parameter it keeps has the class's lifetime (`'a`) or,
// kept by a free function, `'static`; a result it takes from parameters elision does not name borrows them by a
// lifetime of the function's own (`'r`).
FnDraft fitBody(const FnDraft &in, bool classLifetime, std::string &receiver) {
  FnDraft f = in;
  receiver = f.receiver;
  if (!f.body)
    return f;
  for (ParamDraft &p : f.params)
    if (p.kept && !p.type.empty() && p.type[0] == '&')
      p.type = withLifetime(p.type, f.member && classLifetime ? "a" : "static");
  if (f.result.empty() || f.result[0] != '&')
    return f;
  const bool self = f.receiver == "&self" || f.receiver == "&mut self";
  std::vector<ParamDraft *> refs, flowing;
  for (ParamDraft &p : f.params)
    if (p.type[0] == '&' && p.type.rfind("&'", 0) != 0) {
      refs.push_back(&p);
      if (p.flows)
        flowing.push_back(&p);
    }
  // Elided: the object's, or else every reference parameter's.
  if (flowing.empty()) {
    if (classLifetime && self && f.fromObjectsBorrows && !f.fromObject)
      f.result = withLifetime(f.result, "a"); // what the object borrows, not the object
    return f;
  }
  if (!self && flowing.size() == refs.size())
    return f;
  for (ParamDraft *p : flowing)
    p->type = withLifetime(p->type, "r");
  if (self && (f.fromObject || f.fromObjectsBorrows))
    receiver = "&'r " + f.receiver.substr(1);
  f.result = withLifetime(f.result, "r");
  f.generics = f.generics.empty() ? "<'r>" : "<'r, " + f.generics.substr(1);
  return f;
}

void writeFn(llvm::raw_ostream &os, const FnDraft &drafted, const std::string &indent,
             const std::map<std::string, std::string> &destroyers, const std::map<std::string, bool> &owned, bool mark,
             bool classLifetime = false) {
  std::string receiver;
  FnDraft f = fitBody(drafted, classLifetime, receiver);
  f.receiver = receiver;
  std::vector<std::string> types;
  for (const ParamDraft &p : f.params)
    types.push_back(p.type);
  if (mark)
    os << indent << "// new in this update\n";
  os << indent << "// " << llvm::sys::path::filename(f.file) << ":" << f.line << "\n";
  os << indent << safety(f, types) << signature(f, types, f.result) << "\n";
  std::vector<std::string> suggested = types;
  std::string result = f.result;
  suggest(f, destroyers, owned, suggested, result);
  if (suggested != types || result != f.result)
    os << indent << "// suggest: " << safety(f, suggested) << signature(f, suggested, result) << "\n";
}

// Entries in the order the headers declare them; a const overload before the non-const one its pattern shares
// a name with, as the first entry that fits is the one that applies.
template <typename T> std::vector<const T *> ordered(const std::map<std::string, T> &m) {
  std::vector<const T *> out;
  for (const auto &[k, v] : m)
    out.push_back(&v);
  std::stable_sort(out.begin(), out.end(),
                   [](const T *a, const T *b) { return std::tie(a->file, a->line) < std::tie(b->file, b->line); });
  return out;
}

std::vector<const FnDraft *> orderedFns(const std::map<std::string, FnDraft> &m) {
  std::vector<const FnDraft *> out = ordered(m);
  // A name's overloads together, where its first is declared; const ones first.
  std::map<std::string, size_t> firstOf;
  for (size_t i = 0; i < out.size(); ++i)
    firstOf.try_emplace(out[i]->name, i);
  std::stable_sort(out.begin(), out.end(), [&](const FnDraft *a, const FnDraft *b) {
    return std::make_tuple(firstOf[a->name], !a->isConst) < std::make_tuple(firstOf[b->name], !b->isConst);
  });
  return out;
}

} // namespace

bool sameBlock(const BlockKey &file, const BlockKey &drafted) {
  if (file.abi != drafted.abi || file.ns != drafted.ns)
    return false;
  const llvm::StringRef a = file.header, b = drafted.header;
  return a == b || a.ends_with("/" + b.str()) || b.ends_with("/" + a.str());
}

std::unique_ptr<ASTConsumer> Draft::consumer(CompilerInstance &ci) { return std::make_unique<Collector>(*this, ci); }

namespace {
// Destroying functions by the type they take, and the types some creation function hands out.
struct Pairs {
  std::map<std::string, std::string> destroyers;
  std::map<std::string, bool> owned;
  explicit Pairs(const std::map<std::string, FnDraft> &functions) {
    for (const auto &[id, f] : functions)
      if (f.params.size() == 1 && f.params[0].raw && !f.params[0].constPointee &&
          (destructionName(f.name) || f.params[0].released))
        destroyers.emplace(f.params[0].pointeeKey, f.name);
    for (const auto &[id, f] : functions)
      if (!f.resultKey.empty() && creationName(f.name) && destroyers.count(f.resultKey))
        owned[f.resultKey] = true;
  }
};

void writeItems(llvm::raw_ostream &os, const BlockDraft &b, const Pairs &pairs, bool mark, bool newOnly) {
  bool first = true;
  auto gap = [&] {
    if (!first)
      os << "\n";
    first = false;
  };
  for (const ClassDraft *c : ordered(b.classes)) {
    if (newOnly && c->existing)
      continue;
    gap();
    if (mark)
      os << "  // new in this update\n";
    os << "  // " << llvm::sys::path::filename(c->file) << ":" << c->line << "\n";
    const bool lifetime = llvm::any_of(c->members, [](const auto &m) { return keepsInObject(m.second); });
    std::string head = c->head;
    if (lifetime && llvm::StringRef(head).starts_with("class ")) {
      const size_t open = head.find('<');
      head = open == std::string::npos ? head + "<'a>" : head.insert(open + 1, "'a, ");
    }
    if (c->members.empty()) {
      os << "  " << head << ";\n";
    } else {
      os << "  " << head << " {\n";
      for (const FnDraft *f : orderedFns(c->members))
        writeFn(os, *f, "    ", pairs.destroyers, pairs.owned, false, lifetime);
      os << "  }\n";
    }
    if (!c->suggestion.empty())
      os << "  // suggest: " << c->suggestion << "\n";
  }
  for (const FnDraft *f : orderedFns(b.functions)) {
    gap();
    writeFn(os, *f, "  ", pairs.destroyers, pairs.owned, mark);
  }
}
} // namespace

std::string Draft::itemsText(const BlockDraft &b) const {
  std::string out;
  llvm::raw_string_ostream os(out);
  writeItems(os, b, Pairs(pairing_), options_.mark, true);
  return out;
}

std::string Draft::membersText(const ClassDraft &c) const {
  std::string out;
  llvm::raw_string_ostream os(out);
  const Pairs pairs(pairing_);
  // Members added to a reviewed class: a lifetime they need is the class's to declare, which the reviewer does.
  const bool lifetime = llvm::any_of(c.members, [](const auto &m) { return keepsInObject(m.second); });
  for (const FnDraft *f : orderedFns(c.members))
    writeFn(os, *f, "    ", pairs.destroyers, pairs.owned, options_.mark, lifetime);
  return out;
}

void Draft::write(llvm::raw_ostream &os) const {
  const Pairs pairs(pairing_);

  os << "// Drafted by `reloco-facts dump` for " << options_.selection << ".\n"
     << "// Until a person reviews an entry it is as strict as reloco-tidy is without it: a `// suggest:` line under\n"
     << "// an entry is what the declaration suggests, for that review to take or leave.\n";
  for (const auto &[key, b] : blocks_) {
    os << "\nunsafe extern \"" << key.abi << "\"";
    if (!key.ns.empty())
      os << " namespace " << key.ns;
    if (!key.header.empty())
      os << " in \"" << key.header << "\"";
    os << " {\n";
    writeItems(os, b, pairs, false, false);
    os << "}\n";
  }
}

} // namespace reloco::tidy::dump
