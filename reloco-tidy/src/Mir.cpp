// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "Mir.h"
#include "BoundedCalls.h"
#include "FactDb.h"
#include "ReceiverUse.h"
#include "Unsafe.h"

#include "clang/AST/ParentMap.h"
#include "clang/AST/RecursiveASTVisitor.h"
#include "clang/AST/StmtCXX.h"
#include "clang/Analysis/CFG.h"
#include "clang/Basic/SourceManager.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"

#include <map>
#include <memory>
#include <optional>

using namespace clang;

namespace reloco::tidy {

bool PathStep::isCapture() const {
  const auto *rd = field_ ? llvm::dyn_cast<CXXRecordDecl>(field_->getParent()) : nullptr;
  return rd && rd->isLambda();
}

std::string Local::name() const {
  if (isThis)
    return "*this";
  if (!label.empty())
    return label;
  if (const auto *dd = llvm::dyn_cast_or_null<DecompositionDecl>(decl)) { // the hidden object of `auto [a, b]`
    std::string all = "[";
    for (const BindingDecl *b : dd->bindings())
      all += (all.size() > 1 ? ", " : "") + b->getNameAsString();
    return all + "]";
  }
  if (decl)
    return decl->getNameAsString();
  return "a temporary";
}

namespace {

bool isStdCall(const CallExpr *c, llvm::StringRef name) {
  const FunctionDecl *fd = c->getDirectCallee();
  return fd && fd->isInStdNamespace() && fd->getIdentifier() && fd->getName() == name;
}

// The object `std::move(x)`, `std::forward<T>(x)` or `std::move_if_noexcept(x)` names, or null.
const Expr *forwardedObject(const Expr *e) {
  const auto *c = llvm::dyn_cast<CallExpr>(e);
  return c && c->getNumArgs() == 1 &&
                 (isStdCall(c, "move") || isStdCall(c, "forward") || isStdCall(c, "move_if_noexcept"))
             ? c->getArg(0)
             : nullptr;
}

class Lowerer {
public:
  Lowerer(const FunctionDecl *fn, ASTContext &ctx, Facts &facts, Body &body)
      : fn_(fn), ctx_(ctx), facts_(facts), body_(body), pm_(fn->getBody()) {}

  bool run() {
    // Clang builds no reliable flow graph of code that does not compile (it may crash); its errors are reported anyway.
    if (ctx_.getDiagnostics().hasUncompilableErrorOccurred())
      return false;
    CFG::BuildOptions opts;
    opts.AddImplicitDtors = true;
    opts.AddTemporaryDtors = true;
    opts.AddLifetime = true;
    opts.AddInitializers = true;
    opts.setAllAlwaysAdd();
    cfg_ = CFG::buildCFG(fn_, fn_->getBody(), &ctx_, opts);
    if (!cfg_)
      return false;
    // Temporaries whose destructor the CFG runs: they end there; the others end with their full expression.
    for (const CFGBlock *b : *cfg_)
      for (const CFGElement &el : *b)
        if (auto td = el.getAs<CFGTemporaryDtor>())
          withDtor_.insert(td->getBindTemporaryExpr());
    body_.blocks.resize(cfg_->getNumBlockIDs());
    body_.entry = cfg_->getEntry().getBlockID();
    thisLocal_ = addLocal(Local{nullptr, nullptr, true});
    body_.locals[thisLocal_].escapes = true; // the object outlives its member function
    for (const ParmVarDecl *p : fn_->parameters())
      varLocal_[p] = addLocal(Local{p, nullptr, false});
    resultLocal_ = addLocal(exitLocal("the result"));
    outLocal_ = addLocal(exitLocal("what a parameter refers to"));
    globalLocal_ = addLocal(exitLocal("a global"));
    staticLocal_ = addLocal(
        exitLocal("what may keep it for the rest of the program (a thread, an any, a static: RELOCO_REQUIRE_STATIC)"));
    body_.locals[staticLocal_].staticOnly = true;
    struct RangeFors : RecursiveASTVisitor<RangeFors> {
      Lowerer *l;
      bool VisitCXXForRangeStmt(CXXForRangeStmt *f) {
        const auto *b = f->getBeginStmt() ? llvm::dyn_cast<VarDecl>(f->getBeginStmt()->getSingleDecl()) : nullptr;
        const auto *e = f->getEndStmt() ? llvm::dyn_cast<VarDecl>(f->getEndStmt()->getSingleDecl()) : nullptr;
        auto bl = b ? l->varLocal(b) : std::nullopt;
        auto el = e ? l->varLocal(e) : std::nullopt;
        if (bl && el)
          l->body_.rangeFor.push_back({*bl, *el});
        if (bl && f->getLoopVariable()) {
          l->rangeLoopVar_[f->getLoopVariable()] = *bl;
          if (auto v = l->varLocal(f->getLoopVariable()))
            l->body_.rangeElement[*v] = *bl;
        }
        return true;
      }
      // `auto [a, b] = tuple`: each hidden reference is a part of the hidden object of its own.
      bool VisitDecompositionDecl(DecompositionDecl *d) {
        uint64_t i = 0;
        for (const BindingDecl *b : d->bindings()) {
          if (const VarDecl *v = b->getHoldingVar())
            l->tupleParts_.insert({v, {d, PathStep::part(i, b->getType())}});
          ++i;
        }
        return true;
      }
    } rf;
    rf.l = this;
    rf.TraverseStmt(fn_->getBody());
    // In reverse ID order: clang builds a CFG bottom-up, so this goes from the entry and lowers declarations
    // before the ends of their scopes.
    for (auto bi = cfg_->rbegin(); bi != cfg_->rend(); ++bi) {
      const CFGBlock *b = *bi;
      Block &blk = body_.blocks[b->getBlockID()];
      for (const CFGBlock::AdjacentBlock &s : b->succs())
        if (const CFGBlock *sb = s.getReachableBlock())
          blk.succs.push_back(sb->getBlockID());
      for (const CFGBlock::AdjacentBlock &p : b->preds())
        if (const CFGBlock *pb = p.getReachableBlock())
          blk.preds.push_back(pb->getBlockID());
      ops_ = &blk.ops;
      for (const CFGElement &el : *b)
        element(el);
    }
    exit();
    return true;
  }

  static Local exitLocal(const char *label) {
    Local l;
    l.label = label;
    l.escapes = true;
    return l;
  }

  // At the exit, by-value parameters die, then what outlives the function is used: the result, what the parameters
  // refer to, the object (a member function's or constructor's), globals. A loan of a local or by-value parameter
  // any of them still holds has escaped the function (rule B4).
  void exit() {
    ops_ = &body_.blocks[cfg_->getExit().getBlockID()].ops;
    const SourceLocation at = fn_->getBody()->getEndLoc();
    for (const ParmVarDecl *p : fn_->parameters())
      if (!p->getType()->isReferenceType()) {
        drop(varLocal_[p], p->getType(), at);
        end(varLocal_[p], at);
      }
    for (LocalId id : {resultLocal_, outLocal_, globalLocal_, thisLocal_}) {
      Op use{Op::use};
      use.local = id;
      use.atExit = true;
      use.loc = at;
      emit(use);
    }
  }

  // What escapes into: the object a write through a parameter reaches, or a global the expression is rooted in.
  std::optional<LocalId> escapeTarget(const Expr *e, const std::optional<Place> &p) {
    if (p) {
      if (p->deref && body_.locals[p->root].decl && llvm::isa<ParmVarDecl>(body_.locals[p->root].decl))
        return outLocal_;
      return std::nullopt;
    }
    for (e = e->IgnoreParenImpCasts();;) {
      if (const auto *me = llvm::dyn_cast<MemberExpr>(e); me && !me->isArrow()) {
        e = me->getBase()->IgnoreParenImpCasts();
        continue;
      }
      break;
    }
    if (const auto *dre = llvm::dyn_cast<DeclRefExpr>(e))
      if (const auto *vd = llvm::dyn_cast<VarDecl>(dre->getDecl()); vd && vd->hasGlobalStorage())
        return globalLocal_;
    return std::nullopt;
  }

private:
  LocalId addLocal(Local l) {
    body_.locals.push_back(l);
    return static_cast<LocalId>(body_.locals.size() - 1);
  }

  std::optional<LocalId> varLocal(const ValueDecl *d) {
    const auto *vd = llvm::dyn_cast_or_null<VarDecl>(d);
    if (!vd || !vd->hasLocalStorage())
      return std::nullopt;
    if (auto it = varLocal_.find(vd); it != varLocal_.end())
      return it->second;
    if (vd->getDeclContext() != fn_)
      return std::nullopt; // captured from an enclosing function
    const LocalId id = addLocal(Local{vd, nullptr, false});
    varLocal_[vd] = id;
    return id;
  }

  // A variable as a place: a local, or in a closure's body a variable the closure captured, which is a member of
  // the closure object (`this`), behind a reference when captured by reference (Rust's closure environment).
  std::optional<Place> varPlace(const ValueDecl *d) {
    if (auto part = tupleParts_.find(d); part != tupleParts_.end()) {
      auto p = varPlace(part->second.first);
      if (p)
        p->path.push_back(part->second.second);
      return p;
    }
    if (auto id = varLocal(d)) {
      Place p;
      p.root = *id;
      p.deref = d->getType()->isReferenceType();
      return p;
    }
    const auto *md = llvm::dyn_cast<CXXMethodDecl>(fn_);
    if (!md || !md->getParent()->isLambda() || !d)
      return std::nullopt;
    buildCaptureFields();
    auto it = captureFields_.find(d);
    if (it == captureFields_.end())
      return std::nullopt;
    Place p;
    p.root = thisLocal_;
    p.path.push_back(it->second);
    p.deref = it->second->getType()->isReferenceType();
    return p;
  }

  void buildCaptureFields() {
    const auto *md = llvm::dyn_cast<CXXMethodDecl>(fn_);
    if (captureFieldsBuilt_ || !md || !md->getParent()->isLambda())
      return;
    captureFieldsBuilt_ = true;
    FieldDecl *thisField = nullptr;
    md->getParent()->getCaptureFields(captureFields_, thisField);
    thisCaptureField_ = thisField;
  }

  // Whether every use of `this` in closure @p le's body (nested closures included) names a field of it
  // (`this->f`, `f`): then @p fields gets those fields, once each.
  static bool thisFieldsOnly(const LambdaExpr *le, llvm::SmallVectorImpl<const FieldDecl *> &fields) {
    struct V : RecursiveASTVisitor<V> {
      llvm::SmallVectorImpl<const FieldDecl *> *fields;
      unsigned uses = 0;
      unsigned reads = 0;
      bool shouldVisitLambdaBody() const { return true; }
      bool VisitCXXThisExpr(CXXThisExpr *) {
        ++uses;
        return true;
      }
      bool VisitMemberExpr(MemberExpr *me) {
        if (!llvm::isa<CXXThisExpr>(me->getBase()->IgnoreParenImpCasts()))
          return true;
        const auto *fd = llvm::dyn_cast<FieldDecl>(me->getMemberDecl());
        if (!fd)
          return true; // a member function of the object: the whole of it (counted as a use, not a read)
        ++reads;
        if (std::find(fields->begin(), fields->end(), fd) == fields->end())
          fields->push_back(fd);
        return true;
      }
    } v;
    v.fields = &fields;
    v.TraverseStmt(le->getBody());
    return v.uses > 0 && v.uses == v.reads;
  }

  // The object `this` names. In a lambda's body it is the enclosing object, reached through the closure's captured
  // `this` (Rust: a closure capturing `self` holds a reference to it): its capture field, dereferenced.
  Place thisBase() {
    Place p;
    p.root = thisLocal_;
    buildCaptureFields();
    if (thisCaptureField_) {
      p.path.push_back(thisCaptureField_);
      p.deref = true;
    }
    return p;
  }

  // The temporary an expression materialises, keyed by its CXXBindTemporaryExpr when it has one.
  std::optional<LocalId> tempLocal(const Expr *e) {
    const Expr *key = nullptr;
    const MaterializeTemporaryExpr *mte = nullptr;
    if ((mte = llvm::dyn_cast<MaterializeTemporaryExpr>(e))) {
      const Expr *sub = mte->getSubExpr()->IgnoreImpCasts();
      key = llvm::isa<CXXBindTemporaryExpr>(sub) ? sub : mte;
    } else if (llvm::isa<CXXBindTemporaryExpr>(e)) {
      key = e;
      // The CFG visits it before the expression around it that says what keeps the temporary alive.
      const Stmt *parent = pm_.getParent(e);
      while (parent && llvm::isa<ImplicitCastExpr>(parent))
        parent = pm_.getParent(parent);
      mte = llvm::dyn_cast_or_null<MaterializeTemporaryExpr>(parent);
    }
    if (!key)
      return std::nullopt;
    if (auto it = tempLocal_.find(key); it != tempLocal_.end())
      return it->second;
    const LocalId id = addLocal(Local{nullptr, key, false});
    tempLocal_[key] = id;
    if (mte && mte->getExtendingDecl()) {
      extended_[mte->getExtendingDecl()].push_back(id);
    } else if (!withDtor_.count(llvm::dyn_cast<CXXBindTemporaryExpr>(key))) {
      // Ends with the full expression it belongs to.
      const Stmt *top = key;
      while (const Stmt *parent = pm_.getParent(top)) {
        if (!llvm::isa<Expr>(parent))
          break;
        top = parent;
      }
      // A declaration's temporaries end after it binds them; a return's after the result is bound (Rust: E0515,
      // the temporary is dropped while the returned borrow still refers to it).
      if (const Stmt *parent = pm_.getParent(top);
          parent && (llvm::isa<DeclStmt>(parent) || llvm::isa<ReturnStmt>(parent)))
        top = parent;
      // The CFG has no element of its own for the cleanups around an expression statement, only for the expression
      // inside them: that is where the statement's temporaries end.
      while (const auto *ec = llvm::dyn_cast<ExprWithCleanups>(top))
        top = ec->getSubExpr()->IgnoreParens();
      fullExprEnd_[top].push_back(id);
    }
    return id;
  }

  // The conditional that decides which place @p e names (`(c ? a : b).f`, `*(c ? p : q)`), if its branch is not taken
  // yet.
  const ConditionalOperator *choiceIn(const Expr *e) const {
    while (e) {
      e = e->IgnoreParens();
      if (const auto *co = llvm::dyn_cast<ConditionalOperator>(e)) {
        const auto it = choices_.find(co);
        if (it == choices_.end())
          return co;
        e = it->second;
      } else if (const auto *ce = llvm::dyn_cast<CastExpr>(e))
        e = ce->getSubExpr();
      else if (const auto *me = llvm::dyn_cast<MemberExpr>(e))
        e = me->getBase();
      else if (const auto *as = llvm::dyn_cast<ArraySubscriptExpr>(e))
        e = as->getBase();
      else if (const auto *u = llvm::dyn_cast<UnaryOperator>(e);
               u && (u->getOpcode() == UO_Deref || u->getOpcode() == UO_AddrOf))
        e = u->getSubExpr();
      else
        break;
    }
    return nullptr;
  }
  // Runs @p what for each place that @p e may name: what is stored may be in any of them, and none of them is known to
  // have lost what it had (Rust: `*(if c { &mut a } else { &mut b }) = x` stores through one borrow of either).
  template <typename What> void eachChoice(const Expr *e, const What &what) {
    const ConditionalOperator *co = choiceIn(e);
    if (!co) {
      what();
      return;
    }
    for (const Expr *branch : {co->getTrueExpr(), co->getFalseExpr()}) {
      choices_[co] = branch;
      eachChoice(e, what);
    }
    choices_.erase(co);
  }
  const Expr *branchOf(const Expr *e) const {
    while (e) {
      const auto *co = llvm::dyn_cast<ConditionalOperator>(e->IgnoreParens());
      const auto it = co ? choices_.find(co) : choices_.end();
      if (it == choices_.end())
        break;
      e = it->second;
    }
    return e;
  }

  // The place a glvalue designates, if it is rooted in a local, `this` or a temporary.
  std::optional<Place> placeOf(const Expr *e) {
    e = branchOf(e);
    if (!e)
      return std::nullopt;
    e = e->IgnoreParens();
    if (const auto *ic = llvm::dyn_cast<ImplicitCastExpr>(e)) {
      switch (ic->getCastKind()) {
      case CK_NoOp:
      case CK_DerivedToBase:
      case CK_UncheckedDerivedToBase:
        return placeOf(ic->getSubExpr());
      default:
        return std::nullopt;
      }
    }
    // `static_cast<const T &>(x)`, `static_cast<Base &>(x)`: the same object seen as another type.
    if (const auto *xc = llvm::dyn_cast<ExplicitCastExpr>(e); xc && xc->isGLValue()) {
      switch (xc->getCastKind()) {
      case CK_NoOp:
      case CK_DerivedToBase:
      case CK_UncheckedDerivedToBase:
        return placeOf(xc->getSubExpr());
      default:
        return std::nullopt;
      }
    }
    if (const Expr *bound = boundExpr(e)) {
      const auto *as = llvm::dyn_cast<ArraySubscriptExpr>(bound->IgnoreParenImpCasts());
      const auto index = as ? constIndex(as) : std::nullopt;
      if (!index)
        return placeOf(bound);
      auto p = placeOf(as->getBase()->IgnoreParenImpCasts()); // `auto &[a, b] = array;`
      if (p)
        p->path.push_back(PathStep::part(*index, as->getType()));
      return p;
    }
    if (const auto *dre = llvm::dyn_cast<DeclRefExpr>(e))
      return varPlace(dre->getDecl());
    if (const auto *me = llvm::dyn_cast<MemberExpr>(e)) {
      const auto *fd = llvm::dyn_cast<FieldDecl>(me->getMemberDecl());
      if (!fd)
        return std::nullopt;
      const Expr *base = me->getBase()->IgnoreParenImpCasts();
      if (me->isArrow()) {
        if (llvm::isa<CXXThisExpr>(base)) {
          Place p = thisBase();
          p.path.push_back(fd);
          return p;
        }
        // `box->f` is `(*box).f`: a field of what the owner holds.
        if (const Expr *owner = arrowOwner(me->getBase()))
          if (auto p = placeOf(owner)) {
            p->path.push_back(fd);
            return p;
          }
        auto p = derefPlace(me->getBase());
        if (p)
          p->path.push_back(fd);
        return p;
      }
      // Through a reference too: Rust's `&mut r.a` and `&mut r.b` are disjoint parts of `*r`. Past a reference
      // member the place is what it refers to, not part of the object (Rust's `*self.r`).
      auto p = placeOf(me->getBase());
      if (p) {
        p->path.push_back(fd);
        if (fd->getType()->isReferenceType())
          p->deref = true;
      }
      return p;
    }
    // An element of an array: a part of the array, which indexing borrows whole (Rust indexes an array or a slice
    // through the whole of it); through a pointer, the place it points to, as `*p` is.
    if (const auto *as = llvm::dyn_cast<ArraySubscriptExpr>(e)) {
      const Expr *base = as->getBase()->IgnoreParens();
      if (const auto *ic = llvm::dyn_cast<ImplicitCastExpr>(base); ic && ic->getCastKind() == CK_ArrayToPointerDecay) {
        auto p = placeOf(ic->getSubExpr());
        // A constant index names one element (moves track it apart from the others); any other the whole array.
        if (auto index = constIndex(as); p && index)
          p->path.push_back(PathStep::element(*index, as->getType()));
        return p;
      }
      return derefPlace(as->getBase());
    }
    // `std::move(x)`: x itself, as the cast it stands for.
    if (const Expr *x = forwardedObject(e))
      return placeOf(x);
    // What an owner holds (`*box`): the owner's own place, so its fields are the owner's parts (Rust's `Box`).
    if (const Expr *owner = ownerDerefObject(e); owner && e->isLValue())
      return placeOf(owner);
    // An element a borrowing object hands out (`*it`, `it->x` on an iterator class, `view[i]`): the place behind
    // that object, as `*p` is behind a pointer.
    if (const auto *call = llvm::dyn_cast<CallExpr>(e); call && e->isLValue()) {
      const auto *md = llvm::dyn_cast_or_null<CXXMethodDecl>(call->getDirectCallee());
      const Expr *obj = nullptr;
      if (const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(call))
        obj = mc->getImplicitObjectArgument();
      else if (llvm::isa<CXXOperatorCallExpr>(call) && md && call->getNumArgs() > 0)
        obj = call->getArg(0);
      // A closure's call is not an element it hands out: member() derives its result from the captures.
      if (md && obj && !md->getParent()->isLambda() && facts_.carrier(obj->getType().getNonReferenceType()) &&
          facts_.memberResult(md) == Facts::ResultFrom::objectsBorrows) // only what it borrows, not itself
        if (auto inner = placeOf(obj); inner && !inner->deref && inner->path.empty()) {
          Place p;
          p.root = inner->root;
          p.deref = true;
          return p;
        }
    }
    if (const auto *u = llvm::dyn_cast<UnaryOperator>(e); u && u->getOpcode() == UO_Deref)
      return derefPlace(u->getSubExpr());
    if (llvm::isa<MaterializeTemporaryExpr>(e) || llvm::isa<CXXBindTemporaryExpr>(e)) {
      if (auto id = tempLocal(e)) {
        Place p;
        p.root = *id;
        return p;
      }
    }
    return std::nullopt;
  }

  // The owner whose `operator*` or `operator->` an expression applies (`*box`, `box->f`'s `box`), when what it hands
  // out is part of the owner (Rust's `Box`: `(*b).x` and `(*b).y` are disjoint places, both parts of `b`). Only for
  // an owner whose own fields nothing here can name (none public, outside its members): there the content cannot be
  // confused with them. Inside its members, or for one with public fields, the result may be any part of the
  // object (a user `Deref`), so it stays a borrow of all of it.
  const Expr *ownerDerefObject(const Expr *e) {
    const auto *oc = llvm::dyn_cast<CXXOperatorCallExpr>(e->IgnoreParenImpCasts());
    if (!oc || oc->getNumArgs() != 1 || (oc->getOperator() != OO_Star && oc->getOperator() != OO_Arrow))
      return nullptr;
    const auto *md = llvm::dyn_cast_or_null<CXXMethodDecl>(oc->getDirectCallee());
    const Expr *obj = oc->getArg(0);
    if (!facts_.ownerDeref(md) || obj->getType()->isPointerType())
      return nullptr;
    const CXXRecordDecl *rd = md->getParent();
    for (const DeclContext *dc = fn_ ? fn_->getDeclContext() : nullptr; dc; dc = dc->getParent())
      if (const auto *in = llvm::dyn_cast<CXXRecordDecl>(dc); in && in->getCanonicalDecl() == rd->getCanonicalDecl())
        return nullptr;
    return obj;
  }

  // The owner whose `operator->` a pointer-valued expression is (`box->`), not a pointer loaded from what an owner
  // holds (`(*opt)->`, a raw pointer stored in an optional).
  const Expr *arrowOwner(const Expr *e) {
    const auto *oc = llvm::dyn_cast<CXXOperatorCallExpr>(e->IgnoreParens());
    return oc && oc->getOperator() == OO_Arrow ? ownerDerefObject(oc) : nullptr;
  }

  // `operator->` is `&**this`: what it points to is what the class's `operator*` hands out (an unsafe pointer
  // class's raw `operator->` result carries no lifetime of its own). A `[[gsl::Pointer]]` class's `->` reaches what
  // the pointer borrows (`value_ref`, Rust's `NonNull`).
  static const CXXMethodDecl *arrowAsStar(const CXXMethodDecl *md) {
    if (md->getOverloadedOperator() != OO_Arrow)
      return md;
    const CXXMethodDecl *star = nullptr;
    for (const auto *d : md->getParent()->decls()) {
      const auto *m = llvm::dyn_cast<CXXMethodDecl>(d);
      if (m && m->getOverloadedOperator() == OO_Star && m->getNumParams() == 0 && m->isConst() == md->isConst())
        star = m;
    }
    return star ? star : md;
  }

  // `g->` of a guard whose `->` reaches a field of the guard itself (a mapped `Ref<str>`'s view, `cell_borrow`): the
  // operator call, whose object is the guard. What it reaches is a part of the guard, alive only while the guard is.
  static const CXXOperatorCallExpr *guardArrowIntoItself(const Expr *e) {
    const auto *oc = llvm::dyn_cast<CXXOperatorCallExpr>(e->IgnoreParenImpCasts());
    if (!oc || oc->getOperator() != OO_Arrow || oc->getNumArgs() != 1)
      return nullptr;
    const auto *md = llvm::dyn_cast_or_null<CXXMethodDecl>(oc->getDirectCallee());
    return md && Facts::guard(md->getParent()) && Facts::arrowIntoItself(md) ? oc : nullptr;
  }

  // The local a pointer-valued expression is read from: `p`, `s.ptr`.
  // The place a pointer points to: what its local points to, or, for a pointer a closure captured by copy, what
  // that capture points to (the enclosing function's variable, as for a capture by reference).
  std::optional<Place> derefPlace(const Expr *e) {
    e = branchOf(e)->IgnoreParens();
    // `box->`: what the owner holds, a part of the owner (placeOf).
    if (const Expr *owner = arrowOwner(e))
      return placeOf(owner);
    // `g->` of a guard reaching into itself: a part of the guard (Rust: `Deref::deref(&g)`).
    if (const auto *oc = guardArrowIntoItself(e))
      return placeOf(oc->getArg(0));
    // `*this`: the object itself.
    if (llvm::isa<CXXThisExpr>(e->IgnoreParenImpCasts()))
      return thisBase();
    // A pointer a borrowing object hands out (`ref->f()` through `value_ref::operator->`, `it->x`): the place
    // behind that object, as for the reference it would hand out.
    if (const auto *call = llvm::dyn_cast<CallExpr>(e->IgnoreParenImpCasts());
        call && call->isPRValue() && call->getType()->isPointerType()) {
      const auto *md = llvm::dyn_cast_or_null<CXXMethodDecl>(call->getDirectCallee());
      const Expr *obj = nullptr;
      if (const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(call))
        obj = mc->getImplicitObjectArgument();
      else if (llvm::isa<CXXOperatorCallExpr>(call) && md && call->getNumArgs() > 0)
        obj = call->getArg(0);
      if (md && obj && !md->getParent()->isLambda() && facts_.carrier(obj->getType().getNonReferenceType()) &&
          (facts_.memberResult(arrowAsStar(md)) == Facts::ResultFrom::objectsBorrows ||
           (md->getOverloadedOperator() == OO_Arrow && Facts::copiesBorrow(md->getParent()))))
        if (auto inner = placeOf(obj); inner && !inner->deref && inner->path.empty()) {
          Place d;
          d.root = inner->root;
          d.deref = true;
          return d;
        }
    }
    if (const auto *ic = llvm::dyn_cast<ImplicitCastExpr>(e); ic && ic->getCastKind() == CK_LValueToRValue)
      if (auto p = placeOf(ic->getSubExpr())) {
        // What a raw pointer member points to is not part of the object holding it, and dereferencing it is unsafe
        // code's to justify (Rust's `*mut T` is not borrow-checked): an access through it is not tracked.
        if (!p->path.empty() && p->path.back().type()->isPointerType() && !p->path.front().isCapture())
          return std::nullopt;
        Place d;
        d.root = p->root;
        d.deref = true;
        if (p->deref)
          d.path = p->path; // through a pointer member of a referent: overlap() stops at that member
        else if (!p->path.empty() && p->path.front().isCapture())
          d.path.push_back(p->path.front());
        return d;
      }
    return std::nullopt;
  }

  std::optional<LocalId> pointerRoot(const Expr *e) {
    e = e->IgnoreParens();
    if (const auto *ic = llvm::dyn_cast<ImplicitCastExpr>(e); ic && ic->getCastKind() == CK_LValueToRValue)
      if (auto p = placeOf(ic->getSubExpr()))
        return p->root;
    return std::nullopt;
  }

  LoanId newLoan(const Place &p, SourceLocation at, bool weak = false) {
    Loan l;
    l.place = p;
    l.weak = weak;
    l.origin = at;
    const LoanId id = withSharedTwin(l);
    if (weak) {
      Loan strong = l;
      strong.weak = false;
      const LoanId sid = withSharedTwin(strong);
      body_.loans[id].strongTwin = sid;
      body_.loans[body_.loans[id].sharedTwin].strongTwin = body_.loans[sid].sharedTwin;
    }
    return id;
  }

  // Adds the loan, its shared twin (a shared loan is its own twin) and their raw twin.
  LoanId withSharedTwin(Loan l) {
    const auto id = static_cast<LoanId>(body_.loans.size());
    // A borrow of what a raw pointer points to has no lifetime Rust checks (`&*p` is unbounded): it conflicts with
    // nothing, and its pointee is no local that could die first.
    if (l.place.deref && !l.closure) {
      const Local &root = body_.locals[l.place.root];
      // A pointer, or a reference to one with a member path (`tail->next` for `node *&tail`): the path can only go
      // through the pointer.
      const QualType t = root.decl ? root.decl->getType() : QualType();
      if (root.decl && !root.isThis &&
          (t->isPointerType() ||
           (t->isReferenceType() && t.getNonReferenceType()->isPointerType() && !l.place.path.empty()))) {
        l.weak = true;
        l.throughRaw = true;
      }
    }
    l.sharedTwin = id + 1;
    l.rawTwin = id + 2;
    if (l.throughRaw)
      l.strongTwin = id; // stays weak where it is copied
    body_.loans.push_back(l);
    l.shared = true;
    if (l.throughRaw)
      l.strongTwin = id + 1;
    body_.loans.push_back(l);
    l.weak = true;
    l.sharedTwin = id + 2;
    l.strongTwin = id + 2; // kept where unseen code may use it, it stays raw
    body_.loans.push_back(l);
    return id;
  }

  // Loans of a glvalue that is borrowed (bound to a reference, its address taken).
  void bind(const Expr *e, Sources &out) {
    if (!e)
      return;
    e = e->IgnoreParens();
    // The cleanups around a full expression (`const Foo &f = id(Foo{3});`): what is bound is the expression inside,
    // a temporary the reference keeps alive until its own scope ends.
    if (const auto *ec = llvm::dyn_cast<ExprWithCleanups>(e)) {
      bind(ec->getSubExpr(), out);
      return;
    }
    if (const auto *co = llvm::dyn_cast<ConditionalOperator>(e)) {
      bind(co->getTrueExpr(), out);
      bind(co->getFalseExpr(), out);
      return;
    }
    // A call on the object itself (`deref()` in a member, Rust's `self.deref()`): a loan of the whole object.
    if (llvm::isa<CXXThisExpr>(e)) {
      out.push_back({Source::loan, newLoan(thisBase(), e->getBeginLoc())});
      return;
    }
    if (auto p = placeOf(e)) {
      if (p->deref) {
        // A reborrow (Rust: `&mut *data`): it carries what the reference or pointer refers to, and is a loan of the
        // referent itself, so using that referent conflicts with it even when nothing here owns it (a parameter).
        out.push_back({Source::copy, p->root});
        out.push_back({Source::loan, newLoan(*p, e->getBeginLoc())});
      } else
        out.push_back({Source::loan, newLoan(*p, e->getBeginLoc())});
      return;
    }
    if (const auto *ic = llvm::dyn_cast<ImplicitCastExpr>(e)) {
      // A pointer read out of an element (`(*opt)->f()`, `v[i]->f()`): the object is what the pointer points to,
      // which is what the pointer value carries, not the element holding it.
      if (ic->getCastKind() == CK_LValueToRValue && ic->getType()->isPointerType() && !placeOf(ic->getSubExpr())) {
        value(ic, out);
        return;
      }
      bind(ic->getSubExpr(), out);
      return;
    }
    // A member of the object a call designates (`v[0].f`, `(*p).f`): it lies in that object, so binding it borrows
    // what binding the object would (Rust: `&v[0].f` borrows as `&v[0]` does).
    if (const auto *me = llvm::dyn_cast<MemberExpr>(e); me && !me->isArrow() && me->getBase()->isGLValue()) {
      bind(me->getBase(), out);
      return;
    }
    // A member through a pointer a call returns (`c->f` through `operator->`): it lies in what that pointer
    // carries (Rust: `&c.f` through `Deref` borrows `c`), unless the member's own value says what it borrows.
    if (const auto *me = llvm::dyn_cast<MemberExpr>(e); me && me->isArrow()) {
      const size_t first = out.size();
      value(e, out);
      if (out.size() == first)
        value(me->getBase(), out);
      return;
    }
    value(e, out); // a call returning a reference: what that reference borrows
  }

  // Loans a value carries.
  void value(const Expr *e, Sources &out) {
    if (!e)
      return;
    e = e->IgnoreParens();
    if (const auto *ic = llvm::dyn_cast<ImplicitCastExpr>(e)) {
      if (ic->getCastKind() == CK_LValueToRValue) {
        if (facts_.carrier(ic->getType()))
          copyOf(ic->getSubExpr(), out);
        return;
      }
      if (ic->getCastKind() == CK_ArrayToPointerDecay) {
        bind(ic->getSubExpr(), out);
        return;
      }
      value(ic->getSubExpr(), out);
      return;
    }
    if (const auto *ce = llvm::dyn_cast<CastExpr>(e)) {
      value(ce->getSubExpr(), out);
      return;
    }
    if (const auto *mte = llvm::dyn_cast<MaterializeTemporaryExpr>(e)) {
      value(mte->getSubExpr(), out);
      return;
    }
    // `{a, b}` as a std::initializer_list (Rust's slice literal `&[a, b]`): it carries what its elements carry. Its
    // backing array lives through the call it is passed to, or as long as the list variable it initializes.
    if (const auto *sil = llvm::dyn_cast<CXXStdInitializerListExpr>(e)) {
      value(sil->getSubExpr(), out);
      return;
    }
    if (const auto *bt = llvm::dyn_cast<CXXBindTemporaryExpr>(e)) {
      value(bt->getSubExpr(), out);
      return;
    }
    if (const auto *ec = llvm::dyn_cast<ExprWithCleanups>(e)) {
      value(ec->getSubExpr(), out);
      return;
    }
    if (const auto *u = llvm::dyn_cast<UnaryOperator>(e)) {
      if (u->getOpcode() == UO_AddrOf)
        bind(u->getSubExpr(), out);
      return;
    }
    if (const auto *co = llvm::dyn_cast<ConditionalOperator>(e)) {
      value(co->getTrueExpr(), out);
      value(co->getFalseExpr(), out);
      return;
    }
    if (const auto *bo = llvm::dyn_cast<BinaryOperator>(e)) {
      if (bo->isAdditiveOp() && bo->getType()->isPointerType()) {
        value(bo->getLHS(), out);
        value(bo->getRHS(), out);
      }
      return;
    }
    if (const auto *le = llvm::dyn_cast<LambdaExpr>(e)) {
      auto init = le->capture_init_begin();
      for (const LambdaCapture &c : le->captures()) {
        const Expr *ie = init != le->capture_init_end() ? *init : nullptr;
        ++init;
        // `[this]`: a reborrow of the whole object, mutably when the body writes it (Rust: a closure using `self`
        // borrows `*self`, E0502 with a call lent `self.thing`). `[*this]` copies it.
        if (c.capturesThis() && c.getCaptureKind() == LCK_This && fn_ && llvm::isa<CXXMethodDecl>(fn_) &&
            !llvm::cast<CXXMethodDecl>(fn_)->isStatic()) {
          // Rust 2021 (RFC 2229): a closure that only reads fields of the object captures those places, not the
          // whole of it, so the object's other fields stay free (`let same = || self.a == self.b; self.out.write()`).
          llvm::SmallVector<const FieldDecl *, 4> fields;
          if ((!facts_.lambdaWritesThis(le) || !le->isGenericLambda()) && thisFieldsOnly(le, fields)) {
            for (const FieldDecl *fd : fields) {
              Place p = thisBase();
              p.path.push_back(fd);
              const LoanId id = newLoan(p, c.getLocation());
              body_.loans[id].closure = le;
              body_.loans[body_.loans[id].sharedTwin].closure = le;
              Source src{Source::loan, id};
              if (facts_.lambdaWritesThis(le) && facts_.bodyWrites(le->getBody(), fd))
                body_.loans[id].exclusive = true;
              else
                src.shared = true;
              out.push_back(src);
            }
            continue;
          }
          const LoanId id = newLoan(thisBase(), c.getLocation());
          body_.loans[id].closure = le;
          body_.loans[body_.loans[id].sharedTwin].closure = le;
          Source src{Source::loan, id};
          if (facts_.lambdaWritesThis(le))
            body_.loans[id].exclusive = true;
          else
            src.shared = true;
          out.push_back(src);
          continue;
        }
        if (!c.capturesVariable())
          continue;
        if (c.getCaptureKind() == LCK_ByRef) {
          if (auto p = varPlace(c.getCapturedVar())) {
            // Of a reference (or of what an enclosing closure captured by reference): a reborrow of what it refers
            // to, as `&*r`, which carries what the reference does.
            if (p->deref)
              out.push_back({Source::copy, p->root});
            // Rule B7: borrowed from here, mutably when the body writes it (Rust's FnMut capture by `&mut`).
            for (const Facts::CapturedPart &part : facts_.capturedParts(le, c.getCapturedVar())) {
              Place of = *p;
              of.path.append(part.path.begin(), part.path.end());
              const LoanId id = newLoan(of, c.getLocation());
              body_.loans[id].closure = le;
              body_.loans[body_.loans[id].sharedTwin].closure = le;
              Source src{Source::loan, id};
              if (part.writes)
                body_.loans[id].exclusive = true;
              else
                src.shared = true;
              out.push_back(src);
            }
          }
        } else if (ie) {
          value(ie, out);
        }
      }
      return;
    }
    if (const auto *ce = llvm::dyn_cast<CXXConstructExpr>(e)) {
      const CXXConstructorDecl *ctor = ce->getConstructor();
      if (!facts_.carrier(ce->getType()))
        return;
      if (ctor->isCopyOrMoveConstructor() && ce->getNumArgs() >= 1) {
        copyOf(ce->getArg(0), out);
        reborrowHandle(ce->getArg(0), out);
        return;
      }
      const size_t first = out.size();
      args(ctor, ce->arguments(), 0, out);
      // `value_ref<const T>(r)` of a `value_ref<T>`: Rust's `&*r` coercion, a shared reborrow.
      if (readOnlyCoercion(ctor))
        markShared(out, first);
      return;
    }
    if (const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(e)) {
      member(mc->getMethodDecl(), mc->getImplicitObjectArgument(), mc->arguments(), 0, out);
      return;
    }
    if (const auto *oc = llvm::dyn_cast<CXXOperatorCallExpr>(e)) {
      if (const auto *md = llvm::dyn_cast_or_null<CXXMethodDecl>(oc->getDirectCallee()); md && oc->getNumArgs() > 0) {
        member(md, oc->getArg(0), oc->arguments(), 1, out);
        return;
      }
    }
    if (const auto *c = llvm::dyn_cast<CallExpr>(e)) {
      if (const Expr *x = forwardedObject(c)) {
        copyOf(x, out);
        return;
      }
      // `reloco::ptr::from_mut(x)` (Rust's `&raw mut x`): a raw pointer, which keeps x from dangling but holds no
      // borrow that conflicts.
      if (rawAddress(c->getDirectCallee()) && c->getNumArgs() == 1) {
        const size_t first = out.size();
        bind(c->getArg(0), out);
        for (size_t i = first; i < out.size(); ++i)
          out[i].raw = true;
        return;
      }
      // The declared return type: a call's expression type drops the reference.
      if (const FunctionDecl *fd = c->getDirectCallee(); fd && facts_.carrier(fd->getReturnType()))
        args(fd, c->arguments(), 0, out);
      return;
    }
    if (const auto *ne = llvm::dyn_cast<CXXNewExpr>(e)) {
      value(ne->getInitializer(), out); // what the new object carries
      return;
    }
    // An aggregate carries what its members are initialised with: a reference member binds its initialiser (the
    // only glvalue initialiser), a value member copies.
    llvm::ArrayRef<Expr *> inits;
    if (const auto *il = llvm::dyn_cast<InitListExpr>(e))
      inits = il->inits();
    else if (const auto *pl = llvm::dyn_cast<CXXParenListInitExpr>(e))
      inits = pl->getInitExprs();
    if (!inits.empty() && facts_.carrier(e->getType())) {
      const auto *rd = e->getType()->getAsCXXRecordDecl();
      const bool plain = rd && rd->hasDefinition() && !rd->isUnion() && rd->getDefinition()->getNumBases() == 0;
      auto field = plain ? rd->getDefinition()->field_begin() : RecordDecl::field_iterator();
      for (const Expr *i : inits) {
        const size_t first = out.size();
        if (i->isGLValue())
          bind(i, out);
        else
          value(i, out);
        if (!plain)
          continue;
        while (field != rd->getDefinition()->field_end() && field->isUnnamedBitField())
          ++field;
        if (field == rd->getDefinition()->field_end())
          break;
        // Each member keeps its own borrow, as a constructor's argument does (paramSlot).
        if (const FieldDecl *f = *field; facts_.slotOf(rd, f))
          for (size_t k = first; k < out.size(); ++k)
            out[k].into = {f};
        ++field;
      }
    }
  }

  // The loans of the value an expression designates when it is copied or moved: a local's loans, or a temporary's.
  void copyOf(const Expr *e, Sources &out) {
    // `g->f` (or `g->f.x`) of a guard reaching into itself: the field lives in the guard, so a copy of it carries a
    // borrow of the guard, not what the field itself borrows (the guard's own borrow, which ends with it).
    for (const Expr *at = e->IgnoreParenImpCasts(); const auto *me = llvm::dyn_cast<MemberExpr>(at);
         at = me->getBase()->IgnoreParenImpCasts())
      if (me->isArrow()) {
        if (const auto *oc = guardArrowIntoItself(me->getBase())) {
          bind(oc->getArg(0), out);
          return;
        }
        break;
      }
    if (auto p = placeOf(e)) {
      if (p->deref)
        out.push_back({Source::deref, p->root}); // a copy of what a reference refers to
      else if (body_.locals[p->root].temp && p->path.empty() && isTemporaryItself(e, body_.locals[p->root].temp))
        value(e, out); // a temporary carries what the expression that built it borrows
      else if (body_.locals[p->root].temp && p->path.empty())
        out.push_back({Source::copy, p->root}); // a part of a temporary (`*opt`): what the temporary carries
      else {
        out.push_back({Source::copy, p->root});
        selectFieldSlot(*p, out.back());
        if (!p->path.empty() && llvm::isa_and_nonnull<DecompositionDecl>(body_.locals[p->root].decl))
          out.back().part = p->path.front();
      }
      return;
    }
    if (e->isGLValue()) {
      pointeeCopy(e, out); // a call's reference result
      return;
    }
    value(e, out);
  }

  // A constructor of a read-only pointer class taking a `&mut`-like handle (`value_ref<const T>(value_ref<T>)`):
  // Rust's coercion of `&mut T` to `&T`, which reborrows shared and lends nothing mutably.
  // A copy of a `&mut`-like handle local (`value_ref<T>`) is a reborrow of what it refers to (Rust: `&mut T` is not
  // Copy; `let s: &mut T = r;` reborrows `*r`), so using the source while the copy is in use conflicts.
  void reborrowHandle(const Expr *e, Sources &out) {
    auto p = placeOf(e);
    if (!p || p->deref || !p->path.empty() || body_.locals[p->root].temp || !mutableHandle(e->getType()))
      return;
    p->deref = true;
    out.push_back({Source::loan, newLoan(*p, e->getBeginLoc())});
  }

  // A call that takes a `&mut`-like handle argument as a lend (Rust: passing `&mut *r`): not one that stores it as
  // the value it builds or is assigned (`node = next`, Rust's move of the reborrow into `node`).
  static bool lendsHandles(const FunctionDecl *fd) {
    return !llvm::isa<CXXConstructorDecl>(fd) && fd->getOverloadedOperator() != OO_Equal;
  }

  static bool readOnlyCoercion(const FunctionDecl *fd) {
    const auto *ctor = llvm::dyn_cast_or_null<CXXConstructorDecl>(fd);
    if (!ctor || ctor->getNumParams() != 1 || !mutableHandle(ctor->getParamDecl(0)->getType()))
      return false;
    const CXXRecordDecl *rd = ctor->getParent();
    const auto *pointer = rd->hasDefinition() ? rd->getDefinition()->getAttr<PointerAttr>() : nullptr;
    return pointer && !pointer->isImplicit() &&
           !mutableHandle(rd->getASTContext().getCanonicalTagType(rd));
  }

  // A copy of one member of a local (`b.report_`) carries only the borrows that member's slot holds, as a field of
  // a Rust struct carries only the lifetime parameters its own type names (`Builder<'a, 'r>`: moving `b.report`
  // out takes `'r`, not the `'a` of `b.views`). The deepest member on the path that holds slots of the local's
  // class (one, or several its own class splits into) selects; loans held in no known slot still go with it.
  void selectFieldSlot(const Place &p, Source &s) {
    const auto &local = body_.locals[p.root];
    if (p.deref || p.path.empty() || (!local.decl && !local.temp))
      return;
    const QualType type = local.decl ? local.decl->getType() : local.temp->getType();
    const CXXRecordDecl *rd = type.getNonReferenceType()->getAsCXXRecordDecl();
    if (!rd || rd->isLambda())
      return;
    for (auto it = p.path.rbegin(); it != p.path.rend(); ++it)
      if (const FieldDecl *f = it->field(); f && facts_.holdsSlotsOf(rd, f)) {
        s.select = {f};
        s.selectIn = rd;
        s.keepSlots = false;
        return;
      }
  }

  // Whether @p e designates the temporary @p temp itself (through materialization and binding), not a part of it
  // reached through an owner's `operator*` (`*opt`, whose place is the temporary as a whole).
  static bool isTemporaryItself(const Expr *e, const Expr *temp) {
    for (const Expr *at = e;;) {
      at = at->IgnoreParens();
      if (at == temp)
        return true;
      if (const auto *ic = llvm::dyn_cast<ImplicitCastExpr>(at))
        at = ic->getSubExpr();
      else if (const auto *mte = llvm::dyn_cast<MaterializeTemporaryExpr>(at))
        at = mte->getSubExpr();
      else if (const auto *bt = llvm::dyn_cast<CXXBindTemporaryExpr>(at))
        at = bt->getSubExpr();
      else
        return false;
    }
  }

  // What the object a reference or pointer value refers to carries: for each loan, what its place's local carries.
  void pointeeCopy(const Expr *e, Sources &out) {
    // `g->f()` of a guard whose `->` reaches a field of the guard itself (a mapped `Ref<str>`'s view): that value is
    // the guard's own pointer and lives only while the guard does (Rust: `Deref::deref(&g)` yields `&'g str`),
    // whatever it borrows; so the result borrows the guard. A guard pointing at a value stored elsewhere (a lock
    // guard's `T *`) passes on that value's own borrows, as `MutexGuard<C<'a>>` derefs to `&'g C<'a>`.
    if (guardArrowIntoItself(e)) {
      value(e, out);
      return;
    }
    if (auto root = pointerRoot(e)) {
      out.push_back({Source::deref, *root});
      return;
    }
    Sources refs;
    value(e, refs);
    // A member of what a call hands out (`c->content` through a `result`'s `operator->`, `f(x).content`): the object
    // it lies in is what that pointer or reference refers to, so it carries what that object does.
    const FieldDecl *member = nullptr;
    const size_t first = out.size();
    if (const auto *me = llvm::dyn_cast<MemberExpr>(e->IgnoreParenImpCasts()); me && refs.empty())
      if ((member = llvm::dyn_cast<FieldDecl>(me->getMemberDecl()))) {
        if (me->isArrow())
          value(me->getBase(), refs);
        else if (me->getBase()->isGLValue())
          pointeeCopy(me->getBase(), out);
      }
    for (const Source &s : refs) {
      if (s.kind == Source::loan) {
        const Place &place = body_.loans[s.id].place;
        out.push_back({place.deref ? Source::deref : Source::copy, place.root});
        if (!place.deref)
          selectFieldSlot(place, out.back()); // what a member referred to carries: its slot's
      } else
        out.push_back({Source::deref, s.id});
    }
    // Of a member with a lifetime of its own, only what that one holds.
    if (member)
      if (const auto *rd = llvm::dyn_cast<CXXRecordDecl>(member->getParent()); rd && facts_.holdsSlotsOf(rd, member))
        for (size_t i = first; i < out.size(); ++i)
          if (out[i].select.empty()) {
            out[i].select = {member};
            out[i].selectIn = rd;
            out[i].keepSlots = false;
          }
  }

  // The loans an argument passes on: for a reference parameter, a borrow of the argument when the callee keeps the
  // argument itself (an rvalue reference kept is a borrow of the temporary, as a `&T` of one is), and what the
  // argument carries when it keeps only that; by value, what it carries.
  void argument(QualType param, const Expr *a, bool itself, Sources &out) {
    if (param->isReferenceType()) {
      if (itself) {
        // A `const T&` the result borrows lends it shared (Rust: `fn f(a: &'a A) -> &'a mut T`).
        const size_t first = out.size();
        bind(a, out);
        if (param->getPointeeType().isConstQualified())
          markShared(out, first);
      }
      copyOf(a, out);
      return;
    }
    value(a, out);
  }

  template <typename R> void args(const FunctionDecl *fd, R range, unsigned skip, Sources &out) {
    unsigned i = 0;
    for (const Expr *a : range) {
      const unsigned idx = i++;
      if (idx < skip)
        continue;
      const unsigned p = idx - skip;
      if (p >= fd->getNumParams() || !facts_.paramFlows(fd, p))
        continue;
      const size_t first = out.size();
      // A closure the callee only calls (`Ref::map(g, |r| ...)`): the result takes what the closure's call returns,
      // not every borrow the closure holds.
      const CXXMethodDecl *called = nullptr;
      if (const LambdaExpr *le = closureOf(a); le && (called = facts_.onlyCalled(fd, p)) &&
                                               closureResultOf(le, called, a->getBeginLoc(), out))
        ;
      // Only what the argument's referents carry (an element copied out of a table): not the argument's own borrow
      // (Rust: `fn f<'t, 's>(ops: &'t [Op<'s>]) -> E<'s>`).
      else if (facts_.paramFlowsInner(fd, p))
        pointeeCopy(a, out);
      else
        argument(fd->getParamDecl(p)->getType(), a, facts_.paramFlows(fd, p, true), out);
      // Where the result keeps them: a slot of its own, the slots they had, or none known.
      const Facts::Slot slot = facts_.paramSlot(fd, p);
      for (size_t k = first; k < out.size(); ++k) {
        out[k].keepSlots = slot.kind == Facts::Slot::keep;
        out[k].into.clear();
        if (slot.kind == Facts::Slot::field)
          out[k].into.append(slot.members.begin(), slot.members.end());
      }
    }
  }

  template <typename R> void member(const CXXMethodDecl *md, const Expr *obj, R range, unsigned skip, Sources &out) {
    if (!md || !obj)
      return;
    const auto *closure = md->getParent();
    if (closure->isLambda()) {
      // What a closure's result refers to comes from its captures: a closure local's, or a lambda's called where it
      // is made (`auto r = [&v] { return f(v); }();`), as Rust infers a closure's result from its body.
      if (auto p = placeOf(obj); p && facts_.carrier(md->getReturnType())) {
        const LambdaExpr *le = closureOf(obj);
        if (!le || !closureResultOf(le, md, obj->getBeginLoc(), out))
          out.push_back({Source::copyStrong, p->root});
      }
      // A coroutine lambda's frame reads its captures through the closure object, which must outlive the frame
      // (Rust: an async closure's future borrows the closure), and keeps its reference parameters.
      if (const FunctionDecl *def = md->getDefinition();
          def && llvm::isa_and_nonnull<CoroutineBodyStmt>(def->getBody())) {
        if (closure->capture_size() > 0) // a closure without captures holds nothing the frame reads
          bind(obj, out);
        args(md, range, skip, out);
      }
      return;
    }
    const auto from = static_cast<int>(facts_.memberResult(md));
    // A const member function whose result borrows the object lends it shared (Rust: `fn f(&'a self) -> &'a mut T`),
    // and with it what the object borrows: reached through `&'a self`, a `&'b mut` field gives only shared access.
    // A view's const accessor that passes on only what the view borrows (`span::operator[] const`) keeps its kind.
    const size_t firstObject = out.size();
    const bool sharedSelf = md->isConst() && (from & static_cast<int>(Facts::ResultFrom::object));
    if (from & static_cast<int>(Facts::ResultFrom::object)) {
      // `p->f()`: the object is `*p`, a reborrow through the pointer (Rust: `(*p).f()`), not a borrow of `p`.
      auto pp = obj->getType()->isPointerType() && !llvm::isa<CXXThisExpr>(obj->IgnoreParenImpCasts())
                    ? placeOf(obj->IgnoreParenImpCasts())
                    : std::nullopt;
      if (const Expr *owner = arrowOwner(obj); owner && placeOf(owner)) {
        // `box->f()`: the object is what the owner holds, a part of the owner.
        out.push_back({Source::loan, newLoan(*placeOf(owner), obj->getBeginLoc())});
      } else if (pp && !pp->deref && pp->path.empty()) {
        pp->deref = true;
        out.push_back({Source::copy, pp->root});
        out.push_back({Source::loan, newLoan(*pp, obj->getBeginLoc())});
      } else {
        bind(obj, out);
      }
    }
    const bool pointer = obj->getType()->isPointerType() && !llvm::isa<CXXThisExpr>(obj->IgnoreParenImpCasts());
    if ((from & static_cast<int>(Facts::ResultFrom::objectsBorrows)) && !pointer && facts_.memberResultInner(md)) {
      // Only what the object's borrows refer to carry (an element it copies out of a table it views).
      pointeeCopy(obj, out);
    } else if (from & static_cast<int>(Facts::ResultFrom::objectsBorrows)) {
      const size_t first = out.size();
      // `p->f()`: the object is what the pointer points at.
      if (pointer)
        pointeeCopy(obj, out);
      else
        copyOf(obj, out);
      // A result read from some slots of the object carries only their borrows (Rust: `fn view(&self) -> View<'b>` of
      // a `Bound<'a, 'b>`).
      if (const auto slots = facts_.resultSlots(md); !slots.empty())
        selectSlots(md->getParent(), slots, first, out);
    }
    if (sharedSelf)
      markShared(out, firstObject);
    args(md, range, skip, out);
  }

  // Of what the object of class @p rd carries (the sources from @p first on), only what it holds in @p slots.
  void selectSlots(const CXXRecordDecl *rd, llvm::ArrayRef<const FieldDecl *> slots, size_t first, Sources &out) {
    size_t kept = first;
    for (size_t k = first; k < out.size(); ++k) {
      Source &s = out[k];
      if (s.into.empty()) {
        s.select.assign(slots.begin(), slots.end());
        s.selectIn = rd;
      } else if (llvm::none_of(s.into, [&](const FieldDecl *held) {
                   // A temporary (`Cutter(parts, memory).run()`): its constructor's arguments, which say where it
                   // holds them.
                   return !facts_.slotOf(rd, held) || llvm::any_of(slots, [&](const FieldDecl *f) {
                     return facts_.slotWithin(f, held) || facts_.slotsMix(rd, f, held);
                   });
                 })) {
        continue;
      }
      s.into.clear();
      s.keepSlots = false;
      if (kept != k)
        out[kept] = std::move(s);
      ++kept;
    }
    out.truncate(kept);
  }

  static void markShared(Sources &out, size_t first) {
    for (size_t k = first; k < out.size(); ++k)
      out[k].shared = true;
  }

  void emit(Op op) { ops_->push_back(std::move(op)); }

  // A parameter typed as the class's own iterator (`insert(const_iterator pos, ...)`, `erase(iterator)`): a position
  // in the object the call works on, as Rust's index into a Vec, not a borrow held while the object is written.
  static bool positionInObject(const FunctionDecl *fd, QualType pt) {
    const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd);
    if (!md)
      return false;
    for (QualType t = pt.getNonReferenceType(); const auto *td = t->getAs<TypedefType>();
         t = td->getDecl()->getUnderlyingType()) {
      const auto *ctx = llvm::dyn_cast<CXXRecordDecl>(td->getDecl()->getDeclContext());
      if (ctx && td->getDecl()->getName().contains("iterator") &&
          (ctx->getCanonicalDecl() == md->getParent()->getCanonicalDecl() || md->getParent()->isDerivedFrom(ctx)))
        return true;
    }
    return false;
  }

  // `p[i]` or `*p` of a raw pointer (not an array, not an iterator class).
  static bool throughRawPointer(const Expr *e) {
    e = e->IgnoreParenImpCasts();
    if (const auto *as = llvm::dyn_cast<ArraySubscriptExpr>(e)) {
      const auto *ic = llvm::dyn_cast<ImplicitCastExpr>(as->getBase()->IgnoreParens());
      return !(ic && ic->getCastKind() == CK_ArrayToPointerDecay);
    }
    if (const auto *uo = llvm::dyn_cast<UnaryOperator>(e))
      return uo->getOpcode() == UO_Deref;
    return false;
  }

  // The owner a value is reached through when that owner shares it (`(*rc).f`, `rc->f`, `*shared`): what it
  // hands out belongs to all its owners, so none of them may move it out (Rust: E0507, out of an `Rc`).
  const Expr *sharedOwnerDeref(const Expr *src) {
    const Expr *e = src->IgnoreParenImpCasts();
    for (const auto *me = llvm::dyn_cast<MemberExpr>(e); me; me = llvm::dyn_cast<MemberExpr>(e)) {
      e = me->getBase()->IgnoreParenImpCasts();
      if (me->isArrow())
        break;
    }
    const auto *oc = llvm::dyn_cast<CXXOperatorCallExpr>(e);
    if (!oc || oc->getNumArgs() != 1 || (oc->getOperator() != OO_Star && oc->getOperator() != OO_Arrow))
      return nullptr;
    const Expr *owner = oc->getArg(0)->IgnoreParenImpCasts(); // libstdc++'s `->` is a base's
    const CXXRecordDecl *rd = owner->getType()->getAsCXXRecordDecl();
    if (!rd)
      return nullptr;
    const bool shared =
        Facts::sharedOwner(rd) || (rd->isInStdNamespace() && rd->getIdentifier() && rd->getName() == "shared_ptr");
    return shared ? owner : nullptr;
  }

  // Where a move takes its value from, when that is not the function's to give away (Rust: E0507, E0509).
  Op::MoveOut moveOutOf(const Expr *src, const NamedDecl *&what) {
    if (isCopyType(src->getType()))
      return Op::MoveOut::none;
    if (sharedOwnerDeref(src))
      return Op::MoveOut::ofShared;
    auto p = placeOf(src);
    bool indexed = false;
    if (!p) {
      p = ownerOfElement(src);
      // What a call hands out by reference (`std::move(get())`): it lives on in what the call borrowed it from
      // (Rust: E0507, `*mut_ref()`).
      if (!p) {
        const auto *call = llvm::dyn_cast<CallExpr>(src->IgnoreParenImpCasts());
        const FunctionDecl *fd = call ? call->getDirectCallee() : nullptr;
        bool fromOwned = false; // `std::get<0>(t)` of a local the function owns: a part of it, moved out of it
        for (unsigned i = 0; call && i < call->getNumArgs(); ++i)
          if (auto ap = placeOf(call->getArg(i)); ap && !ap->deref && !body_.locals[ap->root].isThis)
            fromOwned = true;
        // A `const T &` is copied by std::move, not moved.
        if (fd && fd->getReturnType()->isLValueReferenceType() &&
            !fd->getReturnType()->getPointeeType().isConstQualified() && !fromOwned &&
            !llvm::isa<CXXMemberCallExpr, CXXOperatorCallExpr>(call)) {
          what = fd;
          return Op::MoveOut::returned;
        }
        return Op::MoveOut::none;
      }
      // `*box`, `opt.value()`: moving out of an owner the function owns consumes it (Rust's `*b` of a Box,
      // `opt.unwrap()`); an element picked by index stays in the container (E0507 for `v[i]`).
      const Expr *e = src->IgnoreParenImpCasts();
      for (const auto *me = llvm::dyn_cast<MemberExpr>(e); me && !me->isArrow(); me = llvm::dyn_cast<MemberExpr>(e))
        e = me->getBase()->IgnoreParenImpCasts();
      if (const auto *oc = llvm::dyn_cast<CXXOperatorCallExpr>(e))
        indexed = oc->getOperator() == OO_Subscript;
      else if (const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(e))
        if (const auto *md = mc->getMethodDecl(); md && md->getIdentifier())
          indexed = md->getName() == "at" || md->getName() == "front" || md->getName() == "back";
    }
    const Local &root = body_.locals[p->root];
    // An init-capture (`[i = std::move(i)]`) is the closure's member, named as a variable in its body.
    if (const auto *vd = llvm::dyn_cast_or_null<VarDecl>(root.decl); vd && vd->isInitCapture() && !p->deref) {
      const auto *md = llvm::dyn_cast<CXXMethodDecl>(fn_);
      if (md && md->getParent()->isLambda()) {
        what = vd;
        return Op::MoveOut::ofCapture;
      }
    }
    if (root.isThis) {
      const auto *md = llvm::dyn_cast<CXXMethodDecl>(fn_);
      if (p->path.empty() || !md)
        return Op::MoveOut::none;
      what = p->path.front().field(); // `this` is not an array: its first step is a member
      if (md->getParent()->isLambda()) {
        // A capture's member has no name: say which variable it captures.
        llvm::DenseMap<const ValueDecl *, FieldDecl *> fields;
        FieldDecl *thisField = nullptr;
        md->getParent()->getCaptureFields(fields, thisField);
        for (const auto &[var, field] : fields)
          if (field == p->path.front().field())
            what = var;
        return Op::MoveOut::ofCapture; // the closure may be called again (Rust: FnMut)
      }
      if (md->getRefQualifier() == RQ_RValue || llvm::isa<CXXDestructorDecl>(md))
        return Op::MoveOut::none; // `&&`-qualified: the object is the function's (Rust: `self`)
      return Op::MoveOut::ofSelf;
    }
    if (p->deref) {
      // An rvalue-reference parameter or variable owns what it refers to (Rust: a by-value `self` or parameter).
      if (root.decl && root.decl->getType()->isRValueReferenceType())
        return indexed ? Op::MoveOut::element : Op::MoveOut::none;
      return Op::MoveOut::behindRef;
    }
    if (indexed)
      return Op::MoveOut::element;
    // A member of a value whose destructor runs afterwards, and would see the member moved (E0509).
    for (const PathStep &step : p->path) {
      const FieldDecl *f = step.field();
      if (!f)
        continue; // an element of an array: the array has no destructor of its own
      const auto *rd = llvm::dyn_cast<CXXRecordDecl>(f->getParent());
      if (rd && rd->hasUserDeclaredDestructor() && !rd->isLambda()) {
        what = f;
        return Op::MoveOut::withDestructor;
      }
      if (f->getType()->isReferenceType() || f->getType()->isPointerType())
        break;
    }
    return Op::MoveOut::none;
  }

  // The reference member a write or mutable lend of `e` goes through after shared (const) access: `s.r` of a
  // `const S &s`, `this->r` in a const member function, `h.inner.r` past a `const H &h` (Rust: `&&mut T` gives only
  // shared access to the `T`). Null when the path is mutable all the way.
  const FieldDecl *sharedReferenceMember(const Expr *e) {
    llvm::SmallVector<const MemberExpr *, 4> chain;
    for (;;) {
      e = e->IgnoreParens();
      if (const auto *ic = llvm::dyn_cast<ImplicitCastExpr>(e);
          ic && (ic->getCastKind() == CK_NoOp || ic->getCastKind() == CK_DerivedToBase ||
                 ic->getCastKind() == CK_UncheckedDerivedToBase || ic->getCastKind() == CK_LValueToRValue)) {
        e = ic->getSubExpr();
        continue;
      }
      if (const auto *me = llvm::dyn_cast<MemberExpr>(e); me && llvm::isa<FieldDecl>(me->getMemberDecl())) {
        chain.push_back(me);
        e = me->getBase();
        continue;
      }
      break;
    }
    if (chain.empty())
      return nullptr;
    bool shared = false;
    if (const auto *dre = llvm::dyn_cast<DeclRefExpr>(e)) {
      const QualType t = dre->getDecl()->getType();
      shared = t.getNonReferenceType().isConstQualified();
    } else if (llvm::isa<CXXThisExpr>(e)) {
      shared = e->getType()->getPointeeType().isConstQualified();
    } else {
      return nullptr; // a temporary, a call's result: not a path the function borrowed through
    }
    for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
      const MemberExpr *me = *it;
      const QualType bt = me->isArrow() ? me->getBase()->getType()->getPointeeType() : me->getBase()->getType();
      if (bt.isConstQualified())
        shared = true;
      const auto *fd = llvm::cast<FieldDecl>(me->getMemberDecl());
      const QualType ft = fd->getType();
      if (ft->isLValueReferenceType()) {
        if (shared)
          return fd;
        if (ft->getPointeeType().isConstQualified())
          shared = true;
      }
    }
    return nullptr;
  }

  // Reports a write or mutable lend through a reference member reached by shared access (E0594, E0596).
  bool writeThroughShared(const Expr *e, bool lend, SourceLocation at) {
    const FieldDecl *fd = sharedReferenceMember(e);
    if (!fd)
      return false;
    Op op{Op::use};
    op.local = thisLocal_;
    op.place.root = thisLocal_;
    op.throughShared = fd;
    op.lend = lend;
    op.loc = at;
    emit(std::move(op));
    return true;
  }

  void access(const Expr *e, AccessKind kind, SourceLocation at) {
    eachChoice(e, [&] { accessOne(e, kind, at); });
  }
  void accessOne(const Expr *e, AccessKind kind, SourceLocation at) {
    if (kind == AccessKind::write)
      writeThroughShared(e, false, at);
    Op::MoveOut out = Op::MoveOut::none;
    if (kind == AccessKind::move) {
      const NamedDecl *what = nullptr;
      if (out = moveOutOf(e, what); out != Op::MoveOut::none) {
        Op op{Op::use};
        auto p = placeOf(e);
        if (const Expr *owner = sharedOwnerDeref(e); !p && owner)
          p = placeOf(owner);
        if (!p)
          p = ownerOfElement(e);
        op.local = p ? p->root : thisLocal_;
        op.place.root = op.local;
        op.moveOut = out; // BorrowCheck reports it and checks nothing else for this op
        op.moved = what;
        op.movedOptional = Facts::optionalMoved(e);
        op.loc = at;
        emit(std::move(op));
      }
    }
    auto p = placeOf(e);
    // An element an owner hands out (`*box`, `vec[i]`): writing it writes the owner (Rust's IndexMut, DerefMut).
    // Moving it out of an owner the function owns consumes the owner (Rust: `let z = *b;` moves out of the Box,
    // which no borrow of it may outlive and which is not used again until reassigned).
    if (!p && (kind == AccessKind::write || (kind == AccessKind::move && out == Op::MoveOut::none)))
      p = ownerOfElement(e);
    // The object of `p->f()`: what the pointer points to.
    if (!p && e->getType()->isPointerType())
      p = derefPlace(e);
    if (!p && e->getType()->isPointerType() && kind == AccessKind::write)
      p = ownerOfElement(e);
    if (!p)
      return;
    Op op{Op::write};
    op.place = *p;
    op.access = kind;
    op.loc = at;
    emit(std::move(op));
  }

  // Rust's Copy: trivially copyable and trivially destructible (Copy cannot have Drop, E0184). Moving one copies it,
  // so the source keeps its value. A dependent type is not known to be Copy.
  bool isCopyType(clang::QualType t) const {
    t = t.getNonReferenceType().getUnqualifiedType();
    if (t.isNull() || t->isDependentType() || t->isIncompleteType())
      return false;
    if (!t.isTriviallyCopyableType(ctx_) || t.isDestructedType() != clang::QualType::DK_none)
      return false;
    // Rust: Copy is opted into, and a type that cannot be copied never is. C++ calls a move-only type with a trivial
    // move trivially copyable: its deleted copy makes it moved, not copied.
    const auto *rd = t->getBaseElementTypeUnsafe()->getAsCXXRecordDecl();
    if (!rd || !rd->hasDefinition())
      return true;
    rd = rd->getDefinition();
    if (rd->needsImplicitCopyConstructor())
      return !rd->defaultedCopyConstructorIsDeleted();
    for (const CXXConstructorDecl *c : rd->ctors())
      if (c->isCopyConstructor() && !c->isDeleted())
        return true;
    return false;
  }

  // The local an xvalue `std::move(x)` / `static_cast<T &&>(x)` moves from.
  const Expr *movedFrom(const Expr *a) {
    a = a->IgnoreParenImpCasts();
    if (const auto *mt = llvm::dyn_cast<MaterializeTemporaryExpr>(a))
      a = mt->getSubExpr()->IgnoreParenImpCasts();
    if (const auto *c = llvm::dyn_cast<CallExpr>(a); c && isStdCall(c, "move") && c->getNumArgs() == 1)
      return c->getArg(0);
    if (const auto *sc = llvm::dyn_cast<CXXStaticCastExpr>(a); sc && sc->getType()->isRValueReferenceType())
      return sc->getSubExpr();
    if (a->isXValue())
      if (const auto *sc = llvm::dyn_cast<CastExpr>(a))
        return sc->getSubExpr();
    return nullptr;
  }

  // What a `&&`-qualified member called on `std::move(x)` takes: `x` itself (Rust: `fn value(self)`, as in
  // `if let Some(t) = maybe`), unless its type is copied rather than moved.
  const Expr *consumedObject(const CXXMethodDecl *md, const Expr *obj) {
    if (!md || !obj || md->getRefQualifier() != RQ_RValue)
      return nullptr;
    const Expr *src = movedFrom(obj);
    return src && !isCopyType(src->getType()) ? src : nullptr;
  }

  // An argument bound to a reference borrows from where it is evaluated until the call (Rust evaluates arguments
  // left to right, each borrow live until the call): a later argument that writes what it borrows conflicts with
  // it, as `v.get(v.push(2))` or `add(v[0], push_and_get(v))` do.
  template <typename R> void holdEvaluatedArguments(const FunctionDecl *fd, R range, unsigned skip, SourceLocation at) {
    llvm::SmallVector<const Expr *, 6> args(range.begin(), range.end());
    llvm::SmallVector<LocalId, 4> held;
    for (unsigned idx = skip; idx + 1 < args.size(); ++idx) {
      const unsigned p = idx - skip;
      if (p >= fd->getNumParams() || !fd->getParamDecl(p)->getType()->isLValueReferenceType())
        continue;
      const Expr *a = args[idx];
      auto it = evaluated_.find(a);
      for (const Expr *e = a; it == evaluated_.end() && e != e->IgnoreImplicit();) {
        e = e->IgnoreImplicit();
        it = evaluated_.find(e);
      }
      if (it == evaluated_.end() || it->second.first != ops_)
        continue;
      const std::size_t from = it->second.second;
      bool written = false;
      for (std::size_t k = from; k < ops_->size() && !written; ++k)
        written = (*ops_)[k].kind == Op::write || (*ops_)[k].kind == Op::assignThrough;
      if (!written)
        continue;
      Sources src;
      bind(a, src);
      if (src.empty())
        continue;
      Local l;
      l.label = "argument " + std::to_string(p + 1) + " of " + fd->getNameAsString();
      const LocalId id = addLocal(std::move(l));
      Op op{Op::assign};
      op.local = id;
      op.sources = std::move(src);
      op.loc = a->getBeginLoc();
      ops_->insert(ops_->begin() + static_cast<std::ptrdiff_t>(from), std::move(op));
      for (auto &[stmt, pos] : evaluated_)
        if (pos.first == ops_ && pos.second > from)
          ++pos.second;
      held.push_back(id);
    }
    for (LocalId id : held) {
      Op use{Op::use};
      use.local = id;
      use.loc = at;
      emit(use);
    }
  }

  // A closure's reference arguments are borrowed for its whole call (Rust: `test(&*ptr)` with a closure that
  // assigns `ptr`, E0502): what the closure writes through its captures conflicts with them.
  llvm::SmallVector<LocalId, 4> holdClosureArguments(const CXXMethodDecl *md, llvm::ArrayRef<const Expr *> args) {
    llvm::SmallVector<LocalId, 4> held;
    for (unsigned i = 0; i < args.size() && i < md->getNumParams(); ++i) {
      if (!md->getParamDecl(i)->getType()->isReferenceType())
        continue;
      Sources src;
      bind(args[i], src);
      if (src.empty())
        continue;
      Local l;
      l.label = "argument " + std::to_string(i + 1) + " of the closure";
      const LocalId id = addLocal(std::move(l));
      Op op{Op::assign};
      op.local = id;
      op.sources = std::move(src);
      op.loc = args[i]->getBeginLoc();
      emit(std::move(op));
      held.push_back(id);
    }
    return held;
  }

  void release(llvm::ArrayRef<LocalId> held, SourceLocation at) {
    for (LocalId id : held) {
      Op use{Op::use};
      use.local = id;
      use.loc = at;
      emit(use);
      end(id, at);
    }
  }

  // The object of a member call is borrowed before its arguments are evaluated, shared until the call (Rust's
  // two-phase borrow of `&mut self`, and `&self`): an argument may read it (`v.push(v.len())`), not change it
  // (`self.foo(self.bar())` with `bar(&mut self)`, E0499/E0502).
  void holdObjectWhileArguments(const FunctionDecl *fd, const Expr *obj, SourceLocation at) {
    if (!obj)
      return;
    auto it = evaluated_.find(obj);
    for (const Expr *e = obj; it == evaluated_.end() && e != e->IgnoreImplicit();) {
      e = e->IgnoreImplicit();
      it = evaluated_.find(e);
    }
    if (it == evaluated_.end() || it->second.first != ops_)
      return;
    const std::size_t from = it->second.second;
    bool written = false;
    for (std::size_t k = from; k < ops_->size() && !written; ++k)
      written = (*ops_)[k].kind == Op::write || (*ops_)[k].kind == Op::assignThrough;
    if (!written)
      return;
    Sources src;
    // `p->f(..)`: the object is what the pointer points to.
    const Expr *o = obj->IgnoreParenImpCasts();
    if (o->getType()->isPointerType() && !llvm::isa<CXXThisExpr>(o)) {
      if (auto d = derefPlace(obj))
        src.push_back({Source::loan, newLoan(*d, obj->getBeginLoc())});
    } else
      bind(obj, src);
    markShared(src, 0);
    if (src.empty())
      return;
    Local l;
    l.label = "the object of " + fd->getNameAsString();
    const LocalId id = addLocal(std::move(l));
    Op op{Op::assign};
    op.local = id;
    op.sources = std::move(src);
    op.loc = obj->getBeginLoc();
    ops_->insert(ops_->begin() + static_cast<std::ptrdiff_t>(from), std::move(op));
    for (auto &[stmt, pos] : evaluated_)
      if (pos.first == ops_ && pos.second > from)
        ++pos.second;
    Op use{Op::use};
    use.local = id;
    use.loc = at;
    emit(use);
    end(id, at);
  }

  // A function marked `[[clang::annotate("reloco_raw_address")]]` (reloco::ptr::from_mut, from_ref): it gives the
  // address of its argument as a raw pointer.
  static bool rawAddress(const FunctionDecl *fd) {
    if (!fd)
      return false;
    if (const FunctionDecl *p = fd->getTemplateInstantiationPattern())
      fd = p;
    for (const auto *an : fd->specific_attrs<AnnotateAttr>())
      if (an->getAnnotation() == "reloco_raw_address")
        return true;
    return false;
  }

  static bool coroutinePromise(const Expr *e) {
    const auto *dr = e ? llvm::dyn_cast<DeclRefExpr>(e->IgnoreParenImpCasts()) : nullptr;
    const auto *vd = dr ? llvm::dyn_cast<VarDecl>(dr->getDecl()) : nullptr;
    return vd && vd->isImplicit() && vd->getIdentifier() && vd->getName() == "__promise";
  }

  // A standard function whose `T &` parameter is a shared borrow by its definition (`std::as_const`).
  static bool sharedByDefinition(const FunctionDecl *fd) {
    return fd->isInStdNamespace() && fd->getIdentifier() && fd->getName() == "as_const";
  }

  // Parameter `p` is declared a forwarding reference (`T &&` of the function template's own parameter, or `auto &&`).
  static bool forwardingParam(const FunctionDecl *fd, unsigned p) {
    const FunctionDecl *pattern = fd->getTemplateInstantiationPattern();
    if (!pattern)
      return false;
    // The pattern's parameter that instantiated parameter `p`: a pack (`Args &&...args`) stands for as many as
    // the call has beyond the other parameters.
    const unsigned extra = fd->getNumParams() + 1 - std::min(fd->getNumParams() + 1, pattern->getNumParams());
    QualType t;
    for (unsigned i = 0, at = 0; i < pattern->getNumParams() && t.isNull(); ++i) {
      const ParmVarDecl *pp = pattern->getParamDecl(i);
      const unsigned covers = pp->isParameterPack() ? extra : 1;
      if (p < at + covers)
        t = pp->getType();
      at += covers;
    }
    if (t.isNull())
      return false;
    if (const auto *pe = t->getAs<PackExpansionType>())
      t = pe->getPattern();
    if (const auto *rr = t->getAs<RValueReferenceType>())
      return !rr->getPointeeType().hasQualifiers() &&
             (rr->getPointeeType()->getAs<TemplateTypeParmType>() || rr->getPointeeType()->getContainedAutoType());
    return false;
  }

  // Rule B1 through an object: a member that writes through what the object borrows mutably (`w.put(x)` with
  // `std::vector<int> &v` in w, `*it = x` on a back_insert_iterator) writes those borrowed places, as Rust's
  // `&mut self` call reaching a `&mut T` field. The object is the place a call returning it names (`*it`, `++it`).
  void writeThroughObject(const CXXMethodDecl *md, const Expr *obj, SourceLocation at) {
    eachChoice(obj, [&] { writeThroughObjectOne(md, obj, at); });
  }
  void writeThroughObjectOne(const CXXMethodDecl *md, const Expr *obj, SourceLocation at) {
    if (!md || !obj || !facts_.writesThroughBorrows(md))
      return;
    auto q = placeOf(objectItself(obj)->IgnoreImplicit());
    if (!q || q->deref)
      return;
    Op write{Op::write};
    write.place = *q;
    write.place.deref = true;
    write.access = AccessKind::write;
    write.loc = at;
    emit(std::move(write));
  }

  // The object a chain of members returning it names: `it` for `*it` and `++it` on an iterator whose `*` gives the
  // iterator itself (an inserter), `os` for `os << x`.
  const Expr *objectItself(const Expr *obj) {
    for (int depth = 0; depth < 8; ++depth) {
      const Expr *e = obj->IgnoreParenImpCasts();
      const CXXMethodDecl *inner = nullptr;
      const Expr *base = nullptr;
      if (const auto *oc = llvm::dyn_cast<CXXOperatorCallExpr>(e); oc && oc->getNumArgs() > 0) {
        inner = llvm::dyn_cast_or_null<CXXMethodDecl>(oc->getDirectCallee());
        base = oc->getArg(0);
      } else if (const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(e)) {
        inner = mc->getMethodDecl();
        base = mc->getImplicitObjectArgument();
      }
      if (!inner || !base || !inner->getReturnType()->isReferenceType() ||
          facts_.memberResult(inner) != Facts::ResultFrom::object)
        break;
      obj = base;
    }
    return obj;
  }

  // Effects of passing arguments: moves into rvalue-reference parameters, writes through non-const references.
  // Effects of a call: moves into rvalue-reference parameters, writes through non-const references, and (`obj`)
  // a write to the object a member function is called on. While the call runs, every other argument's borrows
  // are held: a callee that writes through one argument cannot know another one borrows the same object.
  template <typename R>
  void call(const FunctionDecl *fd, R range, unsigned skip, SourceLocation at, const Expr *obj = nullptr,
            AccessKind objAccess = AccessKind::write, const Expr *readObj = nullptr) {
    if (!fd)
      return;
    if (fd->isInStdNamespace() && fd->getIdentifier() && (fd->getName() == "move" || fd->getName() == "forward"))
      return;
    // The coroutine's own promise, reached only by the calls the compiler makes (`co_return e` is
    // `__promise.return_value(e)`, `co_await` its await_transform): no code names it, so nothing it lends conflicts.
    if (coroutinePromise(obj))
      obj = nullptr;
    if (coroutinePromise(readObj))
      readObj = nullptr;
    struct Effect {
      const Expr *target;
      AccessKind kind;
    };
    llvm::SmallVector<Effect, 2> effects;
    llvm::SmallVector<std::pair<unsigned, const Expr *>, 4> others; // arguments that are not written
    unsigned i = 0;
    for (const Expr *a : range) {
      const unsigned idx = i++;
      if (idx < skip)
        continue;
      const unsigned p = idx - skip;
      if (p >= fd->getNumParams())
        continue;
      const QualType pt = fd->getParamDecl(p)->getType();
      // A handle handed to what releases it (`fclose(f)`, an `Owned<T>` parameter): moved into the call, as Rust's
      // `fn fclose(f: Owned<FILE>)` takes it by value; a later use is a use after release.
      if (pt->isPointerType() && FactDb::get().releasesParam(fd, p) && ownedHandle(a, ctx_)) {
        effects.push_back({a->IgnoreParenImpCasts(), AccessKind::move});
        continue;
      }
      if (pt->isRValueReferenceType()) {
        if (const Expr *src = movedFrom(a)) {
          // A Copy type is copied, not moved (Rust: a move of an i32 leaves it usable): only a read.
          if (isCopyType(src->getType())) {
            others.push_back({p, a});
            continue;
          }
          effects.push_back({src, AccessKind::move});
          continue;
        }
      } else if (pt->isLValueReferenceType() && !pt->getPointeeType().isConstQualified() &&
                 (!forwardingParam(fd, p) || facts_.writesParam(fd, p)) && !sharedByDefinition(fd)) {
        // Rust's `&mut T` parameter lends the argument mutably, whatever the body does with it; a forwarding
        // reference deduced as `T &` is generic, and lends it as the body uses it. `std::as_const(x)` takes `T &`
        // only to hand back `const T &`: it is Rust's `&x`.
        effects.push_back({a, AccessKind::write});
        continue;
      }
      others.push_back({p, a});
    }
    if (obj)
      effects.push_back({obj, objAccess});
    // A closure handed to the call may run at any point in it (Rust: creating it borrows what it writes mutably):
    // what it writes through its captures is written by the call.
    llvm::SmallVector<std::pair<Place, const LambdaExpr *>, 2> closureWrites;
    {
      unsigned j = 0;
      for (const Expr *a : range)
        if (j++ >= skip)
          if (const LambdaExpr *le = closureOf(a))
            for (const ClosureBorrow &b : closureBorrows(le))
              if (b.writes && b.place.root != thisLocal_) // TODO: what is written through `[this]` (Rust: E0499, E0502)
                closureWrites.push_back({b.place, le});
    }
    holdEvaluatedArguments(fd, range, skip, at);
    // Handed to a thread (Rust's F: 'static): what the argument carries must live as long as the program.
    {
      unsigned j = 0;
      for (const Expr *a : range) {
        const unsigned idx = j++;
        // Declared (RELOCO_REQUIRE_STATIC, a facts entry's `&'static`), or, in unchecked code, what its body does.
        if (idx < skip || idx - skip >= fd->getNumParams() || !facts_.requiresStatic(fd, idx - skip))
          continue;
        Sources src;
        // A reference parameter declared so (`const T &x` marked RELOCO_REQUIRE_STATIC, Rust's `&'static T`) keeps
        // the reference itself; a forwarding one (`std::thread`'s `F &&`) is decay-copied, keeping what it carries.
        const FunctionDecl *declared =
            fd->getTemplateInstantiationPattern() ? fd->getTemplateInstantiationPattern() : fd;
        bool itself = !fd->isInStdNamespace() && idx - skip < declared->getNumParams() &&
                      declared->getParamDecl(idx - skip)->getType()->isLValueReferenceType();
        // This function's own reference parameter handed on: what it refers to is its caller's, held to it by the
        // parameter's own RELOCO_REQUIRE_STATIC, which the annotation check asks for.
        if (auto p = placeOf(a); itself && p && p->deref && p->path.empty() && body_.locals[p->root].decl &&
                                 llvm::isa<ParmVarDecl>(body_.locals[p->root].decl))
          itself = false;
        argument(fd->getParamDecl(idx - skip)->getType(), a, itself, src);
        if (src.empty())
          continue;
        Op op{Op::assignPartial};
        op.local = staticLocal_;
        op.sources = std::move(src);
        op.loc = a->getBeginLoc();
        emit(std::move(op));
      }
    }
    llvm::SmallVector<LocalId, 4> held;
    // Held in two rounds around the closures' writes: the other arguments first, so a closure that writes what one
    // borrows conflicts with it; the closures themselves after, so a closure's writes do not conflict with its own
    // captures.
    // A `&mut`-like handle argument (`value_ref<T>`) is a mutable reborrow held for the call.
    bool handles = false;
    for (auto [p, a] : others)
      handles = handles || (!fd->getParamDecl(p)->getType()->isReferenceType() &&
                            mutableHandle(fd->getParamDecl(p)->getType()) && lendsHandles(fd));
    auto hold = [&](bool closures) {
      if (effects.empty() && closureWrites.empty() && !handles)
        return;
      // The object of a member function that only reads it is borrowed shared for the call (Rust's `&self`): a
      // closure argument that writes it conflicts (`p.visit(|| p.x = 1)`).
      if (!closures && readObj) {
        Sources src;
        bind(readObj, src);
        markShared(src, 0);
        if (!src.empty()) {
          Local l;
          l.label = "the object of " + fd->getNameAsString();
          const LocalId id = addLocal(std::move(l));
          Op op{Op::assign};
          op.local = id;
          op.sources = std::move(src);
          op.loc = readObj->getBeginLoc();
          emit(std::move(op));
          held.push_back(id);
        }
      }
      for (auto [p, a] : others) {
        if ((closureOf(a) != nullptr) != closures)
          continue;
        const QualType pt = fd->getParamDecl(p)->getType();
        if (positionInObject(fd, pt))
          continue;
        Sources src;
        if (pt->isReferenceType()) {
          bind(a, src);
          // A reference to a place that itself borrows (a closure, a view, a temporary built from a borrow) holds
          // that borrow too for as long as the reference lives (Rust: `&'b Holder<'a>` needs 'a: 'b), so the
          // call's writes conflict with it: `run(ts, [&ts] { ... })` with `run(Stream &, F &&)`. The callee may
          // call a closure at any point, so its captures are borrowed for the whole call.
          if (auto q = placeOf(a); q && !q->deref && facts_.carrier(a->getType().getNonReferenceType()))
            src.push_back({Source::copyStrong, q->root});
        } else if (facts_.carrier(pt))
          value(a, src);
        if (src.empty())
          continue;
        // A `&mut`-like handle parameter (`value_ref<T>`) lends what the argument refers to mutably, whatever the
        // body does with it, as a `&mut T` parameter does: the handle's referent is written by the call.
        const bool handle = !pt->isReferenceType() && mutableHandle(pt) && lendsHandles(fd);
        if (auto q = placeOf(a->IgnoreImplicit()); handle && q && !q->deref && q->path.empty() &&
                                                   mutableHandle(a->IgnoreImplicit()->getType())) {
          Op write{Op::write};
          write.place = *q;
          write.place.deref = true;
          write.access = AccessKind::write;
          write.loc = a->getBeginLoc();
          emit(std::move(write));
        }
        Local l;
        l.label = "argument " + std::to_string(p + 1) + " of " + fd->getNameAsString();
        l.rawPointer = pt->isPointerType();
        const LocalId id = addLocal(std::move(l));
        Op op{Op::assign};
        op.local = id;
        op.sources = std::move(src);
        op.loc = a->getBeginLoc();
        emit(std::move(op));
        if (handle) {
          Op write{Op::write};
          write.place.root = id;
          write.place.deref = true;
          write.access = AccessKind::write;
          write.loc = a->getBeginLoc();
          emit(std::move(write));
        }
        held.push_back(id);
      }
    };
    hold(false);
    for (const auto &[pl, le] : closureWrites) {
      Op op{Op::write};
      op.place = pl;
      op.via = le;
      op.access = AccessKind::write;
      op.loc = at;
      emit(std::move(op));
    }
    hold(true);
    // What one closure writes and another one only reads: both borrows last for the whole call (Rust: E0502). If both
    // write it (E0499), taking the second borrow was the conflict, but not for closures written in the call and taken
    // by reference (`F &&`): those are only held once both are there. A closure's own loans do not count (`via`).
    auto heldByReference = [&](const LambdaExpr *le) {
      for (auto [p, a] : others)
        if (closureOf(a) == le)
          return fd->getParamDecl(p)->getType()->isReferenceType() && !a->IgnoreParenImpCasts()->isLValue() &&
                 !placeIsNamed(a);
      return false;
    };
    llvm::SmallPtrSet<const LambdaExpr *, 2> written; // whose conflicts with the later ones are reported
    for (const auto &[pl, le] : closureWrites) {
      bool sharedWithAnother = false;
      for (auto [p, a] : others)
        if (const LambdaExpr *other = closureOf(a); other && other != le)
          for (const ClosureBorrow &b : closureBorrows(other))
            sharedWithAnother |=
                overlap(pl, b.place) &&
                (!b.writes || (!written.count(other) && heldByReference(le) && heldByReference(other)));
      written.insert(le);
      if (!sharedWithAnother)
        continue;
      Op op{Op::write};
      op.place = pl;
      op.via = le;
      op.access = AccessKind::write;
      op.loc = at;
      emit(std::move(op));
    }
    // Each written argument (or the object) is a mutable borrow for the whole call: two that reach the same object
    // conflict (Rust's E0499, `foo.method(&mut foo)`). Its loan is taken after its own write.
    llvm::SmallVector<LocalId, 2> lentWhole;
    for (const Effect &e : effects) {
      if (e.kind == AccessKind::write)
        writeThroughShared(e.target, true, at); // lent `&mut` to the call
      access(e.target, e.kind, at);
      // What a call lent (`me().next(found_)`, whose result borrows `*this`) is no place of its own: its borrow is
      // live until this call, so it conflicts with what the other arguments borrow (Rust: E0499, E0502).
      const bool lent = e.kind == AccessKind::write && !held.empty() && lentByCall(e.target);
      if (e.kind != AccessKind::write || (effects.size() < 2 && !lent))
        continue;
      // A whole local lent `&mut` (`&'b mut Rule<'a>`) keeps what it holds alive for the call ('a: 'b): lending one
      // of those places as another argument conflicts with it (Rust: `run(&mut errors, &mut rule)`, E0499).
      if (auto p = placeOf(e.target); p && !p->deref && p->path.empty() && !body_.locals[p->root].temp)
        lentWhole.push_back(p->root);
      // Through a raw pointer (`swap(p[a], p[b])`): Rust's ptr::swap, which holds no borrow.
      if (throughRawPointer(e.target))
        continue;
      Sources src;
      bind(e.target, src);
      if (src.empty())
        continue;
      Local l;
      l.label = (e.target == obj ? "the object of " : "a mutable argument of ") + fd->getNameAsString();
      const LocalId id = addLocal(std::move(l));
      Op op{Op::assign};
      op.local = id;
      op.sources = std::move(src);
      op.loc = e.target->getBeginLoc();
      emit(std::move(op));
      if (lent) {
        Op write{Op::write};
        write.place.root = id;
        write.place.deref = true;
        write.access = AccessKind::write;
        write.loc = at;
        emit(std::move(write));
      }
      held.push_back(id);
    }
    for (LocalId id : lentWhole) {
      Op use{Op::use};
      use.local = id;
      use.loc = at;
      emit(use);
    }
    for (LocalId id : held) {
      Op use{Op::use};
      use.local = id;
      use.loc = at;
      emit(use);
      end(id, at);
    }
  }

  // Whether @p e is a `T &` into an object that the call returning it borrowed for it (`me()`, `part_of(x)`). Not one
  // that the object only held (`*refs[0]`, a handle): two of those may be disjoint (Rust: `let [a, b] = refs`).
  bool lentByCall(const Expr *e) {
    const auto *c = llvm::dyn_cast<CallExpr>(e->IgnoreParenImpCasts());
    const FunctionDecl *fd = c ? c->getDirectCallee() : nullptr;
    if (!fd || !c->isLValue() || c->getType().isConstQualified() || placeOf(e) || ownerOfElement(e) ||
        throughRawPointer(e))
      return false;
    const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd);
    if (md && md->isInstance())
      return (static_cast<int>(facts_.memberResult(md)) & static_cast<int>(Facts::ResultFrom::object)) != 0;
    for (unsigned i = 0; i < fd->getNumParams(); ++i) {
      const QualType t = fd->getParamDecl(i)->getType();
      if (t->isLValueReferenceType() && !t->getPointeeType().isConstQualified() && facts_.paramFlows(fd, i, true))
        return true;
    }
    return false;
  }

  // The fields a use of a local reaches (`x.a.f`): a use of only that part, for partial moves (Rust's `x.b` after
  // `drop(x.a)`). Empty: the whole local. Not through a reference: those parts are not the local's own.
  void usedPath(const DeclRefExpr *dre, llvm::SmallVectorImpl<PathStep> &path) {
    const Stmt *child = dre;
    bool arrow = false; // past an owner's `operator->`: the next member is reached with `->`
    for (const Stmt *parent = pm_.getParent(child); parent; child = parent, parent = pm_.getParent(parent)) {
      if (llvm::isa<ParenExpr>(parent) ||
          (llvm::isa<ImplicitCastExpr>(parent) && llvm::cast<ImplicitCastExpr>(parent)->getCastKind() == CK_NoOp))
        continue;
      // `(*box).f`, `box->f`: what the owner holds is its own part (placeOf).
      if (const auto *oc = llvm::dyn_cast<CXXOperatorCallExpr>(parent);
          oc && !arrow && ownerDerefObject(oc) &&
          oc->getArg(0)->IgnoreParenImpCasts() == llvm::cast<Expr>(child)->IgnoreParenImpCasts()) {
        arrow = oc->getOperator() == OO_Arrow;
        continue;
      }
      if (constElementStep(child, parent, path))
        continue;
      const auto *me = llvm::dyn_cast<MemberExpr>(parent);
      const auto *fd = me ? llvm::dyn_cast<FieldDecl>(me->getMemberDecl()) : nullptr;
      if (!fd || me->isArrow() != arrow ||
          me->getBase()->IgnoreParenImpCasts() != llvm::cast<Expr>(child)->IgnoreParenImpCasts() ||
          fd->getType()->isReferenceType())
        return;
      arrow = false;
      path.push_back(fd);
    }
  }

  // An element at a constant index of the array `child` names (`child[2]`, through its decay): appends that step
  // and moves `parent` to the subscript, so the walk goes on above it. The array is part of the place it is in.
  bool constElementStep(const Stmt *child, const Stmt *&parent, llvm::SmallVectorImpl<PathStep> &path) {
    const auto *decay = llvm::dyn_cast<ImplicitCastExpr>(parent);
    if (!decay || decay->getCastKind() != CK_ArrayToPointerDecay ||
        decay->getSubExpr()->IgnoreParens() != llvm::cast<Expr>(child)->IgnoreParens())
      return false;
    const auto *as = llvm::dyn_cast_or_null<ArraySubscriptExpr>(pm_.getParentIgnoreParens(decay));
    if (!as || as->getBase()->IgnoreParens() != decay)
      return false;
    auto index = constIndex(as);
    if (!index)
      return false;
    path.push_back(PathStep::element(*index, as->getType()));
    parent = as;
    return true;
  }

  // The index of a subscript when it is a constant (`a[2]`).
  std::optional<uint64_t> constIndex(const ArraySubscriptExpr *as) const {
    const Expr *idx = as->getIdx();
    if (idx->isValueDependent() || idx->isTypeDependent())
      return std::nullopt;
    if (auto v = idx->getIntegerConstantExpr(ctx_); v && !v->isNegative())
      return v->getZExtValue();
    return std::nullopt;
  }

  // The place a use of `this` reaches (`this->a.b`): its fields, and past a reference member the fields of what it
  // refers to (Rust: `self.work.litlen` and `&mut self.work.lengths` are disjoint). Empty: the whole object.
  void thisPath(const CXXThisExpr *te, Place &place) {
    const Stmt *child = te;
    bool first = true;
    for (const Stmt *parent = pm_.getParent(child); parent; child = parent, parent = pm_.getParent(parent)) {
      if (llvm::isa<ParenExpr>(parent) ||
          (llvm::isa<ImplicitCastExpr>(parent) && llvm::cast<ImplicitCastExpr>(parent)->getCastKind() == CK_NoOp))
        continue;
      if (!first && constElementStep(child, parent, place.path))
        continue;
      const auto *me = llvm::dyn_cast<MemberExpr>(parent);
      const auto *fd = me ? llvm::dyn_cast<FieldDecl>(me->getMemberDecl()) : nullptr;
      if (!fd || me->isArrow() != first ||
          me->getBase()->IgnoreParenImpCasts() != llvm::cast<Expr>(child)->IgnoreParenImpCasts())
        return;
      place.path.push_back(fd);
      // Built as placeOf builds `this->r.x`, so that a use and a loan of one place compare equal.
      if (!first && fd->getType()->isReferenceType())
        place.deref = true;
      first = false;
    }
  }

  // A cast after which the expression still names the whole object: a no-op, or a conversion to a base through
  // classes that add no data members (`shared_ptr` to libstdc++'s `__shared_ptr`, which holds all of it). A base with
  // members of the derived class beside it is only part of the object: assigning it leaves the rest as it was.
  static bool wholeObjectCast(const Stmt *s) {
    const auto *ic = llvm::dyn_cast<ImplicitCastExpr>(s);
    if (!ic)
      return false;
    if (ic->getCastKind() == CK_NoOp)
      return true;
    if (ic->getCastKind() != CK_DerivedToBase && ic->getCastKind() != CK_UncheckedDerivedToBase)
      return false;
    const CXXRecordDecl *cur = ic->getSubExpr()->getType()->getAsCXXRecordDecl();
    for (const CXXBaseSpecifier *b : ic->path()) {
      if (!cur || !cur->hasDefinition() || !cur->getDefinition()->field_empty() ||
          cur->getDefinition()->getNumBases() != 1)
        return false;
      cur = b->getType()->getAsCXXRecordDecl();
    }
    return cur != nullptr;
  }

  // Whether the DeclRefExpr is the whole left-hand side of an assignment: a definition, not a use.
  // Assigning to a reference writes what it refers to (Rust's `*r = v`): a use of the reference.
  bool assignedWhole(const DeclRefExpr *dre) {
    if (dre->getDecl()->getType()->isReferenceType())
      return false;
    const Stmt *child = dre;
    const Stmt *parent = pm_.getParent(child);
    while (parent && (llvm::isa<ParenExpr>(parent) || wholeObjectCast(parent))) {
      child = parent;
      parent = pm_.getParent(parent);
    }
    if (!parent)
      return false;
    if (const auto *bo = llvm::dyn_cast<BinaryOperator>(parent))
      return bo->getOpcode() == BO_Assign && bo->getLHS()->IgnoreParenImpCasts() == dre;
    if (const auto *oc = llvm::dyn_cast<CXXOperatorCallExpr>(parent))
      return oc->getOperator() == OO_Equal && oc->getNumArgs() == 2 && oc->getArg(0)->IgnoreParenImpCasts() == dre;
    if (const auto *me = llvm::dyn_cast<MemberExpr>(parent); me && !me->isArrow())
      if (const auto *mc = llvm::dyn_cast_or_null<CXXMemberCallExpr>(pm_.getParent(me)))
        return reinitialises(mc);
    return false;
  }

  // A call that gives the object a fresh value (Facts::reinitializes): an assignment, which a moved-from object may
  // take and which ends what the old value held.
  static bool reinitialises(const CXXMemberCallExpr *mc) { return mc && Facts::reinitializes(mc->getMethodDecl()); }

  // The object an element accessor hands a reference into (`v[i]`, `a.at(i).x`, `m[k]` on an owner): a write
  // through that reference stores into the object, as Rust's IndexMut does. Nested accessors reach the outermost
  // object with a place.
  std::optional<Place> ownerOfElement(const Expr *e, int depth = 0) {
    if (!e || depth > 8)
      return std::nullopt;
    e = e->IgnoreParenImpCasts();
    while (const auto *me = llvm::dyn_cast<MemberExpr>(e)) {
      if (me->isArrow())
        return std::nullopt;
      e = me->getBase()->IgnoreParenImpCasts();
    }
    const auto *call = llvm::dyn_cast<CallExpr>(e);
    // An element handed out by reference (`v[0]`), or by a pointer into the object (`arena.context()->release()`,
    // Rust's `DerefMut` through an accessor).
    if (!call || !(call->isLValue() || (depth == 0 && call->getType()->isPointerType())))
      return std::nullopt;
    const auto *md = llvm::dyn_cast_or_null<CXXMethodDecl>(call->getDirectCallee());
    const Expr *obj = nullptr;
    if (const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(call))
      obj = mc->getImplicitObjectArgument();
    else if (llvm::isa<CXXOperatorCallExpr>(call) && md && call->getNumArgs() > 0)
      obj = call->getArg(0);
    if (!md || !obj || obj->getType()->isPointerType() ||
        !(static_cast<int>(facts_.memberResult(md)) & static_cast<int>(Facts::ResultFrom::object)))
      return std::nullopt;
    // A mutable place an unsafe accessor hands out through shared access (`cell.get()`, Rust's
    // `UnsafeCell::get(&self) -> *mut T`): writing it changes the cell's interior, not the owner, so it conflicts
    // with no shared borrow of the owner; the unsafe call vouches for the rest.
    if (md->isConst() && inUnsafeTier(md)) {
      const QualType rt = md->getReturnType();
      if ((rt->isReferenceType() || rt->isPointerType()) && !rt->getPointeeType().isConstQualified())
        return std::nullopt;
    }
    if (auto p = placeOf(obj))
      return p;
    return ownerOfElement(obj, depth + 1);
  }

  void storeThrough(LocalId holder, Sources src, SourceLocation at, bool rawMember = false) {
    if (src.empty())
      return;
    Op op{Op::assignThrough};
    op.local = holder;
    op.rawMember = rawMember;
    op.sources = std::move(src);
    op.loc = at;
    emit(std::move(op));
  }

  // The view an element accessor hands a reference through (`view[i]`, `view.front().x` on a span): a write there
  // stores into what the view borrows.
  std::optional<Place> viewOfElement(const Expr *e) {
    e = e->IgnoreParenImpCasts();
    while (const auto *me = llvm::dyn_cast<MemberExpr>(e)) {
      if (me->isArrow())
        return std::nullopt;
      e = me->getBase()->IgnoreParenImpCasts();
    }
    const auto *call = llvm::dyn_cast<CallExpr>(e);
    if (!call || !call->isLValue())
      return std::nullopt;
    const auto *md = llvm::dyn_cast_or_null<CXXMethodDecl>(call->getDirectCallee());
    const Expr *obj = nullptr;
    if (const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(call))
      obj = mc->getImplicitObjectArgument();
    else if (llvm::isa<CXXOperatorCallExpr>(call) && md && call->getNumArgs() > 0)
      obj = call->getArg(0);
    if (!md || !obj || obj->getType()->isPointerType() || facts_.memberResult(md) != Facts::ResultFrom::objectsBorrows)
      return std::nullopt;
    return placeOf(obj);
  }

  void assignTo(const Expr *lhs, const Expr *rhs, bool isValue, SourceLocation at) {
    eachChoice(lhs, [&] { assignToOne(lhs, rhs, isValue, at); });
  }
  void assignToOne(const Expr *lhs, const Expr *rhs, bool isValue, SourceLocation at) {
    auto p = placeOf(lhs);
    if (!p && facts_.carrier(lhs->getType()))
      if (auto view = viewOfElement(lhs)) {
        Sources src;
        if (isValue)
          value(rhs, src);
        else
          copyOf(rhs, src);
        storeThrough(view->root, std::move(src), at);
        return;
      }
    if (!p && facts_.carrier(lhs->getType()))
      if (auto owner = ownerOfElement(lhs); owner && !owner->deref) {
        Sources src;
        if (isValue)
          value(rhs, src);
        else
          copyOf(rhs, src);
        if (!src.empty()) {
          Op op{Op::assignPartial};
          op.local = owner->root;
          op.sources = std::move(src);
          // A raw pointer element (`pointers[i] = &x`) holds no borrow that conflicts, as a raw pointer member.
          op.rawMember = Facts::rawPointerType(lhs->getType());
          op.rawRoot = owner->root;
          op.loc = at;
          emit(std::move(op));
        }
        return;
      }
    Sources src;
    if (facts_.carrier(lhs->getType())) {
      if (isValue)
        value(rhs, src);
      else
        copyOf(rhs, src);
    }
    const bool rawMember =
        p && ((!p->path.empty() && Facts::rawPointerType(p->path.back().type())) ||
              (llvm::isa<ArraySubscriptExpr>(lhs->IgnoreParenImpCasts()) && Facts::rawPointerType(lhs->getType())));
    if (auto target = escapeTarget(lhs, p); target && !src.empty()) {
      Op op{Op::assignPartial};
      op.local = *target;
      op.sources = src;
      op.rawMember = rawMember;
      op.rawRoot = p ? p->root : 0;
      op.loc = at;
      emit(std::move(op));
    }
    if (!p) {
      // An element an owner hands out (`*box = v`, `vec[i] = v`): writing it writes the owner (Rust's IndexMut).
      if (auto owner = ownerOfElement(lhs))
        access(lhs, AccessKind::write, at);
      return;
    }
    // A whole value with a destructor that uses its borrows is dropped before it is replaced (Rust drops the old
    // value of `x = v` first): its borrows are used here.
    if (!p->deref && p->path.empty() && !llvm::isa<ArraySubscriptExpr>(lhs->IgnoreParenImpCasts()) &&
        facts_.dropUses(lhs->getType())) {
      Op use{Op::dropUse};
      use.local = p->root;
      use.loc = at;
      emit(use);
    }
    Op write{Op::write};
    write.place = *p;
    write.access = AccessKind::write;
    write.loc = at;
    emit(write);
    if (p->deref) {
      // A write through a reference or pointer: the local itself keeps its loans, and what it refers to gets the
      // value's.
      storeThrough(p->root, std::move(src), at, rawMember);
      return;
    }
    // One element written: the others keep theirs.
    const bool element = llvm::isa<ArraySubscriptExpr>(lhs->IgnoreParenImpCasts());
    Op op{p->path.empty() && !element && choices_.empty() ? Op::assign : Op::assignPartial};
    op.local = p->root;
    op.sources = std::move(src);
    op.rawMember = rawMember;
    op.loc = at;
    emit(std::move(op));
  }

  void element(const CFGElement &el) {
    if (auto s = el.getAs<CFGStmt>()) {
      statement(s->getStmt());
      evaluated_[s->getStmt()] = {ops_, ops_->size()};
      if (auto it = fullExprEnd_.find(s->getStmt()); it != fullExprEnd_.end()) {
        for (LocalId t : it->second)
          end(t, s->getStmt()->getEndLoc());
        fullExprEnd_.erase(it);
      }
      return;
    }
    if (auto le = el.getAs<CFGLifetimeEnds>()) {
      const VarDecl *vd = le->getVarDecl();
      const SourceLocation at = le->getTriggerStmt()->getEndLoc();
      // Blocks are lowered in ID order, so a scope may end in a block lowered before the one declaring the variable.
      if (auto id = varLocal(vd)) {
        drop(*id, vd->getType(), at);
        end(*id, at);
      }
      if (auto it = extended_.find(vd); it != extended_.end())
        for (LocalId t : it->second)
          end(t, at);
      return;
    }
    if (auto td = el.getAs<CFGTemporaryDtor>()) {
      if (auto it = tempLocal_.find(td->getBindTemporaryExpr()); it != tempLocal_.end()) {
        // A return's temporaries are destroyed after the result is bound (Rust: E0515/E0716, the guard a returned
        // view borrows is dropped while the view still refers to it); the CFG runs their destructors first.
        if (const ReturnStmt *rs = enclosingReturn(td->getBindTemporaryExpr()))
          fullExprEnd_[rs].push_back(it->second);
        else
          end(it->second, td->getBindTemporaryExpr()->getEndLoc());
      }
      return;
    }
  }

  // The return statement whose value expression @p e is part of, if any.
  const ReturnStmt *enclosingReturn(const Expr *e) {
    const Stmt *top = e;
    while (const Stmt *parent = pm_.getParent(top)) {
      if (const auto *rs = llvm::dyn_cast<ReturnStmt>(parent))
        return rs;
      if (!llvm::isa<Expr>(parent))
        return nullptr;
      top = parent;
    }
    return nullptr;
  }

  // A value's destructor runs: it uses what the value borrows (Rust's drop check), and a user-written one gets the
  // object mutably (Rust's `Drop::drop(&mut self)`), so it may write what a reference member refers to
  // (Rust: E0713, a borrow through such a member must end before the destructor runs).
  void drop(LocalId id, QualType t, SourceLocation at) {
    if (facts_.dropUses(t)) {
      Op use{Op::dropUse};
      use.local = id;
      use.loc = at;
      emit(use);
    }
    if (!destructorWritesReferent(t))
      return;
    Op op{Op::write};
    op.place.root = id;
    op.place.deref = true;
    op.access = AccessKind::write;
    op.loc = at;
    emit(std::move(op));
  }

  // Whether destroying a value of type `t` runs a user-written destructor of a class with a reference member to
  // non-const: through an owner (`Box<Scribble>`), the destructor of what it holds runs too (Rust's drop check
  // looks through `Box`).
  bool destructorWritesReferent(QualType t, int depth = 0) {
    const auto *rd = t->getAsCXXRecordDecl();
    if (!rd || !rd->hasDefinition() || rd->isLambda() || depth > 4)
      return false;
    const CXXDestructorDecl *dd = rd->getDestructor();
    if (dd && dd->isUserProvided())
      for (const FieldDecl *f : rd->fields()) {
        const QualType ft = f->getType();
        // A pointer member is usually what the class owns (a container's buffer, which Rust's may_dangle covers).
        if (ft->isLValueReferenceType() && !ft->getPointeeType().isConstQualified())
          return true;
      }
    for (const auto *d : rd->decls())
      if (const auto *m = llvm::dyn_cast<CXXMethodDecl>(d);
          m && m->getOverloadedOperator() == OO_Star && m->getNumParams() == 0 &&
          m->getReturnType()->isLValueReferenceType() && facts_.memberResult(m) == Facts::ResultFrom::object)
        return destructorWritesReferent(m->getReturnType().getNonReferenceType(), depth + 1);
    return false;
  }

  void end(LocalId id, SourceLocation at) {
    Op op{Op::storageDead};
    op.local = id;
    op.loc = at;
    emit(std::move(op));
  }

  void statement(const Stmt *s) {
    if (llvm::isa<MaterializeTemporaryExpr>(s) || llvm::isa<CXXBindTemporaryExpr>(s)) {
      // A temporary is created: it carries what the expression that built it borrows.
      const auto *e = llvm::cast<Expr>(s);
      auto id = tempLocal(e);
      if (!id || !facts_.carrier(e->getType()) || !builtTemps_.insert(*id).second)
        return;
      Sources src;
      if (const auto *mt = llvm::dyn_cast<MaterializeTemporaryExpr>(e))
        value(mt->getSubExpr(), src);
      else
        value(llvm::cast<CXXBindTemporaryExpr>(e)->getSubExpr(), src);
      Op op{Op::assign};
      op.local = *id;
      op.sources = std::move(src);
      op.loc = e->getBeginLoc();
      emit(std::move(op));
      return;
    }
    // A use of the object (`width`, `this->a.b`, `f()` on it): of the part it reaches, so a read while a local
    // borrows that part mutably conflicts (Rust: `self.width` while `&mut *self` is live, E0503).
    if (const auto *te = llvm::dyn_cast<CXXThisExpr>(s)) {
      Op op{Op::use};
      op.local = thisLocal_;
      op.loc = te->getBeginLoc();
      op.place = thisBase();
      thisPath(te, op.place);
      emit(std::move(op));
      return;
    }
    if (const auto *dre = llvm::dyn_cast<DeclRefExpr>(s)) {
      if (boundExpr(dre)) { // of the part of the hidden object that the binding names
        if (auto place = placeOf(dre); place && !assignedWhole(dre)) {
          Op op{Op::use};
          op.local = place->root;
          op.loc = dre->getLocation();
          op.place = std::move(*place);
          usedPath(dre, op.place.path);
          emit(std::move(op));
        }
        return;
      }
      if (auto id = varLocal(dre->getDecl()); id && !assignedWhole(dre)) {
        Op op{Op::use};
        op.local = *id;
        op.loc = dre->getLocation();
        op.place.root = *id;
        // Through a reference: the part of its referent that is read (rule B1, a use while it is borrowed mutably).
        op.place.deref = dre->getDecl()->getType()->isReferenceType();
        // Captured by reference: of the parts that the closure borrows.
        if (const auto *le = llvm::dyn_cast_or_null<LambdaExpr>(pm_.getParent(dre)); le && capturedByRef(le, dre)) {
          for (const Facts::CapturedPart &part : facts_.capturedParts(le, dre->getDecl())) {
            Op use = op;
            use.place.path.append(part.path.begin(), part.path.end());
            emit(std::move(use));
          }
          return;
        }
        usedPath(dre, op.place.path);
        emit(std::move(op));
      }
      return;
    }
    if (const auto *ds = llvm::dyn_cast<DeclStmt>(s)) {
      for (const Decl *d : ds->decls()) {
        const auto *vd = llvm::dyn_cast<VarDecl>(d);
        auto id = vd && !tupleParts_.count(vd) ? varLocal(vd) : std::nullopt;
        if (!id)
          continue;
        Sources src;
        if (const Expr *init = vd->getInit()) {
          if (vd->getType()->isLValueReferenceType() && !vd->getType()->getPointeeType().isConstQualified())
            writeThroughShared(init, true, vd->getLocation()); // `T &r = s.ref;`: a mutable lend
          if (auto begin = rangeLoopVar_.find(vd);
              begin != rangeLoopVar_.end() && vd->getType()->isReferenceType()) {
            // `for (T &x : v)`: Rust's `for x in v.iter_mut()`. Each element is a fresh `&'a mut T` from the one loan
            // the loop's iterator holds (`IterMut::next` yields `'a`, not a reborrow of the iterator), so the
            // elements of different iterations, and what they are stored into, do not conflict with one another.
            src.push_back(Source{Source::copy, begin->second});
            if (vd->getType()->getPointeeType().isConstQualified())
              markShared(src, 0);
          } else if (vd->getType()->isReferenceType()) {
            bind(init, src);
            // `const T &r = (*p).f;`: a shared reborrow (Rust's `&(*p).f`), which holds what it reaches through `p`
            // shared, as a `const T&` argument the result borrows does: writing through what else holds those
            // loans does not write through `r`.
            if (vd->getType()->getPointeeType().isConstQualified())
              markShared(src, 0);
          } else if (facts_.carrier(vd->getType()))
            value(init, src);
          if (const auto *le = llvm::dyn_cast<LambdaExpr>(strip(init)))
            closures_[*id] = le;
        }
        Op op{Op::assign};
        op.local = *id;
        op.sources = std::move(src);
        op.loc = vd->getLocation();
        emit(std::move(op));
      }
      return;
    }
    if (const auto *bo = llvm::dyn_cast<BinaryOperator>(s)) {
      if (bo->getOpcode() == BO_Assign)
        assignTo(bo->getLHS(), bo->getRHS(), true, bo->getOperatorLoc());
      else if (bo->isCompoundAssignmentOp())
        access(bo->getLHS(), AccessKind::write, bo->getOperatorLoc());
      return;
    }
    if (const auto *u = llvm::dyn_cast<UnaryOperator>(s)) {
      if (u->isIncrementDecrementOp())
        access(u->getSubExpr(), AccessKind::write, u->getOperatorLoc());
      return;
    }
    if (const auto *oc = llvm::dyn_cast<CXXOperatorCallExpr>(s)) {
      const auto *md = llvm::dyn_cast_or_null<CXXMethodDecl>(oc->getDirectCallee());
      const SourceLocation at = oc->getOperatorLoc();
      // `*box`, `box->`: a place, as Rust's built-in `Box` deref; what uses it accesses it.
      if (ownerDerefObject(oc))
        return;
      if (md && oc->getNumArgs() > 0) {
        if (md->getParent()->isLambda()) {
          // Through shared access (`const F &f; f()`, a `const` closure): only Rust's `Fn` may run.
          // The object as written: the call's own implicit conversion to const (`operator()` is const) is not it.
          if (oc->getArg(0)->IgnoreParenImpCasts()->getType().isConstQualified() && facts_.closureWritesCaptures(md)) {
            Op op{Op::use};
            op.local = thisLocal_;
            op.place.root = thisLocal_;
            op.sharedFnMutCall = true;
            op.loc = oc->getArg(0)->getBeginLoc(); // the closure called, not the call's parenthesis
            emit(std::move(op));
          }
          // Calling a closure is calling its body: its arguments are handed over as to any function, and what its
          // signature says it stores between them is stored (Rust: `closure(&mut p, &y)` with
          // `F: FnMut(&mut &'b i32, &'b i32)`).
          const auto args = llvm::ArrayRef<const Expr *>(oc->getArgs(), oc->getNumArgs()).drop_front();
          call(md, args, 0, at);
          const auto held = holdClosureArguments(md, args);
          closureCall(oc->getArg(0), at);
          release(held, at);
          closureKeepsArguments(md, oc->getArg(0), args, at);
          storesInto(md, args);
          return;
        }
        // `flag = true` on an atomic stores through a shared reference, as `flag.store(true)`: a method call.
        const bool sharedStore = !md->isCopyAssignmentOperator() && !md->isMoveAssignmentOperator() &&
                                 FactDb::get().hasTrait(md->getParent(), "sync_primitive");
        if (oc->getOperator() == OO_Equal && oc->getNumArgs() == 2 && !sharedStore) {
          call(md, oc->arguments(), 1, at);
          // A writer's converting assignment (`*it = x` on an inserter, Rust's `Extend::extend(&mut v, [x])`) puts
          // the value where the writer borrows, as `*r = x`: the writer keeps its borrow.
          if (Facts::stdKind(md->getParent()) == Facts::StdKind::writer && !md->isCopyAssignmentOperator() &&
              !md->isMoveAssignmentOperator()) {
            if (auto q = placeOf(objectItself(oc->getArg(0))->IgnoreImplicit()); q && !q->deref) {
              Sources src;
              copyOf(oc->getArg(1), src);
              storeThrough(q->root, std::move(src), at);
            }
            writeThroughObject(md, oc->getArg(0), at);
            return;
          }
          assignTo(oc->getArg(0), oc->getArg(1), false, at);
          writeThroughObject(md, oc->getArg(0), at);
          // A converting assignment builds the object's value from its argument (`opt = closure` makes the
          // function_ref the optional holds): what that value keeps of the argument itself is kept, as Rust's
          // `opt = Some(&closure)`. A copy or move assignment only copies what the argument carries, above.
          if (!md->isCopyAssignmentOperator() && !md->isMoveAssignmentOperator() && facts_.storesParam(md, 0, true))
            stores(md, oc->getArg(0), {oc->getArg(1)});
          return;
        }
        holdObjectWhileArguments(md, oc->getArg(0), at);
        // The call's own accesses come first: the borrow it stores begins once it returns (Rust: `self.put(i)`
        // moves `i: &'a mut T` into the call, which is not a use of `i` while `self` holds it).
        if (const Expr *src = consumedObject(md, oc->getArg(0)))
          call(md, oc->arguments(), 1, at, src, AccessKind::move);
        else if (ReceiverUse(ctx_, facts_, pm_, fn_->getReturnType()).writes(md, oc)) {
          call(md, oc->arguments(), 1, at, oc->getArg(0));
          writeThroughObject(md, oc->getArg(0), at);
        } else
          call(md, oc->arguments(), 1, at, nullptr);
        stores(md, oc->getArg(0), llvm::ArrayRef<const Expr *>(oc->getArgs(), oc->getNumArgs()).drop_front());
        storesInto(md, llvm::ArrayRef<const Expr *>(oc->getArgs(), oc->getNumArgs()).drop_front(), oc->getArg(0));
        return;
      }
      call(oc->getDirectCallee(), oc->arguments(), 0, at);
      return;
    }
    if (const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(s)) {
      const CXXMethodDecl *md = mc->getMethodDecl();
      const SourceLocation at = mc->getExprLoc();
      if (md && !md->getParent()->isLambda())
        holdObjectWhileArguments(md, mc->getImplicitObjectArgument(), at);
      if (md && md->getParent()->isLambda()) {
        call(md, mc->arguments(), 0, at);
        const auto held = holdClosureArguments(md, {mc->getArgs(), mc->getNumArgs()});
        closureCall(mc->getImplicitObjectArgument(), at);
        release(held, at);
        closureKeepsArguments(md, mc->getImplicitObjectArgument(), {mc->getArgs(), mc->getNumArgs()}, at);
        storesInto(md, {mc->getArgs(), mc->getNumArgs()});
        return;
      }
      const bool writes = md && ReceiverUse(ctx_, facts_, pm_, fn_->getReturnType()).writes(md, mc);
      if (const Expr *src = consumedObject(md, mc->getImplicitObjectArgument()))
        call(md, mc->arguments(), 0, at, src, AccessKind::move);
      else
        call(md, mc->arguments(), 0, at, writes ? mc->getImplicitObjectArgument() : nullptr,
             llvm::isa_and_nonnull<CXXDestructorDecl>(md) ? AccessKind::drop : AccessKind::write,
             writes ? nullptr : mc->getImplicitObjectArgument());
      if (writes)
        writeThroughObject(md, mc->getImplicitObjectArgument(), at);
      if (reinitialises(mc))
        if (const auto *dre = llvm::dyn_cast<DeclRefExpr>(mc->getImplicitObjectArgument()->IgnoreParenImpCasts());
            dre && assignedWhole(dre))
          if (auto id = varLocal(dre->getDecl())) {
            Op op{Op::assign}; // the old value, and what it held, are gone
            op.local = *id;
            op.loc = at;
            emit(std::move(op));
          }
      stores(md, mc->getImplicitObjectArgument(), {mc->getArgs(), mc->getNumArgs()}); // after the call's accesses
      storesInto(md, {mc->getArgs(), mc->getNumArgs()}, mc->getImplicitObjectArgument());
      aggregateCall(md, mc->getImplicitObjectArgument(), at);
      return;
    }
    if (const auto *c = llvm::dyn_cast<CallExpr>(s)) {
      call(c->getDirectCallee(), c->arguments(), 0, c->getExprLoc());
      if (c->getDirectCallee())
        storesInto(c->getDirectCallee(), {c->getArgs(), c->getNumArgs()});
      else
        storesIntoThroughPointer(c);
      return;
    }
    // `return e`: the result carries what e borrows (a reference result borrows e itself).
    if (const auto *rs = llvm::dyn_cast<ReturnStmt>(s)) {
      const Expr *rv = rs->getRetValue();
      const QualType rt = fn_->getReturnType();
      if (!rv)
        return;
      Sources src;
      if (rt->isReferenceType())
        bind(rv, src);
      else if (facts_.carrier(rt))
        value(rv, src);
      if (src.empty())
        return;
      Op op{Op::assignPartial};
      op.local = resultLocal_;
      op.sources = std::move(src);
      op.loc = rv->getBeginLoc();
      emit(std::move(op));
      return;
    }
    // `delete p` ends the object p points to: borrows of `*p` may not outlive it.
    if (const auto *de = llvm::dyn_cast<CXXDeleteExpr>(s)) {
      if (auto root = pointerRoot(de->getArgument())) {
        Op op{Op::write};
        op.place.root = *root;
        op.place.deref = true;
        op.access = AccessKind::drop;
        op.loc = de->getBeginLoc();
        emit(std::move(op));
      }
      return;
    }
    if (const auto *ce = llvm::dyn_cast<CXXConstructExpr>(s)) {
      call(ce->getConstructor(), ce->arguments(), 0, ce->getExprLoc());
      return;
    }
  }

  // A function that stores an argument's borrow into what another argument refers to (`lifetime_capture_by(j)`,
  // rule A2): that place now holds it too, as Rust's `attach(&owner, &mut holder)` makes `holder` borrow `owner`.
  void storesInto(const FunctionDecl *fd, llvm::ArrayRef<const Expr *> args, const Expr *obj = nullptr) {
    if (!fd)
      return;
    const unsigned n = std::min<unsigned>(args.size(), fd->getNumParams());
    for (unsigned j = 0; j < n; ++j) {
      const QualType jt = fd->getParamDecl(j)->getType();
      if (!jt->isReferenceType() && !jt->isPointerType())
        continue;
      Sources src;
      for (unsigned i = 0; i < n; ++i)
        if (i != j && facts_.storesParamInto(fd, i, j)) {
          // A closure the callee only calls keeps there what its calls return, not every borrow the closure holds
          // (Rust: the stored value has the closure's return type).
          const CXXMethodDecl *called = nullptr;
          if (const LambdaExpr *le = closureOf(args[i]);
              le && (called = facts_.onlyCalled(fd, i)) && closureResultOf(le, called, args[i]->getBeginLoc(), src))
            continue;
          argument(fd->getParamDecl(i)->getType(), args[i], facts_.storesParamInto(fd, i, j, true), src);
        }
      // The object itself, lent to the holder (`cmds.lend_to(shell)`): Rust's `fn lend_to(&'a mut self, h: &mut
      // H<'a>)`.
      if (obj && !obj->getType()->isPointerType() && facts_.storesThisInto(fd, j)) {
        if (facts_.storesThisInto(fd, j, true)) {
          const size_t first = src.size();
          bind(obj, src);
          if (const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd); md && md->isConst())
            markShared(src, first);
        }
        copyOf(obj, src);
      }
      if (src.empty())
        continue;
      const Expr *at = args[j];
      std::optional<Place> p = jt->isPointerType() ? derefPlace(at) : placeOf(at);
      if (!p)
        p = lentFrom(at);
      std::optional<LocalId> target;
      if (p && p->deref)
        target = escapeTarget(at, p);
      else if (p)
        target = p->root;
      else
        target = escapeTarget(at, p);
      if (!target)
        continue;
      Op op{Op::assignPartial};
      op.local = *target;
      op.sources = std::move(src);
      op.strong = true;
      op.loc = at->getBeginLoc();
      emit(std::move(op));
    }
  }

  // A call through a function pointer whose declarator marks argument i lifetime_capture_by(j) (a vtable's
  // `setup(ctx, src, handler)`): what argument j refers to holds argument i's borrow, as a Rust `fn(&mut Src<'a>,
  // Handler<'a>)` pointer's signature says. A reference parameter keeps the reference, a value what it carries.
  void storesIntoThroughPointer(const CallExpr *c) {
    const llvm::SmallVector<const ParmVarDecl *, 8> ps = Facts::indirectParams(c);
    const unsigned n = std::min<unsigned>(c->getNumArgs(), ps.size());
    for (unsigned j = 0; j < n; ++j) {
      const QualType jt = ps[j] ? ps[j]->getType() : QualType();
      if (jt.isNull() || (!jt->isReferenceType() && !jt->isPointerType()))
        continue;
      Sources src;
      for (unsigned i = 0; i < n; ++i)
        if (i != j && Facts::declaratorCapturedByParam(ps, i, j))
          argument(ps[i]->getType(), c->getArg(i), ps[i]->getType()->isReferenceType(), src);
      if (src.empty())
        continue;
      const Expr *at = c->getArg(j);
      std::optional<Place> p = jt->isPointerType() ? derefPlace(at) : placeOf(at);
      if (!p)
        p = lentFrom(at);
      std::optional<LocalId> target = p && !p->deref ? std::optional<LocalId>(p->root) : escapeTarget(at, p);
      if (!target)
        continue;
      Op op{Op::assignPartial};
      op.local = *target;
      op.sources = std::move(src);
      op.strong = true;
      op.loc = at->getBeginLoc();
      emit(std::move(op));
    }
  }

  // A local guard or view made by a call (`auto g = m.lock();`): writing through it writes what it borrows.
  bool viewLocal(const Expr *e) {
    const auto *dre = llvm::dyn_cast<DeclRefExpr>(e->IgnoreParenImpCasts());
    const auto *vd = dre ? llvm::dyn_cast<VarDecl>(dre->getDecl()) : nullptr;
    return vd && vd->isLocalVarDecl() && vd->getInit() && !vd->getType()->isReferenceType() &&
           facts_.carrier(vd->getType()) && madeByCall(vd->getInit());
  }

  // A temporary a call made (`m.lock()`), not a named place: what it borrows is where its writes go.
  static bool madeByCall(const Expr *e) {
    for (;;) {
      e = e->IgnoreParenImpCasts();
      if (const auto *m = llvm::dyn_cast<MaterializeTemporaryExpr>(e))
        e = m->getSubExpr();
      else if (const auto *b = llvm::dyn_cast<CXXBindTemporaryExpr>(e))
        e = b->getSubExpr();
      else
        return llvm::isa<CallExpr>(e);
    }
  }

  // The place a borrowing value was lent from: a guard or view a member hands out (`h.m.lock()`, `it->x`), or a
  // local made from one, as Rust's `MutexGuard<'_, T>` writes through to the mutex it borrows.
  std::optional<Place> lentFrom(const Expr *e, int hops = 0) {
    for (; hops < 8; ++hops) {
      e = e->IgnoreParenImpCasts();
      if (const auto *m = llvm::dyn_cast<MaterializeTemporaryExpr>(e)) {
        e = m->getSubExpr();
        continue;
      }
      if (const auto *b = llvm::dyn_cast<CXXBindTemporaryExpr>(e)) {
        e = b->getSubExpr();
        continue;
      }
      if (viewLocal(e)) {
        e = llvm::cast<VarDecl>(llvm::cast<DeclRefExpr>(e->IgnoreParenImpCasts())->getDecl())->getInit();
        continue;
      }
      const CXXMethodDecl *md = nullptr;
      const Expr *obj = nullptr;
      if (const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(e)) {
        md = mc->getMethodDecl();
        obj = mc->getImplicitObjectArgument();
      } else if (const auto *oc = llvm::dyn_cast<CXXOperatorCallExpr>(e); oc && oc->getNumArgs() > 0) {
        md = llvm::dyn_cast_or_null<CXXMethodDecl>(oc->getDirectCallee());
        obj = oc->getArg(0);
      }
      if (!md || !obj || md->getParent()->isLambda())
        return std::nullopt;
      // A pointer or reference it hands out reaches what it borrows; a value by copy (a guard, a view) writes
      // through only if it borrows the object itself, not a copy of what the object borrows.
      const Facts::ResultFrom from = facts_.memberResult(md);
      const QualType rt = md->getReturnType();
      const bool place = rt->isPointerType() || rt->isReferenceType();
      const bool view = rt->isRecordType() && facts_.carrier(rt) &&
                        (static_cast<int>(from) & static_cast<int>(Facts::ResultFrom::object));
      if (from == Facts::ResultFrom::nothing || (!place && !view))
        return std::nullopt;
      if (!madeByCall(obj) && !viewLocal(obj))
        return placeOf(obj);
      e = obj;
    }
    return std::nullopt;
  }

  // A member function that stores an argument's borrow into its object (rule A2): the object now holds it too.
  void stores(const CXXMethodDecl *md, const Expr *obj, llvm::ArrayRef<const Expr *> args) {
    eachChoice(obj, [&] { storesOne(md, obj, args); });
  }
  void storesOne(const CXXMethodDecl *md, const Expr *obj, llvm::ArrayRef<const Expr *> args) {
    if (!md || !obj)
      return;
    auto p = placeOf(obj);
    // Through a guard or view lent from a place, or a pointer one hands out (`m.lock()->set(x)`): into that place.
    if (obj->getType()->isPointerType() || !p || madeByCall(obj))
      if (auto lent = lentFrom(obj))
        p = lent;
    auto target = escapeTarget(obj, p);
    if (!target && (!p || p->deref))
      return;
    Sources src, raw;
    const bool unsafeFn = inUnsafeTier(md);
    for (unsigned i = 0; i < args.size() && i < md->getNumParams(); ++i)
      if (facts_.storesParam(md, i)) {
        const QualType pt = md->getParamDecl(i)->getType();
        argument(pt, args[i], facts_.storesParam(md, i, true), unsafeFn && rawHandle(pt) ? raw : src);
      }
    for (Sources *s : {&src, &raw}) {
      if (s->empty())
        continue;
      Op op{Op::assignPartial};
      op.local = target ? *target : p->root;
      op.sources = std::move(*s);
      op.strong = true;
      op.noSelf = s == &raw;
      // Into a raw pointer object (`link_ = &x` on a value_ptr member): it holds no borrow that conflicts, as a raw
      // pointer member assigned directly.
      op.rawMember = Facts::rawPointerType(obj->getType());
      op.rawRoot = p ? p->root : 0;
      op.loc = args.empty() ? obj->getBeginLoc() : args.front()->getBeginLoc();
      emit(std::move(op));
    }
  }

  // What calling a known closure returns, capture by capture as its body shows (Rust: `|| ts.here()` returns what
  // `ts` borrows, not a borrow of `ts`): a borrow of a by-reference capture the result refers to, what the capture
  // carries when the result carries only that. False when the closure is not a local lambda seen here, or it holds
  // `this` or a by-copy capture that borrows: then the result carries everything the closure does.
  // What calling @p le through @p md returns borrows: of each capture, what the body's result reaches (Rust infers
  // a closure's result from its body). False when that cannot be told (a by-copy capture that carries borrows).
  bool closureResultOf(const LambdaExpr *le, const CXXMethodDecl *md, SourceLocation at, Sources &out) {
    const CXXMethodDecl *op = le->getCallOperator();
    const auto *pattern = md->getTemplateInstantiationPattern() ? md->getTemplateInstantiationPattern() : md;
    if (op->getCanonicalDecl() != md->getCanonicalDecl() && op->getCanonicalDecl() != pattern->getCanonicalDecl())
      return false;
    Sources found;
    auto init = le->capture_init_begin();
    for (const LambdaCapture &c : le->captures()) {
      const Expr *ie = init != le->capture_init_end() ? *init : nullptr;
      ++init;
      // `[this]`: what the result reaches through the enclosing object, as that function's own `this->f()`.
      if (c.capturesThis() && c.getCaptureKind() == LCK_This && ie) {
        const int level = facts_.captureLevel(md, nullptr);
        if (level == 0)
          bind(ie, found);
        if (level != Facts::noLevel)
          copyOf(ie, found);
        continue;
      }
      if (c.capturesThis() || c.capturesVLAType())
        return false;
      if (!c.capturesVariable())
        continue;
      const ValueDecl *var = c.getCapturedVar();
      if (c.getCaptureKind() != LCK_ByRef) {
        if (facts_.carrier(var->getType().getNonReferenceType()))
          return false;
        continue;
      }
      const int level = facts_.captureLevel(md, var);
      if (level == Facts::noLevel)
        continue;
      auto q = varPlace(var);
      if (!q)
        return false;
      if (level == 0) {
        if (q->deref)
          found.push_back({Source::copy, q->root});
        found.push_back({Source::loan, newLoan(*q, at)});
      } else {
        found.push_back({q->deref ? Source::deref : Source::copy, q->root});
      }
    }
    out.append(found.begin(), found.end());
    return true;
  }

  // Calling a closure does to its by-reference captures what its body does.
  // What a closure borrows of this function's variables and object: the parts that its body names.
  struct ClosureBorrow {
    Place place;
    bool writes = false;
  };
  llvm::SmallVector<ClosureBorrow, 4> closureBorrows(const LambdaExpr *le) {
    llvm::SmallVector<ClosureBorrow, 4> out;
    for (const LambdaCapture &c : le->captures()) {
      if (c.capturesThis() && c.getCaptureKind() == LCK_This && llvm::isa_and_nonnull<CXXMethodDecl>(fn_) &&
          !llvm::cast<CXXMethodDecl>(fn_)->isStatic()) {
        const bool writes = facts_.lambdaWritesThis(le);
        llvm::SmallVector<const FieldDecl *, 4> fields;
        if ((writes && le->isGenericLambda()) || !thisFieldsOnly(le, fields)) {
          out.push_back({thisBase(), writes});
          continue;
        }
        for (const FieldDecl *fd : fields) {
          ClosureBorrow b{thisBase(), writes && facts_.bodyWrites(le->getBody(), fd)};
          b.place.path.push_back(fd);
          out.push_back(std::move(b));
        }
      } else if (c.capturesVariable() && c.getCaptureKind() == LCK_ByRef) {
        if (auto id = varLocal(c.getCapturedVar()))
          for (const Facts::CapturedPart &part : facts_.capturedParts(le, c.getCapturedVar())) {
            ClosureBorrow b;
            b.place.root = *id;
            b.place.path.append(part.path.begin(), part.path.end());
            b.place.deref = c.getCapturedVar()->getType()->isReferenceType();
            b.writes = part.writes;
            out.push_back(std::move(b));
          }
      }
    }
    return out;
  }
  static bool capturedByRef(const LambdaExpr *le, const DeclRefExpr *dre) {
    return llvm::any_of(le->captures(), [&](const LambdaCapture &c) {
      return c.capturesVariable() && c.getCaptureKind() == LCK_ByRef && c.getCapturedVar() == dre->getDecl();
    });
  }
  // Whether @p a is a variable, not a closure written in its place.
  static bool placeIsNamed(const Expr *a) {
    bool named = false;
    for (const Expr *e = a; e && !named;) {
      e = e->IgnoreParenImpCasts();
      named = llvm::isa<DeclRefExpr>(e) || llvm::isa<MemberExpr>(e);
      const auto *c = llvm::dyn_cast<CallExpr>(e); // std::move(f)
      e = c && c->getNumArgs() == 1 ? c->getArg(0) : nullptr;
    }
    return named;
  }
  // The lambda an argument is or names: `[&v] { ... }` itself, or a local closure.
  const LambdaExpr *closureOf(const Expr *a) {
    for (int hops = 0; hops < 8; ++hops) {
      a = a->IgnoreParenImpCasts();
      if (const auto *le = llvm::dyn_cast<LambdaExpr>(a))
        return le;
      if (const auto *m = llvm::dyn_cast<MaterializeTemporaryExpr>(a))
        a = m->getSubExpr();
      else if (const auto *b = llvm::dyn_cast<CXXBindTemporaryExpr>(a))
        a = b->getSubExpr();
      else if (const auto *c = llvm::dyn_cast<CXXConstructExpr>(a);
               c && c->getNumArgs() == 1 && c->getConstructor()->isCopyOrMoveConstructor())
        a = c->getArg(0);
      else if (auto p = placeOf(a); p && !p->deref && p->path.empty()) {
        auto it = closures_.find(p->root);
        return it == closures_.end() ? nullptr : it->second;
      } else
        return nullptr;
    }
    return nullptr;
  }

  void closureCall(const Expr *obj, SourceLocation at) {
    // A closure local, or a lambda called where it is made (`[&x] { x = 2; }()`).
    const LambdaExpr *le = closureOf(obj);
    if (!le)
      return;
    std::optional<LocalId> holder;
    if (auto hp = placeOf(obj); hp && !hp->deref && hp->path.empty())
      holder = hp->root;
    for (const LambdaCapture &c : le->captures()) {
      if (!c.capturesVariable() || c.getCaptureKind() != LCK_ByRef)
        continue;
      auto id = varLocal(c.getCapturedVar());
      if (!id)
        continue;
      for (const Facts::CapturedPart &part : facts_.capturedParts(le, c.getCapturedVar())) {
        // A capture the body only reads is read by the call: it must still hold its value (not moved from).
        Op op{part.writes ? Op::write : Op::use};
        if (part.writes)
          op.access = AccessKind::write;
        else
          op.local = *id;
        op.place.root = *id;
        op.place.path.append(part.path.begin(), part.path.end());
        op.place.deref = c.getCapturedVar()->getType()->isReferenceType();
        op.via = le;
        op.viaHolder = holder;
        op.loc = at;
        emit(std::move(op));
      }
    }
    closureAssignments(le, obj, at);
  }

  // A closure that keeps one of its arguments in a by-reference capture (`[&](const int &y) { x = y; }`) keeps, at
  // each call, the argument given there. Where the lambda is visible the capture is a local here and holds the
  // argument; where only its type is (`f(x)` in a function given the closure), the capture lies outside, reached
  // through `f`: what the argument borrows escapes through it (Rust: E0521, borrowed data escapes the closure).
  void closureKeepsArguments(const CXXMethodDecl *callOp, const Expr *obj, llvm::ArrayRef<const Expr *> args,
                             SourceLocation at) {
    if (!callOp || !callOp->getBody() || !callOp->getParent()->isLambda())
      return;
    const CXXRecordDecl *closure = callOp->getParent();
    struct V : RecursiveASTVisitor<V> {
      const CXXRecordDecl *closure;
      llvm::SmallVector<std::tuple<const Expr *, const Expr *, bool>, 4> found; // lhs, rhs, assigned by value
      bool TraverseLambdaExpr(LambdaExpr *) { return true; }
      bool byRefCapture(const Expr *e) const {
        const auto *dre = llvm::dyn_cast<DeclRefExpr>(e->IgnoreParenImpCasts());
        const auto *vd = dre ? llvm::dyn_cast<VarDecl>(dre->getDecl()) : nullptr;
        if (!vd)
          return false;
        for (const LambdaCapture &c : closure->captures())
          if (c.capturesVariable() && c.getCapturedVar() == vd && c.getCaptureKind() == LCK_ByRef)
            return true;
        return false;
      }
      bool VisitBinaryOperator(BinaryOperator *b) {
        if (b->getOpcode() == BO_Assign && byRefCapture(b->getLHS()))
          found.push_back({b->getLHS(), b->getRHS(), true});
        return true;
      }
      bool VisitCXXOperatorCallExpr(CXXOperatorCallExpr *c) {
        if (c->getOperator() == OO_Equal && c->getNumArgs() == 2 && byRefCapture(c->getArg(0)))
          found.push_back({c->getArg(0), c->getArg(1), false});
        return true;
      }
      llvm::SmallVector<const CXXMemberCallExpr *, 2> calls; // member calls on a by-reference capture
      bool VisitCXXMemberCallExpr(CXXMemberCallExpr *c) {
        if (c->getImplicitObjectArgument() && byRefCapture(c->getImplicitObjectArgument()))
          calls.push_back(c);
        return true;
      }
    } v;
    v.closure = closure;
    v.TraverseStmt(callOp->getBody());
    // A call that keeps an argument in the capture (`lines.push(ref(y))`, Rust's `Vec::push`) stores it there as an
    // assignment does (borrowck/issue-7573.rs).
    for (const CXXMemberCallExpr *c : v.calls) {
      const CXXMethodDecl *md = c->getMethodDecl();
      if (!md)
        continue;
      for (unsigned k = 0; k < c->getNumArgs() && k < md->getNumParams(); ++k)
        if (facts_.storesParam(md, k))
          v.found.push_back({c->getImplicitObjectArgument(), c->getArg(k), false});
    }
    for (const auto &[lhs, rhs, isValue] : v.found) {
      if (!facts_.carrier(lhs->getType()))
        continue;
      Sources src;
      for (unsigned i = 0; i < callOp->getNumParams() && i < args.size(); ++i) {
        const ParmVarDecl *pd = callOp->getParamDecl(i);
        Origin o;
        o.param = pd;
        if (!facts_.flowsFrom(rhs, o))
          continue;
        if (pd->getType()->isReferenceType())
          bind(args[i], src); // the parameter is the argument itself: what it refers to is borrowed
        else
          value(args[i], src); // a copy: it carries what the argument carries
      }
      if (src.empty())
        continue;
      if (auto p = placeOf(lhs)) { // the captured variable is a local here
        if (p->deref)
          storeThrough(p->root, std::move(src), at);
        else {
          Op op{Op::assignPartial};
          op.local = p->root;
          op.sources = std::move(src);
          op.loc = at;
          emit(std::move(op));
        }
      } else if (auto hp = placeOf(obj);
                 hp && body_.locals[hp->root].decl && llvm::isa<ParmVarDecl>(body_.locals[hp->root].decl)) {
        // The closure was handed in: its captures refer to places of its caller, which outlive this function.
        Op op{Op::assignPartial};
        op.local = outLocal_;
        op.sources = std::move(src);
        op.loc = at;
        emit(std::move(op));
      }
    }
  }

  // A closure written as a struct (`SomeStruct { p: &mut p, y: &y }.invoke()` with `*self.p = self.y`): a member
  // call on a local aggregate whose body assigns one field's value through a reference field does that to the
  // places the local was built from, as calling a closure does to its captures. Only a local built once from an
  // initializer list, and assignments between the object's own fields, are traced.
  void aggregateCall(const CXXMethodDecl *md, const Expr *obj, SourceLocation at) {
    if (!md || md->isConst() || !obj || !md->getBody())
      return;
    const auto *dre = llvm::dyn_cast<DeclRefExpr>(strip(obj));
    const auto *vd = dre ? llvm::dyn_cast<VarDecl>(dre->getDecl()) : nullptr;
    if (!vd || !vd->hasLocalStorage() || vd->getType()->isReferenceType() || !vd->getInit())
      return;
    const auto *il = llvm::dyn_cast<InitListExpr>(vd->getInit()->IgnoreImplicit());
    if (il && !il->isSemanticForm())
      il = il->getSemanticForm();
    if (!il)
      return;
    auto initOf = [&](const FieldDecl *f) -> const Expr * {
      return f->getParent() == md->getParent() && f->getFieldIndex() < il->getNumInits()
                 ? il->getInit(f->getFieldIndex())
                 : nullptr;
    };
    auto ownField = [](const Expr *e) -> const FieldDecl * {
      const auto *me = llvm::dyn_cast<MemberExpr>(e->IgnoreParenImpCasts());
      if (!me || !llvm::isa<CXXThisExpr>(me->getBase()->IgnoreParenImpCasts()))
        return nullptr;
      return llvm::dyn_cast<FieldDecl>(me->getMemberDecl());
    };
    struct V : RecursiveASTVisitor<V> {
      llvm::SmallVector<std::tuple<const Expr *, const Expr *, bool>, 4> found;
      bool TraverseLambdaExpr(LambdaExpr *) { return true; }
      bool VisitBinaryOperator(BinaryOperator *b) {
        if (b->getOpcode() == BO_Assign)
          found.push_back({b->getLHS(), b->getRHS(), true});
        return true;
      }
      bool VisitCXXOperatorCallExpr(CXXOperatorCallExpr *c) {
        if (c->getOperator() == OO_Equal && c->getNumArgs() == 2)
          found.push_back({c->getArg(0), c->getArg(1), false});
        return true;
      }
    } v;
    v.TraverseStmt(md->getBody());
    for (const auto &[lhs, rhs, isValue] : v.found) {
      const FieldDecl *to = ownField(lhs);
      const FieldDecl *from = ownField(rhs);
      if (!to || !from || !to->getType()->isLValueReferenceType())
        continue;
      const Expr *target = initOf(to);
      const Expr *source = initOf(from);
      if (target && source)
        storeVia(target, source, isValue, at);
    }
  }

  // What the body of a closure assigns to its by-reference captures from its other captures (`[&] { p = &y; }`)
  // happens at each call: the captured variable then holds what was assigned (Rust: calling `|| p = &y` makes `p`
  // borrow `y`). Assignments from the closure's own parameters or locals are the closure's business: only what
  // reaches it from the enclosing function is traced here.
  void closureAssignments(const LambdaExpr *le, const Expr *obj, SourceLocation at) {
    const CXXMethodDecl *callOp = le->getCallOperator();
    struct V : RecursiveASTVisitor<V> {
      const LambdaExpr *le;
      const CXXMethodDecl *callOp;
      llvm::SmallVector<std::tuple<const Expr *, const Expr *, bool>, 4> found; // lhs, rhs, assigned by value
      // The closures inside this one the walk is in: what their bodies assign through captures this closure also
      // captures by reference is done to its captures too (Rust: a nested closure's requirements become the
      // enclosing closure's, nll/closure-requirements/escape-upvar-nested.rs).
      llvm::SmallVector<const LambdaExpr *, 2> inner;
      bool TraverseLambdaExpr(LambdaExpr *l) {
        if (l == le)
          return RecursiveASTVisitor::TraverseLambdaExpr(l);
        inner.push_back(l);
        const bool ok = TraverseStmt(l->getBody());
        inner.pop_back();
        return ok;
      }
      static bool capturesByRef(const LambdaExpr *l, const VarDecl *vd) {
        for (const LambdaCapture &c : l->captures())
          if (c.capturesVariable() && c.getCapturedVar() == vd && c.getCaptureKind() == LCK_ByRef)
            return true;
        return false;
      }
      bool byRefCapture(const Expr *e) const {
        const auto *dre = llvm::dyn_cast<DeclRefExpr>(e->IgnoreParenImpCasts());
        const auto *vd = dre ? llvm::dyn_cast<VarDecl>(dre->getDecl()) : nullptr;
        if (!vd || !capturesByRef(le, vd))
          return false;
        for (const LambdaExpr *l : inner)
          if (!capturesByRef(l, vd))
            return false;
        return true;
      }
      bool outerOnly(const Expr *e) const {
        struct R : RecursiveASTVisitor<R> {
          const CXXMethodDecl *callOp;
          bool inner = false;
          bool VisitDeclRefExpr(DeclRefExpr *d) {
            if (const auto *vd = llvm::dyn_cast<VarDecl>(d->getDecl());
                vd && vd->hasLocalStorage() && callOp->Encloses(vd->getDeclContext()))
              inner = true;
            return !inner;
          }
          bool VisitCXXThisExpr(CXXThisExpr *) {
            inner = true;
            return false;
          }
        } r;
        r.callOp = callOp;
        r.TraverseStmt(const_cast<Expr *>(e));
        return !r.inner;
      }
      bool VisitBinaryOperator(BinaryOperator *b) {
        if (b->getOpcode() == BO_Assign && byRefCapture(b->getLHS()) && outerOnly(b->getRHS()))
          found.push_back({b->getLHS(), b->getRHS(), true});
        return true;
      }
      bool VisitCXXOperatorCallExpr(CXXOperatorCallExpr *c) {
        if (c->getOperator() == OO_Equal && c->getNumArgs() == 2 && byRefCapture(c->getArg(0)) &&
            outerOnly(c->getArg(1)))
          found.push_back({c->getArg(0), c->getArg(1), false});
        return true;
      }
    } v;
    v.le = le;
    v.callOp = callOp;
    if (callOp && callOp->getBody())
      v.TraverseStmt(callOp->getBody());
    for (const auto &[lhs, rhs, isValue] : v.found) {
      storeVia(lhs, rhs, isValue, at);
      // A capture by copy is the closure's own member: what refers to it borrows the closure (Rust: E0521,
      // `move || b = Some(&a)` keeps a borrow of the closure's `a` outside it).
      if (!facts_.carrier(lhs->getType()))
        continue;
      Sources src;
      for (const LambdaCapture &c : le->captures()) {
        if (!c.capturesVariable() || c.getCaptureKind() != LCK_ByCopy)
          continue;
        Origin o;
        o.captured = c.getCapturedVar();
        o.throughCopies = false;
        if (facts_.flowsFrom(rhs, o)) {
          bind(obj, src);
          break;
        }
      }
      if (src.empty())
        continue;
      if (auto p = placeOf(lhs)) {
        if (p->deref) {
          storeThrough(p->root, std::move(src), at);
        } else {
          Op op{Op::assignPartial};
          op.local = p->root;
          op.sources = std::move(src);
          op.loc = at;
          emit(std::move(op));
        }
      }
    }
  }

  // What an assignment inside a closure (or a closure-like struct's member) stores, done at its call: the place gets
  // the value's loans. The write itself was already emitted for the call, as going through the closure's own borrow,
  // so it is not repeated here; a value that carries no borrow (`first = false`) stores none.
  void storeVia(const Expr *lhs, const Expr *rhs, bool isValue, SourceLocation at) {
    if (!facts_.carrier(lhs->getType()))
      return;
    auto p = placeOf(lhs);
    if (!p)
      return;
    Sources src;
    if (isValue)
      value(rhs, src);
    else
      copyOf(rhs, src);
    if (src.empty())
      return;
    if (p->deref) {
      storeThrough(p->root, std::move(src), at);
      return;
    }
    Op op{p->path.empty() ? Op::assign : Op::assignPartial};
    op.local = p->root;
    op.sources = std::move(src);
    op.loc = at;
    emit(std::move(op));
  }

  const FunctionDecl *fn_;
  ASTContext &ctx_;
  Facts &facts_;
  Body &body_;
  ParentMap pm_;
  std::unique_ptr<CFG> cfg_;
  std::vector<Op> *ops_ = nullptr;
  // Where each evaluated expression's ops end: an argument's borrow begins there (`f(v[0], g(v))`).
  llvm::DenseMap<const Stmt *, std::pair<std::vector<Op> *, std::size_t>> evaluated_;
  LocalId thisLocal_ = 0;
  LocalId resultLocal_ = 0, outLocal_ = 0, globalLocal_ = 0, staticLocal_ = 0;
  llvm::DenseMap<const ValueDecl *, LocalId> varLocal_;
  std::map<const ValueDecl *, std::pair<const DecompositionDecl *, PathStep>> tupleParts_;
  // A range-for's loop variable, to the local of its hidden begin iterator.
  llvm::DenseMap<const VarDecl *, LocalId> rangeLoopVar_;
  llvm::DenseMap<const Expr *, LocalId> tempLocal_;
  llvm::DenseMap<LocalId, const LambdaExpr *> closures_;
  llvm::DenseMap<const ConditionalOperator *, const Expr *> choices_; // the branch eachChoice is at
  llvm::DenseMap<const ValueDecl *, FieldDecl *> captureFields_;
  bool captureFieldsBuilt_ = false;
  const FieldDecl *thisCaptureField_ = nullptr; // a lambda's captured `this`
  llvm::DenseMap<const Stmt *, llvm::SmallVector<LocalId, 2>> fullExprEnd_;
  llvm::DenseMap<const ValueDecl *, llvm::SmallVector<LocalId, 2>> extended_;
  llvm::DenseSet<const CXXBindTemporaryExpr *> withDtor_;
  llvm::DenseSet<LocalId> builtTemps_;
};

} // namespace

void dump(const Body &body, const SourceManager &sm) {
  auto &os = llvm::errs();
  auto place = [&](const Place &p) {
    os << (p.deref ? "*" : "") << body.locals[p.root].name();
    for (const PathStep &s : p.path)
      if (s.isElement())
        os << "[" << s.index() << "]";
      else
        os << "." << s.field()->getName();
  };
  auto line = [&](SourceLocation l) { return l.isValid() ? sm.getPresumedLineNumber(sm.getExpansionLoc(l)) : 0; };
  for (size_t i = 0; i < body.loans.size(); ++i) {
    os << "  loan " << i << (body.loans[i].weak ? " weak " : " ") << "of ";
    place(body.loans[i].place);
    os << " @" << line(body.loans[i].origin) << "\n";
  }
  static const char *const kinds[] = {"use",         "assign",  "assignPartial", "write",
                                      "storageDead", "dropUse", "assignThrough"};
  static const char *const access[] = {"write", "move", "drop"};
  for (size_t b = 0; b < body.blocks.size(); ++b) {
    os << "  bb" << b << " ->";
    for (unsigned s : body.blocks[b].succs)
      os << " bb" << s;
    os << "\n";
    for (const Op &op : body.blocks[b].ops) {
      os << "    " << kinds[op.kind] << " ";
      if (op.kind == Op::write) {
        os << access[static_cast<int>(op.access)] << " ";
        place(op.place);
      } else {
        os << body.locals[op.local].name();
      }
      static const char *const sources[] = {" loan", " copy", " copyStrong", " deref"};
      for (const Source &s : op.sources) {
        os << sources[s.kind] << ":" << (s.kind == Source::loan ? std::to_string(s.id) : body.locals[s.id].name());
        for (const FieldDecl *f : s.select)
          os << "[from " << f->getParent()->getName() << "::" << f->getName() << "@" << static_cast<const void *>(f)
             << "]";
        for (const FieldDecl *f : s.into)
          os << "[into " << f->getParent()->getName() << "::" << f->getName() << "@" << static_cast<const void *>(f)
             << "]";
        if (s.into.empty() && !s.keepSlots)
          os << "[reset]";
      }
      if (op.rawMember)
        os << " raw";
      os << " @" << line(op.loc) << "\n";
    }
  }
}

bool lower(const FunctionDecl *fn, ASTContext &ctx, Facts &facts, Body &out) {
  if (!fn->hasBody())
    return false;
  Lowerer l(fn, ctx, facts, out);
  return l.run();
}

} // namespace reloco::tidy
