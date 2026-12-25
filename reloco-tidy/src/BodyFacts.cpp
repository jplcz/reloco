// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "BodyFacts.h"

#include "FactDb.h"

#include "clang/AST/DeclCXX.h"
#include "clang/AST/ExprCXX.h"
#include "clang/AST/ParentMap.h"
#include "clang/AST/RecursiveASTVisitor.h"
#include "clang/Basic/SourceManager.h"

#include "llvm/Support/Path.h"

using namespace clang;

namespace reloco::tidy {

namespace {

const Expr *bare(const Expr *e) { return e ? e->IgnoreParenImpCasts() : nullptr; }

// Each use of one parameter in a body, by what it does there. Anything this does not recognise is `other`, which
// rules both suggestions out: they are offered only where every use is understood.
struct ParamUses : RecursiveASTVisitor<ParamUses> {
  const ParmVarDecl *param = nullptr;
  ParentMap *parents = nullptr;
  bool pointer = false;
  unsigned writes = 0, tests = 0, derefs = 0, other = 0;
  bool firstIsTest = false;
  bool firstIsRead = false; // the first use reads what the pointer points to (`*p`, `p->x`, not assigned)
  unsigned seen = 0;

  // The expression the use is part of, past parentheses and implicit casts.
  const Stmt *up(const Stmt *s) const {
    const Stmt *p = parents->getParent(s);
    while (p && (llvm::isa<ParenExpr>(p) || llvm::isa<ImplicitCastExpr>(p)))
      p = parents->getParent(p);
    return p;
  }
  // The expression names the parameter somewhere in it.
  bool mentions(const Stmt *s) const {
    if (const auto *d = llvm::dyn_cast_or_null<DeclRefExpr>(s); d && d->getDecl() == param)
      return true;
    for (const Stmt *c : s ? s->children() : Stmt::const_child_range(nullptr, nullptr))
      if (c && mentions(c))
        return true;
    return false;
  }
  // `*p = e` / `p->x = e` reading the parameter in `e`: the right side runs first (C++17), so it is read first.
  bool readsInValue(const Stmt *assign) const {
    if (const auto *b = llvm::dyn_cast_or_null<BinaryOperator>(assign))
      return mentions(b->getRHS());
    if (const auto *c = llvm::dyn_cast_or_null<CXXOperatorCallExpr>(assign); c && c->getNumArgs() == 2)
      return mentions(c->getArg(1));
    return false;
  }
  static bool assignedTo(const Stmt *p, const Stmt *child) {
    if (const auto *b = llvm::dyn_cast_or_null<BinaryOperator>(p))
      return b->getOpcode() == BO_Assign && bare(b->getLHS()) == child;
    if (const auto *c = llvm::dyn_cast_or_null<CXXOperatorCallExpr>(p))
      return c->getOperator() == OO_Equal && c->getNumArgs() == 2 && bare(c->getArg(0)) == child;
    return false;
  }
  // A null test: `p`, `!p` as a condition, `p == nullptr`, `p != 0`.
  bool nullTest(const Stmt *p, const Expr *use) const {
    if (!p)
      return false;
    if (const auto *u = llvm::dyn_cast<UnaryOperator>(p); u && u->getOpcode() == UO_LNot)
      return true;
    if (const auto *b = llvm::dyn_cast<BinaryOperator>(p); b && b->isEqualityOp()) {
      const Expr *other = bare(b->getLHS()) == use ? b->getRHS() : b->getLHS();
      return other->isNullPointerConstant(param->getASTContext(), Expr::NPC_ValueDependentIsNotNull);
    }
    if (const auto *b = llvm::dyn_cast<BinaryOperator>(p); b && b->isLogicalOp())
      return true;
    if (const auto *i = llvm::dyn_cast<IfStmt>(p))
      return bare(i->getCond()) == use;
    if (const auto *c = llvm::dyn_cast<ConditionalOperator>(p))
      return bare(c->getCond()) == use;
    if (const auto *w = llvm::dyn_cast<WhileStmt>(p))
      return bare(w->getCond()) == use;
    return false;
  }
  bool VisitDeclRefExpr(DeclRefExpr *e) {
    if (e->getDecl() != param)
      return true;
    const Stmt *p = up(e);
    const bool first = seen++ == 0;
    if (!pointer) { // a reference: only `out = v`
      if (assignedTo(p, e))
        ++writes;
      else
        ++other;
      return true;
    }
    if (nullTest(p, e)) {
      ++tests;
      firstIsTest = firstIsTest || first;
      return true;
    }
    if (const auto *u = llvm::dyn_cast_or_null<UnaryOperator>(p); u && u->getOpcode() == UO_Deref) {
      if (assignedTo(up(u), u)) {
        ++writes; // `*p = v`
        firstIsRead = firstIsRead || (first && readsInValue(up(u)));
      } else {
        ++derefs;
        firstIsRead = firstIsRead || first;
      }
      return true;
    }
    if (const auto *m = llvm::dyn_cast_or_null<MemberExpr>(p); m && m->isArrow()) {
      ++derefs; // `p->x`: a use of what it points to, never a whole write
      firstIsRead = firstIsRead || (first && (!assignedTo(up(m), m) || readsInValue(up(m))));
      return true;
    }
    ++other;
    return true;
  }
};

// `&field` of the object itself, through nested fields (`&a_.b`), not through a pointer member.
bool ownFieldAddress(const Expr *e) {
  const auto *u = llvm::dyn_cast_or_null<UnaryOperator>(bare(e));
  if (!u || u->getOpcode() != UO_AddrOf)
    return false;
  const Expr *x = bare(u->getSubExpr());
  while (const auto *m = llvm::dyn_cast<MemberExpr>(x)) {
    if (!llvm::isa<FieldDecl>(m->getMemberDecl()))
      return false;
    if (m->isArrow()) // `this->f`, as a member's own `f` is written: through any other pointer, not its own
      return llvm::isa<CXXThisExpr>(bare(m->getBase()));
    x = bare(m->getBase());
  }
  return false; // a field of a local or a parameter
}

struct Returns : RecursiveASTVisitor<Returns> {
  unsigned own = 0, other = 0;
  bool TraverseLambdaExpr(LambdaExpr *) { return true; }
  bool VisitReturnStmt(ReturnStmt *r) {
    ++(ownFieldAddress(r->getRetValue()) ? own : other);
    return true;
  }
};

void shapeFacts(const FunctionDecl *def, BodyFacts &b) {
  Stmt *body = def->getBody();
  ParentMap parents(body);
  const unsigned n = def->getNumParams();
  b.onlyWritten.assign(n, false);
  b.nullTested.assign(n, false);
  b.untested.assign(n, false);
  b.readFirst.assign(n, false);
  for (unsigned i = 0; i < n; ++i) {
    const QualType t = def->getParamDecl(i)->getType();
    if (!t->isPointerType() || t->isFunctionPointerType())
      continue;
    ParamUses u;
    u.param = def->getParamDecl(i);
    u.parents = &parents;
    u.pointer = true;
    u.TraverseStmt(body);
    b.untested[i] = u.tests == 0 && u.writes + u.derefs > 0;
    b.readFirst[i] = u.firstIsRead;
  }
  for (unsigned i = 0; i < n; ++i) {
    const ParmVarDecl *p = def->getParamDecl(i);
    const QualType t = p->getType();
    const bool pointer = t->isPointerType() && !t->isFunctionPointerType();
    if (!(pointer || t->isLValueReferenceType()) || t->getPointeeType().isConstQualified())
      continue;
    ParamUses u;
    u.param = p;
    u.parents = &parents;
    u.pointer = pointer;
    u.TraverseStmt(body);
    // A pointer it may skip (`if (out) *out = v`) is optional: `Option<&mut T>`, not a value the call initializes.
    b.onlyWritten[i] = u.writes > 0 && u.derefs == 0 && u.tests == 0 && u.other == 0;
    b.nullTested[i] = pointer && u.firstIsTest && u.writes + u.derefs > 0 && u.other == 0;
  }
  // The const pointers too: `Option<&T>` is about the pointer, not what it may write.
  for (unsigned i = 0; i < n; ++i) {
    const ParmVarDecl *p = def->getParamDecl(i);
    const QualType t = p->getType();
    if (b.nullTested[i] || !t->isPointerType() || t->isFunctionPointerType() || !t->getPointeeType().isConstQualified())
      continue;
    ParamUses u;
    u.param = p;
    u.parents = &parents;
    u.pointer = true;
    u.TraverseStmt(body);
    b.nullTested[i] = u.firstIsTest && u.derefs > 0 && u.other == 0;
  }
  if (const auto *md = llvm::dyn_cast<CXXMethodDecl>(def);
      md && !md->isStatic() && def->getReturnType()->isPointerType()) {
    Returns r;
    r.TraverseStmt(body);
    b.returnsOwnField = r.own > 0 && r.other == 0;
  }
}

} // namespace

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
  b.released.assign(n, false);
  const auto *md = llvm::dyn_cast<CXXMethodDecl>(def);
  const bool ctor = llvm::isa<CXXConstructorDecl>(def);
  const QualType ret = def->getReturnType();
  const bool carries = !ctor && !ret->isVoidType() && facts.carrier(ret.getCanonicalType());
  for (unsigned i = 0; i < n; ++i) {
    b.written[i] = facts.writesParam(def, i);
    b.released[i] = def->getParamDecl(i)->getType()->isPointerType() && facts.releasesParam(def, i);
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
  shapeFacts(def, b);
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
    } else if (const facts::Type *r = firstRef(result); r && !r->lifetime.empty() && r->lifetime != "_") {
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
  // The pointer forms a call is checked against (docs/reloco-tidy-facts.md, "Bounded pointers"): what the entry lets
  // a caller pass must be what the body can take.
  for (size_t i = 0; i < ps.size() && i < b->released.size(); ++i) {
    const facts::Type *t = ps[i]->type.get();
    if (!t)
      continue;
    const bool option = t->kind == facts::Type::Kind::path && t->path == "Option";
    const bool lent =
        t->kind == facts::Type::Kind::ref || option || (t->kind == facts::Type::Kind::path && t->path == "Out");
    if (lent && b->released[i])
      report(ps[i]->pos, "the body releases `" + ps[i]->name +
                             "`, which the entry lends: a caller would keep it after the call (`Owned<T>`)" + at);
    if (option && !t->args.empty() && firstRef(t->args.front().type.get()) && b->untested[i])
      report(ps[i]->pos, "the entry says `Option<...>` for `" + ps[i]->name +
                             "`, but the body dereferences it without testing it for null" + at);
    if (t->kind == facts::Type::Kind::path && t->path == "Out" && b->readFirst[i])
      report(ps[i]->pos, "the entry says `Out<...>` for `" + ps[i]->name +
                             "`, but the body reads what it points to before writing it" + at);
  }
  if (self && self->kind == facts::Param::Kind::selfRef && b->writesObject)
    report(self->pos, "the entry says `&self`, but the body changes the object" + at);
}

} // namespace reloco::tidy
