// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule T4: what a coroutine holds across a suspension that may resume it on another thread is Send, as Rust
// requires of a future that a multi-threaded runtime polls.
//
// A C++ coroutine changes thread where it is resumed from: an awaiter that hands its handle to another thread
// states it on the handle parameter of await_suspend (RELOCO_REQUIRE_SEND or RELOCO_REQUIRE_SEND_IF, the bound
// any thread boundary states), and awaiting a task resumes the awaiting coroutine wherever the task's coroutine
// finishes. Whether that coroutine may finish on another thread is derived from its body; a coroutine whose body is
// not visible declares it (RELOCO_MAY_MIGRATE, RELOCO_MAY_MIGRATE_IF, RELOCO_STAYS_ON_THREAD), and the declaration
// is checked against the body where it is visible.
//
// Alive across a suspension are the parameters (and the object of a member or lambda coroutine), every local in
// scope, and the temporaries of the full expression: C++ destroys them only at the end of their scope or
// expression, after the coroutine resumed. A task is Send when the coroutine that made it is Send to start: it is
// lazy, so its frame then holds its parameters only.

#include "SendSyncCheck.h"

#include "clang/AST/ExprCXX.h"
#include "clang/AST/ParentMapContext.h"
#include "clang/AST/RecursiveASTVisitor.h"
#include "clang/AST/StmtCXX.h"

using namespace clang;

namespace reloco::tidy {
namespace {

constexpr llvm::StringLiteral migrateTag = "reloco_may_migrate";

const CXXRecordDecl *recordOf(QualType t) {
  t = t.getNonReferenceType();
  if (t.isNull() || t->isDependentType())
    return nullptr;
  return t.getCanonicalType()->getAsCXXRecordDecl();
}

// The promise type of a coroutine return type: the type names one (`promise_type`), itself or through a base.
const CXXRecordDecl *promiseOf(QualType t, int depth = 0) {
  const CXXRecordDecl *rd = recordOf(t);
  if (!rd || !rd->hasDefinition() || depth > 4)
    return nullptr;
  for (const Decl *d : rd->decls()) {
    const auto *nd = llvm::dyn_cast<NamedDecl>(d);
    if (!nd || !nd->getIdentifier() || nd->getName() != "promise_type")
      continue;
    if (const auto *td = llvm::dyn_cast<TypedefNameDecl>(nd))
      return recordOf(td->getUnderlyingType());
    if (const auto *r = llvm::dyn_cast<CXXRecordDecl>(nd))
      return r;
  }
  for (const CXXBaseSpecifier &b : rd->bases())
    if (const CXXRecordDecl *p = promiseOf(b.getType(), depth + 1))
      return p;
  return nullptr;
}

bool isTask(QualType t) { return promiseOf(t) != nullptr; }

// The task starts suspended (initial_suspend returns std::suspend_always): until it is resumed, its frame holds
// only its parameters.
bool lazy(QualType task) {
  const CXXRecordDecl *p = promiseOf(task);
  if (!p)
    return false;
  for (const CXXRecordDecl *r = p; r;) {
    for (const CXXMethodDecl *m : r->methods())
      if (m->getIdentifier() && m->getName() == "initial_suspend") {
        const CXXRecordDecl *ret = recordOf(m->getReturnType());
        return ret && ret->getIdentifier() && ret->getName() == "suspend_always" && ret->isInStdNamespace();
      }
    r = r->getNumBases() == 1 ? recordOf(r->bases_begin()->getType()) : nullptr;
  }
  return false;
}

const Stmt *visibleBody(const FunctionDecl *fd) {
  const FunctionDecl *def = nullptr;
  if (fd->hasBody(def) && def->getBody())
    return def->getBody();
  if (const FunctionDecl *member = fd->getInstantiatedFromMemberFunction(); member && member->hasBody(def))
    return def->getBody();
  return nullptr;
}

// RELOCO_STAYS_ON_THREAD_IF(cond) on a task class, with cond true: every coroutine returning it stays on its thread
// (reloco::local_task, Rust's future that is not Send).
bool typeStays(QualType t) {
  const CXXRecordDecl *rd = recordOf(t);
  if (!rd)
    return false;
  for (const auto *a : rd->specific_attrs<AnnotateAttr>()) {
    if (a->getAnnotation() != "reloco_stays_on_thread" || a->args_size() == 0)
      continue;
    const Expr *cond = *a->args_begin();
    if (cond->isValueDependent())
      continue;
    if (auto v = cond->getIntegerConstantExpr(rd->getASTContext()))
      return v->getBoolValue();
  }
  return false;
}

// RELOCO_MAY_MIGRATE / RELOCO_MAY_MIGRATE_IF(cond) / RELOCO_STAYS_ON_THREAD on any declaration of the function, or
// a thread-bound task type it returns.
std::optional<bool> declaredMigrates(const FunctionDecl *fd) {
  const FunctionDecl *pattern = fd->getTemplateInstantiationPattern();
  for (const FunctionDecl *f : {fd, pattern})
    if (f)
      for (const FunctionDecl *r : f->redecls())
        for (const auto *a : r->specific_attrs<AnnotateAttr>()) {
          if (a->getAnnotation() != migrateTag || a->args_size() == 0)
            continue;
          const Expr *cond = *a->args_begin();
          if (cond->isValueDependent())
            continue;
          if (auto v = cond->getIntegerConstantExpr(fd->getASTContext()))
            return v->getBoolValue();
        }
  if (typeStays(fd->getReturnType()))
    return false;
  return std::nullopt;
}

// The same, on a task parameter: where the task callers pass finishes.
std::optional<bool> paramMigrates(const ParmVarDecl *p) {
  const auto *fd = p ? llvm::dyn_cast<FunctionDecl>(p->getDeclContext()) : nullptr;
  if (!fd)
    return std::nullopt;
  const unsigned i = p->getFunctionScopeIndex();
  const FunctionDecl *pattern = fd->getTemplateInstantiationPattern();
  for (const FunctionDecl *f : {fd, pattern})
    if (f)
      for (const FunctionDecl *r : f->redecls())
        if (i < r->getNumParams())
          for (const auto *a : r->getParamDecl(i)->specific_attrs<AnnotateAttr>()) {
            if (a->getAnnotation() != migrateTag || a->args_size() == 0)
              continue;
            const Expr *cond = *a->args_begin();
            if (cond->isValueDependent())
              continue;
            if (auto v = cond->getIntegerConstantExpr(fd->getASTContext()))
              return v->getBoolValue();
          }
  return std::nullopt;
}

// The await_suspend the suspension calls.
const CXXMethodDecl *awaitSuspend(const CoroutineSuspendExpr *e) {
  struct Finder : RecursiveASTVisitor<Finder> {
    const CXXMethodDecl *found = nullptr;
    bool VisitCXXMemberCallExpr(CXXMemberCallExpr *c) {
      if (const CXXMethodDecl *m = c->getMethodDecl(); m && m->getIdentifier() && m->getName() == "await_suspend") {
        found = m;
        return false;
      }
      return true;
    }
  } f;
  if (Expr *s = e->getSuspendExpr())
    f.TraverseStmt(s);
  return f.found;
}

std::string nameOf(const FunctionDecl *fd) {
  std::string n;
  if (const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd); md && md->getParent()->getIdentifier())
    n = md->getParent()->getNameAsString() + "::";
  return n + fd->getNameAsString();
}

// The suspensions of a coroutine body, nested lambdas left out (each is its own function).
struct Suspensions : RecursiveASTVisitor<Suspensions> {
  llvm::SmallVector<const CoroutineSuspendExpr *, 8> found;
  bool shouldVisitLambdaBody() const { return false; }
  bool VisitCoawaitExpr(CoawaitExpr *e) {
    found.push_back(e);
    return true;
  }
  bool VisitCoyieldExpr(CoyieldExpr *e) {
    found.push_back(e);
    return true;
  }
};

const Stmt *userBody(const Stmt *body) {
  if (const auto *cb = llvm::dyn_cast_or_null<CoroutineBodyStmt>(body))
    return cb->getBody();
  return nullptr;
}

} // namespace

SendSyncCheck::Origins SendSyncCheck::origins(const Expr *e, int depth) {
  Origins o;
  if (!e || depth > 8)
    return o;
  for (;;) {
    e = e->IgnoreParenImpCasts();
    if (const auto *m = llvm::dyn_cast<MaterializeTemporaryExpr>(e)) {
      e = m->getSubExpr();
      continue;
    }
    if (const auto *b = llvm::dyn_cast<CXXBindTemporaryExpr>(e)) {
      e = b->getSubExpr();
      continue;
    }
    if (const auto *fc = llvm::dyn_cast<CXXFunctionalCastExpr>(e)) {
      e = fc->getSubExpr();
      continue;
    }
    if (const auto *ewc = llvm::dyn_cast<ExprWithCleanups>(e)) {
      e = ewc->getSubExpr();
      continue;
    }
    if (const auto *c = llvm::dyn_cast<CallExpr>(e); c && c->getNumArgs() == 1)
      if (const FunctionDecl *fd = c->getDirectCallee();
          fd && fd->isInStdNamespace() && fd->getIdentifier() && (fd->getName() == "move" || fd->getName() == "forward")) {
        e = c->getArg(0);
        continue;
      }
    if (const auto *ce = llvm::dyn_cast<CXXConstructExpr>(e);
        ce && ce->getNumArgs() == 1 && isTask(ce->getType()) && isTask(ce->getArg(0)->getType())) {
      e = ce->getArg(0); // a task moved or converted from another
      continue;
    }
    break;
  }
  auto merge = [&](const Origins &in) {
    o.fns.append(in.fns.begin(), in.fns.end());
    o.params.append(in.params.begin(), in.params.end());
    o.unknown = o.unknown || in.unknown;
  };
  if (const auto *dr = llvm::dyn_cast<DeclRefExpr>(e)) {
    const auto *vd = llvm::dyn_cast<VarDecl>(dr->getDecl());
    if (vd && !llvm::isa<ParmVarDecl>(vd) && vd->hasLocalStorage() && vd->getInit() && isTask(vd->getType()))
      return origins(vd->getInit(), depth + 1);
    if (const auto *pv = llvm::dyn_cast_or_null<ParmVarDecl>(vd); pv && isTask(e->getType()))
      if (std::optional<bool> declared = paramMigrates(pv)) {
        o.params.push_back({pv, *declared});
        return o;
      }
    o.unknown = isTask(e->getType());
    return o;
  }
  if (const auto *c = llvm::dyn_cast<CallExpr>(e)) {
    if (isTask(c->getType())) {
      if (const FunctionDecl *fd = c->getDirectCallee())
        o.fns.push_back(fd);
      else
        o.unknown = true;
      return o;
    }
    // An awaitable made from tasks (when_all, when_any): it ends where they do.
    for (const Expr *arg : c->arguments())
      if (isTask(arg->getType()))
        merge(origins(arg, depth + 1));
    return o;
  }
  if (const auto *ce = llvm::dyn_cast<CXXConstructExpr>(e)) {
    for (const Expr *arg : ce->arguments())
      if (isTask(arg->getType()))
        merge(origins(arg, depth + 1));
    return o;
  }
  o.unknown = isTask(e->getType());
  return o;
}

std::optional<bool> SendSyncCheck::derivedMigrates(const FunctionDecl *fd) {
  const Stmt *body = visibleBody(fd);
  if (!body)
    return std::nullopt;
  const FunctionDecl *key = fd->getCanonicalDecl();
  if (auto it = migrates_.find(key); it != migrates_.end())
    return it->second;
  if (!migratesBusy_.insert(key).second)
    return false; // recursion: whatever else it awaits decides
  bool result = false;
  if (const Stmt *user = userBody(body)) {
    Suspensions s;
    s.TraverseStmt(const_cast<Stmt *>(user));
    for (const CoroutineSuspendExpr *e : s.found)
      if (crossing(e).crosses) {
        result = true;
        break;
      }
  } else {
    // A function that returns a task another coroutine made: it finishes where that one does.
    struct Returns : RecursiveASTVisitor<Returns> {
      llvm::SmallVector<const Expr *, 4> values;
      bool shouldVisitLambdaBody() const { return false; }
      bool VisitReturnStmt(ReturnStmt *r) {
        if (r->getRetValue())
          values.push_back(r->getRetValue());
        return true;
      }
    } r;
    r.TraverseStmt(const_cast<Stmt *>(body));
    for (const Expr *v : r.values) {
      const Origins o = origins(v);
      bool may = o.unknown;
      for (auto [pv, m] : o.params)
        may = may || m;
      if (may) {
        result = true;
        break;
      }
      for (const FunctionDecl *f : o.fns)
        if (f->getCanonicalDecl() != key && migrates(f))
          result = true;
    }
  }
  migratesBusy_.erase(key);
  migrates_[key] = result;
  return result;
}

bool SendSyncCheck::migrates(const FunctionDecl *fd) {
  if (std::optional<bool> derived = derivedMigrates(fd))
    return *derived;
  if (std::optional<bool> declared = declaredMigrates(fd))
    return *declared;
  return true; // neither visible nor declared: the caller reports that a declaration is needed
}

SendSyncCheck::Crossing SendSyncCheck::crossing(const CoroutineSuspendExpr *e) {
  Crossing c;
  if (const CXXMethodDecl *suspend = awaitSuspend(e);
      suspend && suspend->getNumParams() >= 1 && Facts::paramRequires(suspend, 0, Facts::Requires::send)) {
    c.crosses = true;
    c.reason = "its awaiter ('" + suspend->getParent()->getNameAsString() +
               "') resumes the coroutine on another thread";
    return c;
  }
  // A thread-bound task finishes on the thread that runs it, wherever it came from (its type says so, and each
  // coroutine returning it is checked).
  if (typeStays(e->getOperand()->getType()))
    return c;
  const Origins o = origins(e->getOperand());
  for (const FunctionDecl *fd : o.fns) {
    if (!derivedMigrates(fd) && !declaredMigrates(fd)) {
      c.crosses = true;
      c.undeclared = fd;
      c.reason = "'" + nameOf(fd) + "' may finish on another thread (its body is not visible and it declares "
                                    "nothing)";
      return c;
    }
    if (migrates(fd)) {
      c.crosses = true;
      c.reason = "'" + nameOf(fd) + "' may finish on another thread and resume the coroutine there";
      return c;
    }
  }
  for (auto [pv, may] : o.params)
    if (may) {
      c.crosses = true;
      c.reason = "the task parameter '" + pv->getNameAsString() + "' may finish on another thread (as declared)";
      return c;
    }
  if (o.unknown) {
    c.crosses = true;
    c.reason = "the awaited task's coroutine is not known here and may finish on another thread";
  }
  return c;
}

bool SendSyncCheck::taskSend(const Origins &o, std::string *why) {
  if (o.unknown) {
    if (why)
      *why = "the coroutine that made the task is not known here";
    return false;
  }
  for (const FunctionDecl *fd : o.fns) {
    if (!lazy(fd->getReturnType())) {
      if (why)
        *why = "'" + nameOf(fd) + "' starts at once, so its frame may already hold its locals";
      return false;
    }
    for (unsigned i = 0; i < fd->getNumParams(); ++i) {
      const ParmVarDecl *p = fd->getParamDecl(i);
      std::string inner;
      if (Facts::paramRequires(fd, i, Facts::Requires::send) || traits_.holds(SendSync::send, p->getType(), &inner))
        continue;
      if (why)
        *why = "'" + nameOf(fd) + "' keeps its parameter '" + p->getNameAsString() + "' in its frame" +
               (inner.empty() ? "" : ": " + inner);
      return false;
    }
    if (const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd); md && md->isInstance()) {
      ASTContext &ctx = fd->getASTContext();
      const QualType self = md->getThisType()->getPointeeType();
      std::string inner;
      if (!traits_.holds(SendSync::send, ctx.getLValueReferenceType(self), &inner)) {
        if (why)
          *why = "'" + nameOf(fd) + "' keeps a reference to its object in its frame" +
                 (inner.empty() ? "" : ": " + inner);
        return false;
      }
    }
  }
  return true;
}

bool SendSyncCheck::valueSend(const Expr *e, QualType t, std::string *why) {
  if (isTask(t) && !t->isReferenceType())
    return taskSend(origins(e), why);
  return traits_.holds(SendSync::send, t, why);
}

void SendSyncCheck::heldAcross(const FunctionDecl *fn, const CoroutineSuspendExpr *e, const Crossing &c,
                               ASTContext &ctx) {
  const SourceManager &sm = ctx.getSourceManager();
  const SourceLocation at = e->getBeginLoc();
  if (at.isInvalid() || sm.isInSystemHeader(sm.getExpansionLoc(at)))
    return;
  auto report = [&](const void *key, const std::string &what, const std::string &why, SourceLocation declared) {
    if (!heldReported_.insert({sm.getExpansionLoc(at).getRawEncoding(), key}).second)
      return;
    diag(at, "%0 is not Send, but it is held across a suspension where %1: %2") << what << c.reason << why;
    if (declared.isValid())
      diag(declared, "declared here", DiagnosticIDs::Note);
  };

  // The parameters, and the object of a member or lambda coroutine: alive for the whole coroutine.
  for (unsigned i = 0; i < fn->getNumParams(); ++i) {
    const ParmVarDecl *p = fn->getParamDecl(i);
    if (Facts::paramRequires(fn, i, Facts::Requires::send))
      continue; // its callers were checked
    std::string why;
    if (isTask(p->getType()) && !p->getType()->isReferenceType())
      why = "a task of unknown making (mark the parameter RELOCO_REQUIRE_SEND so callers pass a Send one)";
    else if (traits_.holds(SendSync::send, p->getType(), &why))
      continue;
    report(p, "parameter '" + p->getNameAsString() + "'", why, p->getLocation());
  }
  if (const auto *md = llvm::dyn_cast<CXXMethodDecl>(fn); md && md->isInstance()) {
    const QualType self = md->getThisType()->getPointeeType();
    std::string why;
    if (!traits_.holds(SendSync::send, ctx.getLValueReferenceType(self), &why))
      report(md, md->getParent()->isLambda() ? std::string("the closure") : std::string("'this'"), why,
             SourceLocation());
  }

  // Locals in scope: walk out from the suspension, taking what each enclosing statement declared before it.
  auto local = [&](const VarDecl *v) {
    if (!v || !v->hasLocalStorage() || llvm::isa<ParmVarDecl>(v))
      return;
    QualType t = v->getType();
    std::string why;
    bool ok;
    if (t->isReferenceType()) {
      // A reference bound to a temporary keeps the temporary alive with it.
      const Expr *init = v->getInit() ? v->getInit()->IgnoreImplicit() : nullptr;
      const auto *mt = llvm::dyn_cast_or_null<MaterializeTemporaryExpr>(init);
      ok = mt && mt->getExtendingDecl() == v ? valueSend(mt->getSubExpr(), mt->getType(), &why)
                                              : traits_.holds(SendSync::send, t, &why);
    } else {
      ok = valueSend(v->getInit(), t, &why);
    }
    if (!ok)
      report(v, "'" + v->getNameAsString() + "'", why, v->getLocation());
  };
  auto declStmt = [&](const Stmt *s) {
    if (const auto *ds = llvm::dyn_cast_or_null<DeclStmt>(s))
      for (const Decl *d : ds->decls())
        local(llvm::dyn_cast<VarDecl>(d));
  };
  DynTypedNode child = DynTypedNode::create(*static_cast<const Stmt *>(e));
  const Expr *fullExpr = e;
  bool inExpr = true;
  for (int depth = 0; depth < 64; ++depth) {
    const auto parents = ctx.getParents(child);
    if (parents.empty())
      break;
    const DynTypedNode parent = parents[0];
    const Stmt *cs = child.get<Stmt>();
    if (const auto *pe = parent.get<Expr>(); pe && inExpr) {
      fullExpr = pe;
    } else {
      inExpr = false;
    }
    if (const auto *cmp = parent.get<CompoundStmt>()) {
      for (const Stmt *s : cmp->body()) {
        if (s == cs)
          break;
        declStmt(s);
      }
    } else if (const auto *is = parent.get<IfStmt>()) {
      if (cs != is->getInit())
        declStmt(is->getInit());
      if (cs != is->getInit() && cs != is->getConditionVariableDeclStmt())
        local(is->getConditionVariable());
    } else if (const auto *ss = parent.get<SwitchStmt>()) {
      if (cs != ss->getInit())
        declStmt(ss->getInit());
      local(ss->getConditionVariable());
    } else if (const auto *ws = parent.get<WhileStmt>()) {
      local(ws->getConditionVariable());
    } else if (const auto *fs = parent.get<ForStmt>()) {
      if (cs != fs->getInit())
        declStmt(fs->getInit());
      local(fs->getConditionVariable());
    } else if (const auto *rs = parent.get<CXXForRangeStmt>()) {
      if (cs != rs->getInit() && cs != rs->getRangeStmt()) {
        declStmt(rs->getInit());
        declStmt(rs->getRangeStmt());
        declStmt(rs->getBeginStmt());
        declStmt(rs->getEndStmt());
        if (cs == rs->getBody())
          local(rs->getLoopVariable());
      }
    } else if (parent.get<CoroutineBodyStmt>() || parent.get<FunctionDecl>() || parent.get<LambdaExpr>()) {
      break;
    }
    child = parent;
  }

  // The temporaries of the full expression, which die only at its end. Inside a suspension only the operand is the
  // program's own; the rest is the compiler's await machinery.
  struct Temps : RecursiveASTVisitor<Temps> {
    llvm::SmallVector<const MaterializeTemporaryExpr *, 4> found;
    bool shouldVisitLambdaBody() const { return false; }
    bool TraverseCoawaitExpr(CoawaitExpr *c) { return TraverseStmt(c->getOperand()); }
    bool TraverseCoyieldExpr(CoyieldExpr *c) { return TraverseStmt(c->getOperand()); }
    bool VisitMaterializeTemporaryExpr(MaterializeTemporaryExpr *m) {
      if (!m->getExtendingDecl())
        found.push_back(m);
      return true;
    }
  } temps;
  temps.TraverseStmt(const_cast<Expr *>(fullExpr));
  for (const MaterializeTemporaryExpr *m : temps.found) {
    std::string why;
    if (!valueSend(m->getSubExpr(), m->getType(), &why))
      report(m, "a temporary of type '" + m->getType().getUnqualifiedType().getAsString() + "'", why,
             m->getBeginLoc());
  }

  // The awaiter itself lives in the frame across the suspension. A task's awaiter only refers to the task, which
  // the operand stands for. An awaiter made from tasks (when_all, when_any) is judged by what it is made of: the
  // tasks as they were made, its other arguments as values, and the value it yields, which the tasks produced on
  // the threads they finished on (the rest is the awaiting coroutine's own handle and an atomic count).
  const Expr *operand = e->getOperand()->IgnoreImplicit();
  if (isTask(operand->getType())) {
    // the task is checked as a value below, through the operand's temporaries or the local it came from
  } else if (origins(operand).any()) {
    auto argument = [&](const Expr *arg) {
      std::string why;
      if (!valueSend(arg, arg->getType(), &why))
        report(arg, "an argument of type '" + arg->getType().getUnqualifiedType().getAsString() + "'", why,
               arg->getBeginLoc());
    };
    if (const auto *call = llvm::dyn_cast<CallExpr>(operand))
      for (const Expr *arg : call->arguments())
        argument(arg);
    else if (const auto *ce = llvm::dyn_cast<CXXConstructExpr>(operand))
      for (const Expr *arg : ce->arguments())
        argument(arg);
    std::string why;
    if (!e->getType()->isVoidType() && !traits_.holds(SendSync::send, e->getType(), &why))
      report(e, "the value it yields ('" + e->getType().getUnqualifiedType().getAsString() + "')", why,
             SourceLocation());
  } else {
    if (const Expr *common = e->getCommonExpr()) {
      std::string why;
      if (!traits_.holds(SendSync::send, common->getType().getNonReferenceType(), &why))
        report(common, "the awaiter '" + common->getType().getNonReferenceType().getUnqualifiedType().getAsString() +
                           "'",
               why, SourceLocation());
    }
  }
}

void SendSyncCheck::staysArgument(const FunctionDecl *fd, unsigned param, const Expr *arg, const SourceManager &sm) {
  if (param >= fd->getNumParams() || !isTask(fd->getParamDecl(param)->getType()))
    return;
  const std::optional<bool> declared = paramMigrates(fd->getParamDecl(param));
  if (!declared || *declared)
    return; // nothing required of where the task finishes
  if (typeStays(arg->getType()))
    return; // its type says so, wherever it came from, as for an awaited one
  const SourceLocation loc = arg->getBeginLoc();
  if (loc.isInvalid() || sm.isInSystemHeader(sm.getExpansionLoc(loc)))
    return;
  const Origins o = origins(arg);
  std::string why;
  for (const FunctionDecl *f : o.fns)
    if (!derivedMigrates(f) && !declaredMigrates(f)) {
      why = "'" + nameOf(f) + "' does not show or declare where it finishes (its body is not visible)";
      break;
    } else if (migrates(f)) {
      why = "'" + nameOf(f) + "' may finish on another thread";
      break;
    }
  for (auto [pv, may] : o.params)
    if (may && why.empty())
      why = "the task parameter '" + pv->getNameAsString() + "' may finish on another thread";
  if (o.unknown && why.empty())
    why = "the coroutine that made the task is not known here";
  if (why.empty() || !reported_.insert(sm.getExpansionLoc(loc).getRawEncoding()).second)
    return;
  diag(loc, "'%0' needs a task that finishes on the thread that runs it, but %1") << nameOf(fd) << why;
}

void SendSyncCheck::coroutine(const FunctionDecl *fd, ASTContext &ctx) {
  const Stmt *user = userBody(fd->getBody());
  if (!user)
    return;
  const SourceManager &sm = ctx.getSourceManager();
  Suspensions s;
  s.TraverseStmt(const_cast<Stmt *>(user));
  bool anyCrossing = false;
  std::string firstReason;
  for (const CoroutineSuspendExpr *e : s.found) {
    const Crossing c = crossing(e);
    if (!c.crosses)
      continue;
    if (!anyCrossing)
      firstReason = c.reason;
    anyCrossing = true;
    if (c.undeclared) {
      const SourceLocation at = e->getBeginLoc();
      if (at.isValid() && !sm.isInSystemHeader(sm.getExpansionLoc(at)) &&
          reported_.insert(sm.getExpansionLoc(at).getRawEncoding()).second)
        diag(at, "cannot tell whether '%0' finishes on the thread that awaits it: its body is not visible here; "
                 "declare it RELOCO_MAY_MIGRATE or RELOCO_STAYS_ON_THREAD")
            << nameOf(c.undeclared);
    }
    heldAcross(fd, e, c, ctx);
  }

  // The declaration says where the coroutine finishes, for callers that cannot see this body: it must say what the
  // body does.
  if (std::optional<bool> declared = declaredMigrates(fd); declared && *declared != anyCrossing) {
    const SourceLocation at = fd->getLocation();
    if (at.isValid() && !sm.isInSystemHeader(sm.getExpansionLoc(at)) &&
        reported_.insert(sm.getExpansionLoc(at).getRawEncoding()).second) {
      if (anyCrossing && typeStays(fd->getReturnType()))
        diag(at, "'%0' returns a thread-bound task ('%1'), but it may resume on another thread: %2")
            << nameOf(fd) << fd->getReturnType().getUnqualifiedType().getAsString() << firstReason;
      else if (anyCrossing)
        diag(at, "'%0' is declared to stay on its thread, but it may resume on another: %1") << nameOf(fd)
                                                                                              << firstReason;
      else
        diag(at, "'%0' is declared to resume on another thread, but nothing in it does: drop RELOCO_MAY_MIGRATE")
            << nameOf(fd);
    }
  }
}

} // namespace reloco::tidy
