// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "UninitCheck.h"

#include "FactDb.h"

#include "clang/AST/ParentMapContext.h"
#include "clang/AST/RecursiveASTVisitor.h"
#include "clang/ASTMatchers/ASTMatchFinder.h"
#include "clang/Analysis/CFG.h"

#include "llvm/ADT/BitVector.h"

#include <functional>
#include <vector>

using namespace clang;
using namespace clang::ast_matchers;

namespace reloco::tidy {

namespace {

// How a use of a not yet initialized variable treats it.
enum class Use {
  read,   // its value is read: an error everywhere
  borrow, // it is handed out to be initialized: unsafe code only
  assign, // it is the target of an assignment as a whole: the assignment initializes it
  out,    // it is handed to an `Out<T>` parameter (a facts entry): the call initializes it
};

const Stmt *parentStmt(ASTContext &ctx, const Stmt *s, const Decl **decl = nullptr) {
  DynTypedNodeList ps = ctx.getParents(*s);
  if (ps.empty())
    return nullptr;
  if (decl)
    *decl = ps[0].get<Decl>();
  return ps[0].get<Stmt>();
}

bool mutableRef(QualType t) { return t->isLValueReferenceType() && !t.getNonReferenceType().isConstQualified(); }

// What the expression `e`, which names the variable, does with it.
// A member of a union, named directly (`u.m`, not `u.s.m`).
bool unionField(const MemberExpr *me) {
  const auto *fd = llvm::dyn_cast<FieldDecl>(me->getMemberDecl());
  return fd && fd->getParent()->isUnion() && !me->isArrow();
}

// The call's parameter that argument `arg` binds is `Out<T>` in a facts entry: the call initializes what it names.
bool outArgument(ASTContext &ctx, const Stmt *arg) {
  const Stmt *child = arg;
  for (const Stmt *p = parentStmt(ctx, child); p; child = p, p = parentStmt(ctx, child)) {
    if (llvm::isa<ParenExpr>(p) || llvm::isa<ImplicitCastExpr>(p))
      continue;
    const auto *c = llvm::dyn_cast<CallExpr>(p);
    const FunctionDecl *fd = c ? c->getDirectCallee() : nullptr;
    if (!fd)
      return false;
    for (unsigned i = 0; i < c->getNumArgs() && i < fd->getNumParams(); ++i)
      if (c->getArg(i) == child) {
        const facts::Param *fp = FactDb::get().paramOf(fd, i);
        return fp && fp->type && fp->type->kind == facts::Type::Kind::path && fp->type->path == "Out";
      }
    return false;
  }
  return false;
}

Use classify(ASTContext &ctx, const Expr *e) {
  const Stmt *child = e;
  bool member = false; // a member of the variable, not the variable itself
  for (;;) {
    const Decl *pd = nullptr;
    const Stmt *p = parentStmt(ctx, child, &pd);
    if (!p) {
      if (const auto *vd = llvm::dyn_cast_or_null<VarDecl>(pd)) // `int &r = x;`, `int y = x;`
        return mutableRef(vd->getType()) ? Use::borrow : Use::read;
      return Use::read;
    }
    if (llvm::isa<ParenExpr>(p)) {
      child = p;
      continue;
    }
    if (const auto *ic = llvm::dyn_cast<ImplicitCastExpr>(p)) {
      switch (ic->getCastKind()) {
      case CK_LValueToRValue:
        return Use::read;
      case CK_ArrayToPointerDecay:
        return Use::borrow;
      case CK_NoOp:
      case CK_DerivedToBase:
      case CK_UncheckedDerivedToBase:
        child = p;
        continue;
      default:
        return Use::read;
      }
    }
    if (const auto *me = llvm::dyn_cast<MemberExpr>(p)) {
      if (me->getBase()->IgnoreParenImpCasts() != child && me->getBase() != child)
        return Use::read;
      if (llvm::isa<CXXMethodDecl>(me->getMemberDecl())) { // `x.f()`: a const member reads, others may write
        const auto *md = llvm::cast<CXXMethodDecl>(me->getMemberDecl());
        return md->isConst() ? Use::read : Use::borrow;
      }
      // Assigning a union variable's member assigns the whole union (the member becomes the active one).
      if (!member && unionField(me)) {
        child = p;
        continue;
      }
      member = true;
      child = p;
      continue;
    }
    if (const auto *bo = llvm::dyn_cast<BinaryOperator>(p)) {
      if (bo->getOpcode() == BO_Assign && bo->getLHS()->IgnoreParens() == child)
        return member ? Use::borrow : Use::assign;
      if (bo->getOpcode() == BO_Comma && bo->getLHS()->IgnoreParens() == child)
        return Use::read;
      return Use::read;
    }
    if (const auto *uo = llvm::dyn_cast<UnaryOperator>(p)) {
      if (uo->getOpcode() == UO_AddrOf) // `&x` for an `Out<T>` parameter: the call initializes x
        return !member && outArgument(ctx, uo) ? Use::out : Use::borrow;
      return Use::read;
    }
    if (const auto *oc = llvm::dyn_cast<CXXOperatorCallExpr>(p)) {
      if (oc->getNumArgs() > 0 && oc->getArg(0)->IgnoreParens() == child) {
        if (oc->getOperator() == OO_Equal)
          return member ? Use::borrow : Use::assign;
        if (const auto *md = llvm::dyn_cast_or_null<CXXMethodDecl>(oc->getDirectCallee()))
          return md->isConst() ? Use::read : Use::borrow;
      }
    }
    auto byParam = [&](const FunctionDecl *fd, unsigned i) {
      if (!fd || i >= fd->getNumParams())
        return Use::read; // a variadic argument is copied
      return mutableRef(fd->getParamDecl(i)->getType()) ? Use::borrow : Use::read;
    };
    if (const auto *c = llvm::dyn_cast<CallExpr>(p)) {
      const unsigned shift =
          llvm::isa<CXXOperatorCallExpr>(c) && llvm::isa_and_nonnull<CXXMethodDecl>(c->getDirectCallee()) ? 1 : 0;
      for (unsigned i = 0; i < c->getNumArgs(); ++i)
        if (c->getArg(i)->IgnoreParens() == child) {
          if (i >= shift && !member && outArgument(ctx, c->getArg(i))) // `x` for an `Out<T>` reference
            return Use::out;
          return i < shift ? Use::borrow : byParam(c->getDirectCallee(), i - shift);
        }
      return Use::read;
    }
    if (const auto *ce = llvm::dyn_cast<CXXConstructExpr>(p)) {
      for (unsigned i = 0; i < ce->getNumArgs(); ++i)
        if (ce->getArg(i)->IgnoreParens() == child)
          return byParam(ce->getConstructor(), i);
      return Use::read;
    }
    if (llvm::isa<ReturnStmt>(p))
      return Use::read;
    return Use::read;
  }
}

} // namespace

bool UninitCheck::indeterminate(QualType t) {
  t = t.getCanonicalType();
  if (t->isDependentType() || t->isReferenceType())
    return false;
  if (const ArrayType *at = t->getAsArrayTypeUnsafe())
    return indeterminate(at->getElementType());
  if (t->isScalarType())
    return true;
  const auto *rd = t->getAsCXXRecordDecl();
  if (!rd || !rd->hasDefinition())
    return false;
  rd = rd->getDefinition();
  if (auto it = records_.find(rd); it != records_.end())
    return it->second;
  records_[rd] = false;
  bool result = false;
  // A user-written default constructor answers for its class (its own fields are its constructor's concern).
  if (!rd->hasUserProvidedDefaultConstructor() && !rd->isLambda()) {
    for (const FieldDecl *f : rd->fields())
      if (!f->hasInClassInitializer() && !f->isUnnamedBitField() && !unsafeMark(f) && indeterminate(f->getType())) {
        result = true;
        break;
      }
    for (const CXXBaseSpecifier &b : rd->bases())
      if (!result)
        result = indeterminate(b.getType());
  }
  records_[rd] = result;
  return result;
}

namespace {

bool mentionsThis(const Stmt *s) {
  if (!s)
    return false;
  if (llvm::isa<CXXThisExpr>(s))
    return true;
  for (const Stmt *c : s->children())
    if (mentionsThis(c))
      return true;
  return false;
}

// The member `s` assigns as a whole, `m = e` or `this->m = e`, when `e` does not touch the object.
const FieldDecl *wholeMemberAssignment(const Stmt *s) {
  const Expr *lhs = nullptr;
  const Expr *rhs = nullptr;
  if (const auto *bo = llvm::dyn_cast<BinaryOperator>(s); bo && bo->getOpcode() == BO_Assign) {
    lhs = bo->getLHS();
    rhs = bo->getRHS();
  } else if (const auto *oc = llvm::dyn_cast<CXXOperatorCallExpr>(s);
             oc && oc->getOperator() == OO_Equal && oc->getNumArgs() == 2) {
    const auto *md = llvm::dyn_cast_or_null<CXXMethodDecl>(oc->getDirectCallee());
    if (!md || !md->isTrivial()) // a user-written operator= may read the object it assigns
      return nullptr;
    lhs = oc->getArg(0);
    rhs = oc->getArg(1);
  }
  if (!lhs || mentionsThis(rhs))
    return nullptr;
  const auto *me = llvm::dyn_cast<MemberExpr>(lhs->IgnoreParenImpCasts());
  if (!me || !llvm::isa<CXXThisExpr>(me->getBase()->IgnoreParenImpCasts()))
    return nullptr;
  return llvm::dyn_cast<FieldDecl>(me->getMemberDecl());
}

} // namespace

void UninitCheck::checkConstructor(const CXXConstructorDecl *ctor, ASTContext &ctx) {
  if (ctor->isDelegatingConstructor() || !ctor->isUserProvided())
    return;
  const CXXRecordDecl *rd = ctor->getParent();
  if (rd->isUnion() || rd->isLambda())
    return;
  llvm::DenseSet<const FieldDecl *> done;
  llvm::DenseSet<const Type *> doneBases;
  for (const CXXCtorInitializer *init : ctor->inits()) {
    if (!init->isWritten())
      continue; // an implicit default initialization leaves what it leaves
    if (const FieldDecl *f = init->getAnyMember())
      done.insert(f);
    else if (init->isBaseInitializer())
      doneBases.insert(init->getBaseClass()->getCanonicalTypeUnqualified().getTypePtr());
  }
  // The body's leading statements, unsafe blocks stepped into: whole-member assignments until the object is used.
  std::function<bool(const CompoundStmt *)> scan = [&](const CompoundStmt *cs) {
    for (const Stmt *s : cs->body()) {
      if (const auto *as = llvm::dyn_cast<AttributedStmt>(s))
        if (const auto *inner = llvm::dyn_cast<CompoundStmt>(as->getSubStmt())) {
          if (!scan(inner))
            return false;
          continue;
        }
      if (const FieldDecl *f = wholeMemberAssignment(s)) {
        done.insert(f);
        continue;
      }
      if (mentionsThis(s))
        return false; // the object is used: what is not initialized by now may be read
    }
    return true;
  };
  if (const auto *body = llvm::dyn_cast_or_null<CompoundStmt>(ctor->getBody()))
    scan(body);
  const SourceManager &sm = ctx.getSourceManager();
  // Each location once: an instantiated template repeats its pattern's constructor.
  for (const CXXBaseSpecifier &b : rd->bases()) {
    if (doneBases.count(b.getType()->getCanonicalTypeUnqualified().getTypePtr()) || !indeterminate(b.getType()))
      continue;
    if (!reported_.insert(sm.getExpansionLoc(ctor->getLocation()).getRawEncoding() ^ 0x5bd1e995u).second)
      continue;
    diag(ctor->getLocation(), "the constructor leaves base '%0' indeterminate: initialize it in the initializer "
                              "list")
        << b.getType().getAsString();
  }
  for (const FieldDecl *f : rd->fields()) {
    if (f->hasInClassInitializer() || f->isUnnamedBitField() || done.count(f) || unsafeMark(f))
      continue;
    if (const auto *frd = f->getType()->getAsRecordDecl(); frd && frd->isUnion())
      continue; // reading a union member is unsafe code's concern
    if (!indeterminate(f->getType()))
      continue;
    const unsigned key = sm.getExpansionLoc(ctor->getLocation()).getRawEncoding() * 31u +
                         sm.getExpansionLoc(f->getLocation()).getRawEncoding();
    if (!reported_.insert(key).second)
      continue;
    diag(ctor->getLocation(), "the constructor leaves member '%0' indeterminate: give it a default member "
                              "initializer, or initialize it in the initializer list")
        << f->getName();
    diag(f->getLocation(), "declared here", DiagnosticIDs::Note);
  }
}

// Rule C8: while a constructor or destructor runs, the object is only as derived as its class: a virtual call on
// it, made there or in a member function it calls, dispatches to that class's version. When that version is pure,
// there is nothing to run (undefined behaviour). Rust has no constructors: a trait object exists only once its value
// is complete.
void UninitCheck::checkConstructionDispatch(const CXXMethodDecl *special) {
  const CXXRecordDecl *rd = special->getParent();
  if (!rd->isPolymorphic())
    return;
  const SourceManager &sm = special->getASTContext().getSourceManager();
  llvm::SmallPtrSet<const FunctionDecl *, 8> seen;
  std::function<void(const FunctionDecl *, unsigned)> walk = [&](const FunctionDecl *fd, unsigned depth) {
    if (!fd || depth > 8 || !seen.insert(fd).second)
      return;
    const FunctionDecl *def = nullptr;
    if (!fd->hasBody(def) || !def)
      return;
    struct V : RecursiveASTVisitor<V> {
      llvm::SmallVector<const CXXMemberCallExpr *, 8> calls;
      bool VisitCXXMemberCallExpr(CXXMemberCallExpr *mc) {
        const Expr *obj = mc->getImplicitObjectArgument();
        const auto *me = llvm::dyn_cast<MemberExpr>(mc->getCallee()->IgnoreParens());
        if (obj && llvm::isa<CXXThisExpr>(obj->IgnoreParenImpCasts()) && me && !me->hasQualifier())
          calls.push_back(mc);
        return true;
      }
      bool TraverseLambdaExpr(LambdaExpr *) { return true; } // a closure may run later
    } v;
    v.TraverseStmt(def->getBody());
    for (const CXXMemberCallExpr *mc : v.calls) {
      const CXXMethodDecl *md = mc->getMethodDecl();
      if (!md)
        continue;
      if (md->isVirtual()) {
        // The version the call reaches in the class being built or destroyed.
        const CXXMethodDecl *target = md->getCorrespondingMethodInClass(rd);
        if (target && target->isPureVirtual()) {
          if (!reported_.insert(sm.getExpansionLoc(mc->getExprLoc()).getRawEncoding()).second)
            continue;
          diag(mc->getExprLoc(), "%0 is pure in %1, and this call runs while %2 builds or destroys the object, "
                                 "when it is only a %1: there is no %0 to call; do not reach virtual functions from "
                                 "constructors and destructors")
              << target << rd << special;
          continue;
        }
        if (target && target != md)
          md = target;
      }
      walk(md, depth + 1);
    }
  };
  walk(special, 0);
}

void UninitCheck::registerMatchers(MatchFinder *finder) {
  finder->addMatcher(functionDecl(isDefinition(), unless(isImplicit()), unless(isDefaulted())).bind("fn"), this);
}

void UninitCheck::check(const MatchFinder::MatchResult &result) {
  const auto *fn = result.Nodes.getNodeAs<FunctionDecl>("fn");
  ASTContext &ctx = *result.Context;
  const SourceManager &sm = ctx.getSourceManager();
  // A template is analyzed in its instantiations, where every type is known; each location is reported once.
  if (!fn || !fn->getBody() || fn->isDependentContext())
    return;
  if (sm.isInSystemHeader(sm.getExpansionLoc(fn->getLocation())))
    return;
  regions_->collect(ctx);
  if (const auto *ctor = llvm::dyn_cast<CXXConstructorDecl>(fn))
    checkConstructor(ctor, ctx);
  if (llvm::isa<CXXConstructorDecl>(fn) || llvm::isa<CXXDestructorDecl>(fn))
    checkConstructionDispatch(llvm::cast<CXXMethodDecl>(fn));

  // The locals the analysis follows: declared without making their value determinate.
  llvm::DenseMap<const VarDecl *, unsigned> index;
  std::vector<const VarDecl *> vars;
  auto tracked = [&](const VarDecl *vd) -> bool {
    if (!vd->isLocalVarDecl() || vd->isStaticLocal() || llvm::isa<ParmVarDecl>(vd) || vd->isExceptionVariable())
      return false;
    if (!indeterminate(vd->getType()))
      return false;
    const Expr *init = vd->getInit();
    if (!init)
      return true;
    // A default constructor the compiler provides, called without `{}` or `()`, leaves the members without
    // initializers as they were (the others it initializes).
    if (const auto *ce = llvm::dyn_cast<CXXConstructExpr>(init->IgnoreImplicit()))
      return !ce->getConstructor()->isUserProvided() && ce->getConstructor()->isDefaultConstructor() &&
             !ce->requiresZeroInitialization() && ce->getParenOrBraceRange().isInvalid() && !ce->isListInitialization();
    return false;
  };

  CFG::BuildOptions opts;
  opts.setAllAlwaysAdd();
  std::unique_ptr<CFG> cfg = ctx.getDiagnostics().hasUncompilableErrorOccurred()
                                 ? nullptr // no reliable flow graph of code that does not compile
                                 : CFG::buildCFG(fn, fn->getBody(), &ctx, opts);
  if (!cfg)
    return;
  for (const CFGBlock *b : *cfg)
    for (const CFGElement &el : *b)
      if (auto cs = el.getAs<CFGStmt>())
        if (const auto *ds = llvm::dyn_cast<DeclStmt>(cs->getStmt()))
          for (const Decl *d : ds->decls())
            if (const auto *vd = llvm::dyn_cast<VarDecl>(d); vd && !index.count(vd) && tracked(vd)) {
              index[vd] = vars.size();
              vars.push_back(vd);
            }
  if (vars.empty())
    return;

  // Unsafe code is a block (Rust 2024: an unsafe function's body is not unsafe code).
  auto inUnsafe = [&](SourceLocation loc) { return regions_->contains(sm, loc); };
  auto varOf = [&](const Expr *e) -> const VarDecl * {
    e = e->IgnoreParens();
    // `u.m = v` on a union variable initializes it: the written member becomes the active one (Rust: writing a union
    // field is safe).
    if (const auto *me = llvm::dyn_cast<MemberExpr>(e); me && unionField(me))
      e = me->getBase()->IgnoreParenImpCasts();
    if (const auto *dr = llvm::dyn_cast<DeclRefExpr>(e))
      if (const auto *vd = llvm::dyn_cast<VarDecl>(dr->getDecl()))
        if (index.count(vd))
          return vd;
    return nullptr;
  };

  // One element's effect on the variables that may still be uninitialized; `report` on the final pass.
  auto transfer = [&](const CFGElement &el, llvm::BitVector &maybe, bool report) {
    auto cs = el.getAs<CFGStmt>();
    if (!cs)
      return;
    const Stmt *s = cs->getStmt();
    if (const auto *ds = llvm::dyn_cast<DeclStmt>(s)) {
      for (const Decl *d : ds->decls())
        if (const auto *vd = llvm::dyn_cast<VarDecl>(d); vd && index.count(vd))
          maybe[index[vd]] = tracked(vd);
      return;
    }
    if (const auto *bo = llvm::dyn_cast<BinaryOperator>(s); bo && bo->getOpcode() == BO_Assign) {
      if (const VarDecl *vd = varOf(bo->getLHS()))
        maybe.reset(index[vd]);
      return;
    }
    if (const auto *oc = llvm::dyn_cast<CXXOperatorCallExpr>(s); oc && oc->getOperator() == OO_Equal) {
      if (const VarDecl *vd = varOf(oc->getArg(0)))
        maybe.reset(index[vd]);
      return;
    }
    auto use = [&](const VarDecl *vd, SourceLocation loc, Use how) {
      const unsigned i = index[vd];
      if (how == Use::out)
        maybe.reset(i); // initialized by the call
      if (!maybe.test(i) || how == Use::assign)
        return;
      maybe.reset(i); // one report per variable and path
      if (!report || (how == Use::borrow && inUnsafe(loc)))
        return;
      if (!reported_.insert(sm.getExpansionLoc(loc).getRawEncoding()).second)
        return;
      if (how == Use::read)
        diag(loc, "'%0' is read before it is initialized on some path: initialize it where it is declared, or "
                  "assign all of it on every path first")
            << vd->getName();
      else
        diag(loc, "'%0' is handed out before it is initialized: initialize it first, or mark the code "
                  "RELOCO_UNSAFE(\"why it gets initialized\")")
            << vd->getName();
    };
    if (const auto *dr = llvm::dyn_cast<DeclRefExpr>(s)) {
      if (const auto *vd = llvm::dyn_cast<VarDecl>(dr->getDecl()); vd && index.count(vd))
        use(vd, dr->getLocation(), classify(ctx, dr));
      return;
    }
    if (const auto *le = llvm::dyn_cast<LambdaExpr>(s)) {
      for (const LambdaCapture &c : le->captures())
        if (c.capturesVariable())
          if (const auto *vd = llvm::dyn_cast<VarDecl>(c.getCapturedVar()); vd && index.count(vd))
            use(vd, c.getLocation(), c.getCaptureKind() == LCK_ByCopy ? Use::read : Use::borrow);
    }
  };

  // Forward may-be-uninitialized analysis to a fixed point, then one pass that reports.
  const unsigned n = cfg->getNumBlockIDs();
  std::vector<llvm::BitVector> out(n, llvm::BitVector(vars.size()));
  std::vector<bool> seen(n, false);
  auto in = [&](const CFGBlock *b) {
    llvm::BitVector state(vars.size());
    for (const CFGBlock::AdjacentBlock &p : b->preds())
      if (const CFGBlock *pb = p.getReachableBlock(); pb && seen[pb->getBlockID()])
        state |= out[pb->getBlockID()];
    return state;
  };
  for (bool changed = true; changed;) {
    changed = false;
    for (const CFGBlock *b : *cfg) {
      llvm::BitVector state = in(b);
      for (const CFGElement &el : *b)
        transfer(el, state, false);
      if (!seen[b->getBlockID()] || state != out[b->getBlockID()]) {
        out[b->getBlockID()] = state;
        seen[b->getBlockID()] = true;
        changed = true;
      }
    }
  }
  for (const CFGBlock *b : *cfg) {
    llvm::BitVector state = in(b);
    for (const CFGElement &el : *b)
      transfer(el, state, true);
  }
}

} // namespace reloco::tidy
