// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// The standard library's facts, stated instead of derived. Which kind each standard class is (owner, co-owner,
// view, writer, type-erased) is stated in facts/std.rfacts, with what each kind means; this file answers the
// per-member questions for those kinds. Its remaining name lists move into std.rfacts as the facts language grows
// to state them (docs/reloco-tidy-facts.md, "What stays in C++").
//
// A few free functions: std::ref and its kind borrow their argument; make_unique and its kind copy it in.
// Everything else in namespace std is derived from its body, as user code is.

#include "Facts.h"

#include "FactDb.h"

#include "clang/AST/ASTContext.h"
#include "clang/AST/DeclTemplate.h"

#include "llvm/ADT/StringSwitch.h"

using namespace clang;

namespace reloco::tidy {

namespace {


std::string nameOf(const NamedDecl *d) { return d->getNameAsString(); }

// The type arguments of a class template specialization (packs expanded).
void typeArgs(const CXXRecordDecl *rd, llvm::SmallVectorImpl<QualType> &out) {
  const auto *spec = llvm::dyn_cast<ClassTemplateSpecializationDecl>(rd);
  if (!spec)
    return;
  for (const TemplateArgument &a : spec->getTemplateArgs().asArray()) {
    if (a.getKind() == TemplateArgument::Type)
      out.push_back(a.getAsType());
    else if (a.getKind() == TemplateArgument::Pack)
      for (const TemplateArgument &p : a.pack_elements())
        if (p.getKind() == TemplateArgument::Type)
          out.push_back(p.getAsType());
  }
}

const CXXRecordDecl *templateRecord(QualType t) {
  if (const CXXRecordDecl *rd = t->getAsCXXRecordDecl())
    return rd;
  if (const auto *ts = t->getAs<TemplateSpecializationType>())
    if (const TemplateDecl *td = ts->getTemplateName().getAsTemplateDecl())
      return llvm::dyn_cast_or_null<CXXRecordDecl>(td->getTemplatedDecl());
  return nullptr;
}

// Parameter `i` takes an element (or a value built into one), a whole container of the same family, an
// allocator, or anything a template deduces (emplace's arguments, an iterator range): what it carries may be
// stored. A position (`const_iterator pos`) or a count is not.
bool takesElement(const FunctionDecl *fd, unsigned i) {
  const FunctionDecl *pattern = fd->getTemplateInstantiationPattern();
  if (!pattern)
    pattern = fd;
  if (i >= pattern->getNumParams() || pattern->getParamDecl(i)->isParameterPack())
    return true;
  QualType t = pattern->getParamDecl(i)->getType().getNonReferenceType();
  if (t->isPointerType())
    t = t->getPointeeType(); // `const CharT *s`, `element_type *p`
  if (t->getAs<TemplateTypeParmType>() || t->getAs<PackExpansionType>())
    return true;
  if (const CXXRecordDecl *rd = templateRecord(t))
    return Facts::stdKind(rd) != Facts::StdKind::none;
  return false;
}

} // namespace

// Whether what a std container holds may borrow: false only for one with an allocator argument and no other type
// argument that carries a borrow (a `pmr::string`), whose borrow is its allocator's.
bool Facts::elementsBorrow(const CXXRecordDecl *rd) {
  const auto *cs = llvm::dyn_cast_or_null<ClassTemplateSpecializationDecl>(rd);
  if (!cs)
    return true;
  const std::optional<unsigned> alloc = FactDb::get().allocatorParam(rd); // std.rfacts: `alloc = A`
  const llvm::ArrayRef<TemplateArgument> args = cs->getTemplateArgs().asArray();
  for (unsigned i = 0; i < args.size(); ++i)
    if (args[i].getKind() == TemplateArgument::Type && (!alloc || i != *alloc) && carrier(args[i].getAsType()))
      return true;
  return !alloc || *alloc >= args.size();
}

// The allocator type argument of a container (std.rfacts: `alloc = A`), or null.
static QualType allocatorType(const CXXRecordDecl *rd) {
  const auto *cs = llvm::dyn_cast_or_null<ClassTemplateSpecializationDecl>(rd);
  const std::optional<unsigned> alloc = cs ? FactDb::get().allocatorParam(rd) : std::nullopt;
  if (!alloc || *alloc >= cs->getTemplateArgs().size() ||
      cs->getTemplateArgs()[*alloc].getKind() != TemplateArgument::Type)
    return {};
  return cs->getTemplateArgs()[*alloc].getAsType().getCanonicalType();
}

// The kind std.rfacts gives the class.
Facts::StdKind Facts::stdKind(const CXXRecordDecl *rd) {
  if (!rd || !rd->getIdentifier())
    return StdKind::none;
  return llvm::StringSwitch<StdKind>(FactDb::get().kindOf(rd))
      .Case("owner", StdKind::owner)
      .Case("shared", StdKind::shared)
      .Case("view", StdKind::view)
      .Case("writer", StdKind::writer)
      .Case("erased", StdKind::erased)
      .Default(StdKind::none);
}

QualType Facts::getRecordType(const CXXRecordDecl *rd) { return rd->getASTContext().getCanonicalTagType(rd); }

std::optional<bool> Facts::stdCarrier(const CXXRecordDecl *rd) {
  const StdKind kind = stdKind(rd);
  switch (kind) {
  case StdKind::none:
    return std::nullopt;
  case StdKind::view:
  case StdKind::writer:
  case StdKind::erased:
    return true; // a view or a writer borrows; a type-erased callable may hold anything
  case StdKind::owner:
  case StdKind::shared:
    break;
  }
  llvm::SmallVector<QualType, 4> args;
  typeArgs(rd, args);
  const bool pointerOwner = kind == StdKind::shared || rd->getName() == "unique_ptr";
  for (unsigned i = 0; i < args.size(); ++i) {
    const QualType a = args[i].getCanonicalType();
    if (pointerOwner && i == 0) {
      if (ownedCarrier(rd->getASTContext().getPointerType(a)))
        return true;
      continue;
    }
    if (carrier(a))
      return true;
  }
  return false;
}

std::optional<bool> Facts::stdDropUses(const CXXRecordDecl *rd) {
  const StdKind kind = stdKind(rd);
  switch (kind) {
  case StdKind::none:
    return std::nullopt;
  case StdKind::view:
    return false; // a view's destruction touches nothing
  case StdKind::writer: // std.rfacts: a synchronized stream hands what it holds to the wrapped one when destroyed
    return FactDb::get().hasTrait(rd, "drop_uses");
  case StdKind::erased:
    return carrier(getRecordType(rd)); // a type-erased callable destroys what it may hold, unknown here
  case StdKind::owner:
  case StdKind::shared:
    break;
  }
  llvm::SmallVector<QualType, 4> args;
  typeArgs(rd, args);
  for (QualType a : args)
    if (dropUses(a.getCanonicalType()))
      return true;
  // An allocator the owner returns its memory to: using it uses what it borrows (a pmr resource).
  const QualType alloc = allocatorType(rd);
  return !alloc.isNull() && carrier(alloc);
}

std::optional<Facts::ResultFrom> Facts::stdMemberResult(const CXXMethodDecl *md) {
  const StdKind kind = stdKind(md->getParent());
  if (kind == StdKind::none) {
    // A rule that states the result borrows what the object borrows (std.rfacts: an iterator's `*`, `->`, `[]`).
    const FnEntry *e = FactDb::get().resultRule(md);
    if (!e || !e->entry->borrows || e->entry->borrows->kind != facts::Borrows::Kind::selfsBorrows)
      return std::nullopt;
    return carrier(md->getReturnType().getCanonicalType()) ? ResultFrom::objectsBorrows : ResultFrom::nothing;
  }
  const QualType ret = md->getReturnType().getCanonicalType();
  if (!carrier(ret))
    return ResultFrom::nothing;
  // A result std.rfacts states: the object itself (`-> &mut Self`), or what it borrows (`-> borrows *self`).
  if (const FnEntry *e = FactDb::get().resultRule(md)) {
    const facts::Fn &f = *e->entry;
    if (f.borrows && f.borrows->kind == facts::Borrows::Kind::selfsBorrows)
      return ResultFrom::objectsBorrows;
    if (f.borrows && f.borrows->kind == facts::Borrows::Kind::self)
      return ResultFrom::object;
    const facts::Type *t = f.result.get();
    if (t && t->kind == facts::Type::Kind::ref)
      t = t->inner.get();
    if (t && t->kind == facts::Type::Kind::path && t->path == "Self")
      return ResultFrom::object;
  }
  if (kind == StdKind::view)
    return ResultFrom::objectsBorrows;
  if (kind == StdKind::writer) // `*it`, `++it`, `os << x` give the object; rdbuf(), span() what it writes
    return ret->isReferenceType() ? ResultFrom::object : ResultFrom::objectsBorrows;
  if (ret->isReferenceType() || ret->isPointerType())
    return ResultFrom::object;
  if (const CXXRecordDecl *rd = ret->getAsCXXRecordDecl()) {
    const StdKind rk = stdKind(rd);
    if (rk == StdKind::owner || rk == StdKind::shared || rk == StdKind::erased)
      return ResultFrom::objectsBorrows; // a copy: substr, lock
    llvm::SmallVector<QualType, 4> args;
    typeArgs(md->getParent(), args);
    for (QualType a : args)
      if (a.getCanonicalType().getUnqualifiedType() == ret.getUnqualifiedType())
        return ResultFrom::objectsBorrows; // an element by value: value_or, a popped element
    return ResultFrom::object;             // an iterator or a view into the owner
  }
  return ResultFrom::objectsBorrows;
}

std::optional<bool> Facts::stdWritesObject(const CXXMethodDecl *md) {
  const StdKind kind = stdKind(md->getParent());
  if (kind == StdKind::none)
    return std::nullopt;
  if (md->isStatic())
    return false;
  if (llvm::isa<CXXDestructorDecl>(md))
    return true;
  if (md->isConst())
    return false;
  // The receiver of the kind rule that applies (std.rfacts): an owner's accessor and a view's non-const members other
  // than its reassignments take `&self`; anything else changes the object.
  if (const FnEntry *e = FactDb::get().receiverRule(md))
    return e->entry->params->front().kind != facts::Param::Kind::selfRef;
  return true;
}

std::optional<bool> Facts::stdWritesParam(const FunctionDecl *fd, unsigned i) {
  // Functions that hand their argument on as a pointer or reference (std.rfacts: `x: &_`): they change nothing; a
  // write through their result is a write where it happens.
  if (!llvm::isa<CXXMethodDecl>(fd) && FactDb::get().sharedParam(fd, i))
    return false;
  const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd);
  const StdKind kind = md ? stdKind(md->getParent()) : StdKind::none;
  if (kind == StdKind::none)
    return std::nullopt;
  if (kind == StdKind::view)
    return false; // a view is built from what it borrows, and never changes it
  if (kind == StdKind::writer) {
    // It writes what it is built from (exclusive from then on), and a member writes what it is given to fill
    // (`is >> x`); a value, a view or what a const reference names is only read.
    const QualType pt = fd->getParamDecl(i)->getType();
    return (pt->isLValueReferenceType() || pt->isPointerType()) && !pt->getPointeeType().isConstQualified();
  }
  // A forwarding reference (emplace's arguments) does what the constructor it reaches does: derived. A container
  // of the same family is spliced, swapped or merged.
  const FunctionDecl *pattern = fd->getTemplateInstantiationPattern();
  if (pattern && i < pattern->getNumParams() && !pattern->getParamDecl(i)->isParameterPack()) {
    const QualType pt = pattern->getParamDecl(i)->getType();
    if (pt->isRValueReferenceType() && pt.getNonReferenceType()->getAs<TemplateTypeParmType>())
      return std::nullopt; // forwarded: what the constructor it reaches does
  } else if (pattern) {
    return std::nullopt;
  }
  return true;
}

std::optional<bool> Facts::stdStoresParam(const FunctionDecl *fd, unsigned i, bool itself) {
  const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd);
  const StdKind kind = md ? stdKind(md->getParent()) : StdKind::none;
  if (kind == StdKind::none)
    return std::nullopt;
  const QualType pt = fd->getParamDecl(i)->getType();
  if (md->isStatic() || !carrier(pt))
    return false;
  const bool ctor = llvm::isa<CXXConstructorDecl>(md);
  if (kind == StdKind::view || kind == StdKind::writer) {
    // A writer also keeps what its setters are given (std.rfacts: a stream's buffer and tied stream, a span
    // buffer's memory).
    const FnEntry *e = kind == StdKind::writer ? FactDb::get().paramsRule(md) : nullptr;
    const bool setter = e && FactDb::keepsParam(*e->entry, i);
    if (!ctor && !setter && nameOf(md) != "operator=")
      return false;
    if (!itself)
      return true;
    // Built from a container or an array it borrows; a view or pointer argument is copied.
    if ((!ctor && !setter) || !pt->isLValueReferenceType())
      return false;
    const CXXRecordDecl *rd = pt.getNonReferenceType()->getAsCXXRecordDecl();
    return !rd || stdKind(rd) != StdKind::view;
  }
  if (itself) // owners copy or move what they are given into memory they own, except what builds an element in place
    return emplaceKeepsArgument(md, i);
  if (!carrier(getRecordType(md->getParent())))
    return false; // elements that borrow nothing
  if (!ctor && !*stdWritesObject(md))
    return false;
  if (kind == StdKind::owner && !elementsBorrow(md->getParent())) {
    // It borrows only through its allocator (a `pmr::string`): only an allocator, or a whole container that brings
    // its own, can bring a borrow in; text or elements are copied into memory it owns.
    const CXXRecordDecl *rd = pt.getNonReferenceType()->getAsCXXRecordDecl();
    if (!rd)
      return false;
    if (const QualType alloc = allocatorType(md->getParent());
        !alloc.isNull() &&
        pt.getNonReferenceType().getCanonicalType().getUnqualifiedType() == alloc.getUnqualifiedType())
      return true;
    const auto *ps = llvm::dyn_cast<ClassTemplateSpecializationDecl>(rd);
    const auto *os = llvm::dyn_cast<ClassTemplateSpecializationDecl>(md->getParent());
    return ps && os &&
           ps->getSpecializedTemplate()->getCanonicalDecl() == os->getSpecializedTemplate()->getCanonicalDecl();
  }
  return takesElement(fd, i);
}

bool Facts::emplaceKeepsArgument(const CXXMethodDecl *md, unsigned i) {
  if (!FactDb::get().modified(md, "builds")) // std.rfacts: `builds T(args)`
    return false;
  const FunctionDecl *pattern = md->getTemplateInstantiationPattern();
  if (!pattern)
    return false;
  unsigned first = 0; // where the arguments forwarded to the element's constructor begin
  while (first < pattern->getNumParams() && !pattern->getParamDecl(first)->isParameterPack())
    ++first;
  if (first == pattern->getNumParams() || i < first)
    return false;
  const auto found = md->getParent()->lookup(&md->getASTContext().Idents.get("value_type"));
  const auto *alias = found.empty() ? nullptr : llvm::dyn_cast<TypedefNameDecl>(found.front());
  const CXXRecordDecl *element = alias ? alias->getUnderlyingType()->getAsCXXRecordDecl() : nullptr;
  if (!element || !element->hasDefinition())
    return false;
  const unsigned n = md->getNumParams() - first;
  auto bare = [](QualType t) { return t.getNonReferenceType().getCanonicalType().getUnqualifiedType(); };
  // The constructors the forwarded arguments may pick: same arity, same parameter types up to references and cv.
  for (const CXXConstructorDecl *c : element->getDefinition()->ctors()) {
    if (c->getNumParams() != n || c->isDeleted())
      continue;
    // A reference parameter also binds an argument of a class derived from its own, with no temporary
    // (`ostream_iterator(ostream &)` from an `ostringstream`): the constructor sees the argument itself.
    auto binds = [&](QualType param, QualType arg) {
      if (bare(param) == bare(arg))
        return true;
      const CXXRecordDecl *pr = bare(param)->getAsCXXRecordDecl();
      const CXXRecordDecl *ar = bare(arg)->getAsCXXRecordDecl();
      return param->isReferenceType() && pr && ar && ar->hasDefinition() && ar->isDerivedFrom(pr);
    };
    bool matches = true;
    for (unsigned k = 0; k < n && matches; ++k)
      matches = binds(c->getParamDecl(k)->getType(), md->getParamDecl(first + k)->getType());
    // By value, the argument is moved or copied into the element: only what it borrows flows, which the
    // non-`itself` question covers. By reference, the constructor may keep the argument itself.
    if (matches && c->getParamDecl(i - first)->getType()->isReferenceType() && storesParam(c, i - first, true))
      return true;
  }
  return false;
}

std::optional<bool> Facts::stdParamFlows(const FunctionDecl *fd, unsigned i, bool itself) {
  if (const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd); md && stdKind(md->getParent()) != StdKind::none)
    return false; // what a member returns comes from its object (memberResult), not from its arguments
  if (llvm::isa<CXXMethodDecl>(fd))
    return std::nullopt;
  return FactDb::get().resultFlows(fd, i, itself); // std.rfacts: the free functions whose result is stated
}

} // namespace reloco::tidy
