// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include "Checks.h"

#include "clang/AST/ParentMapContext.h"
#include "clang/AST/RecursiveASTVisitor.h"
#include "clang/Analysis/CFG.h"

#include <algorithm>
#include <map>
#include <optional>
#include <string>
#include <tuple>
#include <set>
#include <vector>

namespace reloco::tidy {

namespace {

// A moved place: a local/parameter (or `this`, with a null root) plus a field path. `x` moved whole has an
// empty path; `std::move(x.f.g)` moves the place x -> f -> g and leaves x.h valid.
struct MovedKey {
  const VarDecl *root = nullptr;
  std::vector<const FieldDecl *> path;
  bool operator==(const MovedKey &o) const { return root == o.root && path == o.path; }
  bool operator<(const MovedKey &o) const { return std::tie(root, path) < std::tie(o.root, o.path); }
  // One path is a prefix of the other: the two places share storage.
  [[nodiscard]] bool overlaps(const MovedKey &o) const {
    if (root != o.root)
      return false;
    const size_t n = std::min(path.size(), o.path.size());
    return std::equal(path.begin(), path.begin() + static_cast<std::ptrdiff_t>(n), o.path.begin());
  }
  [[nodiscard]] bool isThis() const { return root == nullptr; }
  [[nodiscard]] std::string str() const {
    std::string s = root ? root->getName().str() : "this";
    for (const FieldDecl *f : path)
      s += (root ? "." : "->") + f->getName().str();
    return s;
  }
};

using MovedSet = std::map<MovedKey, SourceLocation>;

bool isStdMove(const CallExpr *call) {
  const FunctionDecl *fd = call->getDirectCallee();
  if (!fd || !fd->getIdentifier() || fd->getName() != "move" || call->getNumArgs() != 1)
    return false;
  const auto *ns = llvm::dyn_cast<NamespaceDecl>(fd->getDeclContext()->getRedeclContext());
  return ns && ns->getIdentifier() && ns->getName() == "std";
}

// A local pointer initialised with `&x` and only ever read afterwards: `*p` and `p->f` are places of `x`.
using PointerAliases = std::map<const VarDecl *, MovedKey>;

std::optional<MovedKey> placeOfExpr(const Expr *e, const PointerAliases *aliases = nullptr);

// `T &same(T &v) { return v; }`: a call hands back the argument it was given, so it names the same place.
const Expr *identityArgument(const CallExpr *call) {
  const FunctionDecl *fd = call->getDirectCallee();
  if (!fd || llvm::isa<CXXMethodDecl>(fd) || !fd->getReturnType()->isLValueReferenceType())
    return nullptr;
  const FunctionDecl *def = fd->getDefinition();
  if (!def)
    if (const FunctionDecl *pattern = fd->getTemplateInstantiationPattern())
      def = pattern->getDefinition();
  const auto *body = def ? llvm::dyn_cast_or_null<CompoundStmt>(def->getBody()) : nullptr;
  if (!body || body->size() != 1)
    return nullptr;
  const auto *ret = llvm::dyn_cast<ReturnStmt>(body->body_front());
  const auto *dre = ret && ret->getRetValue() ? llvm::dyn_cast<DeclRefExpr>(ret->getRetValue()->IgnoreParenImpCasts()) : nullptr;
  const auto *parm = dre ? llvm::dyn_cast<ParmVarDecl>(dre->getDecl()) : nullptr;
  if (!parm || !parm->getType()->isLValueReferenceType())
    return nullptr;
  const unsigned i = parm->getFunctionScopeIndex();
  return i < call->getNumArgs() ? call->getArg(i) : nullptr;
}

// The pointer alias a pointer-valued expression is, if any.
const MovedKey *aliasTarget(const Expr *e, const PointerAliases *aliases) {
  if (!aliases || !e)
    return nullptr;
  const auto *dre = llvm::dyn_cast<DeclRefExpr>(e->IgnoreParenImpCasts());
  const auto *vd = dre ? llvm::dyn_cast<VarDecl>(dre->getDecl()) : nullptr;
  auto it = vd ? aliases->find(vd) : aliases->end();
  return it == aliases->end() ? nullptr : &it->second;
}

// Resolves `x`, `x.f.g`, `this->f` (or an implicit-this member), `*p` / `p->f` for a pointer alias `p = &x`,
// and `same(x)` for a helper returning its reference argument, to a place.
std::optional<MovedKey> placeOfExpr(const Expr *e, const PointerAliases *aliases) {
  std::vector<const FieldDecl *> rev;
  for (e = e ? e->IgnoreParenImpCasts() : nullptr; e;) {
    if (const auto *me = llvm::dyn_cast<MemberExpr>(e)) {
      const auto *fd = llvm::dyn_cast<FieldDecl>(me->getMemberDecl());
      if (!fd)
        return std::nullopt;
      const Expr *base = me->getBase()->IgnoreParenImpCasts();
      rev.push_back(fd);
      if (me->isArrow() && !llvm::isa<CXXThisExpr>(base)) {
        const MovedKey *target = aliasTarget(base, aliases);
        if (!target)
          return std::nullopt;
        MovedKey key = *target;
        key.path.insert(key.path.end(), rev.rbegin(), rev.rend());
        return key;
      }
      e = base;
      continue;
    }
    std::optional<MovedKey> base;
    if (const auto *dre = llvm::dyn_cast<DeclRefExpr>(e)) {
      const auto *vd = llvm::dyn_cast<VarDecl>(dre->getDecl());
      if (!vd || vd->isStaticLocal() || vd->hasGlobalStorage())
        return std::nullopt;
      base = MovedKey{vd, {}};
    } else if (llvm::isa<CXXThisExpr>(e)) {
      base = MovedKey{};
    } else if (const auto *uo = llvm::dyn_cast<UnaryOperator>(e); uo && uo->getOpcode() == UO_Deref) {
      if (const MovedKey *target = aliasTarget(uo->getSubExpr(), aliases))
        base = *target;
    } else if (const auto *call = llvm::dyn_cast<CallExpr>(e)) {
      if (const Expr *arg = identityArgument(call))
        base = placeOfExpr(arg, aliases);
    }
    if (!base)
      return std::nullopt;
    base->path.insert(base->path.end(), rev.rbegin(), rev.rend());
    return base;
  }
  return std::nullopt;
}

// Pointer locals that are initialised with the address of a place and then only read: each one is an alias.
PointerAliases collectPointerAliases(const FunctionDecl *fn, ASTContext &ctx) {
  struct Finder : RecursiveASTVisitor<Finder> {
    std::map<const VarDecl *, MovedKey> candidates;
    std::set<const VarDecl *> spoiled;
    std::vector<const DeclRefExpr *> refs;
    bool VisitVarDecl(VarDecl *vd) {
      if (llvm::isa<ParmVarDecl>(vd) || !vd->hasLocalStorage() || !vd->getType()->isPointerType() ||
          vd->getType().isVolatileQualified() || !vd->hasInit())
        return true;
      const auto *uo = llvm::dyn_cast<UnaryOperator>(vd->getInit()->IgnoreParenImpCasts());
      if (!uo || uo->getOpcode() != UO_AddrOf)
        return true;
      if (auto key = placeOfExpr(uo->getSubExpr()); key && !key->isThis())
        candidates.emplace(vd, *key);
      return true;
    }
    bool VisitDeclRefExpr(DeclRefExpr *dre) {
      refs.push_back(dre);
      return true;
    }
  } finder;
  finder.TraverseStmt(fn->getBody());
  PointerAliases aliases;
  if (finder.candidates.empty())
    return aliases;
  for (const DeclRefExpr *dre : finder.refs) {
    const auto *vd = llvm::dyn_cast<VarDecl>(dre->getDecl());
    if (!vd || !finder.candidates.count(vd))
      continue;
    // Only a plain read of the pointer value keeps it pointing where it was initialised.
    auto parents = ctx.getParents(*dre);
    const auto *cast = parents.empty() ? nullptr : parents[0].get<ImplicitCastExpr>();
    if (!cast || cast->getCastKind() != CK_LValueToRValue)
      finder.spoiled.insert(vd);
  }
  for (auto &[vd, key] : finder.candidates)
    if (!finder.spoiled.count(vd))
      aliases.emplace(vd, key);
  return aliases;
}

// `std::forward<T>(x)` with a non-reference T is an unconditional move (its result is an xvalue).
bool isStdForwardMove(const CallExpr *call) {
  const FunctionDecl *fd = call->getDirectCallee();
  if (!fd || !fd->getIdentifier() || fd->getName() != "forward" || call->getNumArgs() != 1 || !call->isXValue())
    return false;
  const auto *ns = llvm::dyn_cast<NamespaceDecl>(fd->getDeclContext()->getRedeclContext());
  return ns && ns->getIdentifier() && ns->getName() == "std";
}

// `static_cast<T &&>(x)`: the spelled-out form of std::move.
bool isRvalueCast(const Stmt *s) {
  const auto *sc = llvm::dyn_cast<CXXStaticCastExpr>(s);
  return sc && sc->getTypeAsWritten()->isRValueReferenceType() && sc->getSubExpr()->isLValue();
}

// The place moved by `std::move(place)`, or nullopt when the move cannot leave it in a moved-from state.
std::optional<MovedKey> movedPlace(const Expr *arg, ASTContext &ctx, const PointerAliases &aliases) {
  const QualType t = arg->getType().getNonReferenceType();
  if (t.isNull() || t->isDependentType() || t->isScalarType() || t.isTriviallyCopyableType(ctx))
    return std::nullopt;
  auto key = placeOfExpr(arg, &aliases);
  if (key && key->isThis() && key->path.empty())
    return std::nullopt; // std::move(*this) is not a field move
  return key;
}

bool isReinitName(llvm::StringRef n) {
  return n == "clear" || n == "reset" || n == "assign" || n == "emplace" || n == "emplace_back" || n == "reinit" ||
         n == "init" || n == "destroy";
}

// The lambda a variable holds when it is initialised with one (the closure, or a callable wrapper built from it).
const LambdaExpr *heldLambda(const VarDecl *v) {
  const Expr *e = v && v->hasInit() ? v->getInit() : nullptr;
  while (e) {
    e = e->IgnoreImplicit();
    if (const auto *le = llvm::dyn_cast<LambdaExpr>(e))
      return le;
    const auto *ce = llvm::dyn_cast<CXXConstructExpr>(e);
    if (!ce || ce->getNumArgs() != 1)
      return nullptr;
    e = ce->getArg(0);
  }
  return nullptr;
}

class Analysis {
public:
  Analysis(ASTContext &ctx, PointerAliases aliases) : ctx_(ctx), aliases_(std::move(aliases)) {}

  // The place expression a root (variable reference or `this`) is the start of, e.g. `x` in `x.f.g`.
  const Expr *climb(const Expr *root) {
    const Expr *top = root;
    // A pointer alias is the start of the place `*p` (or `p->f`, handled below), not a place of its own.
    if (aliasTarget(root, &aliases_))
      if (const auto *uo = llvm::dyn_cast_or_null<UnaryOperator>(parentOf(root)); uo && uo->getOpcode() == UO_Deref)
        top = uo;
    for (;;) {
      const Stmt *p = parentOf(top);
      const auto *me = p ? llvm::dyn_cast<MemberExpr>(p) : nullptr;
      if (!me || !llvm::isa<FieldDecl>(me->getMemberDecl()) || me->getBase()->IgnoreParenImpCasts() != top->IgnoreParenImpCasts() ||
          (me->isArrow() && !llvm::isa<CXXThisExpr>(root) && !(top == root && aliasTarget(root, &aliases_))))
        return top;
      top = me;
    }
  }

  // `x = ...`, `x.f = ...` (builtin or overloaded): the place is valid again afterwards.
  std::optional<MovedKey> assignedPlace(const Stmt *s) const {
    const Expr *lhs = nullptr;
    if (const auto *bo = llvm::dyn_cast<BinaryOperator>(s); bo && bo->isAssignmentOp())
      lhs = bo->getLHS();
    else if (const auto *oc = llvm::dyn_cast<CXXOperatorCallExpr>(s); oc && oc->isAssignmentOp() && oc->getNumArgs())
      lhs = oc->getArg(0);
    return lhs ? placeOfExpr(lhs, &aliases_) : std::nullopt;
  }

  // `x.clear()` and friends re-establish a known state.
  std::optional<MovedKey> reinitPlace(const Stmt *s) const {
    const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(s);
    if (!mc || !mc->getMethodDecl() || !mc->getMethodDecl()->getIdentifier() ||
        !isReinitName(mc->getMethodDecl()->getName()))
      return std::nullopt;
    return placeOfExpr(mc->getImplicitObjectArgument(), &aliases_);
  }

  // The place is only a target being (re)initialised, not a use of the old value.
  bool isReinitTarget(const Expr *top) {
    const Stmt *p = parentOf(top);
    if (!p)
      return false;
    if (const auto *bo = llvm::dyn_cast<BinaryOperator>(p); bo && bo->isAssignmentOp() && bo->getLHS()->IgnoreParenImpCasts() == top)
      return true;
    if (const auto *oc = llvm::dyn_cast<CXXOperatorCallExpr>(p);
        oc && oc->isAssignmentOp() && oc->getNumArgs() && oc->getArg(0)->IgnoreParenImpCasts() == top)
      return true;
    if (const auto *me = llvm::dyn_cast<MemberExpr>(p))
      if (const Stmt *pp = parentOf(me))
        if (const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(pp); mc && mc->getMethodDecl() &&
                                                                   mc->getMethodDecl()->getIdentifier() &&
                                                                   isReinitName(mc->getMethodDecl()->getName()))
          return true;
    return false;
  }

  // Applies one CFG element; reports uses of moved places when `report` is set.
  template <typename Report> void step(const Stmt *s, MovedSet &moved, Report &&report) {
    const Expr *root = nullptr;
    if (const auto *dre = llvm::dyn_cast<DeclRefExpr>(s); dre && llvm::isa<VarDecl>(dre->getDecl()))
      root = dre;
    else if (llvm::isa<CXXThisExpr>(s))
      root = llvm::cast<CXXThisExpr>(s);
    if (root) {
      if (moved.empty())
        return;
      // Calling (or handing on) a lambda that captures by reference uses what it captured.
      if (const auto *dre = llvm::dyn_cast<DeclRefExpr>(root))
        if (const LambdaExpr *le = heldLambda(llvm::dyn_cast<VarDecl>(dre->getDecl()))) {
          for (const LambdaCapture &c : le->captures()) {
            if (!c.capturesVariable())
              continue;
            const auto *captured_var = llvm::dyn_cast<VarDecl>(c.getCapturedVar());
            if (!captured_var)
              continue;
            MovedKey captured{captured_var, {}};
            // A captured pointer alias reaches what it points at, whichever way the pointer itself was captured.
            if (auto it = aliases_.find(captured_var); it != aliases_.end())
              captured = it->second;
            else if (c.getCaptureKind() != LCK_ByRef)
              continue;
            for (const auto &[moved_key, at] : moved)
              if (moved_key.overlaps(captured)) {
                report(root, moved_key, at);
                return;
              }
          }
          return;
        }
      const Expr *top = climb(root);
      auto key = placeOfExpr(top, &aliases_);
      // A bare `this` (method call, `*this`) is not a use of one moved member: that would flag every idiom.
      if (!key || (key->isThis() && key->path.empty()) || isReinitTarget(top))
        return;
      for (const auto &[moved_key, at] : moved)
        if (moved_key.overlaps(*key)) {
          report(root, *key, at);
          return;
        }
      return;
    }
    if (const auto *call = llvm::dyn_cast<CallExpr>(s); call && (isStdMove(call) || isStdForwardMove(call))) {
      if (auto key = movedPlace(call->getArg(0), ctx_, aliases_))
        moved[*key] = call->getBeginLoc();
      return;
    }
    if (isRvalueCast(s)) {
      const auto *sc = llvm::cast<CXXStaticCastExpr>(s);
      if (auto key = movedPlace(sc->getSubExpr(), ctx_, aliases_))
        moved[*key] = sc->getBeginLoc();
      return;
    }
    // A declaration creates a new object: whatever an earlier loop iteration moved from is a different variable.
    if (const auto *ds = llvm::dyn_cast<DeclStmt>(s)) {
      for (const Decl *d : ds->decls())
        if (const auto *vd = llvm::dyn_cast<VarDecl>(d))
          std::erase_if(moved, [&](const auto &kv) { return kv.first.root == vd; });
      return;
    }
    std::optional<MovedKey> revived = assignedPlace(s);
    if (!revived)
      revived = reinitPlace(s);
    if (revived)
      std::erase_if(moved, [&](const auto &kv) {
        const MovedKey &k = kv.first;
        return k.root == revived->root && k.path.size() >= revived->path.size() &&
               std::equal(revived->path.begin(), revived->path.end(), k.path.begin());
      });
  }

private:
  const Stmt *parentOf(const Stmt *s) {
    for (const Stmt *cur = s;;) {
      auto parents = ctx_.getParents(*cur);
      if (parents.empty())
        return nullptr;
      const Stmt *p = parents[0].get<Stmt>();
      if (!p)
        return nullptr;
      if (llvm::isa<ImplicitCastExpr>(p) || llvm::isa<ParenExpr>(p)) {
        cur = p;
        continue;
      }
      return p;
    }
  }

  ASTContext &ctx_;
  PointerAliases aliases_;
};

} // namespace

void UseAfterMoveCheck::registerMatchers(MatchFinder *finder) {
  finder->addMatcher(functionDecl(isDefinition(), unless(isImplicit()),
                                  forEachDescendant(expr(anyOf(callExpr(callee(functionDecl(hasAnyName("::std::move", "::std::forward")))),
                                                               cxxStaticCastExpr(hasDestinationType(rValueReferenceType()))))))
                         .bind("fn"),
                     this);
}

void UseAfterMoveCheck::check(const MatchFinder::MatchResult &result) {
  const auto *fn = result.Nodes.getNodeAs<FunctionDecl>("fn");
  if (!fn || !fn->getBody() || fn->isInvalidDecl() || exempt(*result.SourceManager, fn->getLocation()))
    return;
  if (!seen_.insert(fn->getCanonicalDecl()).second)
    return;

  CFG::BuildOptions opts;
  opts.setAllAlwaysAdd();
  const std::unique_ptr<CFG> cfg = CFG::buildCFG(fn, fn->getBody(), result.Context, opts);
  if (!cfg)
    return;

  Analysis an(*result.Context, collectPointerAliases(fn, *result.Context));
  std::vector<const CFGBlock *> blocks;
  for (const CFGBlock *b : *cfg)
    blocks.push_back(b);

  // May-analysis: a variable is "moved" at a point if some path to it moved the variable and did not reinitialise it.
  std::vector<MovedSet> in(cfg->getNumBlockIDs()), out(cfg->getNumBlockIDs());
  for (bool changed = true; changed;) {
    changed = false;
    for (const CFGBlock *b : blocks) {
      MovedSet s;
      for (const CFGBlock::AdjacentBlock &pred : b->preds())
        if (pred.isReachable())
          for (const auto &kv : out[pred->getBlockID()])
            s.emplace(kv);
      in[b->getBlockID()] = s;
      for (const CFGElement &el : *b)
        if (auto cs = el.getAs<CFGStmt>())
          an.step(cs->getStmt(), s, [](const Expr *, const MovedKey &, SourceLocation) {});
      if (s != out[b->getBlockID()]) {
        out[b->getBlockID()] = std::move(s);
        changed = true;
      }
    }
  }

  std::set<const Expr *> reported;
  for (const CFGBlock *b : blocks) {
    MovedSet s = in[b->getBlockID()];
    for (const CFGElement &el : *b)
      if (auto cs = el.getAs<CFGStmt>())
        an.step(cs->getStmt(), s, [&](const Expr *use, const MovedKey &key, SourceLocation movedAt) {
          if (!reported.insert(use).second || exempt(*result.SourceManager, use->getBeginLoc()))
            return;
          const auto *dre = llvm::dyn_cast<DeclRefExpr>(use);
          const auto *closure = dre ? llvm::dyn_cast<VarDecl>(dre->getDecl()) : nullptr;
          if (closure && heldLambda(closure) && closure != key.root)
            diag(use->getBeginLoc(), "%0 is used after it was moved from, through the lambda %1 that captures a "
                                     "reference or pointer to it")
                << key.str() << closure;
          else
            diag(use->getBeginLoc(), "%0 is used after it was moved from") << key.str();
          diag(movedAt, "moved here", DiagnosticIDs::Note);
          howToFix(use->getBeginLoc(), "reassign it ('x = T{};') or call a reinitialising member ('x.clear();') before "
                                       "reuse, copy explicitly ('T copy(x);') instead of moving, or restructure so the "
                                       "moved-from value is never touched again (Rust rejects this at compile time)");
        });
  }
}

} // namespace reloco::tidy
