// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "BodyFacts.h"

#include "FactDb.h"

#include "clang/AST/DeclCXX.h"
#include "clang/Basic/SourceManager.h"

#include "llvm/Support/Path.h"

using namespace clang;

namespace reloco::tidy {

std::optional<BodyFacts> deriveBody(const FunctionDecl *fd) {
  // A fresh analysis: what it caches about other functions must not have seen this one's entry set aside.
  Facts facts;
  facts.setAside = fd;
  return deriveBody(facts, fd);
}

std::optional<BodyFacts> deriveBody(Facts &facts, const FunctionDecl *fd) {
  const FunctionDecl *def = fd->getDefinition();
  if (!def || !def->hasBody() || def->isDependentContext() || def->isImplicit())
    return std::nullopt;
  BodyFacts b;
  b.body = def;
  const unsigned n = def->getNumParams();
  b.flows.assign(n, false);
  b.kept.assign(n, false);
  b.keptStatic.assign(n, false);
  b.written.assign(n, false);
  const auto *md = llvm::dyn_cast<CXXMethodDecl>(def);
  const bool ctor = llvm::isa<CXXConstructorDecl>(def);
  const QualType ret = def->getReturnType();
  const bool carries = !ctor && !ret->isVoidType() && facts.carrier(ret.getCanonicalType());
  for (unsigned i = 0; i < n; ++i) {
    b.written[i] = facts.writesParam(def, i);
    b.keptStatic[i] = facts.paramReachesStatic(def, i);
    // A constructor's "result" is the object it builds: what flows there is kept in it.
    if (ctor) {
      b.kept[i] = facts.paramFlows(def, i);
    } else {
      // The argument itself (a reference parameter's referent), or what it carries.
      b.flows[i] = carries && (facts.paramFlows(def, i, /*itself=*/true) || facts.paramFlows(def, i));
      b.kept[i] = facts.storesParam(def, i) || b.keptStatic[i];
      for (unsigned j = 0; j < n && !b.kept[i]; ++j)
        b.kept[i] = j != i && facts.storesParamInto(def, i, j);
    }
  }
  if (md && !md->isStatic() && !ctor) {
    if (carries) {
      const int r = static_cast<int>(facts.memberResult(md));
      b.fromObject = r & static_cast<int>(Facts::ResultFrom::object);
      b.fromObjectsBorrows = r & static_cast<int>(Facts::ResultFrom::objectsBorrows);
    }
    b.writesObject = !md->isConst() && facts.writesObject(md);
  }
  return b;
}

namespace {

// The first reference in a type, `Option<&'a T>` included.
const facts::Type *firstRef(const facts::Type *t) {
  if (!t)
    return nullptr;
  if (t->kind == facts::Type::Kind::ref)
    return t;
  for (const facts::TypeArg &a : t->args)
    if (const facts::Type *r = firstRef(a.type.get()))
      return r;
  return nullptr;
}

std::string where(const FunctionDecl *def) {
  const SourceManager &sm = def->getASTContext().getSourceManager();
  const PresumedLoc p = sm.getPresumedLoc(sm.getExpansionLoc(def->getLocation()));
  return p.isInvalid() ? std::string()
                       : " (its body at " + llvm::sys::path::filename(p.getFilename()).str() + ":" +
                             std::to_string(p.getLine()) + ")";
}

} // namespace

void contradictions(const facts::Fn &f, const FunctionDecl *fd,
                    llvm::function_ref<void(facts::Pos, const std::string &)> report) {
  if (!f.params)
    return;
  const std::optional<BodyFacts> b = deriveBody(fd);
  if (!b)
    return;
  const std::string at = where(b->body);
  std::vector<const facts::Param *> ps;
  const facts::Param *self = nullptr;
  for (const facts::Param &p : *f.params) {
    if (p.kind == facts::Param::Kind::named)
      ps.push_back(&p);
    else if (p.kind != facts::Param::Kind::rest)
      self = &p;
  }

  // The result: what the entry lets it borrow, against what the body returns.
  const facts::Type *result = f.result.get();
  if (!(result && result->kind == facts::Type::Kind::infer)) {
    std::vector<bool> declared(ps.size(), false);
    bool object = false, objectsBorrows = false;
    if (f.borrows) {
      switch (f.borrows->kind) {
      case facts::Borrows::Kind::self:
        object = true;
        break;
      case facts::Borrows::Kind::selfsBorrows:
        objectsBorrows = true;
        break;
      case facts::Borrows::Kind::param:
        for (size_t i = 0; i < ps.size(); ++i)
          declared[i] = ps[i]->name == f.borrows->param;
        break;
      }
    } else if (const facts::Type *r = firstRef(result); r && !r->lifetime.empty()) {
      // A named lifetime: the parameters and the object that have it; one the function does not declare is the
      // class's, which the object's borrows have (`fn get(&self) -> &'a T` for `holder<'a>`).
      const std::string lt = r->lifetime;
      if (lt != "static") {
        for (size_t i = 0; i < ps.size(); ++i)
          if (const facts::Type *pr = firstRef(ps[i]->type.get()))
            declared[i] = pr->lifetime == lt;
        object = self && self->lifetime == lt;
        objectsBorrows = !llvm::is_contained(f.generics, "'" + lt);
      }
    } else {
      // Elided: the object's, or else every parameter that may carry a borrow (Rust's single input lifetime).
      if (self && self->kind != facts::Param::Kind::self)
        object = true;
      else
        for (size_t i = 0; i < ps.size(); ++i) {
          const facts::Type *t = ps[i]->type.get();
          declared[i] = t && (t->kind == facts::Type::Kind::infer || firstRef(t) || t->kind == facts::Type::Kind::path);
        }
    }
    if ((b->fromObject && !object) || (b->fromObjectsBorrows && !object && !objectsBorrows))
      report(f.pos, std::string("the body returns a borrow of ") +
                        (b->fromObject ? "the object" : "what the object borrows") +
                        ", which the entry does not declare" + at);
    for (size_t i = 0; i < ps.size() && i < b->flows.size(); ++i)
      if (b->flows[i] && !declared[i])
        report(ps[i]->pos, "the body returns a borrow of `" + ps[i]->name + "`, which the entry does not declare" + at);
  }

  for (size_t i = 0; i < ps.size() && i < b->kept.size(); ++i) {
    const facts::Type *t = ps[i]->type.get();
    if (!t || t->kind != facts::Type::Kind::ref)
      continue; // a value is the callee's to keep; a raw pointer keeps no borrow it must declare
    if (b->kept[i] && !FactDb::keepsParam(f, static_cast<unsigned>(i)) && t->lifetime != "static")
      report(ps[i]->pos, "the body keeps `" + ps[i]->name +
                             "` past the call, for no lifetime the entry gives it (`&'a`, the class's)" + at);
    else if (b->keptStatic[i] && t->lifetime != "static")
      report(ps[i]->pos, "the body keeps `" + ps[i]->name + "` in a static: it is `&'static`" + at);
    if (!t->mut && b->written[i])
      report(ps[i]->pos, "the entry says `&` for `" + ps[i]->name + "`, but the body writes through it" + at);
  }
  if (self && self->kind == facts::Param::Kind::selfRef && b->writesObject)
    report(self->pos, "the entry says `&self`, but the body changes the object" + at);
}

} // namespace reloco::tidy
