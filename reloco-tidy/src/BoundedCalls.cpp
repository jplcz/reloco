// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "BoundedCalls.h"

#include "FactDb.h"
#include "StaticValue.h"

#include "clang/AST/DeclCXX.h"
#include "clang/AST/ExprCXX.h"
#include "clang/AST/ParentMapContext.h"
#include "clang/AST/RecursiveASTVisitor.h"
#include "clang/AST/StmtCXX.h"

using namespace clang;

namespace reloco::tidy {
namespace {

const Expr *bare(const Expr *e) { return e ? e->IgnoreParenImpCasts() : nullptr; }

bool same(const Expr *a, const Expr *b) { return a && b && Expr::isSameComparisonOperand(bare(a), bare(b)); }

std::optional<std::int64_t> constant(const Expr *e, const ASTContext &ctx) {
  Expr::EvalResult r;
  if (!e || e->isValueDependent() || !bare(e)->EvaluateAsInt(r, ctx))
    return std::nullopt;
  return r.Val.getInt().getExtValue();
}

// A class whose data() and size() describe one block of elements: the standard library's and reloco's containers,
// strings, arrays and spans (code the analysis trusts to keep the two in step).
bool boundedClass(const CXXRecordDecl *rd) {
  if (!rd || !rd->getIdentifier())
    return false;
  if (rd->isInStdNamespace())
    return llvm::is_contained({"basic_string", "basic_string_view", "vector", "array", "span"}, rd->getName());
  for (const DeclContext *dc = rd->getDeclContext(); dc; dc = dc->getParent())
    if (const auto *ns = llvm::dyn_cast<NamespaceDecl>(dc); ns && !ns->isInline())
      return ns->getName() == "reloco" && llvm::isa<TranslationUnitDecl>(ns->getParent());
  return false;
}

// `x.name(args)` on a bounded class: its object, or null.
const CXXMemberCallExpr *boundedMember(const Expr *e, llvm::StringRef name) {
  const auto *mc = llvm::dyn_cast_or_null<CXXMemberCallExpr>(bare(e));
  const CXXMethodDecl *md = mc ? mc->getMethodDecl() : nullptr;
  if (!md || !md->getIdentifier() || md->getName() != name || !boundedClass(md->getParent()))
    return nullptr;
  return mc;
}

// The size in bytes of what a pointer expression points to; 1 for void (bytes), nullopt when unknown.
std::optional<std::uint64_t> pointeeSize(QualType t, const ASTContext &ctx) {
  if (!t->isPointerType())
    return std::nullopt;
  const QualType p = t->getPointeeType();
  if (p->isVoidType())
    return 1;
  if (p->isIncompleteType() || p->isDependentType())
    return std::nullopt;
  return ctx.getTypeSizeInChars(p).getQuantity();
}

// `std::size(a)` / `std::data(a)`: its argument, or null.
const Expr *stdCall(const Expr *e, llvm::StringRef name) {
  const auto *c = llvm::dyn_cast_or_null<CallExpr>(bare(e));
  const FunctionDecl *fd = c ? c->getDirectCallee() : nullptr;
  if (!fd || !fd->isInStdNamespace() || !fd->getIdentifier() || fd->getName() != name || c->getNumArgs() != 1)
    return nullptr;
  return c->getArg(0);
}

// The object `&x` names, when it is one the code names (not `&*p`, not `&a[i]`).
const Expr *addressed(const Expr *e) {
  e = bare(e);
  if (const auto *u = llvm::dyn_cast<UnaryOperator>(e); u && u->getOpcode() == UO_AddrOf) {
    const Expr *x = bare(u->getSubExpr());
    for (const Expr *y = x;;) {
      if (llvm::isa<DeclRefExpr>(y))
        return x;
      if (const auto *m = llvm::dyn_cast<MemberExpr>(y)) {
        if (m->isArrow())
          return llvm::isa<CXXThisExpr>(bare(m->getBase())) ? x : nullptr;
        y = bare(m->getBase());
        continue;
      }
      return nullptr;
    }
  }
  if (const Expr *a = stdCall(e, "addressof"))
    return a;
  return nullptr;
}

// --- handles ---

struct Handles {
  ASTContext &ctx;

  // The function body the expression is in.
  const Stmt *bodyOf(const Expr *e) const {
    DynTypedNodeList ps = ctx.getParents(*e);
    while (!ps.empty()) {
      if (const auto *fd = ps[0].get<FunctionDecl>())
        return fd->getBody();
      ps = ctx.getParents(ps[0]);
    }
    return nullptr;
  }

  // The handle variable the argument names, and whether it may be null; none when it is no handle.
  std::pair<const VarDecl *, FactDb::Ownership> handle(const Expr *arg) const {
    const auto *dr = llvm::dyn_cast_or_null<DeclRefExpr>(bare(arg));
    const auto *vd = dr ? llvm::dyn_cast<VarDecl>(dr->getDecl()) : nullptr;
    if (!vd || !vd->hasLocalStorage() || llvm::isa<ParmVarDecl>(vd) || !vd->getType()->isPointerType() ||
        !vd->getInit())
      return {nullptr, FactDb::Ownership::none};
    const auto *c = llvm::dyn_cast<CallExpr>(bare(vd->getInit()));
    const FactDb::Ownership o =
        c && c->getDirectCallee() ? FactDb::get().resultOwnership(c->getDirectCallee()) : FactDb::Ownership::none;
    if (o == FactDb::Ownership::none)
      return {nullptr, o};
    // Never assigned again, nor its address taken (through which it could be): its value is the call's.
    struct Changes : RecursiveASTVisitor<Changes> {
      const VarDecl *v;
      bool found = false;
      bool names(const Expr *e) const {
        const auto *d = llvm::dyn_cast_or_null<DeclRefExpr>(bare(e));
        return d && d->getDecl() == v;
      }
      bool VisitBinaryOperator(BinaryOperator *b) {
        found |= b->isAssignmentOp() && names(b->getLHS());
        return !found;
      }
      bool VisitUnaryOperator(UnaryOperator *u) {
        found |= (u->getOpcode() == UO_AddrOf || u->isIncrementDecrementOp()) && names(u->getSubExpr());
        return !found;
      }
    } ch;
    ch.v = vd;
    if (const Stmt *body = bodyOf(arg))
      ch.TraverseStmt(const_cast<Stmt *>(body));
    if (ch.found)
      return {nullptr, FactDb::Ownership::none};
    return {vd, o};
  }

  // `h`, `h != nullptr`, `nullptr != h`, or a conjunction with one: true when the condition holds only for non-null h.
  static bool testsNonNull(const Expr *cond, const VarDecl *v, const ASTContext &ctx) {
    cond = bare(cond);
    if (const auto *d = llvm::dyn_cast<DeclRefExpr>(cond))
      return d->getDecl() == v;
    if (const auto *b = llvm::dyn_cast<BinaryOperator>(cond)) {
      if (b->getOpcode() == BO_LAnd)
        return testsNonNull(b->getLHS(), v, ctx) || testsNonNull(b->getRHS(), v, ctx);
      if (b->getOpcode() == BO_NE) {
        const Expr *l = bare(b->getLHS()), *r = bare(b->getRHS());
        auto isV = [&](const Expr *e) {
          const auto *d = llvm::dyn_cast<DeclRefExpr>(e);
          return d && d->getDecl() == v;
        };
        auto isNull = [&](const Expr *e) {
          return e->isNullPointerConstant(const_cast<ASTContext &>(ctx), Expr::NPC_ValueDependentIsNotNull);
        };
        return (isV(l) && isNull(r)) || (isV(r) && isNull(l));
      }
    }
    return false;
  }
  // `!h`, `h == nullptr`, `nullptr == h`: true when the condition holds for null h.
  static bool testsNull(const Expr *cond, const VarDecl *v, const ASTContext &ctx) {
    cond = bare(cond);
    if (const auto *u = llvm::dyn_cast<UnaryOperator>(cond); u && u->getOpcode() == UO_LNot)
      return testsNonNull(u->getSubExpr(), v, ctx) && !llvm::isa<BinaryOperator>(bare(u->getSubExpr()));
    if (const auto *b = llvm::dyn_cast<BinaryOperator>(cond)) {
      if (b->getOpcode() == BO_LOr)
        return testsNull(b->getLHS(), v, ctx) || testsNull(b->getRHS(), v, ctx);
      if (b->getOpcode() == BO_EQ) {
        const Expr *l = bare(b->getLHS()), *r = bare(b->getRHS());
        auto isV = [&](const Expr *e) {
          const auto *d = llvm::dyn_cast<DeclRefExpr>(e);
          return d && d->getDecl() == v;
        };
        auto isNull = [&](const Expr *e) {
          return e->isNullPointerConstant(const_cast<ASTContext &>(ctx), Expr::NPC_ValueDependentIsNotNull);
        };
        return (isV(l) && isNull(r)) || (isV(r) && isNull(l));
      }
    }
    return false;
  }
  // The statement leaves the enclosing block or function (`return`, `break`, `continue`, `throw`), always.
  static bool exits(const Stmt *s) {
    if (!s)
      return false;
    if (llvm::isa<ReturnStmt>(s) || llvm::isa<BreakStmt>(s) || llvm::isa<ContinueStmt>(s))
      return true;
    if (const auto *e = llvm::dyn_cast<Expr>(s))
      return llvm::isa<CXXThrowExpr>(bare(e));
    if (const auto *c = llvm::dyn_cast<CompoundStmt>(s))
      return !c->body_empty() && exits(c->body_back());
    return false;
  }

  // The use is reached only where `v` was tested non-null.
  bool tested(const Expr *use, const VarDecl *v) const {
    DynTypedNode child = DynTypedNode::create(*use);
    for (int hops = 0; hops < 64; ++hops) {
      DynTypedNodeList ps = ctx.getParents(child);
      if (ps.empty())
        return false;
      const DynTypedNode parent = ps[0];
      const Stmt *c = child.get<Stmt>();
      if (parent.get<FunctionDecl>() || parent.get<LambdaExpr>())
        return false;
      if (const auto *i = parent.get<IfStmt>()) {
        if (c == i->getThen() && testsNonNull(i->getCond(), v, ctx))
          return true;
        if (c == i->getElse() && testsNull(i->getCond(), v, ctx))
          return true;
      } else if (const auto *co = parent.get<ConditionalOperator>()) {
        if (c == co->getTrueExpr() && testsNonNull(co->getCond(), v, ctx))
          return true;
      } else if (const auto *b = parent.get<BinaryOperator>()) {
        if (b->getOpcode() == BO_LAnd && c == b->getRHS() && testsNonNull(b->getLHS(), v, ctx))
          return true;
      } else if (const auto *cs = parent.get<CompoundStmt>()) {
        // An earlier `if (!h) return;` in the same block.
        for (const Stmt *s : cs->body()) {
          if (s == c)
            break;
          if (const auto *i = llvm::dyn_cast<IfStmt>(s);
              i && !i->getElse() && testsNull(i->getCond(), v, ctx) && exits(i->getThen()))
            return true;
        }
      }
      child = parent;
    }
    return false;
  }
};

const char *pointerHint = " (pass `&x` of an object the code names, or a handle an entry returns)";

} // namespace

std::optional<std::string> boundedCall(const CallExpr *call, const FunctionDecl *fd, ASTContext &ctx) {
  FactDb &db = FactDb::get();
  const FnEntry *rule = db.safetyRule(fd);
  if (!rule || rule->entry->safety != facts::Fn::Safety::safe)
    return std::nullopt;
  const Handles handles{ctx};
  const unsigned n = std::min<unsigned>(call->getNumArgs(), fd->getNumParams());
  auto argOf = [&](llvm::StringRef name) -> const Expr * {
    for (unsigned k = 0; k < fd->getNumParams() && k < call->getNumArgs(); ++k)
      if (const facts::Param *p = db.paramOf(fd, k); p && p->name == name)
        return call->getArg(k);
    return nullptr;
  };
  // Parameters declared as pointers: a template's own (`std::copy` instantiated over `int *` takes iterators).
  const FunctionDecl *declared = fd->getTemplateInstantiationPattern() ? fd->getTemplateInstantiationPattern() : fd;
  for (unsigned i = 0; i < n; ++i) {
    const QualType pt = fd->getParamDecl(i)->getType();
    if (!pt->isPointerType() || pt->isFunctionPointerType())
      continue;
    if (i < declared->getNumParams() && declared->getParamDecl(i)->getType()->isDependentType())
      continue;
    const Expr *arg = call->getArg(i);
    const facts::Param *p = db.paramOf(fd, i);
    const std::string name = p && !p->name.empty() ? p->name : fd->getParamDecl(i)->getNameAsString();
    auto fail = [&](const std::string &why) {
      return "a call to '" + fd->getNameAsString() + "' whose `" + name + "` " + why;
    };
    const facts::Type *t = p ? p->type.get() : nullptr;
    if (!t)
      return fail("has no form its entry states");
    // A handle the code holds: a local initialized from a call whose entry returns one, tested for null where it may
    // be null. A release takes only an owned one.
    auto handleOk = [&](bool nullOk, bool owning = false) {
      auto [v, o] = handles.handle(arg);
      if (owning && o != FactDb::Ownership::owned && o != FactDb::Ownership::maybeNull)
        return false;
      const bool nonNull = o == FactDb::Ownership::owned || o == FactDb::Ownership::borrowed;
      return v && (nullOk || nonNull || handles.tested(arg, v));
    };
    auto object = [&] { return addressed(arg) || llvm::isa<CXXThisExpr>(bare(arg)) || handleOk(false); };
    const bool isNull = arg->isNullPointerConstant(ctx, Expr::NPC_ValueDependentIsNotNull);
    auto cstr = [](const facts::Type *x) {
      return x && x->kind == facts::Type::Kind::ref && x->inner && x->inner->kind == facts::Type::Kind::path &&
             x->inner->path == "CStr";
    };
    // A NUL-terminated string: a literal, `__func__`, a std string's c_str() or data(), a static-string value.
    auto terminated = [&] {
      const CXXMemberCallExpr *m = boundedMember(arg, "c_str");
      if (!m)
        m = boundedMember(arg, "data");
      const bool stdString = m && m->getMethodDecl()->getParent()->isInStdNamespace() &&
                             m->getMethodDecl()->getParent()->getName() == "basic_string";
      return llvm::isa<StringLiteral>(bare(arg)) || llvm::isa<PredefinedExpr>(bare(arg)) || stdString ||
             (!isNull && isStaticString(arg->IgnoreParens()->getType()));
    };
    if (t->kind == facts::Type::Kind::ref && t->inner && t->inner->kind == facts::Type::Kind::slice) {
      // `&[T; n]`: the pointer and its count from one bounded object.
      const facts::Type &sl = *t->inner;
      const Expr *count = argOf(sl.count);
      const std::optional<std::int64_t> fixed =
          count ? std::nullopt
                : (llvm::all_of(sl.count, [](char c) { return c >= '0' && c <= '9'; }) && !sl.count.empty()
                       ? std::optional<std::int64_t>(std::stoll(sl.count))
                       : std::nullopt);
      if (!count && !fixed)
        return fail("is counted by `" + sl.count + "`, which is no parameter");
      const std::optional<std::uint64_t> want = pointeeSize(pt, ctx);
      const std::optional<std::uint64_t> have = pointeeSize(bare(arg)->getType(), ctx);
      const bool decayed = bare(arg)->getType()->isArrayType();
      const QualType arrayType = decayed ? bare(arg)->getType() : QualType();
      const bool sizesMatch =
          want && (decayed ? ctx.getTypeSizeInChars(ctx.getAsArrayType(arrayType)->getElementType()).getQuantity() ==
                                 static_cast<std::int64_t>(*want)
                           : have && *have == *want);
      bool ok = false;
      if (const CXXMemberCallExpr *data = boundedMember(arg, "data")) {
        const Expr *obj = data->getImplicitObjectArgument();
        if (count) {
          if (const CXXMemberCallExpr *size = boundedMember(count, "size"))
            ok = sizesMatch && same(obj, size->getImplicitObjectArgument());
          if (const CXXMemberCallExpr *bytes = boundedMember(count, "size_bytes"); bytes && want && *want == 1)
            ok = same(obj, bytes->getImplicitObjectArgument());
          // A subspan's own count: `x.subspan(o, k).data()` / `x.first(k).data()` with `k`.
          if (const auto *sub = llvm::dyn_cast<CXXMemberCallExpr>(bare(obj)); !ok && sub && sizesMatch) {
            const CXXMethodDecl *sm = sub->getMethodDecl();
            if (sm && sm->getIdentifier() && boundedClass(sm->getParent())) {
              const llvm::StringRef s = sm->getName();
              const Expr *k = s == "subspan" && sub->getNumArgs() == 2                  ? sub->getArg(1)
                              : (s == "first" || s == "last") && sub->getNumArgs() == 1 ? sub->getArg(0)
                                                                                        : nullptr;
              const std::optional<std::int64_t> kc = constant(k, ctx), cc = constant(count, ctx);
              ok = k && (same(k, count) || (kc && cc && *kc == *cc));
            }
          }
        } else if (fixed) {
          ok = false; // a container's size is not a constant the call can see
        }
      } else if (decayed || stdCall(arg, "data")) {
        // A C array: its constant length, or `std::size(a)`.
        const Expr *array = decayed ? bare(arg) : stdCall(arg, "data");
        const auto *at = ctx.getAsConstantArrayType(bare(array)->getType());
        if (at && sizesMatch) {
          const std::int64_t len = static_cast<std::int64_t>(at->getSize().getZExtValue());
          if (count) {
            const std::optional<std::int64_t> cc = constant(count, ctx);
            ok = same(stdCall(count, "size"), array) || (cc && *cc <= len);
          } else {
            ok = *fixed <= len;
          }
        }
      } else if (const Expr *x = addressed(arg); x && want && *want == 1) {
        // `&x` with `sizeof x`, for bytes.
        const std::int64_t bytes = ctx.getTypeSizeInChars(x->getType()).getQuantity();
        if (count) {
          const std::optional<std::int64_t> cc = constant(count, ctx);
          const auto *so = llvm::dyn_cast<UnaryExprOrTypeTraitExpr>(bare(count));
          ok = (so && so->getKind() == UETT_SizeOf &&
                (so->isArgumentType() ? ctx.hasSameType(so->getArgumentType(), x->getType())
                                      : same(so->getArgumentExpr(), x))) ||
               (cc && *cc <= bytes);
        } else {
          ok = *fixed <= bytes;
        }
      }
      if (!ok)
        return fail("is not shown bounded by `" + sl.count +
                    "` (pass `x.data(), x.size()` of one container, string, array or span)");
      continue;
    }
    if (cstr(t)) {
      if (!terminated())
        return fail(isNull ? "may not be null (its entry would say `Option<&CStr>`)"
                           : "is not shown NUL-terminated (pass a literal or a string's c_str())");
      continue;
    }
    if (t->kind == facts::Type::Kind::ref) {
      if (!object())
        return fail(std::string("is not shown to point to a live object") + pointerHint);
      continue;
    }
    if (t->kind == facts::Type::Kind::path && t->path == "Option") {
      const facts::Type *in = t->args.empty() ? nullptr : t->args.front().type.get();
      if (cstr(in)) {
        if (!(isNull || terminated()))
          return fail("is not shown NUL-terminated or null");
        continue;
      }
      if (!(isNull || addressed(arg) || llvm::isa<CXXThisExpr>(bare(arg)) || handleOk(true)))
        return fail(std::string("is not shown null or pointing to a live object") + pointerHint);
      continue;
    }
    if (t->kind == facts::Type::Kind::path && t->path == "Out") {
      if (!(addressed(arg) || llvm::isa<CXXThisExpr>(bare(arg))))
        return fail("is not shown to point to an object it may initialize (pass `&x`)");
      continue;
    }
    if (t->kind == facts::Type::Kind::path && t->path == "Owned") {
      if (!handleOk(false, true))
        return fail("takes ownership of what is not a handle the code holds (a local initialized from a call whose "
                    "entry returns `Owned`, tested for null if it may be null)");
      continue;
    }
    // `*const T`, `*mut T`: the entry states any pointer will do (Rust: a `safe fn` taking a raw pointer, which it
    // does not dereference).
    if (t->kind == facts::Type::Kind::ptr)
      continue;
    return fail("has a form no call can show (state it as `&T`, `&[T; n]`, `&CStr`, `Option<&T>`, `Out<T>`, "
                "`Owned<T>` or a raw pointer)");
  }
  return std::string();
}

const VarDecl *ownedHandle(const Expr *arg, ASTContext &ctx) { return Handles{ctx}.handle(arg).first; }

} // namespace reloco::tidy
