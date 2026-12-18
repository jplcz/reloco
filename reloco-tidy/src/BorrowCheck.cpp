// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// reloco-borrow: Rust's borrow rules where breaking them is a memory error.
//
//  * A loan lives while a local that may hold it is live (used later): non-lexical lifetimes.
//  * Writing, moving or destroying a place conflicts with every live loan of an overlapping place (B1, B5).
//  * Writing through a reference or pointer writes what it borrows: it conflicts with every other live loan of
//    those places, except loans held by the locals it was itself derived from (its iterator may write an element
//    while the container reference it came from lives on).
//  * A call that writes through one argument holds the other arguments' loans while it runs (lowered in Mir).
//  * Reads never conflict: with the rules above, no read can reach memory a write invalidated.
//  * Any write conflicts, as in Rust. A range-for's begin and end iterators are one borrow (Rust's iter_mut).
//  * A local may not be destroyed while a live local holds a loan of it (B3, B7).
//  * A local that may have been moved from may not be used until it is assigned again (B5).
//
// Everything a function does is lowered to the operations in Mir.h; what calls do comes from Facts, which reads
// the callees' bodies.

#include "BorrowCheck.h"

#include "Facts.h"
#include "Mir.h"

#include "clang/ASTMatchers/ASTMatchFinder.h"
#include "clang/Lex/Preprocessor.h"

#include "llvm/ADT/BitVector.h"
#include "llvm/ADT/DenseSet.h"

#include <cstdlib>
#include <set>

using namespace clang;
using namespace clang::ast_matchers;

namespace reloco::tidy {

namespace {

using LoanSet = std::set<LoanId>;

struct State {
  std::vector<LoanSet> holds;        // per local: the loans it may hold
  std::vector<llvm::BitVector> from; // per local: the locals its loans were copied from, transitively
  llvm::BitVector moved;             // per local: may have been moved from
  bool operator==(const State &o) const { return holds == o.holds && from == o.from && moved == o.moved; }
};

bool prefix(const Place &a, const Place &b) {
  if (a.path.size() > b.path.size())
    return false;
  for (size_t i = 0; i < a.path.size(); ++i)
    if (a.path[i] != b.path[i])
      return false;
  return true;
}

// Two places overlap when one contains the other. Behind a reference or pointer (`*data`, a parameter's referent)
// the path is not followed, so two places behind the same one overlap: the whole referent, as Rust's `*data`.
bool overlap(const Place &a, const Place &b) {
  if (a.root != b.root || a.deref != b.deref)
    return false;
  // Two captures of a closure are two variables of the enclosing function: what they refer to is distinct.
  if (a.deref && !a.path.empty() && !b.path.empty() && a.path.front() != b.path.front() &&
      llvm::cast<clang::CXXRecordDecl>(a.path.front()->getParent())->isLambda() &&
      llvm::cast<clang::CXXRecordDecl>(b.path.front()->getParent())->isLambda())
    return false;
  return a.deref || prefix(a, b) || prefix(b, a);
}

class Analysis {
public:
  Analysis(const Body &body, BorrowCheck &check) : body_(body), check_(check) {}

  void run() {
    const size_t nb = body_.blocks.size();
    const size_t nl = body_.locals.size();
    // Liveness, backward.
    liveIn_.assign(nb, llvm::BitVector(nl));
    liveOut_.assign(nb, llvm::BitVector(nl));
    for (bool changed = true; changed;) {
      changed = false;
      for (size_t b = nb; b-- > 0;) {
        llvm::BitVector out(nl);
        for (unsigned s : body_.blocks[b].succs)
          out |= liveIn_[s];
        llvm::BitVector in = out;
        const auto &ops = body_.blocks[b].ops;
        for (size_t i = ops.size(); i-- > 0;)
          liveStep(ops[i], in);
        if (out != liveOut_[b] || in != liveIn_[b]) {
          liveOut_[b] = out;
          liveIn_[b] = in;
          changed = true;
        }
      }
    }
    // Loans held and moves, forward.
    State empty{std::vector<LoanSet>(nl), std::vector<llvm::BitVector>(nl, llvm::BitVector(nl)), llvm::BitVector(nl)};
    in_.assign(nb, empty);
    std::vector<bool> seen(nb, false);
    std::vector<unsigned> work{body_.entry};
    seen[body_.entry] = true;
    while (!work.empty()) {
      const unsigned b = work.back();
      work.pop_back();
      State s = in_[b];
      for (const Op &op : body_.blocks[b].ops)
        step(op, s, nullptr);
      for (unsigned succ : body_.blocks[b].succs) {
        State merged = in_[succ];
        for (size_t l = 0; l < nl; ++l) {
          merged.holds[l].insert(s.holds[l].begin(), s.holds[l].end());
          merged.from[l] |= s.from[l];
        }
        merged.moved |= s.moved;
        if (!seen[succ] || !(merged == in_[succ])) {
          in_[succ] = std::move(merged);
          seen[succ] = true;
          work.push_back(succ);
        }
      }
    }
    // Check, with the facts of the fixpoint.
    for (size_t b = 0; b < nb; ++b) {
      if (!seen[b])
        continue;
      const auto &ops = body_.blocks[b].ops;
      std::vector<llvm::BitVector> after(ops.size());
      llvm::BitVector live = liveOut_[b];
      for (size_t i = ops.size(); i-- > 0;) {
        after[i] = live;
        liveStep(ops[i], live);
      }
      State s = in_[b];
      for (size_t i = 0; i < ops.size(); ++i)
        step(ops[i], s, &after[i]);
    }
  }

private:
  void liveStep(const Op &op, llvm::BitVector &live) const {
    switch (op.kind) {
    case Op::use:
    case Op::dropUse:
      live.set(op.local);
      break;
    case Op::assign:
      // A copy of another local's loans keeps them alive through the new holder only: it is not a use.
      live.reset(op.local);
      break;
    case Op::assignPartial:
    case Op::write:
    case Op::storageDead:
      break;
    }
  }

  LoanSet resolve(const Sources &src, const State &s) const {
    LoanSet out;
    for (const Source &x : src) {
      switch (x.kind) {
      case Source::loan:
        out.insert(x.id);
        break;
      case Source::copy:
        out.insert(s.holds[x.id].begin(), s.holds[x.id].end());
        break;
      case Source::copyStrong:
        for (LoanId l : s.holds[x.id])
          out.insert(body_.loans[l].weak ? body_.loans[l].strongTwin : l);
        break;
      case Source::deref:
        for (LoanId l : s.holds[x.id])
          carried(l, s, out, 0);
        break;
      }
    }
    return out;
  }

  // What the place a loan borrows carries. A loan of a referent (`*r`, a reborrow) is followed through the loans
  // `r` holds to the objects it refers to: the reference's own loans are not what its referent carries.
  void carried(LoanId l, const State &s, LoanSet &out, int depth) const {
    const Loan &loan = body_.loans[l];
    if (loan.weak || depth > 8)
      return;
    const auto &held = s.holds[loan.place.root];
    if (!loan.place.deref) {
      out.insert(held.begin(), held.end());
      return;
    }
    for (LoanId inner : held)
      carried(inner, s, out, depth + 1);
  }

  void step(const Op &op, State &s, const llvm::BitVector *liveAfter) {
    switch (op.kind) {
    case Op::use:
      if (liveAfter && s.moved.test(op.local))
        reportMovedUse(op);
      break;
    case Op::dropUse:
      break;
    case Op::assign:
      s.holds[op.local] = strengthen(op, resolve(op.sources, s));
      s.from[op.local].reset();
      derive(op, s);
      s.moved.reset(op.local);
      break;
    case Op::assignPartial: {
      LoanSet add = strengthen(op, resolve(op.sources, s));
      if (liveAfter && body_.locals[op.local].staticOnly)
        notStatic(op, add);
      s.holds[op.local].insert(add.begin(), add.end());
      derive(op, s);
      break;
    }
    case Op::write:
      if (liveAfter)
        conflicts(op, s, *liveAfter);
      if (op.access == AccessKind::move && op.place.path.empty() && !op.place.deref)
        s.moved.set(op.place.root);
      break;
    case Op::storageDead:
      if (liveAfter)
        outlives(op, s, *liveAfter);
      s.holds[op.local].clear();
      s.from[op.local].reset();
      s.moved.reset(op.local);
      break;
    }
  }

  // Kept where unseen code may call it: a closure's weak loans become the borrows they stand for.
  LoanSet strengthen(const Op &op, LoanSet loans) const {
    if (!op.strong && !body_.locals[op.local].escapes)
      return loans;
    LoanSet out;
    for (LoanId l : loans)
      out.insert(body_.loans[l].weak ? body_.loans[l].strongTwin : l);
    return out;
  }

  static void derive(const Op &op, State &s) {
    for (const Source &x : op.sources)
      if ((x.kind == Source::copy || x.kind == Source::copyStrong) && x.id != op.local) {
        s.from[op.local].set(x.id);
        s.from[op.local] |= s.from[x.id];
      }
  }

  static const char *what(AccessKind k) {
    static const char *const names[] = {"mutation", "move", "destruction"};
    return names[static_cast<int>(k)];
  }

  // `l` is the end iterator of a range-for whose begin iterator the writer `r` is, or was derived from.
  bool rangeEnd(unsigned l, unsigned r, const State &s) const {
    for (auto [begin, end] : body_.rangeFor)
      if (end == l && (begin == r || s.from[r].test(begin)))
        return true;
    return false;
  }

  // A write through `op.place.root`: everything it borrows is written.
  void conflictsThrough(const Op &op, const State &s, const llvm::BitVector &live) {
    const unsigned r = op.place.root;
    for (LoanId target : s.holds[r]) {
      const Loan &t = body_.loans[target];
      if (t.weak)
        continue;
      for (unsigned l : live.set_bits()) {
        if (l == r || s.from[r].test(l) || s.moved.test(l) || rangeEnd(l, r, s))
          continue; // the writer itself, a borrow it was derived from, its loop's end, or a moved value
        for (LoanId id : s.holds[l]) {
          const Loan &loan = body_.loans[id];
          if (loan.weak || !overlap(loan.place, t.place))
            continue;
          if (!reported_.insert(op.loc.getRawEncoding()).second)
            return;
          check_.diag(op.loc, "%0 through '%1' of '%2' while it is borrowed by '%3'")
              << what(op.access) << body_.locals[r].name() << body_.locals[t.place.root].name()
              << body_.locals[l].name();
          check_.diag(loan.origin, "borrowed here", DiagnosticIDs::Note);
          return;
        }
      }
    }
  }

  void conflicts(const Op &op, const State &s, const llvm::BitVector &live) {
    if (op.place.deref)
      conflictsThrough(op, s, live); // what the reference or pointer was bound to, then its own referent below
    for (unsigned l : live.set_bits()) {
      if (s.moved.test(l))
        continue; // its borrows moved on with its value
      for (LoanId id : s.holds[l]) {
        const Loan &loan = body_.loans[id];
        if (loan.weak || !overlap(loan.place, op.place))
          continue;
        if (!reported_.insert(op.loc.getRawEncoding()).second)
          return;
        check_.diag(op.loc, "%0 of '%1' while it is borrowed by '%2'")
            << what(op.access) << body_.locals[op.place.root].name() << body_.locals[l].name();
        check_.diag(loan.origin, "borrowed here", DiagnosticIDs::Note);
        return;
      }
    }
  }

  void outlives(const Op &op, const State &s, const llvm::BitVector &live) {
    for (unsigned l : live.set_bits()) {
      if (l == op.local || s.moved.test(l))
        continue;
      for (LoanId id : s.holds[l]) {
        const Loan &loan = body_.loans[id];
        if (loan.place.root != op.local || loan.place.deref)
          continue;
        if (!reported_.insert(loan.origin.getRawEncoding()).second)
          continue;
        if (body_.locals[l].escapes)
          check_.diag(loan.origin, "'%0' does not live long enough: this borrow escapes the function through %1")
              << body_.locals[op.local].name() << body_.locals[l].name();
        else
          check_.diag(loan.origin,
                      "'%0' does not live long enough: '%1' still uses this borrow after it is destroyed")
              << body_.locals[op.local].name() << body_.locals[l].name();
        if (op.loc.isValid())
          check_.diag(op.loc, "destroyed here", DiagnosticIDs::Note);
      }
    }
  }

  // Loans handed to what lives as long as the program: only a global's may be (Rust's 'static bound).
  template <typename Set> void notStatic(const Op &op, const Set &loans) {
    for (LoanId id : loans) {
      const Loan &loan = body_.loans[id];
      const Local &root = body_.locals[loan.place.root];
      if (const auto *vd = llvm::dyn_cast_or_null<VarDecl>(root.decl); vd && vd->hasGlobalStorage())
        continue;
      if (!reported_.insert(loan.origin.getRawEncoding()).second)
        continue;
      check_.diag(loan.origin, "'%0' does not live long enough: it is handed to %1, so it must live as long as the "
                               "program (borrow it in a thread_scope instead, which joins its threads first)")
          << root.name() << body_.locals[op.local].name();
      check_.diag(op.loc, "handed over here", DiagnosticIDs::Note);
    }
  }

  void reportMovedUse(const Op &op) {
    if (!reported_.insert(op.loc.getRawEncoding()).second)
      return;
    check_.diag(op.loc, "'%0' is used after it was moved from") << body_.locals[op.local].name();
  }

  const Body &body_;
  BorrowCheck &check_;
  std::vector<llvm::BitVector> liveIn_, liveOut_;
  std::vector<State> in_;
  llvm::DenseSet<uint64_t> reported_;
};

} // namespace

void BorrowCheck::registerMatchers(MatchFinder *finder) {
  finder->addMatcher(functionDecl(isDefinition(), unless(isImplicit())).bind("fn"), this);
}

void BorrowCheck::check(const MatchFinder::MatchResult &result) {
  const auto *fn = result.Nodes.getNodeAs<FunctionDecl>("fn");
  if (!fn || !fn->hasBody() || fn->isDependentContext() || fn->isTemplateInstantiation())
    return;
  const SourceManager &sm = *result.SourceManager;
  if (!sm.isInMainFile(sm.getExpansionLoc(fn->getLocation())))
    return;
  Body body;
  if (!lower(fn, *result.Context, facts_, body))
    return;
  if (std::getenv("RELOCO_TIDY_DUMP_MIR")) {
    llvm::errs() << fn->getQualifiedNameAsString() << ":\n";
    dump(body, sm);
  }
  Analysis(body, *this).run();
}

} // namespace reloco::tidy
