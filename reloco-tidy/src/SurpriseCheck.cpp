// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "SurpriseCheck.h"

#include "Facts.h"
#include "SurpriseTypes.h"

#include "clang/AST/DeclTemplate.h"
#include "clang/AST/ExprCXX.h"
#include "clang/AST/ParentMapContext.h"
#include "clang/AST/RecursiveASTVisitor.h"
#include "clang/ASTMatchers/ASTMatchFinder.h"

using namespace clang;
using namespace clang::ast_matchers;

namespace reloco::tidy {

bool stdFunction(const FunctionDecl *fd, llvm::ArrayRef<llvm::StringRef> names) {
  return fd && fd->isInStdNamespace() && fd->getDeclName().isIdentifier() && llvm::is_contained(names, fd->getName());
}
const CXXRecordDecl *stdClass(QualType t, llvm::ArrayRef<llvm::StringRef> names) {
  const CXXRecordDecl *rd = t.isNull() ? nullptr : t.getNonReferenceType()->getAsCXXRecordDecl();
  return rd && rd->isInStdNamespace() && rd->getDeclName().isIdentifier() && llvm::is_contained(names, rd->getName())
             ? rd
             : nullptr;
}

// Without the wrappers that say nothing about where a value comes from.
const Expr *plain(const Expr *e) {
  for (;;) {
    const Expr *inner = e->IgnoreParenImpCasts();
    if (const auto *c = llvm::dyn_cast<ExprWithCleanups>(inner))
      inner = c->getSubExpr();
    else if (const auto *b = llvm::dyn_cast<CXXBindTemporaryExpr>(inner))
      inner = b->getSubExpr();
    else if (const auto *m = llvm::dyn_cast<MaterializeTemporaryExpr>(inner))
      inner = m->getSubExpr();
    if (inner == e)
      return e;
    e = inner;
  }
}

// A type for text; `std::uint8_t` is an unsigned char, and a number.
bool isText(QualType t) {
  t = t.getCanonicalType();
  return t->isSpecificBuiltinType(BuiltinType::Char_S) || t->isSpecificBuiltinType(BuiltinType::Char_U) ||
         t->isWideCharType() || t->isChar8Type() || t->isChar16Type() || t->isChar32Type();
}

bool subscripts(const Stmt *body, const ValueDecl *of, const ValueDecl *index) {
  struct V : RecursiveASTVisitor<V> {
    const ValueDecl *of = nullptr;
    const ValueDecl *index = nullptr;
    bool found = false;
    static const ValueDecl *name(const Expr *e) {
      e = e->IgnoreParenImpCasts();
      if (const auto *d = llvm::dyn_cast<DeclRefExpr>(e))
        return d->getDecl();
      const auto *m = llvm::dyn_cast<MemberExpr>(e);
      return m ? m->getMemberDecl() : nullptr;
    }
    bool VisitCXXOperatorCallExpr(CXXOperatorCallExpr *c) {
      found |= c->getOperator() == OO_Subscript && c->getNumArgs() == 2 && name(c->getArg(0)) == of &&
               name(c->getArg(1)) == index;
      return !found;
    }
  } v;
  v.of = of;
  v.index = index;
  v.TraverseStmt(const_cast<Stmt *>(body));
  return v.found;
}

namespace {

// The operand of a std::move.
const Expr *movedOperand(const Expr *e) {
  const auto *c = llvm::dyn_cast<CallExpr>(plain(e));
  return c && c->getNumArgs() == 1 && stdFunction(c->getDirectCallee(), {"move"}) ? c->getArg(0) : nullptr;
}

// An integer that becomes a character, and that no character or digit is part of: `65`, `n`, but not `'0' + d`.
bool numberAsCharacter(const Expr *e) {
  const auto *cast = llvm::dyn_cast<ImplicitCastExpr>(e->IgnoreParens());
  if (!cast || cast->getCastKind() != CK_IntegralCast || !isText(cast->getType()))
    return false;
  struct V : RecursiveASTVisitor<V> {
    bool character = false;
    bool VisitExpr(Expr *x) {
      character |= x->getType()->isAnyCharacterType();
      return !character;
    }
  } v;
  v.TraverseStmt(const_cast<Expr *>(cast->getSubExpr()));
  return !v.character;
}

// The type of what an iterator points to.
QualType elementOf(QualType iterator) {
  iterator = iterator.getNonReferenceType();
  if (iterator->isPointerType())
    return iterator->getPointeeType();
  const CXXRecordDecl *rd = iterator->getAsCXXRecordDecl();
  if (!rd || !rd->hasDefinition())
    return {};
  for (const CXXMethodDecl *m : rd->methods())
    if (m->getOverloadedOperator() == OO_Star && m->getNumParams() == 0)
      return m->getReturnType().getNonReferenceType();
  return {};
}

// A lock, or another object that only borrows and does its work when it is destroyed.
bool guardClass(const CXXRecordDecl *rd, const ASTContext &ctx) {
  return stdClass(ctx.getCanonicalTagType(rd), {"lock_guard", "unique_lock", "scoped_lock", "shared_lock"}) ||
         (rd->hasDefinition() && Facts::guard(rd));
}

// `v.size()`, `sizeof(x)`: meant as a number of elements.
bool sizeLike(const Expr *e) {
  e = e->IgnoreParenCasts();
  if (llvm::isa<UnaryExprOrTypeTraitExpr>(e))
    return true;
  const auto *c = llvm::dyn_cast<CXXMemberCallExpr>(e);
  const CXXMethodDecl *m = c ? c->getMethodDecl() : nullptr;
  return m && m->getDeclName().isIdentifier() && (m->getName() == "size" || m->getName() == "length");
}

// `static_cast<bool>(o)`, `if (const auto on = find()) use(*on)`: the question is asked on purpose.
bool writtenOut(const Expr *e, ASTContext &ctx) {
  for (DynTypedNodeList p = ctx.getParents(*e); !p.empty(); p = ctx.getParents(p[0])) {
    if (p[0].get<ExplicitCastExpr>())
      return true;
    if (const auto *i = p[0].get<IfStmt>())
      return i->getConditionVariable() != nullptr;
    if (const auto *w = p[0].get<WhileStmt>())
      return w->getConditionVariable() != nullptr;
    if (!p[0].get<ImplicitCastExpr>() && !p[0].get<ParenExpr>())
      return false;
  }
  return false;
}

// Whether the body of a move constructor sees to the member itself: `other.o_.reset()`.
bool emptied(const FunctionDecl *def, const FieldDecl *f) {
  struct V : RecursiveASTVisitor<V> {
    const FieldDecl *f = nullptr;
    bool found = false;
    bool VisitMemberExpr(MemberExpr *m) {
      found |= m->getMemberDecl()->getCanonicalDecl() == f->getCanonicalDecl();
      return !found;
    }
  } v;
  v.f = f;
  v.TraverseStmt(def->getBody());
  return v.found;
}

} // namespace

bool SurpriseCheck::once(SourceLocation at) { return reported_.insert(at.getRawEncoding()).second; }

void SurpriseCheck::registerMatchers(MatchFinder *finder) {
  // As written: what a template does for one type is right for that type.
  const auto here = unless(anyOf(isExpansionInSystemHeader(), isInTemplateInstantiation()));
  finder->addMatcher(expr(hasParent(compoundStmt(unless(hasParent(stmtExpr())))), here).bind("dropped"), this);
  finder->addMatcher(callExpr(here).bind("call"), this);
  finder->addMatcher(cxxConstructExpr(here).bind("construct"), this);
  finder->addMatcher(
      varDecl(hasAutomaticStorageDuration(), unless(isExpansionInSystemHeader()), unless(isInstantiated()))
          .bind("variable"),
      this);
  finder->addMatcher(
      cxxDestructorDecl(isDefinition(), unless(isExpansionInSystemHeader()), unless(isInstantiated())).bind("dtor"),
      this);
  finder->addMatcher(cxxForRangeStmt(here).bind("loop"), this);
  finder->addMatcher(implicitCastExpr(here).bind("cast"), this);
  finder->addMatcher(binaryOperator(isComparisonOperator(), here).bind("compare"), this);
  finder->addMatcher(binaryOperator(hasOperatorName("&&"), here).bind("both"), this);
  finder->addMatcher(stmt(anyOf(forStmt(), whileStmt(), doStmt()), here).bind("until"), this);
  finder->addMatcher(binaryOperator(hasOperatorName("+="), here).bind("added"), this);
  finder->addMatcher(castExpr(hasCastKind(CK_IntegralCast), here).bind("character"), this);
  finder->addMatcher(cxxOperatorCallExpr(here).bind("operator"), this);
  finder->addMatcher(cxxCatchStmt(here).bind("catch"), this);
  finder->addMatcher(cxxMethodDecl(isOverride(), unless(isExpansionInSystemHeader())).bind("override"), this);
  if (strict_)
    finder->addMatcher(
        declaratorDecl(anyOf(fieldDecl(), varDecl(unless(parmVarDecl()))), unless(isExpansionInSystemHeader()))
            .bind("table"),
        this);
  finder->addMatcher(fieldDecl(isBitField(), unless(isExpansionInSystemHeader())).bind("bits"), this);
  finder->addMatcher(unaryExprOrTypeTraitExpr(here).bind("sizeof"), this);
  finder->addMatcher(ifStmt(here).bind("if"), this);
  finder->addMatcher(arraySubscriptExpr(here).bind("element"), this);
  finder->addMatcher(binaryOperator(here).bind("binary"), this);
  // The types of a class template's own structs are only known in its instantiations.
  finder->addMatcher(binaryOperator(hasAnyOperatorName("*", "+", "-"), unless(isExpansionInSystemHeader()),
                                    isInTemplateInstantiation())
                         .bind("inInstance"),
                     this);
  finder->addMatcher(
      functionDecl(hasOverloadedOperatorName("<"), isDefinition(), unless(isExpansionInSystemHeader())).bind("less"),
      this);
  // Which allocator a template hands on is known in its instantiations.
  finder->addMatcher(functionDecl(isDefinition(), unless(isExpansionInSystemHeader())).bind("allocates"), this);
}

void SurpriseCheck::check(const MatchFinder::MatchResult &result) {
  ASTContext &ctx = *result.Context;
  if (const auto *e = result.Nodes.getNodeAs<Expr>("dropped"))
    dropped(e, ctx);
  else if (const auto *c = result.Nodes.getNodeAs<CallExpr>("call")) {
    call(c, ctx);
    habit(c, ctx);
    padding(c, ctx);
    cFunction(c, ctx);
    standardCall(c, ctx);
    atomics(c, ctx);
    forwarding(c, ctx);
    unasked(c, ctx);
    lengths(c, ctx);
  } else if (const auto *k = result.Nodes.getNodeAs<CXXConstructExpr>("construct")) {
    construct(k);
    owner(k, ctx);
  } else if (const auto *v = result.Nodes.getNodeAs<VarDecl>("variable")) {
    variable(v);
    twice(v, ctx);
  } else if (const auto *d = result.Nodes.getNodeAs<CXXDestructorDecl>("dtor"))
    destructor(d);
  else if (const auto *l = result.Nodes.getNodeAs<CXXForRangeStmt>("loop"))
    overMap(l);
  else if (const auto *n = result.Nodes.getNodeAs<ImplicitCastExpr>("cast")) {
    number(n, ctx);
    if (n->getCastKind() == CK_IntegralToBoolean || n->getCastKind() == CK_PointerToBoolean)
      errorNumber(n, ctx);
    if (n->getCastKind() == CK_IntegralToBoolean)
      askedWithOr(n, ctx);
  } else if (const auto *b = result.Nodes.getNodeAs<BinaryOperator>("compare")) {
    compare(b, ctx);
    errorNumber(b, ctx);
  } else if (const auto *w = result.Nodes.getNodeAs<BinaryOperator>("both"))
    askedLate(w, ctx);
  else if (const auto *u = result.Nodes.getNodeAs<Stmt>("until")) {
    steppedOver(u, ctx);
    smallCounter(u, ctx);
  } else if (const auto *p = result.Nodes.getNodeAs<BinaryOperator>("added"))
    addedUp(p);
  else if (const auto *x = result.Nodes.getNodeAs<CastExpr>("character")) {
    signedCharacter(x, ctx);
    errorAsLength(x, ctx);
    negated(x, ctx);
  } else if (const auto *o = result.Nodes.getNodeAs<CXXOperatorCallExpr>("operator")) {
    operatorNames(o);
    onlyReserved(o, ctx);
  } else if (const auto *s = result.Nodes.getNodeAs<CXXCatchStmt>("catch"))
    caught(s);
  else if (const auto *m = result.Nodes.getNodeAs<CXXMethodDecl>("override"))
    overrides(m);
  else if (const auto *d = result.Nodes.getNodeAs<DeclaratorDecl>("table"))
    predictable(d);
  else if (const auto *f = result.Nodes.getNodeAs<FieldDecl>("bits"))
    bitField(f);
  else if (const auto *u = result.Nodes.getNodeAs<UnaryExprOrTypeTraitExpr>("sizeof"))
    sizeOf(u);
  else if (const auto *i = result.Nodes.getNodeAs<IfStmt>("if")) {
    lateQuestion(i, ctx);
    askedByName(i, ctx);
    chain(i, ctx);
  } else if (const auto *a = result.Nodes.getNodeAs<ArraySubscriptExpr>("element"))
    lastByte(a, ctx), unasked(a, ctx), lengths(a, ctx);
  else if (const auto *b = result.Nodes.getNodeAs<BinaryOperator>("binary")) {
    condition(b, ctx);
    arithmetic(b, ctx);
    unasked(b, ctx);
    impossible(b, ctx);
    shiftedBy(b, ctx);
  } else if (const auto *p = result.Nodes.getNodeAs<BinaryOperator>("inInstance")) {
    if (p->getOpcode() == BO_Mul)
      product(p, ctx);
    else
      signedSum(p, ctx);
  } else if (const auto *f = result.Nodes.getNodeAs<FunctionDecl>("less"))
    order(f);
  else if (const auto *f = result.Nodes.getNodeAs<FunctionDecl>("allocates"))
    otherAllocator(f), outcomes(f, ctx);
}

Changes &SurpriseCheck::changes(ASTContext &ctx) {
  if (!changes_)
    changes_ = std::make_unique<Changes>(ctx);
  return *changes_;
}

// A statement that is only an expression, whose value nobody takes.
void SurpriseCheck::dropped(const Expr *whole, ASTContext &ctx) {
  if (whole->isTypeDependent())
    return;
  const Expr *e = plain(whole);
  // `lock_guard<mutex>{m};`. A call that returns such an object says so with [[nodiscard]].
  const Expr *made = e;
  if (const auto *f = llvm::dyn_cast<CXXFunctionalCastExpr>(e))
    made = plain(f->getSubExpr());
  if (const auto *c = llvm::dyn_cast<CXXConstructExpr>(made);
      c && (llvm::isa<CXXTemporaryObjectExpr>(c) || made != e) && c->getNumArgs() != 0 &&
      guardClass(c->getConstructor()->getParent(), ctx)) {
    if (once(e->getBeginLoc()))
      diag(e->getBeginLoc(),
           "this %0 has no name: it is destroyed at the end of this statement, and guards nothing after "
           "it; give it a name")
          << c->getConstructor()->getParent();
    return;
  }
  const auto *c = llvm::dyn_cast<CallExpr>(e);
  const FunctionDecl *fd = c ? c->getDirectCallee() : nullptr;
  if (stdFunction(fd, {"async"})) {
    diag(e->getBeginLoc(), "the future of std::async is dropped, and its destructor waits: nothing runs at the same "
                           "time; keep the future");
  } else if (stdFunction(fd, {"remove", "remove_if", "unique"}) && !llvm::isa<CXXMethodDecl>(fd) &&
             fd->getNumParams() > 1) {
    diag(e->getBeginLoc(), "std::%0 only moves the elements that stay to the front and returns where they end; the "
                           "container is as long as before: erase the rest, or use erase_if")
        << fd->getName();
  } else if (const auto *r = llvm::dyn_cast<CXXMemberCallExpr>(e);
             r && fd && fd->getDeclName().isIdentifier() && fd->getName() == "release" &&
             stdClass(r->getImplicitObjectArgument()->getType(), {"unique_ptr"})) {
    diag(e->getBeginLoc(), "release() gives the object up and nobody destroys it now: reset() destroys it");
  } else if (const auto *m = llvm::dyn_cast_or_null<CXXMethodDecl>(fd);
             m && m->getDeclName().isIdentifier() && m->getName() == "empty" && m->isConst() &&
             m->getNumParams() == 0 && m->getReturnType()->isBooleanType()) {
    diag(e->getBeginLoc(), "empty() only asks whether something is empty; clear() empties it");
  }
}

void SurpriseCheck::call(const CallExpr *c, ASTContext &ctx) {
  const FunctionDecl *fd = c->getDirectCallee();
  if (!fd || c->isTypeDependent())
    return;
  // A const rvalue binds to `const T &`: a copy.
  if (stdFunction(fd, {"move"}) && c->getNumArgs() == 1) {
    const QualType t = c->getArg(0)->getType();
    const CXXRecordDecl *rd = t->getAsCXXRecordDecl();
    if (t.isConstQualified() && rd && rd->hasDefinition() && !rd->isTriviallyCopyable() && rd->hasMoveConstructor() &&
        once(c->getExprLoc()))
      diag(c->getExprLoc(), "std::move of something const does not move, it copies: make it non-const, or copy it "
                            "without std::move");
    return;
  }
  if (stdFunction(fd, {"accumulate", "reduce"}) && c->getNumArgs() >= 3 && fd->getNumParams() >= 3) {
    const QualType start = c->getArg(2)->getType().getNonReferenceType();
    const QualType element = elementOf(c->getArg(0)->getType());
    if (!element.isNull() && start->isIntegerType() && element->isArithmeticType() &&
        (element->isRealFloatingType() || ctx.getTypeSize(element) > ctx.getTypeSize(start)) && once(c->getExprLoc()))
      diag(c->getArg(2)->getExprLoc(), "the sum is computed in the type of its start value, %0, not in that of the "
                                       "elements, %1: start with a value of the type the sum needs")
          << start.getUnqualifiedType() << element.getUnqualifiedType();
    return;
  }
  // `s = 65`, `s += n`, `s.push_back(n)`
  const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd);
  if (md && c->getNumArgs() != 0 && fd->getNumParams() == 1 && isText(fd->getParamDecl(0)->getType()) &&
      (md->getOverloadedOperator() == OO_Equal || md->getOverloadedOperator() == OO_PlusEqual) &&
      numberAsCharacter(c->getArg(c->getNumArgs() - 1)) && once(c->getExprLoc()))
    diag(c->getExprLoc(), "the number becomes one character, not its digits: use std::to_string or to_chars, or write "
                          "the character");
  // A literal for a bool: true, always.
  for (unsigned i = 0; i < c->getNumArgs(); ++i) {
    const auto *cast = llvm::dyn_cast<ImplicitCastExpr>(c->getArg(i)->IgnoreParens());
    if (cast && cast->getCastKind() == CK_PointerToBoolean &&
        llvm::isa<StringLiteral>(cast->getSubExpr()->IgnoreParenImpCasts()) && once(cast->getExprLoc()))
      diag(cast->getExprLoc(), "the text is passed as a bool, and is always true: there is no overload for text, or a "
                               "better match hides it");
  }
  // `if (o)` asks whether there is a value.
  if (const auto *conv = llvm::dyn_cast_or_null<CXXConversionDecl>(md);
      conv && conv->getConversionType()->isBooleanType()) {
    const auto *spec = llvm::dyn_cast_or_null<ClassTemplateSpecializationDecl>(Facts::optionalClass(
        llvm::cast<CXXMemberCallExpr>(c)->getImplicitObjectArgument()->IgnoreParenImpCasts()->getType()));
    if (spec && spec->getTemplateArgs().size() > 0 && spec->getTemplateArgs()[0].getKind() == TemplateArgument::Type &&
        spec->getTemplateArgs()[0].getAsType()->isBooleanType() && !writtenOut(c, ctx) && once(c->getExprLoc()))
      diag(c->getExprLoc(), "this asks whether the optional<bool> has a value, not whether that is true: write "
                            "has_value(), or compare it with true");
  }
  if (!strict_)
    return;
  if (md && md->getOverloadedOperator() == OO_Subscript &&
      stdClass(c->getArg(0)->getType(), {"map", "unordered_map"})) {
    const DynTypedNodeList p = ctx.getParents(*c);
    const auto *read = p.empty() ? nullptr : p[0].get<ImplicitCastExpr>();
    if (read && (read->getCastKind() == CK_LValueToRValue || read->getType().isConstQualified()))
      diag(c->getExprLoc(), "[] of a map inserts the key if it is missing, also to read it: use find, at or contains");
  }
  const OverloadedOperatorKind op = fd->getOverloadedOperator();
  if ((op == OO_Less || op == OO_Greater || op == OO_LessEqual || op == OO_GreaterEqual) && c->getNumArgs() == 2 &&
      !Facts::optionalClass(c->getArg(0)->IgnoreParenImpCasts()->getType()) !=
          !Facts::optionalClass(c->getArg(1)->IgnoreParenImpCasts()->getType()))
    diag(c->getExprLoc(), "an optional without a value is less than every value: check for one first");
}

void SurpriseCheck::construct(const CXXConstructExpr *c) {
  if (c->isTypeDependent())
    return;
  const CXXRecordDecl *rd = c->getConstructor()->getParent();
  // `string{50, '*'}` is two characters.
  if (c->isStdInitListInitialization() && c->getNumArgs() != 0) {
    const Expr *list = plain(c->getArg(0));
    if (const auto *std = llvm::dyn_cast<CXXStdInitializerListExpr>(list))
      list = plain(std->getSubExpr());
    const auto *il = llvm::dyn_cast<InitListExpr>(list);
    if (il && il->getNumInits() == 2 && (numberAsCharacter(il->getInit(0)) || sizeLike(il->getInit(0))) &&
        once(c->getExprLoc()))
      diag(c->getExprLoc(),
           "braces make a %0 of these two elements, not of that many: use parentheses for a size and a "
           "value")
          << rd;
    return;
  }
  // `string('*', 50)`: 42 times the character 50.
  if (rd->isInStdNamespace() && rd->getDeclName().isIdentifier() && rd->getName() == "basic_string" &&
      c->getNumArgs() >= 2 && isText(c->getArg(0)->IgnoreParenImpCasts()->getType()) &&
      !c->getArg(0)->getType()->isPointerType() && numberAsCharacter(c->getArg(1)) && once(c->getExprLoc()))
    diag(c->getExprLoc(), "the number of characters comes first, then the character");
  // A base made from a derived object: the rest is cut off. Not where the derived class builds its own base.
  if (c->getConstructor()->isCopyOrMoveConstructor() && c->getConstructionKind() == CXXConstructionKind::Complete &&
      rd->isPolymorphic() && c->getNumArgs() != 0) {
    const Expr *from = c->getArg(0);
    if (const auto *moved = movedOperand(from))
      from = moved;
    for (from = from->IgnoreParens(); const auto *cast = llvm::dyn_cast<ImplicitCastExpr>(from);
         from = cast->getSubExpr()->IgnoreParens())
      if ((cast->getCastKind() == CK_DerivedToBase || cast->getCastKind() == CK_UncheckedDerivedToBase) &&
          once(c->getExprLoc())) {
        diag(c->getExprLoc(), "only the %0 of the %1 is copied, without its other members and overrides: pass a "
                              "reference or an owning pointer")
            << rd << cast->getSubExpr()->getType().getUnqualifiedType();
        break;
      }
  }
}

void SurpriseCheck::variable(const VarDecl *v) {
  const QualType t = v->getType();
  if (t->isDependentType() || v->isImplicit())
    return;
  // `unique_lock<mutex>(m);` declares m.
  if (const TypeSourceInfo *tsi = v->getTypeSourceInfo();
      tsi && !llvm::isa<ParmVarDecl>(v) && tsi->getTypeLoc().getAs<ParenTypeLoc>() && t->isRecordType() &&
      v->getInitStyle() != VarDecl::CInit && once(v->getLocation()))
    diag(v->getLocation(), "this declares a new variable %0 and does not use the one of that name: give the object a "
                           "name of its own, before the parentheses")
        << v;
  if (v->getInit() && t.getCanonicalType() != t && !t->isReferenceType() && v->getType()->getContainedAutoType() &&
      stdClass(t, {"_Bit_reference", "__bit_reference", "reference", "_Vb_reference"}) && once(v->getLocation()))
    diag(v->getLocation(), "%0 is no bool but refers to the bit, and changes with it: write bool instead of auto") << v;
  if (v->getType()->getContainedAutoType() && !t->isReferenceType() && stdClass(t, {"initializer_list"}) &&
      once(v->getLocation()))
    diag(v->getLocation(), "auto makes %0 an initializer_list of these braces: name the type, or leave the braces out")
        << v;
  // A std::thread that is destroyed while it can be joined ends the program.
  if (!stdClass(t, {"thread"}) || t->isReferenceType() || !v->isLocalVarDecl())
    return;
  const Expr *init = v->getInit() ? plain(v->getInit()) : nullptr;
  const auto *made = llvm::dyn_cast_or_null<CXXConstructExpr>(init);
  if (!made || made->getNumArgs() == 0 || made->getConstructor()->isCopyOrMoveConstructor())
    return;
  const auto *fn = llvm::dyn_cast<FunctionDecl>(v->getDeclContext());
  if (!fn || !fn->getBody())
    return;
  struct V : RecursiveASTVisitor<V> {
    const VarDecl *v = nullptr;
    unsigned uses = 0;
    bool VisitDeclRefExpr(DeclRefExpr *r) {
      uses += r->getDecl() == v ? 1U : 0U;
      return true;
    }
    bool VisitCXXMemberCallExpr(CXXMemberCallExpr *c) { // what neither joins nor detaches
      const auto *r = llvm::dyn_cast<DeclRefExpr>(c->getImplicitObjectArgument()->IgnoreParenImpCasts());
      const CXXMethodDecl *m = c->getMethodDecl();
      if (r && r->getDecl() == v && m && m->getDeclName().isIdentifier() &&
          (m->getName() == "get_id" || m->getName() == "joinable" || m->getName() == "native_handle"))
        --uses;
      return true;
    }
  } uses;
  uses.v = v;
  uses.TraverseStmt(fn->getBody());
  if (uses.uses == 0 && once(v->getLocation()))
    diag(v->getLocation(), "%0 is neither joined nor detached: its destructor ends the program; join it, or use "
                           "std::jthread")
        << v;
}

// A destructor that asks an optional member whether there is something to do, in a class whose move leaves it full:
// the work is done twice.
void SurpriseCheck::destructor(const CXXDestructorDecl *d) {
  const CXXRecordDecl *rd = d->getParent();
  if (!d->isUserProvided() || rd->isDependentContext())
    return;
  struct Uses : RecursiveASTVisitor<Uses> {
    llvm::SmallPtrSet<const FieldDecl *, 4> fields;
    bool VisitMemberExpr(MemberExpr *m) {
      if (const auto *f = llvm::dyn_cast<FieldDecl>(m->getMemberDecl()); f && Facts::optionalClass(f->getType()))
        fields.insert(f->getCanonicalDecl());
      return true;
    }
  } uses;
  uses.TraverseStmt(d->getBody());
  if (uses.fields.empty())
    return;
  const auto report = [&](SourceLocation at, const FieldDecl *f) {
    if (once(at))
      diag(at,
           "%0 still holds a value after the move, so the destructor of the object that was moved from uses it, too: "
           "move it with %select{.take()|std::exchange(..., std::nullopt)}1")
          << f << Facts::optionalClass(f->getType())->isInStdNamespace();
  };
  for (const CXXConstructorDecl *c : rd->ctors()) {
    if (!c->isMoveConstructor() || c->isDeleted())
      continue;
    const FunctionDecl *def = nullptr;
    if (c->isDefaulted()) {
      for (const FieldDecl *f : rd->fields())
        if (uses.fields.contains(f->getCanonicalDecl()))
          report(c->getLocation(), f);
    } else if (c->hasBody(def)) {
      for (const CXXCtorInitializer *init : llvm::cast<CXXConstructorDecl>(def)->inits()) {
        const FieldDecl *f = init->isMemberInitializer() ? init->getMember() : nullptr;
        if (!f || !uses.fields.contains(f->getCanonicalDecl()) || !init->isWritten())
          continue;
        const auto *k = llvm::dyn_cast<CXXConstructExpr>(plain(init->getInit()));
        if (!k || k->getNumArgs() != 1 || !movedOperand(k->getArg(0)) || emptied(def, f))
          continue;
        report(init->getSourceLocation(), f);
      }
    }
  }
}

// `for (const std::pair<K, V> &p : map)`: a map's elements are pair<const K, V>, so each is converted, into a copy.
void SurpriseCheck::overMap(const CXXForRangeStmt *loop) {
  const VarDecl *v = loop->getLoopVariable();
  if (!v || !v->getType()->isReferenceType() || v->getType()->isDependentType() || !v->getInit())
    return;
  const Expr *init = v->getInit()->IgnoreParens();
  if (const auto *c = llvm::dyn_cast<ExprWithCleanups>(init))
    init = c->getSubExpr()->IgnoreParens();
  while (const auto *cast = llvm::dyn_cast<ImplicitCastExpr>(init)) {
    if (cast->getCastKind() != CK_NoOp)
      return;
    init = cast->getSubExpr()->IgnoreParens();
  }
  const auto *temporary = llvm::dyn_cast<MaterializeTemporaryExpr>(init);
  if (!temporary)
    return;
  const Expr *e = plain(temporary);
  const auto *made = llvm::dyn_cast<CXXConstructExpr>(e);
  if (!made || made->getNumArgs() != 1)
    return;
  const Expr *from = made->getArg(0)->IgnoreParenImpCasts();
  if (from->isLValue() && from->getType()->isRecordType() &&
      !v->getASTContext().hasSameUnqualifiedType(from->getType(), made->getType()) && once(v->getLocation()))
    diag(v->getLocation(),
         "each element is a %0, so %1 refers to a converted copy, made anew each time: use const auto &")
        << from->getType().getUnqualifiedType() << v;
}

} // namespace reloco::tidy
