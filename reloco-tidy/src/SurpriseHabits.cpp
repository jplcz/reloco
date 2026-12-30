// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// reloco-surprise, rule P3: calls and declarations that look right, and are a known trap.

#include "SurpriseCheck.h"
#include "SurpriseTypes.h"

#include "Facts.h"

#include "clang/AST/DeclTemplate.h"
#include "clang/AST/ExprCXX.h"
#include "clang/AST/ParentMapContext.h"
#include "clang/AST/RecursiveASTVisitor.h"
#include "clang/AST/StmtCXX.h"

using namespace clang;

namespace reloco::tidy {
namespace {

const ValueDecl *variableOf(const Expr *e) {
  const auto *d = llvm::dyn_cast<DeclRefExpr>(e->IgnoreParenImpCasts());
  return d ? llvm::dyn_cast<VarDecl>(d->getDecl()) : nullptr;
}

bool inReloco(const Decl *d) {
  for (const DeclContext *c = d->getDeclContext(); c; c = c->getParent())
    if (const auto *ns = llvm::dyn_cast<NamespaceDecl>(c); ns && ns->getName() == "reloco")
      return true;
  return false;
}

bool sameObject(const Expr *a, const Expr *b) {
  a = a->IgnoreParenImpCasts();
  b = b->IgnoreParenImpCasts();
  if (const auto *x = llvm::dyn_cast<DeclRefExpr>(a)) {
    const auto *y = llvm::dyn_cast<DeclRefExpr>(b);
    return y && x->getDecl() == y->getDecl();
  }
  if (const auto *x = llvm::dyn_cast<MemberExpr>(a)) {
    const auto *y = llvm::dyn_cast<MemberExpr>(b);
    return y && x->getMemberDecl() == y->getMemberDecl() && sameObject(x->getBase(), y->getBase());
  }
  return llvm::isa<CXXThisExpr>(a) && llvm::isa<CXXThisExpr>(b);
}

bool isAtomic(QualType t) {
  const CXXRecordDecl *rd = t.getNonReferenceType()->getAsCXXRecordDecl();
  return rd && rd->getDeclName().isIdentifier() &&
         (rd->getName() == "atomic" || rd->getName() == "__atomic_base" || rd->getName() == "atomic_ref");
}

// Whether @p value reads the atomic @p object: `a.load()`, or its conversion.
bool readsAtomic(const Expr *value, const Expr *object) {
  struct V : RecursiveASTVisitor<V> {
    const Expr *object = nullptr;
    bool found = false;
    bool VisitCXXMemberCallExpr(CXXMemberCallExpr *c) {
      const CXXMethodDecl *m = c->getMethodDecl();
      const bool read =
          m && (llvm::isa<CXXConversionDecl>(m) || (m->getDeclName().isIdentifier() && m->getName() == "load"));
      found |= read && sameObject(c->getImplicitObjectArgument(), object);
      return !found;
    }
  } v;
  v.object = object;
  v.TraverseStmt(const_cast<Expr *>(value));
  return v.found;
}

bool inLoop(const Expr *e, ASTContext &ctx) {
  for (DynTypedNodeList p = ctx.getParents(*e); !p.empty(); p = ctx.getParents(p[0])) {
    if (p[0].get<WhileStmt>() || p[0].get<DoStmt>() || p[0].get<ForStmt>() || p[0].get<CXXForRangeStmt>())
      return true;
    if (p[0].get<FunctionDecl>() || p[0].get<LambdaExpr>())
      return false;
  }
  return false;
}

// `[](a, b) { return a <= b; }`
const BinaryOperator *notStrict(const Expr *e) {
  const auto *l = llvm::dyn_cast<LambdaExpr>(plain(e));
  const auto *body = l ? llvm::dyn_cast<CompoundStmt>(l->getBody()) : nullptr;
  if (!body || body->size() != 1 || !l->getCallOperator() || l->getCallOperator()->getNumParams() != 2)
    return nullptr;
  const auto *r = llvm::dyn_cast<ReturnStmt>(body->body_front());
  const Expr *value = r && r->getRetValue() ? r->getRetValue()->IgnoreParenImpCasts() : nullptr;
  const auto *b = llvm::dyn_cast_or_null<BinaryOperator>(value);
  return b && (b->getOpcode() == BO_LE || b->getOpcode() == BO_GE) ? b : nullptr;
}

// The variable whose being null or empty a condition asks for.
const ValueDecl *askedForNull(const Expr *e) {
  e = e->IgnoreParenImpCasts();
  if (const auto *u = llvm::dyn_cast<UnaryOperator>(e); u && u->getOpcode() == UO_LNot)
    return askedForNull(u->getSubExpr());
  if (const auto *b = llvm::dyn_cast<BinaryOperator>(e); b && b->isEqualityOp()) {
    for (const auto &[of, with] : {std::pair(b->getLHS(), b->getRHS()), std::pair(b->getRHS(), b->getLHS())})
      if (const ValueDecl *d = variableOf(of);
          d && with->isNullPointerConstant(d->getASTContext(), Expr::NPC_ValueDependentIsNotNull))
        return d;
    return nullptr;
  }
  if (const auto *c = llvm::dyn_cast<CXXMemberCallExpr>(e);
      c && llvm::isa_and_nonnull<CXXConversionDecl>(c->getMethodDecl()) &&
      Facts::optionalClass(c->getImplicitObjectArgument()->getType()))
    return variableOf(c->getImplicitObjectArgument());
  const ValueDecl *d = variableOf(e);
  return d && d->getType()->isPointerType() ? d : nullptr;
}

// Where @p s uses what @p d points to or holds, whatever happens in @p s; or changes d, which ends the search.
struct Uses : RecursiveASTVisitor<Uses> {
  const ValueDecl *d = nullptr;
  SourceLocation used;
  bool changed = false;
  bool TraverseLambdaExpr(LambdaExpr *) { return true; }
  bool TraverseConditionalOperator(ConditionalOperator *c) { return TraverseStmt(c->getCond()); }
  bool TraverseUnaryExprOrTypeTraitExpr(UnaryExprOrTypeTraitExpr *, DataRecursionQueue * = nullptr) { return true; }
  bool TraverseBinaryOperator(BinaryOperator *b, DataRecursionQueue * = nullptr) {
    return b->isLogicalOp() ? TraverseStmt(b->getLHS()) : TraverseStmt(b->getLHS()) && TraverseStmt(b->getRHS());
  }
  bool VisitUnaryOperator(UnaryOperator *u) {
    if (u->getOpcode() == UO_Deref)
      see(u->getSubExpr(), u->getOperatorLoc());
    else if (u->isIncrementDecrementOp() || u->getOpcode() == UO_AddrOf)
      changed |= variableOf(u->getSubExpr()) == d;
    return true;
  }
  bool VisitMemberExpr(MemberExpr *m) {
    if (m->isArrow())
      see(m->getBase(), m->getOperatorLoc());
    return true;
  }
  bool VisitArraySubscriptExpr(ArraySubscriptExpr *a) {
    see(a->getBase(), a->getExprLoc());
    return true;
  }
  bool VisitCXXOperatorCallExpr(CXXOperatorCallExpr *c) {
    if (c->getNumArgs() == 1 && (c->getOperator() == OO_Star || c->getOperator() == OO_Arrow))
      see(c->getArg(0), c->getExprLoc());
    else if (c->isAssignmentOp())
      changed |= variableOf(c->getArg(0)) == d;
    return true;
  }
  bool VisitBinaryOperator(BinaryOperator *b) {
    changed |= b->isAssignmentOp() && variableOf(b->getLHS()) == d;
    return true;
  }
  bool VisitCallExpr(CallExpr *c) { // lent mutably
    const FunctionDecl *fd = c->getDirectCallee();
    for (unsigned i = 0; fd && !llvm::isa<CXXOperatorCallExpr>(c) && i < c->getNumArgs() && i < fd->getNumParams();
         ++i) {
      const QualType t = fd->getParamDecl(i)->getType();
      changed |= t->isReferenceType() && !t->getPointeeType().isConstQualified() && variableOf(c->getArg(i)) == d;
    }
    return true;
  }
  void see(const Expr *e, SourceLocation at) {
    if (variableOf(e) == d && used.isInvalid())
      used = at;
  }
};

} // namespace

// `at += snprintf(to + at, room - at, ...)`: what it returns is what it would have written.
void SurpriseCheck::addedUp(const BinaryOperator *b) {
  const auto *c = llvm::dyn_cast<CallExpr>(b->getRHS()->IgnoreParenCasts());
  const FunctionDecl *fd = c ? c->getDirectCallee() : nullptr;
  if (fd && fd->getDeclName().isIdentifier() &&
      llvm::is_contained({"snprintf", "vsnprintf", "strlcpy", "strlcat"}, fd->getName()) && once(b->getOperatorLoc()))
    diag(b->getOperatorLoc(), "%0 returns the length that the whole text has, also if it did not fit: compare it with "
                              "the room before it is added")
        << fd;
}

bool hasPadding(QualType t, const ASTContext &ctx) {
  t = ctx.getBaseElementType(t);
  const RecordDecl *rd = t->getAsRecordDecl();
  if (!rd || !rd->getDefinition() || rd->isUnion() || rd->isInvalidDecl() || t->isDependentType())
    return false;
  uint64_t bits = 0;
  if (const auto *cx = llvm::dyn_cast<CXXRecordDecl>(rd->getDefinition())) {
    if (cx->isPolymorphic() || cx->getNumVBases() != 0)
      return false;
    for (const CXXBaseSpecifier &b : cx->bases()) {
      if (hasPadding(b.getType(), ctx))
        return true;
      const CXXRecordDecl *base = b.getType()->getAsCXXRecordDecl();
      bits += base && base->isEmpty() ? 0 : ctx.getTypeSize(b.getType());
    }
  }
  for (const FieldDecl *f : rd->getDefinition()->fields()) {
    if (hasPadding(f->getType(), ctx))
      return true;
    bits += f->isBitField() ? f->getBitWidthValue() : ctx.getTypeSize(f->getType());
  }
  return bits < ctx.getTypeSize(t) && !(rd->field_empty() && bits == 0);
}

// `from_ref(header).as_bytes()`: with the bytes between the members, which nobody has written.
void SurpriseCheck::padding(const CallExpr *c, ASTContext &ctx) {
  const auto *m = llvm::dyn_cast<CXXMemberCallExpr>(c);
  const CXXMethodDecl *md = m ? m->getMethodDecl() : nullptr;
  if (!md || !md->getDeclName().isIdentifier() || md->getName() != "as_bytes" || !m->getRecordDecl())
    return;
  const auto *s = llvm::dyn_cast<ClassTemplateSpecializationDecl>(m->getRecordDecl());
  if (!s || s->getTemplateArgs().size() == 0 || s->getTemplateArgs()[0].getKind() != TemplateArgument::Type)
    return;
  const QualType t = s->getTemplateArgs()[0].getAsType();
  regions_->collect(ctx);
  // What is read as raw memory on purpose is said to be so.
  if (hasPadding(t, ctx) && !regions_->contains(ctx.getSourceManager(), c->getExprLoc()) && once(c->getExprLoc()))
    diag(c->getExprLoc(), "%0 has padding, and as_bytes() shows what was in that memory before: write its members one "
                          "by one")
        << t.getUnqualifiedType();
}

void SurpriseCheck::habit(const CallExpr *c, ASTContext &ctx) {
  const FunctionDecl *fd = c->getDirectCallee();
  if (!fd || c->isTypeDependent())
    return;
  const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd);
  const llvm::StringRef name = fd->getDeclName().isIdentifier() ? fd->getName() : "";
  const SourceLocation at = c->getExprLoc();
  // The character functions take an int that fits an unsigned char, or EOF.
  if (c->getNumArgs() == 1 &&
      llvm::is_contained({"isalnum", "isalpha", "isblank", "iscntrl", "isdigit", "isgraph", "islower", "isprint",
                          "ispunct", "isspace", "isupper", "isxdigit", "tolower", "toupper"},
                         name) &&
      !md && ctx.getSourceManager().isInSystemHeader(fd->getLocation())) {
    const QualType t = c->getArg(0)->IgnoreParenImpCasts()->getType();
    if (t->isAnyCharacterType() && isText(t) && once(at))
      diag(at, "a char may be negative, and %0 is only defined from 0 to 255: convert it to unsigned char first") << fd;
  }
  if (name.contains("sort"))
    for (const Expr *a : c->arguments())
      if (const auto *l = llvm::dyn_cast<LambdaExpr>(plain(a)); l && l->getCallOperator())
        order(l->getCallOperator());
  for (const Expr *a : c->arguments())
    if (const BinaryOperator *b = notStrict(a);
        b && (name.contains("sort") || name.contains("heap") || name.contains("bound") || name.contains("element")) &&
        once(b->getOperatorLoc()))
      diag(b->getOperatorLoc(),
           "%0 needs an order in which nothing comes before itself, and may read past the end with "
           "this one: use < or >")
          << fd;
  if (!md)
    return;
  const Expr *object = nullptr;
  if (const auto *m = llvm::dyn_cast<CXXMemberCallExpr>(c))
    object = m->getImplicitObjectArgument();
  else if (llvm::isa<CXXOperatorCallExpr>(c) && c->getNumArgs() != 0)
    object = c->getArg(0);
  if (!object)
    return;
  const QualType type = object->getType()->isPointerType() ? object->getType()->getPointeeType() : object->getType();
  // With a time, one wait may be all that is meant.
  if (stdClass(type, {"condition_variable", "condition_variable_any"}) && name == "wait" && c->getNumArgs() == 1 &&
      !inLoop(c, ctx) && once(at))
    diag(at, "a condition variable also wakes up without a reason: wait in a loop, or pass what to wait for");
  // libstdc++ and libc++ give each mutex class its own name.
  if (name == "lock" && c->getNumArgs() == 0 &&
      stdClass(type, {"mutex", "recursive_mutex", "timed_mutex", "recursive_timed_mutex", "shared_mutex",
                      "shared_timed_mutex", "__mutex_base", "__recursive_mutex_base"}) &&
      once(at))
    diag(at, "a return or an exception before unlock() leaves this locked: use std::lock_guard");
  if (isAtomic(type)) {
    // `a = a + 1` looks like one step; a load and a store that are written out do not.
    const Expr *value = strict_ && name == "store" && c->getNumArgs() != 0 ? c->getArg(0) : nullptr;
    if (const auto *o = llvm::dyn_cast<CXXOperatorCallExpr>(c); o && o->getOperator() == OO_Equal)
      value = c->getArg(1);
    if (value && readsAtomic(value, object) && once(at))
      diag(at, "another thread may change the value between the load and the store, and that change is lost: use one "
               "operation, such as fetch_add, or compare_exchange");
  }
}

void SurpriseCheck::operatorNames(const CXXOperatorCallExpr *c) {
  // `out << std::uint8_t{7}` prints a control character.
  if (c->getOperator() != OO_LessLess || c->getNumArgs() != 2 || c->isTypeDependent())
    return;
  const Expr *value = c->getArg(1)->IgnoreParenImpCasts();
  const QualType t = value->getType();
  const CXXRecordDecl *stream = c->getArg(0)->getType()->getAsCXXRecordDecl();
  for (const auto *td = t->getAs<TypedefType>(); td; td = td->getDecl()->getUnderlyingType()->getAs<TypedefType>())
    if (const llvm::StringRef n = td->getDecl()->getName();
        (n == "uint8_t" || n == "int8_t") && stream && stream->isInStdNamespace() && once(c->getExprLoc())) {
      diag(c->getExprLoc(), "a stream prints this %0 as a character, not as a number: convert it to int first") << t;
      return;
    }
}

// Whether another parameter gives T too: `T` is then the type of a value (`push(const list<T> &, T &&)`).
bool givenElsewhere(const FunctionDecl *fn, const ParmVarDecl *p, const TemplateTypeParmType *t) {
  struct V : RecursiveASTVisitor<V> {
    const TemplateTypeParmType *t = nullptr;
    bool found = false;
    bool VisitTemplateTypeParmType(TemplateTypeParmType *x) {
      found |= x->getDepth() == t->getDepth() && x->getIndex() == t->getIndex();
      return !found;
    }
  } v;
  v.t = t;
  for (const ParmVarDecl *other : fn->parameters())
    if (other != p)
      v.TraverseType(other->getType());
  return v.found;
}

// `std::move(x)` of a forwarding reference takes what the caller still has.
void SurpriseCheck::forwarding(const CallExpr *c, ASTContext &) {
  if (c->getNumArgs() != 1)
    return;
  const auto *callee = llvm::dyn_cast<UnresolvedLookupExpr>(c->getCallee()->IgnoreParenImpCasts());
  const FunctionDecl *fd = c->getDirectCallee();
  const bool move = callee ? callee->getName().isIdentifier() && callee->getName().getAsIdentifierInfo() &&
                                 callee->getName().getAsIdentifierInfo()->isStr("move") && callee->getQualifier()
                           : stdFunction(fd, {"move"});
  const auto *p = move ? llvm::dyn_cast_or_null<ParmVarDecl>(variableOf(c->getArg(0))) : nullptr;
  if (!p)
    return;
  const auto *r = p->getType()->getAs<RValueReferenceType>();
  const auto *t =
      r && !r->getPointeeType().hasQualifiers() ? r->getPointeeType()->getAs<TemplateTypeParmType>() : nullptr;
  const auto *fn = llvm::dyn_cast<FunctionDecl>(p->getDeclContext());
  const FunctionTemplateDecl *own = fn ? fn->getDescribedFunctionTemplate() : nullptr;
  if (!t || !own || t->getDepth() != own->getTemplateParameters()->getDepth() || givenElsewhere(fn, p, t) ||
      !once(c->getExprLoc()))
    return;
  diag(c->getExprLoc(), "%0 may be a variable that the caller goes on using, as a forwarding reference takes both: use "
                        "std::forward")
      << p;
}

void SurpriseCheck::caught(const CXXCatchStmt *s) {
  const VarDecl *v = s->getExceptionDecl();
  const CXXRecordDecl *rd = v ? v->getType()->getAsCXXRecordDecl() : nullptr;
  if (rd && rd->hasDefinition() && rd->isPolymorphic() && once(v->getLocation()))
    diag(v->getLocation(), "only the %0 of what was thrown is copied: catch it by reference") << rd;
}

void SurpriseCheck::overrides(const CXXMethodDecl *m) {
  for (const CXXMethodDecl *base : m->overridden_methods())
    for (unsigned i = 0; i < m->getNumParams() && i < base->getNumParams(); ++i) {
      const ParmVarDecl *p = m->getParamDecl(i);
      const ParmVarDecl *b = base->getParamDecl(i);
      if (!p->hasDefaultArg() || !b->hasDefaultArg() || p->hasUninstantiatedDefaultArg() ||
          b->hasUninstantiatedDefaultArg() || p->hasUnparsedDefaultArg() || b->hasUnparsedDefaultArg())
        continue;
      const ASTContext &ctx = m->getASTContext();
      Expr::EvalResult x;
      Expr::EvalResult y;
      if (p->getDefaultArg()->isValueDependent() || b->getDefaultArg()->isValueDependent() ||
          !p->getDefaultArg()->EvaluateAsInt(x, ctx) || !b->getDefaultArg()->EvaluateAsInt(y, ctx) ||
          x.Val.getInt().getExtValue() == y.Val.getInt().getExtValue())
        continue;
      if (once(p->getLocation()))
        diag(p->getLocation(), "a call through the base uses the base's default, not this one: use the same");
    }
}

// A table with names for keys and a hash without a key of its own: whoever chooses the names can choose ones that all
// land in one place. Where they come from is not to be seen here, so only Strict asks.
void SurpriseCheck::predictable(const DeclaratorDecl *d) {
  const QualType t = d->getType().getNonReferenceType();
  if (!strict_ || t->isDependentType())
    return;
  const auto *table = llvm::dyn_cast_or_null<ClassTemplateSpecializationDecl>(t->getAsCXXRecordDecl());
  if (!table)
    return;
  const llvm::StringRef name = table->getName();
  const bool standard =
      stdClass(t, {"unordered_map", "unordered_set", "unordered_multimap", "unordered_multiset"}) != nullptr;
  if (!standard && (!inReloco(table) || (name != "flat_hash_map" && name != "flat_hash_set" && name != "lru_cache")))
    return;
  const TemplateArgumentList &args = table->getTemplateArgs();
  const unsigned at = name.contains("set") ? 1 : 2;
  if (args.size() <= at || args[0].getKind() != TemplateArgument::Type || args[at].getKind() != TemplateArgument::Type)
    return;
  const auto *key = args[0].getAsType()->getAsCXXRecordDecl();
  const auto *hash = args[at].getAsType()->getAsCXXRecordDecl();
  if (!key || !hash || !key->getIdentifier() || !key->getName().contains("string") || !hash->getIdentifier() ||
      hash->getName() != "hash" || !(hash->isInStdNamespace() || inReloco(hash)))
    return;
  if (once(d->getLocation()))
    diag(d->getLocation(), "whoever chooses the names in %0 can choose ones that all land in one place, which makes "
                           "every lookup slow: hash names from outside with reloco::keyed_hash")
        << d;
}

void SurpriseCheck::bitField(const FieldDecl *f) {
  if (f->isBitField() && !f->getBitWidth()->isValueDependent() && f->getType()->isSignedIntegerType() &&
      !f->getType()->isEnumeralType() && f->getBitWidthValue() == 1 && once(f->getLocation()))
    diag(f->getLocation(), "a signed field of one bit is 0 or -1, never 1: use an unsigned type or bool");
}

void SurpriseCheck::sizeOf(const UnaryExprOrTypeTraitExpr *e) {
  if (e->getKind() != UETT_SizeOf || e->isArgumentType())
    return;
  const QualType t = e->getArgumentExpr()->getType();
  if (stdClass(t, {"basic_string", "basic_string_view", "vector", "span", "deque", "list", "map", "set"}) &&
      once(e->getExprLoc()))
    diag(e->getExprLoc(), "this is the size of the object that manages the elements, not of what is in it: use size()");
}

// A pointer or optional that is used first, and asked whether there is anything afterwards. A compiler may drop the
// question, as the use says that it is not null.
void SurpriseCheck::lateQuestion(const IfStmt *s, ASTContext &ctx) {
  const ValueDecl *d = s->getConditionVariable() ? nullptr : askedForNull(s->getCond());
  if (!d)
    return;
  const DynTypedNodeList p = ctx.getParents(*s);
  const auto *block = p.empty() ? nullptr : p[0].get<CompoundStmt>();
  if (!block)
    return;
  SourceLocation used;
  for (const Stmt *before : block->body()) {
    if (before == s)
      break;
    if (!llvm::isa<DeclStmt, Expr>(before)) { // what may not run, but may change it
      Uses in;
      in.d = d;
      in.TraverseStmt(const_cast<Stmt *>(before));
      if (in.changed)
        used = SourceLocation();
      continue;
    }
    Uses in;
    in.d = d;
    in.TraverseStmt(const_cast<Stmt *>(before));
    if (in.changed)
      used = SourceLocation();
    else if (used.isInvalid())
      used = in.used;
  }
  if (used.isValid() && once(s->getCond()->getExprLoc())) {
    diag(s->getCond()->getExprLoc(), "%0 has been used before it is asked whether there is anything: ask first") << d;
    diag(used, "it is used here", DiagnosticIDs::Note);
  }
}

} // namespace reloco::tidy
