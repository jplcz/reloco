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
  // A member type the template computes from its arguments (unique_ptr's `pointer`, from the deleter or `T *`): the
  // caller already found it carries a borrow, so it may be the element.
  if (t->getAs<DependentNameType>())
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
  // Owned through a pointer: a shared owner's object, or the argument std.rfacts lists as `Box<T>` (unique_ptr).
  const std::optional<unsigned> boxed = kind == StdKind::shared ? 0U : FactDb::get().boxedParam(rd);
  for (unsigned i = 0; i < args.size(); ++i) {
    const QualType a = args[i].getCanonicalType();
    if (boxed && i == *boxed) {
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

namespace {

// The first reference in a result type, `Option<&T>` included.
const facts::Type *resultRef(const facts::Type *t) {
  for (int hops = 0; t && hops < 8; ++hops) {
    if (t->kind == facts::Type::Kind::ref)
      return t;
    if (t->kind != facts::Type::Kind::path || t->path != "Option" || t->args.empty())
      return nullptr;
    t = t->args.front().type.get();
  }
  return nullptr;
}

// How an entry's result relates to the object, by Rust's rules; nullopt where the entry does not say.
std::optional<Facts::ResultFrom> resultOfEntry(const facts::Fn &f) {
  using RF = Facts::ResultFrom;
  if (f.borrows)
    switch (f.borrows->kind) {
    case facts::Borrows::Kind::selfsBorrows:
      return RF::objectsBorrows; // `-> borrows *self`
    case facts::Borrows::Kind::self:
      return RF::object; // `-> borrows self`
    case facts::Borrows::Kind::param:
      return RF::nothing; // an argument, not the object
    }
  const facts::Type *r = resultRef(f.result.get());
  std::string lifetime;
  if (r) {
    if (const facts::Type *in = r->inner.get(); in && in->kind == facts::Type::Kind::path && in->path == "Self")
      return RF::object; // `-> &mut Self`
    lifetime = r->lifetime;
  } else if (const facts::Type *t = f.result.get(); t && t->kind == facts::Type::Kind::path) {
    // A class that borrows, by its lifetime argument: `-> guard<'_>` from `&mut self` borrows the object.
    const auto lt = llvm::find_if(t->args, [](const facts::TypeArg &a) { return !a.lifetime.empty(); });
    if (lt == t->args.end())
      return std::nullopt; // a value: what it carries is the kind's to say
    lifetime = lt->lifetime;
  } else {
    return std::nullopt;
  }
  const facts::Param *self = f.params && !f.params->empty() && f.params->front().kind != facts::Param::Kind::named &&
                                     f.params->front().kind != facts::Param::Kind::rest
                                 ? &f.params->front()
                                 : nullptr;
  const bool selfRef = self && self->kind != facts::Param::Kind::self;
  if (lifetime.empty() || lifetime == "_") // elided: the object's, from `&self` or `&mut self`
    return selfRef ? std::optional<RF>(RF::object) : std::nullopt;
  if (lifetime == "static")
    return RF::nothing;
  if (selfRef && self->lifetime == lifetime)
    return RF::object; // `fn get<'b>(&'b self) -> &'b T`
  if (llvm::is_contained(f.generics, "'" + lifetime))
    return RF::nothing;      // the function's own lifetime, which only its parameters have
  return RF::objectsBorrows; // the class's: what the object borrows (`fn get(&self) -> &'a T` of `holder<'a>`)
}

} // namespace

std::optional<Facts::ResultFrom> Facts::stdMemberResult(const CXXMethodDecl *md) {
  const StdKind kind = stdKind(md->getParent());
  const QualType ret = md->getReturnType().getCanonicalType();
  if (kind == StdKind::none) {
    // What a rule states (an entry of a third-party class, std.rfacts' iterator `*`, `->`, `[]`); otherwise the
    // body says.
    const FnEntry *e = asideFrom(md) ? nullptr : FactDb::get().resultRule(md);
    const std::optional<ResultFrom> stated = e ? resultOfEntry(*e->entry) : std::nullopt;
    if (!stated)
      return std::nullopt;
    return carrier(ret) ? *stated : ResultFrom::nothing;
  }
  if (!carrier(ret))
    return ResultFrom::nothing;
  // A result the rule states: the object itself (`-> &T` from `&self`, `-> &mut Self`), what it borrows
  // (`-> borrows *self`), or nothing (`-> &'static T`).
  if (const FnEntry *e = FactDb::get().resultRule(md))
    if (const std::optional<ResultFrom> stated = resultOfEntry(*e->entry))
      return *stated;
  // Every member of a std-kind class has a result rule (std.rfacts: by its result's shape, last in each kind); a
  // class whose kinds state none keeps what it borrows only.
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
  if (!llvm::isa<CXXMethodDecl>(fd) && !asideFrom(fd) && FactDb::get().sharedParam(fd, i))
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
  const auto found = md->getParent()->lookup(&md->getASTContext().Idents.get("value_type"));
  const auto *alias = found.empty() ? nullptr : llvm::dyn_cast<TypedefNameDecl>(found.front());
  return buildKeepsArgument(md, alias ? alias->getUnderlyingType()->getAsCXXRecordDecl() : nullptr, i);
}

bool Facts::buildKeepsArgument(const FunctionDecl *md, const CXXRecordDecl *element, unsigned i) {
  const FunctionDecl *pattern = md->getTemplateInstantiationPattern();
  if (!pattern || !element || !element->hasDefinition())
    return false;
  unsigned first = 0; // where the arguments forwarded to the element's constructor begin
  while (first < pattern->getNumParams() && !pattern->getParamDecl(first)->isParameterPack())
    ++first;
  if (first == pattern->getNumParams() || i < first)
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
    // Through a conversion of the argument's class to the parameter's (`string` to `string_view`): what the
    // conversion returns borrows the argument when it is the object's.
    auto convertsBorrowing = [&](QualType param, QualType arg) {
      const auto *ar = bare(arg)->getAsCXXRecordDecl();
      if (!ar || !ar->hasDefinition())
        return false;
      for (const NamedDecl *d : ar->getVisibleConversionFunctions()) {
        const auto *cv = llvm::dyn_cast<CXXConversionDecl>(d->getUnderlyingDecl());
        if (cv && bare(cv->getConversionType()) == bare(param) &&
            (static_cast<int>(memberResult(cv)) & static_cast<int>(ResultFrom::object)))
          return true;
      }
      return false;
    };
    bool matches = true;
    bool converted = false; // the argument at i reaches the constructor through a borrowing conversion
    for (unsigned k = 0; k < n && matches; ++k) {
      const QualType param = c->getParamDecl(k)->getType(), arg = md->getParamDecl(first + k)->getType();
      if (binds(param, arg))
        continue;
      matches = arg->isLValueReferenceType() && convertsBorrowing(param, arg);
      converted |= matches && k == i - first;
    }
    if (!matches)
      continue;
    // Converted: the element holds the conversion's result, which borrows the argument, when the constructor keeps
    // that parameter (a view's copy constructor does: it is the view).
    if (converted && (storesParam(c, i - first, false) || storesParam(c, i - first, true) ||
                      (c->isCopyOrMoveConstructor() && carrier(getRecordType(element)))))
      return true;
    // By value, the argument is moved or copied into the element: only what it borrows flows, which the
    // non-`itself` question covers. By reference, the constructor may keep the argument itself.
    if (c->getParamDecl(i - first)->getType()->isReferenceType() && storesParam(c, i - first, true))
      return true;
  }
  // The element is the argument's conversion itself (`string_view` from a `string`, with no constructor taking one).
  if (n == 1 && md->getParamDecl(first)->getType()->isLValueReferenceType() && i == first) {
    const auto *ar = bare(md->getParamDecl(first)->getType())->getAsCXXRecordDecl();
    if (ar && ar->hasDefinition())
      for (const NamedDecl *d : ar->getVisibleConversionFunctions())
        if (const auto *cv = llvm::dyn_cast<CXXConversionDecl>(d->getUnderlyingDecl());
            cv && bare(cv->getConversionType()) == bare(getRecordType(element)) &&
            (static_cast<int>(memberResult(cv)) & static_cast<int>(ResultFrom::object)))
          return true;
  }
  return false;
}

std::optional<bool> Facts::stdParamFlows(const FunctionDecl *fd, unsigned i, bool itself) {
  if (const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd); md && stdKind(md->getParent()) != StdKind::none)
    return false; // what a member returns comes from its object (memberResult), not from its arguments
  if (llvm::isa<CXXMethodDecl>(fd) || asideFrom(fd))
    return std::nullopt;
  // Built in place (`make_unique<T>(args)` builds T(args)): the element may keep an argument itself.
  if (itself && FactDb::get().modified(fd, "builds"))
    if (const TemplateArgumentList *ta = fd->getTemplateSpecializationArgs();
        ta && ta->size() > 0 && (*ta)[0].getKind() == TemplateArgument::Type &&
        buildKeepsArgument(fd, (*ta)[0].getAsType()->getAsCXXRecordDecl(), i))
      return true;
  return FactDb::get().resultFlows(fd, i, itself); // std.rfacts: the free functions whose result is stated
}

} // namespace reloco::tidy
