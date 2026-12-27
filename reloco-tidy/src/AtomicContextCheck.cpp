// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "AtomicContextCheck.h"

#include "clang/AST/Attr.h"
#include "clang/AST/DeclTemplate.h"
#include "clang/AST/ParentMapContext.h"
#include "clang/AST/RecursiveASTVisitor.h"
#include "clang/ASTMatchers/ASTMatchFinder.h"
#include "clang/Analysis/CFG.h"

#include <algorithm>
#include <memory>
#include <set>
#include <vector>

using namespace clang;
using namespace clang::ast_matchers;

namespace reloco::tidy {
namespace {

bool declHas(const Decl *d, llvm::StringRef name) {
  if (!d)
    return false;
  for (const Decl *r : d->redecls())
    for (const auto *a : r->specific_attrs<AnnotateAttr>())
      if (a->getAnnotation() == name)
        return true;
  return false;
}

const CXXRecordDecl *patternOf(const CXXRecordDecl *rd) {
  if (const auto *spec = llvm::dyn_cast_or_null<ClassTemplateSpecializationDecl>(rd))
    if (const CXXRecordDecl *pattern = spec->getSpecializedTemplate()->getTemplatedDecl()) // its definition, not a
      return pattern->getDefinition() ? pattern->getDefinition() : pattern;                // forward declaration
  return rd;
}

// The annotation on the class, or on the template it specialises.
bool recordHas(const CXXRecordDecl *rd, llvm::StringRef name) {
  return rd && (declHas(rd, name) || declHas(patternOf(rd), name));
}

// The annotation on the class or one of its bases.
bool classHas(const CXXRecordDecl *rd, llvm::StringRef name, int depth = 0) {
  if (!rd || depth > 8)
    return false;
  if (recordHas(rd, name))
    return true;
  if (!rd->hasDefinition())
    return false;
  for (const CXXBaseSpecifier &b : rd->bases())
    if (!b.getType()->isDependentType() && classHas(b.getType()->getAsCXXRecordDecl(), name, depth + 1))
      return true;
  return false;
}

const CXXRecordDecl *recordOf(QualType t) {
  t = t.getNonReferenceType();
  if (t.isNull() || t->isDependentType() || t->isArrayType())
    return nullptr;
  return t.getCanonicalType()->getAsCXXRecordDecl();
}

bool exposesLockApi(const CXXRecordDecl *rd) {
  for (const CXXMethodDecl *m : rd->methods())
    if (!m->isStatic() && m->getIdentifier() &&
        (m->getName() == "lock" || m->getName() == "lock_shared" || m->getName() == "read_lock" ||
         m->getName() == "write_lock"))
      return true;
  return false;
}

// A lock whose holder runs atomic (a spinlock): RELOCO_ATOMIC_LOCK on the class, a base, or the lock a class with a
// lock API wraps.
bool atomicLock(const CXXRecordDecl *rd, int depth = 0) {
  if (!rd || depth > 8)
    return false;
  if (recordHas(rd, "reloco_atomic_lock"))
    return true;
  if (!rd->hasDefinition())
    return false;
  for (const CXXBaseSpecifier &b : rd->bases())
    if (!b.getType()->isDependentType() && atomicLock(b.getType()->getAsCXXRecordDecl(), depth + 1))
      return true;
  if (!exposesLockApi(rd))
    return false;
  for (const FieldDecl *f : rd->fields()) {
    QualType t = f->getType();
    while (t->isArrayType())
      t = llvm::cast<ArrayType>(t.getCanonicalType().getTypePtr())->getElementType();
    if (t->isReferenceType() || t->isPointerType() || t->isDependentType())
      continue;
    if (atomicLock(t.getCanonicalType()->getAsCXXRecordDecl(), depth + 1))
      return true;
  }
  return false;
}

// A scope object: RELOCO_ATOMIC_SCOPE, or a RELOCO_ATOMIC_GUARD template specialised over an atomic lock.
bool scopeRecord(const CXXRecordDecl *rd) {
  if (!rd)
    return false;
  if (classHas(rd, "reloco_atomic_scope"))
    return true;
  const auto *spec = llvm::dyn_cast<ClassTemplateSpecializationDecl>(rd);
  if (!spec || !declHas(patternOf(spec), "reloco_atomic_guard"))
    return false;
  for (const TemplateArgument &a : spec->getTemplateArgs().asArray())
    if (a.getKind() == TemplateArgument::Type && atomicLock(recordOf(a.getAsType())))
      return true;
  return false;
}

// An annotation on the function, its template, or the class it is a member of.
bool fnHas(const FunctionDecl *fd, llvm::StringRef name) {
  if (!fd)
    return false;
  if (declHas(fd, name))
    return true;
  if (const FunctionDecl *pattern = fd->getTemplateInstantiationPattern(); pattern && declHas(pattern, name))
    return true;
  if (const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd))
    return recordHas(md->getParent(), name);
  return false;
}

const FunctionDecl *calleeOf(const Stmt *s) {
  if (const auto *call = llvm::dyn_cast<CallExpr>(s))
    return call->getDirectCallee();
  if (const auto *ce = llvm::dyn_cast<CXXConstructExpr>(s))
    return ce->getConstructor();
  return nullptr;
}

bool paramHas(const FunctionDecl *fd, unsigned i, llvm::StringRef name) {
  for (const FunctionDecl *r : fd->redecls())
    if (i < r->getNumParams() && declHas(r->getParamDecl(i), name))
      return true;
  if (const FunctionDecl *pattern = fd->getTemplateInstantiationPattern())
    if (i < pattern->getNumParams() && declHas(pattern->getParamDecl(i), name))
      return true;
  return false;
}

// The atomic depth over every path reaching a point.
struct State {
  bool reached = false;
  int lo = 0;
  int hi = 0;
  SourceLocation entry; // where the outermost atomic scope of the deepest path began

  bool operator==(const State &o) const { return reached == o.reached && lo == o.lo && hi == o.hi; }
  void join(const State &o) {
    if (!o.reached)
      return;
    if (!reached) {
      *this = o;
      return;
    }
    if (o.hi > hi || (o.hi == hi && entry.isInvalid()))
      entry = o.entry;
    lo = std::min(lo, o.lo);
    hi = std::max(hi, o.hi);
  }
};

// Depth is bounded so loops that enter without leaving reach a fixed point.
constexpr int maxDepth = 8;

} // namespace

class AtomicContextCheck::Analysis {
public:
  Analysis(AtomicContextCheck &check, ASTContext &ctx) : check_(check), ctx_(ctx) {}

  std::string sleepChain(const FunctionDecl *fd) {
    if (!fd)
      return {};
    fd = fd->getCanonicalDecl();
    if (const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd); md && md->getParent()->isLambda())
      return {}; // a lambda's body is judged where the lambda is created
    if (fnHas(fd, "reloco_atomic_only") || fnHas(fd, "reloco_atomic_entry"))
      return {}; // these never sleep: a sleeping call inside one is reported there
    if (fnHas(fd, "reloco_might_sleep"))
      return name(fd);
    if (auto it = check_.sleepMemo_.find(fd); it != check_.sleepMemo_.end())
      return it->second;
    if (!check_.sleepBusy_.insert(fd).second)
      return {};
    std::string chain;
    const FunctionDecl *def = nullptr;
    if (!fd->hasBody(def))
      if (const FunctionDecl *member = fd->getInstantiatedFromMemberFunction())
        member->hasBody(def);
    if (def && def->getBody()) {
      struct Finder : RecursiveASTVisitor<Finder> {
        Analysis &a;
        std::string chain;
        explicit Finder(Analysis &an) : a(an) {}
        bool shouldVisitLambdaBody() const { return false; }
        bool visit(const Stmt *s) {
          if (const FunctionDecl *callee = calleeOf(s))
            if (std::string c = a.sleepChain(callee); !c.empty()) {
              chain = a.name(callee) == c ? c : a.name(callee) + " -> " + c;
              return false;
            }
          return true;
        }
        bool VisitCallExpr(CallExpr *c) { return visit(c); }
        bool VisitCXXConstructExpr(CXXConstructExpr *c) { return visit(c); }
      } finder(*this);
      finder.TraverseStmt(def->getBody());
      chain = finder.chain;
    }
    check_.sleepBusy_.erase(fd);
    check_.sleepMemo_[fd] = chain;
    return chain;
  }

  // Analyses `fn` from `base`; a lambda created inside is analysed in the state where it is created.
  void run(const FunctionDecl *fn, State base) {
    if (!fn->hasBody() || fn->isInvalidDecl() || fn->isDependentContext())
      return;
    CFG::BuildOptions opts;
    opts.setAllAlwaysAdd();
    opts.AddImplicitDtors = true;
    opts.AddTemporaryDtors = true;
    opts.AddInitializers = true;
    const std::unique_ptr<CFG> cfg = ctx_.getDiagnostics().hasUncompilableErrorOccurred()
                                         ? nullptr // no reliable flow graph of code that does not compile
                                         : CFG::buildCFG(fn, fn->getBody(), &ctx_, opts);
    if (!cfg)
      return;
    std::vector<State> in(cfg->getNumBlockIDs()), out(cfg->getNumBlockIDs());
    const CFGBlock &entry = cfg->getEntry();
    for (bool changed = true; changed;) {
      changed = false;
      for (const CFGBlock *b : *cfg) {
        State s;
        if (b == &entry)
          s = base;
        else
          for (const CFGBlock::AdjacentBlock &pred : b->preds())
            if (pred.isReachable())
              s.join(out[pred->getBlockID()]);
        in[b->getBlockID()] = s;
        if (s.reached)
          for (const CFGElement &el : *b)
            step(el, s, nullptr);
        if (!(s == out[b->getBlockID()])) {
          out[b->getBlockID()] = s;
          changed = true;
        }
      }
    }
    std::vector<std::pair<const LambdaExpr *, State>> lambdas;
    for (const CFGBlock *b : *cfg) {
      State s = in[b->getBlockID()];
      if (!s.reached)
        continue;
      for (const CFGElement &el : *b)
        step(el, s, &lambdas);
    }
    for (auto &[lambda, st] : lambdas) {
      State inner = st;
      if (callbackArgument(lambda))
        enter(inner, lambda->getBeginLoc());
      if (const CXXMethodDecl *op = lambda->getCallOperator(); op && lambdaSeen_.insert(op).second)
        run(op, inner);
    }
  }

  // The state a function's body starts in, from its annotations and parameters.
  State baseOf(const FunctionDecl *fn) const {
    State s;
    s.reached = true;
    bool atomic = fnHas(fn, "reloco_atomic_only") || fnHas(fn, "reloco_atomic_entry");
    for (const ParmVarDecl *p : fn->parameters())
      atomic = atomic || recordHas(recordOf(p->getType()), "reloco_atomic_token");
    if (atomic) {
      s.lo = s.hi = 1;
      s.entry = fn->getLocation();
    }
    return s;
  }

  std::string name(const FunctionDecl *fd) const {
    std::string n;
    if (const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd); md && md->getParent()->getIdentifier())
      n = md->getParent()->getNameAsString() + "::";
    return n + fd->getNameAsString();
  }

private:
  void step(const CFGElement &el, State &s, std::vector<std::pair<const LambdaExpr *, State>> *lambdas) {
    switch (el.getKind()) {
    case CFGElement::Statement:
    case CFGElement::Constructor: {
      const Stmt *st = el.castAs<CFGStmt>().getStmt();
      if (const auto *le = llvm::dyn_cast<LambdaExpr>(st)) {
        if (lambdas)
          lambdas->emplace_back(le, s);
        return;
      }
      call(st, s, lambdas != nullptr);
      return;
    }
    case CFGElement::AutomaticObjectDtor: {
      const VarDecl *vd = el.castAs<CFGAutomaticObjDtor>().getVarDecl();
      if (vd && !vd->getType()->isArrayType() && scopeRecord(recordOf(vd->getType())))
        leave(s);
      return;
    }
    case CFGElement::TemporaryDtor: {
      const CXXBindTemporaryExpr *bt = el.castAs<CFGTemporaryDtor>().getBindTemporaryExpr();
      if (bt && scopeRecord(recordOf(bt->getType())))
        leave(s);
      return;
    }
    default:
      return;
    }
  }

  static void enter(State &s, SourceLocation at) {
    if (s.hi == 0 || s.entry.isInvalid())
      s.entry = at;
    s.lo = std::min(s.lo + 1, maxDepth);
    s.hi = std::min(s.hi + 1, maxDepth);
  }
  static void leave(State &s) {
    s.lo = std::max(0, s.lo - 1);
    s.hi = std::max(0, s.hi - 1);
  }

  void call(const Stmt *st, State &s, bool report) {
    const FunctionDecl *fd = calleeOf(st);
    if (!fd)
      return;
    const SourceLocation at = st->getBeginLoc();
    // A scope object comes into existence: constructed in place, or returned by value from a factory.
    const auto *ctor = llvm::dyn_cast<CXXConstructExpr>(st);
    const bool makesScope =
        ctor && !ctor->getConstructor()->isCopyOrMoveConstructor() && scopeRecord(recordOf(ctor->getType()));
    const auto *callExpr = llvm::dyn_cast<CallExpr>(st);
    const bool returnsScope =
        callExpr && !callExpr->getType()->isReferenceType() && scopeRecord(recordOf(callExpr->getType()));
    if (report) {
      if (s.hi > 0)
        if (std::string chain = sleepChain(fd); !chain.empty())
          diagSleep(at, fd, chain, s);
      if (s.lo == 0 && fnHas(fd, "reloco_atomic_only"))
        diagNeedsAtomic(at, fd);
    }
    if (makesScope || returnsScope || fnHas(fd, "reloco_enter_atomic"))
      enter(s, at);
    if (fnHas(fd, "reloco_leave_atomic"))
      leave(s);
  }

  bool firstReport(SourceLocation at) {
    return check_.reported_.insert(ctx_.getSourceManager().getExpansionLoc(at).getRawEncoding()).second;
  }

  void diagSleep(SourceLocation at, const FunctionDecl *fd, const std::string &chain, const State &s) {
    if (!firstReport(at))
      return;
    const std::string via = chain == name(fd) ? "" : " (via " + chain + ")";
    check_.diag(at, "'%0' may sleep%1, but this point may be in atomic context: end the atomic scope before the "
                    "call, or use a variant that does not block (try_lock)")
        << name(fd) << via;
    if (s.entry.isValid())
      check_.diag(s.entry, "atomic context begins here", DiagnosticIDs::Note);
  }

  void diagNeedsAtomic(SourceLocation at, const FunctionDecl *fd) {
    if (!firstReport(at))
      return;
    check_.diag(at, "'%0' needs atomic context, but this point may be preemptible: take an atomic scope (an irq or "
                    "preemption guard) first, pass the proof token, or mark the caller RELOCO_ATOMIC_ONLY")
        << name(fd);
  }

  // The lambda is the argument for a RELOCO_ATOMIC_CALLBACK parameter.
  bool callbackArgument(const LambdaExpr *le) {
    DynTypedNode node = DynTypedNode::create(*static_cast<const Stmt *>(le));
    for (int depth = 0; depth < 8; ++depth) {
      auto parents = ctx_.getParents(node);
      if (parents.empty())
        return false;
      node = parents[0];
      const auto *call = node.get<CallExpr>();
      const auto *ctor = node.get<CXXConstructExpr>();
      if (!call && !ctor)
        continue;
      const FunctionDecl *fd = call ? call->getDirectCallee() : ctor->getConstructor();
      if (!fd)
        return false;
      const unsigned n = call ? call->getNumArgs() : ctor->getNumArgs();
      const unsigned skip = call && llvm::isa<CXXOperatorCallExpr>(call) && llvm::isa<CXXMethodDecl>(fd) ? 1 : 0;
      for (unsigned i = skip; i < n; ++i) {
        const Expr *arg = call ? call->getArg(i) : ctor->getArg(i);
        if (arg->getSourceRange().fullyContains(le->getSourceRange()) && i - skip < fd->getNumParams())
          return paramHas(fd, i - skip, "reloco_atomic_callback");
      }
      return false;
    }
    return false;
  }

  AtomicContextCheck &check_;
  ASTContext &ctx_;
  std::set<const CXXMethodDecl *> lambdaSeen_;
};

void AtomicContextCheck::registerMatchers(MatchFinder *finder) {
  finder->addMatcher(functionDecl(unless(isImplicit())).bind("fn"), this);
}

void AtomicContextCheck::check(const MatchFinder::MatchResult &result) {
  const auto *fn = result.Nodes.getNodeAs<FunctionDecl>("fn");
  if (!fn || fn->isInvalidDecl() || fn->isDependentContext())
    return;
  if (const auto *md = llvm::dyn_cast<CXXMethodDecl>(fn); md && md->getParent()->isLambda())
    return; // analysed with the function that creates it
  Analysis an(*this, *result.Context);
  if (fnHas(fn, "reloco_might_sleep") && (declHas(fn, "reloco_atomic_only") || declHas(fn, "reloco_atomic_entry")) &&
      reported_.insert(fn->getLocation().getRawEncoding()).second)
    diag(fn->getLocation(), "'%0' is marked both RELOCO_MIGHT_SLEEP and RELOCO_ATOMIC_ONLY/RELOCO_ATOMIC_ENTRY: a "
                            "function in atomic context cannot sleep")
        << an.name(fn);
  if (fn->isThisDeclarationADefinition() && fn->getBody())
    an.run(fn, an.baseOf(fn));
}

} // namespace reloco::tidy
