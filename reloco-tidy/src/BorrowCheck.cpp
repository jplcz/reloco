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

#include <map>
#include <set>

#include "Facts.h"
#include "Mir.h"

#include "clang/AST/RecursiveASTVisitor.h"
#include "clang/ASTMatchers/ASTMatchFinder.h"
#include "clang/Lex/Preprocessor.h"

#include "llvm/ADT/BitVector.h"
#include "llvm/ADT/DenseSet.h"

#include <cstdlib>
#include <functional>
#include <optional>
#include <set>

using namespace clang;
using namespace clang::ast_matchers;

namespace reloco::tidy {

namespace {

// A loan a local holds, and the slot of the local's value it is held in (Rust's lifetime parameter of a struct;
// null: no slot known, which every slot selector matches).
using Held = std::pair<LoanId, const clang::FieldDecl *>;
using LoanSet = std::set<Held>;

using FieldPath = llvm::SmallVector<PathStep, 2>;
struct State {
  std::vector<LoanSet> holds;        // per local: the loans it may hold
  std::vector<llvm::BitVector> from; // per local: the locals its loans were copied from, transitively
  llvm::BitVector moved;             // per local: may have been moved from
  // Moved-out parts (Rust's partial moves, `drop(x.a)`), sorted: the rest of the local stays usable.
  std::map<LocalId, std::set<FieldPath>> movedParts;
  bool operator==(const State &o) const {
    return holds == o.holds && from == o.from && moved == o.moved && movedParts == o.movedParts;
  }
};

// One field path inside the other: `x.a` and `x.a.f` (or `x` and anything).
bool pathOverlap(llvm::ArrayRef<PathStep> a, llvm::ArrayRef<PathStep> b) {
  const size_t n = std::min(a.size(), b.size());
  for (size_t i = 0; i < n; ++i)
    if (a[i] != b[i])
      return false;
  return true;
}

bool prefix(const Place &a, const Place &b) {
  if (a.path.size() > b.path.size())
    return false;
  for (size_t i = 0; i < a.path.size(); ++i)
    if (a.path[i] != b.path[i])
      return false;
  return true;
}

// Whether a loan reaches past a shared reference member that an access of its first `m` path steps does not go
// past (Rust: a borrow of `*self.cx` with `cx: &Map` is a copy of the reference; `&mut *self`, or overwriting
// `self.cx`, leaves it valid, as the borrow's prefixes stop at the shared deref).
static bool behindSharedReference(const Place &loan, size_t m) {
  for (size_t j = m == 0 ? 0 : m - 1; j < loan.path.size(); ++j) {
    const clang::QualType t = loan.path[j].type();
    if (t->isLValueReferenceType() && t->getPointeeType().isConstQualified())
      return true;
  }
  return false;
}

// Two different steps at one point of two paths that still name the same storage: two members of one union
// (Rust: `&u.a` and `u.b` conflict), or two elements of one array (Rust's indexing borrows the whole array:
// `&mut a[0]` and `&mut a[1]` conflict, E0499), unless both are parts of a pattern.
static bool sameStorage(const PathStep &a, const PathStep &b) {
  if (a.isElement() && b.isElement())
    return !(a.isPart() && b.isPart());
  return a.unionOf() && a.unionOf() == b.unionOf();
}

// Whether @p step is a closure's capture of `this` or a by-reference capture: the one object it refers to is the
// enclosing function's, whose fields are disjoint places, as in that function (Rust 2021 closures capture
// `self.a` and `self.b` apart). Another pointer or reference member may alias anything, so it is not followed.
static bool throughOneCapture(const PathStep &step) {
  if (!step.isCapture())
    return false;
  const clang::FieldDecl *fd = step.field();
  if (fd->getType()->isReferenceType())
    return true;
  llvm::DenseMap<const clang::ValueDecl *, clang::FieldDecl *> fields;
  clang::FieldDecl *thisField = nullptr;
  llvm::cast<clang::CXXRecordDecl>(fd->getParent())->getCaptureFields(fields, thisField);
  return thisField == fd;
}

} // namespace

// Whether an access of place `b` conflicts with a loan of place `a`: when one contains the other. Behind a
// reference or pointer (`*data`, a parameter's referent) two sibling fields of the referent are disjoint, as Rust's
// `&mut data.a` and `&mut data.b`; past a reference or pointer member the path reaches another object, which
// another member may refer to as well, so it is not followed.
bool overlap(const Place &a, const Place &b) {
  if (a.root != b.root)
    return false;
  // What a reference, pointer, iterator or view refers to is not the variable itself. (An owner's element, `*box`,
  // is the owner's place: Mir lowers it to the owner.)
  if (a.deref != b.deref) {
    // Through a reference member of the variable (`*y.r`, Rust's `**y` with `y: Box<&mut i32>`): reached only
    // through the variable, so it overlaps a borrow of the variable or of the member.
    const Place &d = a.deref ? a : b;
    const Place &v = a.deref ? b : a;
    for (size_t k = 0; k < d.path.size(); ++k)
      if (d.path[k].type()->isReferenceType()) {
        const size_t n = std::min(k + 1, v.path.size());
        for (size_t i = 0; i < n; ++i)
          if (d.path[i] != v.path[i])
            return false;
        return !(a.deref && behindSharedReference(a, v.path.size()));
      }
    return false;
  }
  if (!a.deref) {
    const size_t n = std::min(a.path.size(), b.path.size());
    for (size_t i = 0; i < n; ++i)
      if (a.path[i] != b.path[i])
        return sameStorage(a.path[i], b.path[i]);
    return b.path.size() > a.path.size() || !behindSharedReference(a, b.path.size()); // one contains the other
  }
  const size_t n = std::min(a.path.size(), b.path.size());
  for (size_t i = 0; i < n; ++i) {
    if (a.path[i] == b.path[i]) {
      const clang::QualType t = a.path[i].type();
      if ((t->isReferenceType() || t->isPointerType()) && i + 1 < n && !throughOneCapture(a.path[i]))
        return true; // beyond here, for both: what the member refers to
      continue;
    }
    // Two captures of a closure are two variables of the enclosing function: what they refer to is distinct.
    if (i == 0 && a.path[0].isCapture() && b.path[0].isCapture())
      return false;
    if (sameStorage(a.path[i], b.path[i]))
      return true;
    // Sibling fields of one object.
    return false;
  }
  return b.path.size() > a.path.size() || !behindSharedReference(a, b.path.size()); // one contains the other
}

namespace {

class Analysis {
public:
  Analysis(const Body &body, BorrowCheck &check, Facts &facts) : body_(body), check_(check), facts_(facts) {}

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
    exclusive_.resize(body_.loans.size());
    for (size_t i = 0; i < body_.loans.size(); ++i)
      if (body_.loans[i].exclusive)
        exclusive_.set(i);
    findParts();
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
        for (const auto &[l, parts] : s.movedParts)
          merged.movedParts[l].insert(parts.begin(), parts.end());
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
      for (size_t i = 0; i < ops.size(); ++i) {
        const llvm::BitVector live = impliedLive(after[i], s);
        step(ops[i], s, &live);
      }
    }
  }

private:
  // Rust's implied bounds: a borrow of a value that itself borrows (`&'b mut Rule<'a>`, a closure capturing it)
  // needs 'a: 'b, so while the holder is live, what the borrowed local holds is live too. Raw pointers carry no
  // lifetime (Rust's `*mut Rule<'a>` keeps nothing alive).
  llvm::BitVector impliedLive(const llvm::BitVector &live, const State &s) const {
    llvm::BitVector out = live;
    llvm::SmallVector<LocalId, 8> work(live.set_bits_begin(), live.set_bits_end());
    while (!work.empty()) {
      const LocalId l = work.pop_back_val();
      if (l >= s.holds.size())
        continue;
      for (const Held &h : s.holds[l]) {
        const Loan &loan = body_.loans[h.first];
        if (loan.rawTwin == h.first || loan.throughRaw)
          continue;
        const LocalId root = loan.place.root;
        if (root < out.size() && !out.test(root)) {
          out.set(root);
          work.push_back(root);
        }
      }
    }
    return out;
  }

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
    case Op::assignThrough:
      live.set(op.local); // the reference is read to store through it
      break;
    case Op::write:
      // Writing through a reference or pointer reads it (Rust's `*r = v` uses `r`).
      if (op.place.deref)
        live.set(op.place.root);
      break;
    case Op::assignPartial:
    case Op::storageDead:
      break;
    }
  }

  // The locals a loan lets its holder store into: the borrowed place's root, or, for a loan of a referent (`*r`),
  // what `r` refers to.
  void targets(LoanId l, const State &s, llvm::SmallVectorImpl<LocalId> &out, int depth) const {
    const Loan &loan = body_.loans[l];
    if (depth > 8)
      return;
    if (!loan.place.deref) {
      out.push_back(loan.place.root);
      return;
    }
    for (auto [inner, slot] : s.holds[loan.place.root])
      targets(inner, s, out, depth + 1);
  }

  // A member that is a reference to const (Rust's `&'a T` field): what it borrows is lent shared, so writing the
  // object, or through a mutable borrow of it, does not write that.
  bool sharedSlot(const FieldDecl *f) const {
    const auto [it, fresh] = sharedSlots_.try_emplace(f, false);
    if (fresh && f->getType()->isLValueReferenceType()) {
      const QualType to = f->getType()->getPointeeType();
      it->second = to.isConstQualified() && !lendsMutablyThroughConst(to, 0);
    }
    return it->second;
  }

  // Whether shared access to a value of the type reaches something to write, as a view's does in C++
  // (`const span<int> &s; s[0] = 1`; Rust would need `&mut` for it). Not through a cell, whose contents are written
  // by itself, and not through a reference member, which E0594 and E0596 cover.
  static bool lendsMutablyThroughConst(QualType t, int depth) {
    t = t.getNonReferenceType();
    if (t->isPointerType())
      return !t->getPointeeType().isConstQualified();
    if (t->isDependentType() || depth > 8)
      return true;
    const CXXRecordDecl *rd = t->getAsCXXRecordDecl();
    if (!rd)
      return false;
    if (!rd->hasDefinition() || rd->isLambda())
      return true;
    rd = rd->getDefinition();
    if (llvm::any_of(rd->fields(), [](const FieldDecl *f) { return f->isMutable(); }))
      return false;
    for (const CXXMethodDecl *md : rd->methods()) {
      const QualType r = md->getReturnType();
      if (md->isConst() && md->getAccess() == AS_public && !inUnsafeTier(md) &&
          (r->isPointerType() || r->isLValueReferenceType()) && !r->getPointeeType().isConstQualified())
        return true;
    }
    for (const CXXBaseSpecifier &b : rd->bases())
      if (lendsMutablyThroughConst(b.getType(), depth + 1))
        return true;
    if (const auto *spec = llvm::dyn_cast<ClassTemplateSpecializationDecl>(rd)) // the elements of a container
      for (const TemplateArgument &a : spec->getTemplateArgs().asArray())
        if (a.getKind() == TemplateArgument::Type && lendsMutablyThroughConst(a.getAsType(), depth + 1))
          return true;
    return llvm::any_of(rd->fields(), [&](const FieldDecl *f) {
      const QualType ft = f->getType();
      return ft->isPointerType() ? f->getAccess() == AS_public && lendsMutablyThroughConst(ft, depth + 1)
                                 : lendsMutablyThroughConst(ft, depth + 1);
    });
  }

  LoanSet resolve(const Sources &src, const State &s) const {
    LoanSet out;
    for (const Source &x : src) {
      LoanSet got;
      switch (x.kind) {
      case Source::loan:
        got.insert({x.id, nullptr});
        break;
      case Source::copy:
        got = s.holds[x.id];
        break;
      case Source::copyStrong:
        for (auto [l, slot] : s.holds[x.id])
          got.insert({body_.loans[l].weak ? body_.loans[l].strongTwin : l, slot});
        break;
      case Source::deref:
        for (auto [l, slot] : s.holds[x.id])
          carried(l, s, got, 0);
        break;
      }
      for (auto [l, slot] : got) {
        // Held in another slot of the value: not what the result reads.
        const FieldDecl *held = slot;
        if (!x.select.empty() && held && facts_.slotOf(x.selectIn, held) &&
            llvm::none_of(x.select, [&](const FieldDecl *f) {
              return facts_.slotWithin(f, held) || facts_.slotsMix(x.selectIn, f, held);
            }))
          continue;
        const LoanId kept = x.raw ? body_.loans[l].rawTwin : x.shared ? body_.loans[l].sharedTwin : l;
        for (const FieldDecl *f : x.into)
          out.insert({!x.raw && sharedSlot(f) ? body_.loans[l].sharedTwin : kept, f});
        if (x.into.empty())
          out.insert({kept, x.keepSlots ? held : nullptr});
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
    for (auto [inner, slot] : held)
      carried(inner, s, out, depth + 1);
  }

  void step(const Op &op, State &s, const llvm::BitVector *liveAfter) {
    switch (op.kind) {
    case Op::use:
      if (op.sharedFnMutCall) {
        if (liveAfter && reported_.insert(op.loc.getRawEncoding()).second)
          check_.diag(op.loc, "calling a closure that writes its captures through shared (const) access: it needs "
                              "mutable access (Rust: FnMut called as Fn, E0596); take or hold it non-const");
        break;
      }
      if (op.throughShared) {
        if (liveAfter && reported_.insert(op.loc.getRawEncoding()).second)
          check_.diag(op.loc, "cannot %0 what '%1' refers to: it is reached through shared (const) access, which "
                              "gives no mutable access past a reference (Rust: %2)")
              << (op.lend ? "lend mutably" : "write") << op.throughShared->getName() << (op.lend ? "E0596" : "E0594");
        break;
      }
      if (op.moveOut != Op::MoveOut::none) {
        if (liveAfter)
          reportMoveOut(op);
        break;
      }
      // At the exit a member moved out of the object is reported where it moved (or is the function's to give
      // away, in a `&&` member function): the object is not read there.
      if (liveAfter && !op.atExit &&
          (s.moved.test(op.local) || (!op.place.deref && partMoved(s, op.local, op.place.path))))
        reportMovedUse(op, op.local, s);
      if (liveAfter)
        usedWhileExclusive(op, s, *liveAfter);
      break;
    case Op::dropUse:
      break;
    case Op::assign:
      if (liveAfter)
        borrowedWhileBorrowed(op, s, *liveAfter);
      s.holds[op.local] = strengthen(op, resolve(op.sources, s));
      if (rawLocal(op))
        s.holds[op.local] = rawTwins(s.holds[op.local]);
      // What the local referred to before is no longer reached through it: loans of that referent (`*link`) stop
      // conflicting with accesses through the local's new value (Rust kills them on assignment). Holders keep the
      // old referent's own loans, copied when they borrowed it.
      for (LoanSet &held : s.holds)
        for (auto it = held.begin(); it != held.end();) {
          const Place &pl = body_.loans[it->first].place;
          it = pl.root == op.local && pl.deref ? held.erase(it) : std::next(it);
        }
      if (liveAfter)
        selfBorrow(op, s.holds[op.local], *liveAfter);
      s.from[op.local].reset();
      derive(op, s);
      s.moved.reset(op.local);
      s.movedParts.erase(op.local);
      break;
    case Op::assignPartial: {
      if (liveAfter)
        borrowedWhileBorrowed(op, s, *liveAfter);
      LoanSet add = strengthen(op, resolve(op.sources, s));
      // A self-referential store in unsafe code (Rust needs unsafe and Pin for one: the store is a raw pointer
      // there) keeps no borrow of the object it is stored in; the unsafe reason says why it stays valid on a move.
      if (op.noSelf || op.rawMember || inUnsafe(op.loc)) {
        const LocalId self = op.rawMember && body_.locals[op.local].escapes ? op.rawRoot : op.local;
        for (auto it = add.begin(); it != add.end();)
          it = body_.loans[it->first].place.root == self ? add.erase(it) : std::next(it);
      }
      // Handed out to the caller in unsafe code (Rust: a reference made from a raw pointer, as `IterMut` hands out
      // one per element): it must not dangle, but does not conflict with the borrows it was made through; the reason
      // says why the places it reaches stay apart. Stores into locals or the object keep their borrows.
      const Local &into = body_.locals[op.local];
      if (op.rawMember || (inUnsafe(op.loc) && into.escapes && !into.decl && !into.isThis))
        add = rawTwins(add);
      if (liveAfter)
        selfBorrow(op, add, *liveAfter);
      if (liveAfter && body_.locals[op.local].staticOnly)
        notStatic(op, add);
      s.holds[op.local].insert(add.begin(), add.end());
      derive(op, s);
      break;
    }
    case Op::assignThrough: {
      writtenThrough(op.local, s);
      LoanSet add = strengthen(op, resolve(op.sources, s));
      if (op.rawMember) {
        for (auto it = add.begin(); it != add.end();)
          it = body_.loans[it->first].place.root == op.local ? add.erase(it) : std::next(it);
        add = rawTwins(add);
      }
      llvm::SmallVector<LocalId, 4> into;
      for (auto [l, slot] : s.holds[op.local])
        targets(l, s, into, 0);
      for (LocalId t : into) {
        if (liveAfter && body_.locals[t].staticOnly)
          notStatic(op, add);
        for (auto [l, slot] : add)
          s.holds[t].insert({l, nullptr});
      }
      break;
    }
    case Op::write:
      if (op.place.deref && op.access == AccessKind::write)
        writtenThrough(op.place.root, s);
      if (liveAfter)
        conflicts(op, s, *liveAfter);
      // Taken out of the object in unsafe code (Rust's `ptr::read(&self.value)`): the reason says the value is not
      // used again; the object is not marked moved, as `ptr::read` marks nothing.
      if (op.access == AccessKind::move && body_.locals[op.place.root].isThis && inUnsafe(op.loc))
        break;
      if (!op.place.deref && op.place.path.empty() && op.access == AccessKind::move) {
        if (liveAfter && partMoved(s, op.place.root, op.place.path))
          reportMovedUse(op, op.place.root, s); // the whole of a partly moved value
        s.moved.set(op.place.root);
      }
      if (!op.place.deref && !op.place.path.empty()) {
        auto it = s.movedParts.find(op.place.root);
        if (op.access == AccessKind::move) {
          if (liveAfter && (s.moved.test(op.place.root) || partMoved(s, op.place.root, op.place.path)))
            reportMovedUse(op, op.place.root, s);
          s.movedParts[op.place.root].insert(FieldPath(op.place.path.begin(), op.place.path.end()));
        } else if (op.access == AccessKind::write && it != s.movedParts.end()) {
          // Assigning the moved part itself reinitialises it; assigning inside it is a use (Rust: E0382).
          if (it->second.erase(FieldPath(op.place.path.begin(), op.place.path.end())) == 0 && liveAfter &&
              partMoved(s, op.place.root, op.place.path))
            reportMovedUse(op, op.place.root, s);
          if (it->second.empty())
            s.movedParts.erase(it);
        }
      }
      break;
    case Op::storageDead:
      if (liveAfter)
        outlives(op, s, *liveAfter);
      // Rust kills the loans of a local at its StorageDead: a later use of one was reported just above, and the
      // next iteration's local of the same name is a fresh place that nothing borrows yet.
      for (LoanSet &held : s.holds)
        for (auto it = held.begin(); it != held.end();) {
          const Loan &loan = body_.loans[it->first];
          it = loan.place.root == op.local && !loan.place.deref ? held.erase(it) : std::next(it);
        }
      s.holds[op.local].clear();
      s.from[op.local].reset();
      s.moved.reset(op.local);
      s.movedParts.erase(op.local);
      break;
    }
  }

  // Rule B1: a loan written through anywhere in the function is a mutable borrow, exclusive from its creation to
  // its holders' last use (Rust's `&mut`). A reference only read through is a shared borrow, as Rust would type it.
  void writtenThrough(LocalId r, const State &s) {
    for (auto [l, slot] : s.holds[r])
      if (!body_.loans[l].shared && !body_.loans[l].weak)
        exclusive_.set(l);
  }

  // Reading a place, or borrowing it again, while another live local holds an exclusive loan of it (Rust: E0502,
  // E0503). The holder itself, and what was derived from it, may: those accesses go through the borrow.
  void usedWhileExclusive(const Op &op, const State &s, const llvm::BitVector &live) {
    // A range-for's own range variable: its end iterator is part of the loop's borrow (rule B1, `rangeFor`).
    if (const auto *vd = llvm::dyn_cast_or_null<VarDecl>(body_.locals[op.local].decl); vd && vd->isImplicit())
      return;
    // Only a variable's own use names a place (an argument held for a call is used where the call ends).
    if (op.place.root != op.local)
      return;
    // A `&mut`-like handle used whole (copied, passed on) uses what it refers to: Rust's `r` while `*r` is
    // reborrowed (E0499).
    const auto *handle = body_.locals[op.local].decl;
    const bool wholeHandle =
        !op.place.deref && op.place.path.empty() && handle && mutableHandle(handle->getType());
    for (unsigned l : live.set_bits()) {
      if (l == op.local || s.moved.test(l) || s.from[op.local].test(l) || op.viaHolder == l)
        continue;
      for (auto [id, slot] : s.holds[l]) {
        const Loan &loan = body_.loans[id];
        const bool throughHandle =
            wholeHandle && loan.place.root == op.local && loan.place.deref && loan.place.path.empty();
        if (!exclusive_.test(id) || (op.via && loan.closure == op.via) ||
            (!throughHandle && !overlap(loan.place, op.place)))
          continue;
        // The mutable borrow is inside a `mutable` member of what is used (Rust: the contents of an `UnsafeCell`):
        // shared use of the enclosing object does not reach them.
        if (intoCell(op.place, loan.place))
          continue;
        if (!reported_.insert(op.loc.getRawEncoding()).second)
          return;
        check_.diag(op.loc, "use of '%0' while it is borrowed mutably by '%1'")
            << body_.locals[op.local].name() << body_.locals[l].name();
        check_.diag(loan.origin, "borrowed mutably here", DiagnosticIDs::Note);
        return;
      }
    }
  }

  // A mutable borrow taken while another live local borrows the place (Rust: E0499, E0502 at the `&mut`).
  void borrowedWhileBorrowed(const Op &op, const State &s, const llvm::BitVector &live) {
    for (const Source &x : op.sources) {
      if (x.kind != Source::loan || x.shared || !exclusive_.test(x.id))
        continue;
      const Loan &fresh = body_.loans[x.id];
      for (unsigned l : live.set_bits()) {
        if (l == op.local || s.moved.test(l) || s.from[op.local].test(l))
          continue;
        for (auto [id, slot] : s.holds[l]) {
          const Loan &loan = body_.loans[id];
          if (loan.weak || (fresh.closure && loan.closure == fresh.closure) || !overlap(loan.place, fresh.place))
            continue;
          if (!reported_.insert(fresh.origin.getRawEncoding()).second)
            return;
          check_.diag(fresh.origin, "'%0' is borrowed mutably while it is borrowed by '%1'")
              << body_.locals[fresh.place.root].name() << body_.locals[l].name();
          check_.diag(loan.origin, "borrowed here", DiagnosticIDs::Note);
          return;
        }
      }
    }
  }

  // A raw pointer local set in unsafe code (Rust's `&mut x as *mut T`): it keeps no borrow that conflicts, only one
  // that must not dangle.
  bool rawLocal(const Op &op) const {
    const Local &l = body_.locals[op.local];
    return (l.rawPointer || (l.decl && !l.isThis && l.decl->getType()->isPointerType())) && inUnsafe(op.loc);
  }

  // Kept by a raw pointer member: the loans' raw twins.
  LoanSet rawTwins(const LoanSet &loans) const {
    LoanSet out;
    for (auto [l, slot] : loans)
      out.insert({body_.loans[l].rawTwin, slot});
    return out;
  }

  static bool partMoved(const State &s, LocalId l, llvm::ArrayRef<PathStep> path) {
    auto it = s.movedParts.find(l);
    if (it == s.movedParts.end())
      return false;
    for (const FieldPath &p : it->second)
      if (pathOverlap(p, path))
        return true;
    return false;
  }

  // Kept where unseen code may call it: a closure's weak loans become the borrows they stand for.
  LoanSet strengthen(const Op &op, LoanSet loans) const {
    if (!op.strong && !body_.locals[op.local].escapes)
      return loans;
    LoanSet out;
    for (auto [l, slot] : loans)
      out.insert({body_.loans[l].weak ? body_.loans[l].strongTwin : l, slot});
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

  // `r` is a range-for's element variable and `id` a loan its loop's begin iterator holds: whoever else holds that
  // very loan got it from an earlier element (Rust's `IterMut::next` hands out disjoint `&'a mut T`), not this one.
  bool elementOfLoopLoan(unsigned r, LoanId id, const State &s) const {
    auto it = body_.rangeElement.find(r);
    if (it == body_.rangeElement.end())
      return false;
    for (auto [held, slot] : s.holds[it->second])
      if (held == id)
        return true;
    return false;
  }

  // `l` reborrowed parts of what `place.root` refers to (Rust's `&(*r).a`), and none of them overlaps `place`: an
  // access of `place` through the reference leaves them alone, as Rust's `(*r).b = 1` does `&(*r).a`.
  bool reborrowsApart(unsigned l, const Place &place, const State &s) const {
    bool any = false;
    for (auto [id, slot] : s.holds[l]) {
      const Loan &loan = body_.loans[id];
      if (loan.place.root != place.root || !loan.place.deref)
        continue;
      if (overlap(loan.place, place))
        return false;
      any = true;
    }
    return any;
  }

  // `r` and `l` reborrowed parts of what one reference `c` refers to (Rust's `&mut (*e).st` and `&mut (*e).r`), the
  // parts are apart, and `target` is a loan `c` holds: each inherited it from `c` and reaches it only through its own
  // part, so a write through `r` leaves what `l` borrows alone (Rust checks `(*st).slot = 1` against loans of `st`'s
  // own place, never against the sibling `&mut (*e).r`).
  bool siblingsApart(unsigned r, unsigned l, LoanId target, const State &s) const {
    for (unsigned c : s.from[r].set_bits()) {
      if (!s.from[l].test(c))
        continue;
      bool inherited = false;
      for (auto [id, slot] : s.holds[c])
        inherited |= id == target;
      if (!inherited)
        continue;
      bool mine = false;
      bool theirs = false;
      bool apart = true;
      for (auto [a, sa] : s.holds[r]) {
        const Place &pa = body_.loans[a].place;
        if (pa.root != c || !pa.deref)
          continue;
        mine = true;
        for (auto [b, sb] : s.holds[l]) {
          const Place &pb = body_.loans[b].place;
          if (pb.root != c || !pb.deref)
            continue;
          theirs = true;
          apart &= !overlap(pa, pb);
        }
      }
      if (mine && theirs && apart)
        return true;
    }
    return false;
  }

  // The parts of what one call returned (`const auto [x, y] = s.split_at(8);`, Rust's `(&mut [T], &mut [T])`), as far
  // as nothing else ever got into a local: for a local, the hidden object and the part everything it holds is from.
  // The call was lent one thing, so what it returned in two parts is apart, or its own body would not pass.
  using PartOf = std::pair<LocalId, PathStep>;
  static bool returnedInParts(const Local &l) {
    const auto *dd = llvm::dyn_cast_or_null<DecompositionDecl>(l.decl);
    if (!dd || dd->getType()->isReferenceType() || !dd->getInit())
      return false;
    const auto *call = llvm::dyn_cast<CallExpr>(dd->getInit()->IgnoreImplicit());
    if (!call || llvm::isa<CXXOperatorCallExpr>(call))
      return false;
    const auto lends = [](const Expr *e) {
      const QualType t = e->getType();
      return !t->isArithmeticType() && !t->isEnumeralType();
    };
    unsigned lent = 0;
    if (const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(call))
      lent += mc->getImplicitObjectArgument() ? 1 : 0;
    for (const Expr *a : call->arguments())
      lent += lends(a) ? 1 : 0;
    return lent == 1;
  }

  void findParts() {
    // Written through a borrow of its own (`fill(&ys)`), a local may get anything.
    bool through = false;
    for (const Block &b : body_.blocks)
      for (const Op &op : b.ops)
        through |= op.kind == Op::assignThrough;
    llvm::BitVector unknown(body_.locals.size());
    if (through)
      for (const Loan &loan : body_.loans)
        if (!loan.place.deref)
          unknown.set(loan.place.root);
    std::vector<std::vector<const Op *>> sets(body_.locals.size());
    for (const Block &b : body_.blocks)
      for (const Op &op : b.ops)
        if (op.kind == Op::assign || op.kind == Op::assignPartial)
          sets[op.local].push_back(&op);
    llvm::BitVector whole(body_.locals.size());
    for (unsigned l = 0; l < body_.locals.size(); ++l)
      if (!unknown.test(l) && sets[l].size() == 1 && returnedInParts(body_.locals[l]))
        whole.set(l);
    if (whole.none())
      return;
    for (bool changed = true; changed;) {
      changed = false;
      for (unsigned l = 0; l < body_.locals.size(); ++l) {
        if (unknown.test(l) || partOf_.count(l) || sets[l].empty())
          continue;
        std::optional<PartOf> all;
        llvm::SmallVector<LocalId, 2> beside;
        bool one = true;
        for (const Op *op : sets[l])
          for (const Source &x : op->sources) {
            std::optional<PartOf> from;
            if (x.kind == Source::loan) { // a capture
              const Place &place = body_.loans[x.id].place;
              if (!place.deref) {
                beside.push_back(place.root); // of another local (`[&work, &a]`), which is no part of anything
                continue;
              }
              if (auto it = partOf_.find(place.root); it != partOf_.end()) // of `*a`, where `a` refers to a part
                from = it->second;
            }
            if (x.kind == Source::copy && x.part && x.id != l && whole.test(x.id))
              from = PartOf{x.id, *x.part};
            else if (auto it = partOf_.find(x.id); x.kind == Source::copy && it != partOf_.end()) {
              from = it->second;
              const auto &more = beside_[x.id];
              beside.append(more.begin(), more.end());
            } else if (x.kind == Source::deref)
              from = partReferredTo(sets[x.id], whole); // a range-for's iterator: of what `__range` refers to
            one &= from && (!all || (all->first == from->first && all->second == from->second));
            if (from && !all)
              all = from;
          }
        if (one && all && (beside.empty() || !whole.test(l))) {
          partOf_.insert({l, *all});
          beside_[l] = std::move(beside);
          changed = true;
        }
      }
    }
  }

  // What a reference set by @p sets refers to: one local that holds a part of what a call returned.
  std::optional<PartOf> partReferredTo(llvm::ArrayRef<const Op *> sets, const llvm::BitVector &whole) const {
    if (sets.size() != 1 || sets[0]->sources.size() != 1 || sets[0]->sources[0].kind != Source::loan)
      return std::nullopt;
    const Place &place = body_.loans[sets[0]->sources[0].id].place;
    if (!place.deref && place.path.size() == 1 && whole.test(place.root))
      return PartOf{place.root, place.path.front()};
    auto it = partOf_.find(place.root);
    if (place.deref || !place.path.empty() || it == partOf_.end())
      return std::nullopt;
    return it->second;
  }

  // `r` and `l` hold different parts of what one call returned, or of what was split again: with `[x, y] =
  // s.split_at(8)` and `[z, w] = y.split_at(8)`, `x` is apart from `w`, which is a part of `y`.
  bool partsApart(unsigned r, unsigned l) const {
    constexpr unsigned deepest = 8;
    unsigned steps = 0;
    for (auto a = partOf_.find(r); a != partOf_.end() && steps < deepest; a = partOf_.find(a->second.first), ++steps) {
      unsigned more = 0;
      for (auto b = partOf_.find(l); b != partOf_.end() && more < deepest; b = partOf_.find(b->second.first), ++more)
        if (a->second.first == b->second.first)
          return a->second.second != b->second.second;
    }
    return false;
  }

  // A write through `op.place.root`: everything it borrows is written.
  void conflictsThrough(const Op &op, const State &s, const llvm::BitVector &live) {
    const unsigned r = op.place.root;
    for (auto [target, targetSlot] : s.holds[r]) {
      const Loan &t = body_.loans[target];
      if (t.weak || t.shared)
        continue; // a closure's capture, or a place only lent shared: writing through r does not write it
      for (unsigned l : live.set_bits()) {
        if (l == r || s.from[r].test(l) || s.moved.test(l) || rangeEnd(l, r, s) || op.viaHolder == l)
          continue; // the writer itself, a borrow it was derived from, its loop's end, a moved value, the closure
        if (s.from[l].test(r) && reborrowsApart(l, op.place, s))
          continue; // a part of what r refers to, reborrowed through r, apart from the place written
        if (siblingsApart(r, l, target, s))
          continue; // r and l reborrowed parts of one referent apart from each other
        if (partsApart(r, l) && !llvm::is_contained(beside_.lookup(l), t.place.root))
          continue; // `ys` of `y` and `xs` of `x`, in `const auto [x, y] = s.split_at(8);`
        for (auto [id, slot] : s.holds[l]) {
          const Loan &loan = body_.loans[id];
          if (loan.weak || (op.via && loan.closure == op.via) || !overlap(loan.place, t.place))
            continue;
          if (id == target && elementOfLoopLoan(r, id, s))
            continue; // an earlier element of the same `IterMut` loop: a different element of the range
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
      if (s.moved.test(l) || op.viaHolder == l)
        continue; // its borrows moved on with its value, or the closure the access is made by
      for (auto [id, slot] : s.holds[l]) {
        const Loan &loan = body_.loans[id];
        if ((loan.weak && !(loan.throughRaw && op.access == AccessKind::drop)) || (op.via && loan.closure == op.via) ||
            !overlap(loan.place, op.place))
          continue;
        if (op.access == AccessKind::write && !exclusive_.test(id) && intoCell(loan.place, op.place))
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

  // A write into a `mutable` member below what a shared loan covers (Rust: through an `UnsafeCell` reached by
  // `&self`): it does not conflict with that loan, only with loans of the member itself or exclusive ones.
  static bool intoCell(const Place &loan, const Place &write) {
    if (loan.deref != write.deref || loan.path.size() >= write.path.size() || !prefix(loan, write))
      return false;
    for (size_t k = loan.path.size(); k < write.path.size(); ++k)
      if (write.path[k].isMutable())
        return true;
    return false;
  }

  void outlives(const Op &op, const State &s, const llvm::BitVector &live) {
    for (unsigned l : live.set_bits()) {
      if (l == op.local || s.moved.test(l))
        continue;
      for (auto [id, slot] : s.holds[l]) {
        const Loan &loan = body_.loans[id];
        if (loan.place.root != op.local || loan.place.deref)
          continue;
        if (!reported_.insert(loan.origin.getRawEncoding()).second)
          continue;
        if (body_.locals[l].escapes)
          check_.diag(loan.origin, "'%0' does not live long enough: this borrow escapes the function through %1")
              << body_.locals[op.local].name() << body_.locals[l].name();
        else
          check_.diag(loan.origin, "'%0' does not live long enough: '%1' still uses this borrow after it is destroyed")
              << body_.locals[op.local].name() << body_.locals[l].name();
        if (op.loc.isValid())
          check_.diag(op.loc, "destroyed here", DiagnosticIDs::Note);
      }
    }
    impliedOutlives(op, s, live);
  }

  // Rust's implied bound: a borrow of what holds a borrow (`&'a Alloc<'b>`) needs both alive ('b: 'a). A live local
  // that borrows a local holding a loan of the one destroyed still uses that loan, however many borrows away.
  void impliedOutlives(const Op &op, const State &s, const llvm::BitVector &live) {
    const unsigned n = static_cast<unsigned>(s.holds.size());
    // through[m]: the loan of the destroyed local that m holds, directly or through a borrow of another such local.
    std::vector<std::optional<LoanId>> through(n);
    for (unsigned m = 0; m < n; ++m)
      if (m != op.local)
        for (auto [id, slot] : s.holds[m])
          if (body_.loans[id].place.root == op.local && !body_.loans[id].place.deref) {
            through[m] = id;
            break;
          }
    for (bool grew = true; grew;) {
      grew = false;
      for (unsigned m = 0; m < n; ++m) {
        if (through[m] || m == op.local)
          continue;
        for (auto [id, slot] : s.holds[m])
          if (auto via = through[body_.loans[id].place.root]; via && body_.loans[id].place.root != m) {
            through[m] = via;
            grew = true;
            break;
          }
      }
    }
    for (unsigned l : live.set_bits()) {
      if (l == op.local || s.moved.test(l))
        continue;
      for (auto [id, slot] : s.holds[l]) {
        const unsigned via = body_.loans[id].place.root;
        if (via == op.local || !through[via] || via == l)
          continue;
        const Loan &loan = body_.loans[*through[via]];
        if (!reported_.insert(loan.origin.getRawEncoding()).second)
          continue;
        check_.diag(loan.origin, "'%0' does not live long enough: '%1' still uses a borrow of '%2', which holds "
                                 "this borrow, after it is destroyed")
            << body_.locals[op.local].name() << body_.locals[l].name() << body_.locals[via].name();
        if (op.loc.isValid())
          check_.diag(op.loc, "destroyed here", DiagnosticIDs::Note);
        break;
      }
    }
  }

  // A value that holds a borrow of the object it is stored in (a callable capturing itself by reference): Rust
  // rejects the assignment, as the object is written while that borrow lives in it.
  template <typename Set> void selfBorrow(const Op &op, const Set &loans, const llvm::BitVector &live) {
    // One member of `*this` borrowing another is rule B9's, judged on the class.
    if (!live.test(op.local) || body_.locals[op.local].isThis)
      return;
    for (auto [id, slot] : loans) {
      const Loan &loan = body_.loans[id];
      if (loan.place.root != op.local || loan.place.deref)
        continue;
      if (!reported_.insert(loan.origin.getRawEncoding()).second)
        continue;
      check_.diag(loan.origin, "'%0' is assigned a value that borrows '%0' itself: the borrow lives as long as the "
                               "object, so it can never be used or changed again")
          << body_.locals[op.local].name();
      return;
    }
  }

  // Loans handed to what lives as long as the program: only a global's may be (Rust's 'static bound).
  template <typename Set> void notStatic(const Op &op, const Set &loans) {
    for (auto [id, slot] : loans) {
      const Loan &loan = body_.loans[id];
      const Local &root = body_.locals[loan.place.root];
      if (const auto *vd = llvm::dyn_cast_or_null<VarDecl>(root.decl); vd && vd->hasGlobalStorage())
        continue;
      if (!reported_.insert(loan.origin.getRawEncoding()).second)
        continue;
      check_.diag(loan.origin, "'%0' does not live long enough: it is handed to %1, so it must live as long as the "
                               "program (pass a value that owns its data; for a thread, borrow it in a thread_scope, "
                               "which joins its threads first)")
          << root.name() << body_.locals[op.local].name();
      check_.diag(op.loc, "handed over here", DiagnosticIDs::Note);
    }
  }

  bool inUnsafe(SourceLocation loc) const {
    const SourceManager &sm = check_.fn_->getASTContext().getSourceManager();
    return check_.regions_->contains(sm, loc); // a block: an unsafe function's body is not unsafe code (Rust 2024)
  }

  // Rust: E0507 (out of a borrow), E0509 (out of a value with a destructor). Unsafe code may, as Rust's ptr::read.
  void reportMoveOut(const Op &op) {
    if (inUnsafe(op.loc))
      return;
    if (!reported_.insert(op.loc.getRawEncoding()).second)
      return;
    const std::string name = body_.locals[op.local].name();
    // The optional that is moved from still says that it holds a value.
    const std::string take =
        op.movedOptional ? takeAdvice(op.movedOptional) : "take it with std::exchange or swap (Rust's mem::replace)";
    switch (op.moveOut) {
    case Op::MoveOut::behindRef:
      check_.diag(op.loc, "cannot move out of '%0', which is behind a reference or pointer: %1") << name << take;
      break;
    case Op::MoveOut::ofSelf:
      check_.diag(op.loc, "cannot move out of %0, a member of '*this', which the function only borrows: %1")
          << op.moved << take;
      break;
    case Op::MoveOut::ofCapture:
      check_.diag(op.loc, "cannot move out of %0: the closure may be called again (Rust's FnMut); %1")
          << op.moved << take;
      break;
    case Op::MoveOut::withDestructor:
      check_.diag(op.loc, "cannot move %0 out of '%1': its class has a destructor, which would see it moved "
                          "(Rust: E0509); %2")
          << op.moved << name << take;
      break;
    case Op::MoveOut::element:
      check_.diag(op.loc, "cannot move out of an element of '%0' (Rust: E0507): %1, or remove it from the container")
          << name << take;
      break;
    case Op::MoveOut::ofShared:
      check_.diag(op.loc, "cannot move out of what '%0' shares with its other owners (Rust: E0507, out of an Rc): "
                          "%1, or hold a value that can be taken (a cell or optional)")
          << name << take;
      break;
    case Op::MoveOut::returned:
      check_.diag(op.loc, "cannot move out of what %0 returns by reference (Rust: E0507): %1") << op.moved << take;
      break;
    case Op::MoveOut::none:
      break;
    }
  }

  // How to move out of an optional, so that it is empty afterwards (Rust's Option::take).
  static std::string takeAdvice(const CXXRecordDecl *optional) {
    return optional->isInStdNamespace()
               ? "std::move leaves an optional that still says it holds a value; take it with std::exchange(o, "
                 "std::nullopt) (Rust's Option::take)"
               : "std::move leaves an optional that still says it holds a value; take it with .take() (Rust's "
                 "Option::take)";
  }

  // Reported once per move (rustc keeps one error per set of moves): the value counts as present again from here
  // on this path, so the uses after it that only the same move explains say nothing more. A later move reports anew.
  void reportMovedUse(const Op &op, LocalId l, State &s) {
    s.moved.reset(l);
    s.movedParts.erase(l);
    if (!reported_.insert(op.loc.getRawEncoding()).second)
      return;
    const ValueDecl *decl = body_.locals[l].decl;
    if (const CXXRecordDecl *optional = decl ? Facts::optionalClass(decl->getType()) : nullptr)
      check_.diag(op.loc, "'%0' is used after it was moved from: %1") << body_.locals[l].name() << takeAdvice(optional);
    else
      check_.diag(op.loc, "'%0' is used after it was moved from") << body_.locals[l].name();
  }

  const Body &body_;
  BorrowCheck &check_;
  Facts &facts_;
  std::vector<llvm::BitVector> liveIn_, liveOut_;
  std::vector<State> in_;
  llvm::DenseSet<uint64_t> reported_;
  mutable llvm::DenseMap<const FieldDecl *, bool> sharedSlots_; // sharedSlot(), once found
  llvm::DenseMap<LocalId, llvm::SmallVector<LocalId, 2>> beside_; // what these borrow beside that part: whole locals
  llvm::DenseMap<LocalId, PartOf> partOf_;                      // locals that hold only a part of what a call returned
  llvm::BitVector exclusive_; // loans written through: Rust's `&mut` borrows (rule B1)
};

} // namespace

void BorrowCheck::registerMatchers(MatchFinder *finder) {
  finder->addMatcher(functionDecl(isDefinition(), unless(isImplicit())).bind("fn"), this);
  finder->addMatcher(cxxRecordDecl(isDefinition(), unless(isImplicit())).bind("rec"), this);
}

namespace {
// The member a store writes: `this->x`, `this->x.y`, `x[i]` of the object, or what a guard of a member reaches
// (`*x.borrow_mut() = v`, `x.lock()->y = v`: a method whose result refers to the member, then `*` or `->` of it).
const FieldDecl *storedMember(const Expr *e, Facts &facts) {
  const FieldDecl *f = nullptr;
  for (e = e->IgnoreParenImpCasts();;) {
    if (const auto *as = llvm::dyn_cast<ArraySubscriptExpr>(e)) {
      e = as->getBase()->IgnoreParenImpCasts();
      continue;
    }
    if (const auto *oc = llvm::dyn_cast<CXXOperatorCallExpr>(e);
        oc && (oc->getOperator() == OO_Star || oc->getOperator() == OO_Arrow) && oc->getNumArgs() >= 1) {
      e = oc->getArg(0)->IgnoreImplicit()->IgnoreParenImpCasts(); // a guard is a temporary with a destructor
      if (const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(e);
          mc && mc->getMethodDecl() &&
          (static_cast<int>(facts.memberResult(mc->getMethodDecl())) & static_cast<int>(Facts::ResultFrom::object)))
        e = mc->getImplicitObjectArgument()->IgnoreParenImpCasts();
      continue;
    }
    const auto *me = llvm::dyn_cast<MemberExpr>(e);
    if (!me)
      return nullptr;
    if (const auto *fd = llvm::dyn_cast<FieldDecl>(me->getMemberDecl()))
      f = fd;
    const Expr *base = me->getBase()->IgnoreParenImpCasts();
    if (llvm::isa<CXXThisExpr>(base))
      return f;
    if (me->isArrow())
      return nullptr;
    e = base;
  }
}
} // namespace

namespace {
// `e` names member `y` of the object itself (`y`, `y.z`, `y[i]` of an array member), not through a pointer; with
// no `y`, the object itself (`*this`).
bool namesMember(const Expr *e, const FieldDecl *y) {
  if (!y) {
    const auto *u = llvm::dyn_cast<UnaryOperator>(e->IgnoreParenImpCasts());
    return u && u->getOpcode() == UO_Deref && llvm::isa<CXXThisExpr>(u->getSubExpr()->IgnoreParenImpCasts());
  }
  for (e = e->IgnoreParenImpCasts();;) {
    if (const auto *as = llvm::dyn_cast<ArraySubscriptExpr>(e)) {
      const auto *decay = llvm::dyn_cast<ImplicitCastExpr>(as->getBase()->IgnoreParens());
      if (!decay || decay->getCastKind() != CK_ArrayToPointerDecay)
        return false;
      e = decay->getSubExpr()->IgnoreParenImpCasts();
      continue;
    }
    const auto *me = llvm::dyn_cast<MemberExpr>(e);
    if (!me || me->isArrow() != llvm::isa<CXXThisExpr>(me->getBase()->IgnoreParenImpCasts()))
      return false;
    const Expr *base = me->getBase()->IgnoreParenImpCasts();
    if (llvm::isa<CXXThisExpr>(base))
      return me->getMemberDecl() == y;
    if (me->getMemberDecl()->getType()->isReferenceType())
      return false;
    e = base;
  }
}
} // namespace

// The value of `e` refers to member `y`'s own storage: its address, its decayed array, a reference to it kept by a
// constructor or a function, or a member result that refers to it. A copy of `y`'s value does not: that refers to
// what `y` refers to.
bool BorrowCheck::borrowsMember(const Expr *e, const FieldDecl *y, int depth) {
  if (!e || depth > 8)
    return false;
  e = e->IgnoreParens();
  if (!y) {
    // The object itself: its address, or a closure that captures it (`[this]`, `[&]` using it; `[*this]` copies).
    if (llvm::isa<CXXThisExpr>(e))
      return true;
    if (const auto *le = llvm::dyn_cast<LambdaExpr>(e)) {
      for (const LambdaCapture &c : le->captures())
        if (c.capturesThis() && c.getCaptureKind() == LCK_This)
          return true;
      for (const Expr *init : le->capture_inits())
        if (init && borrowsMember(init, nullptr, depth + 1))
          return true;
      return false;
    }
  }
  if (const auto *c = llvm::dyn_cast<ImplicitCastExpr>(e)) {
    if (c->getCastKind() == CK_ArrayToPointerDecay)
      return namesMember(c->getSubExpr(), y);
    return borrowsMember(c->getSubExpr(), y, depth + 1);
  }
  if (const auto *c = llvm::dyn_cast<CastExpr>(e))
    return borrowsMember(c->getSubExpr(), y, depth + 1);
  if (const auto *m = llvm::dyn_cast<MaterializeTemporaryExpr>(e))
    return borrowsMember(m->getSubExpr(), y, depth + 1);
  if (const auto *b = llvm::dyn_cast<CXXBindTemporaryExpr>(e))
    return borrowsMember(b->getSubExpr(), y, depth + 1);
  if (const auto *w = llvm::dyn_cast<ExprWithCleanups>(e))
    return borrowsMember(w->getSubExpr(), y, depth + 1);
  if (const auto *u = llvm::dyn_cast<UnaryOperator>(e); u && u->getOpcode() == UO_AddrOf)
    return namesMember(u->getSubExpr(), y);
  if (const auto *co = llvm::dyn_cast<AbstractConditionalOperator>(e))
    return borrowsMember(co->getTrueExpr(), y, depth + 1) || borrowsMember(co->getFalseExpr(), y, depth + 1);
  if (const auto *bo = llvm::dyn_cast<BinaryOperator>(e); bo && bo->isAdditiveOp())
    return borrowsMember(bo->getLHS(), y, depth + 1) || borrowsMember(bo->getRHS(), y, depth + 1);
  // An argument bound to a reference the callee keeps, or that carries such a borrow on.
  auto argBorrows = [&](const FunctionDecl *fd, unsigned i, const Expr *arg) {
    if (!fd || i >= fd->getNumParams())
      return false;
    if (fd->getParamDecl(i)->getType()->isReferenceType() && namesMember(arg, y) && facts_.paramFlows(fd, i, true))
      return true;
    return facts_.paramFlows(fd, i, false) && borrowsMember(arg, y, depth + 1);
  };
  if (const auto *ce = llvm::dyn_cast<CXXConstructExpr>(e)) {
    for (unsigned i = 0; i < ce->getNumArgs(); ++i)
      if (argBorrows(ce->getConstructor(), i, ce->getArg(i)))
        return true;
    return false;
  }
  if (const auto *mc = llvm::dyn_cast<CXXMemberCallExpr>(e)) {
    const CXXMethodDecl *md = mc->getMethodDecl();
    const Expr *obj = mc->getImplicitObjectArgument();
    if (md && obj && namesMember(obj, y) &&
        (static_cast<int>(facts_.memberResult(md)) & static_cast<int>(Facts::ResultFrom::object)))
      return true;
    for (unsigned i = 0; md && i < mc->getNumArgs(); ++i)
      if (argBorrows(md, i, mc->getArg(i)))
        return true;
    return false;
  }
  if (const auto *c = llvm::dyn_cast<CallExpr>(e)) {
    const FunctionDecl *fd = c->getDirectCallee();
    unsigned skip = 0;
    if (const auto *oc = llvm::dyn_cast<CXXOperatorCallExpr>(c); oc && llvm::isa_and_nonnull<CXXMethodDecl>(fd)) {
      skip = 1; // the object is argument 0
      if (namesMember(oc->getArg(0), y) && (static_cast<int>(facts_.memberResult(llvm::cast<CXXMethodDecl>(fd))) &
                                            static_cast<int>(Facts::ResultFrom::object)))
        return true;
    }
    for (unsigned i = skip; fd && i < c->getNumArgs(); ++i)
      if (argBorrows(fd, i - skip, c->getArg(i)))
        return true;
    return false;
  }
  if (const auto *il = llvm::dyn_cast<InitListExpr>(e)) {
    for (const Expr *i : il->inits())
      if (borrowsMember(i, y, depth + 1))
        return true;
    return false;
  }
  return false;
}

void BorrowCheck::checkMembers(const CXXRecordDecl *rd) {
  if (rd->isLambda() || rd->isDependentContext() || rd->isUnion())
    return;
  llvm::SmallVector<const FieldDecl *, 8> fields(rd->fields());
  if (fields.empty())
    return;
  // Moving or copying the object moves the borrower, not what it borrows (Rust: a self-referential struct needs Pin).
  // A copy or move the compiler writes copies the borrow as it is; one the class writes may re-point it (as
  // sso_string's does to its own inline buffer), and is judged as code.
  bool movable = false;
  for (const CXXConstructorDecl *c : rd->ctors())
    movable |= c->isCopyOrMoveConstructor() && !c->isDeleted() && !c->isUserProvided();
  for (const CXXMethodDecl *m : rd->methods())
    movable |=
        (m->isCopyAssignmentOperator() || m->isMoveAssignmentOperator()) && !m->isDeleted() && !m->isUserProvided();
  movable |= (rd->needsImplicitCopyConstructor() && !rd->defaultedCopyConstructorIsDeleted()) ||
             (rd->needsImplicitMoveConstructor() && !rd->defaultedMoveConstructorIsDeleted());
  const SourceManager &sm = rd->getASTContext().getSourceManager();
  auto report = [&](const FieldDecl *x, const FieldDecl *y, SourceLocation at) {
    if (!at.isValid() || !memberReported_.insert(sm.getExpansionLoc(at).getRawEncoding()).second)
      return;
    // A borrow of the whole object (`[this]` kept in a member, or the object's own store of it): Rust's Pin, so the
    // object must not move; the order of its members cannot help, as the borrow reaches all of them.
    if (!y) {
      if (movable) {
        if (x)
          diag(at, "%0 keeps a borrow of the object it is in, but %1 can be moved or copied: the copy would still "
                   "reach the original; delete its copy and move operations (pin it)")
              << x << rd;
        else
          diag(at, "the object keeps a borrow of itself, but %0 can be moved or copied: the copy would still reach "
                   "the original; delete its copy and move operations (pin it)")
              << rd;
      }
      return;
    }
    if (x->getFieldIndex() < y->getFieldIndex())
      diag(at, "%0 keeps a borrow of %1, which is declared after it: members are destroyed in reverse order, so %1 "
               "is gone while %0 still uses it; declare %1 first")
          << x << y;
    else if (movable)
      diag(at, "%0 keeps a borrow of %1 of the same object, but %2 can be moved or copied: the copy would still "
               "borrow the original's %1; delete its copy and move operations (pin it)")
          << x << y << rd;
  };
  // y: each member that is not a reference or pointer (which lend what they refer to, not themselves), then none:
  // the object itself.
  llvm::SmallVector<const FieldDecl *, 9> borrowed;
  for (const FieldDecl *y : fields)
    if (!y->getType()->isReferenceType() && !y->getType()->isPointerType())
      borrowed.push_back(y);
  borrowed.push_back(nullptr);
  for (const FieldDecl *y : borrowed) {
    auto check = [&](const FieldDecl *x, const Expr *init) {
      if (x && x != y && init && facts_.carrier(x->getType()) && borrowsMember(init, y, 0))
        report(x, y, init->getBeginLoc());
    };
    // A method of the object that keeps its argument in the object (`keep([this] { ... })`).
    auto checkSelf = [&](const Expr *arg) {
      if (!y && arg && borrowsMember(arg, nullptr, 0))
        report(nullptr, nullptr, arg->getBeginLoc());
    };
    for (const FieldDecl *x : fields)
      if (x->hasInClassInitializer())
        check(x, x->getInClassInitializer());
    for (const CXXMethodDecl *m : rd->methods()) {
      if (!m->hasBody() || m->isStatic() || llvm::isa<CXXDestructorDecl>(m))
        continue;
      if (const auto *c = llvm::dyn_cast<CXXConstructorDecl>(m)) {
        if (c->isCopyOrMoveConstructor())
          continue;
        for (const CXXCtorInitializer *init : c->inits())
          if (init->isWritten())
            check(init->getMember(), init->getInit());
      }
      struct V : RecursiveASTVisitor<V> {
        Facts *facts;
        std::function<void(const FieldDecl *, const Expr *)> check;
        std::function<void(const Expr *)> checkSelf;
        bool TraverseLambdaExpr(LambdaExpr *) { return true; }
        void checkStore(const Expr *to, const Expr *what) const {
          if (const auto *co = llvm::dyn_cast<ConditionalOperator>(to->IgnoreParenImpCasts())) { // `(c ? a_ : b_) = x`
            checkStore(co->getTrueExpr(), what);
            checkStore(co->getFalseExpr(), what);
            return;
          }
          check(storedMember(to, *facts), what);
        }
        bool VisitBinaryOperator(BinaryOperator *b) {
          if (b->getOpcode() == BO_Assign)
            checkStore(b->getLHS(), b->getRHS());
          return true;
        }
        bool VisitCXXMemberCallExpr(CXXMemberCallExpr *c) {
          const Expr *obj = c->getImplicitObjectArgument();
          const CXXMethodDecl *md = c->getMethodDecl();
          const bool self = obj && llvm::isa<CXXThisExpr>(obj->IgnoreParenImpCasts());
          const FieldDecl *x = obj && !obj->getType()->isPointerType() ? storedMember(obj, *facts) : nullptr;
          if ((x || self) && md)
            for (unsigned i = 0; i < c->getNumArgs() && i < md->getNumParams(); ++i)
              if (facts->storesParam(md, i, false) || facts->storesParam(md, i, true)) {
                if (x)
                  check(x, c->getArg(i));
                else
                  checkSelf(c->getArg(i));
              }
          return true;
        }
        bool VisitCXXOperatorCallExpr(CXXOperatorCallExpr *c) {
          if (c->getOperator() == OO_Equal && c->getNumArgs() == 2)
            checkStore(c->getArg(0), c->getArg(1));
          return true;
        }
      } v;
      v.facts = &facts_;
      v.check = check;
      v.checkSelf = checkSelf;
      v.TraverseStmt(m->getBody());
    }
  }
}

namespace {
// The member `e` names on `base` (`base.m`, or `m` on this when `base` is null).
const FieldDecl *memberOn(const Expr *e, const ParmVarDecl *base) {
  const auto *me = llvm::dyn_cast<MemberExpr>(e->IgnoreParenImpCasts());
  if (!me)
    return nullptr;
  const Expr *b = me->getBase()->IgnoreParenImpCasts();
  const bool ok =
      base ? (llvm::isa<DeclRefExpr>(b) && llvm::cast<DeclRefExpr>(b)->getDecl() == base) : llvm::isa<CXXThisExpr>(b);
  return ok ? llvm::dyn_cast<FieldDecl>(me->getMemberDecl()) : nullptr;
}

// The pointer members a destructor releases: `delete m`, `delete[] m`, or `m` handed to a function that frees
// (free, deallocate, dealloc, release, destroy...).
llvm::SmallPtrSet<const FieldDecl *, 4> releasedMembers(const CXXDestructorDecl *dd) {
  llvm::SmallPtrSet<const FieldDecl *, 4> out;
  if (!dd || !dd->hasBody())
    return out;
  struct V : RecursiveASTVisitor<V> {
    llvm::SmallPtrSet<const FieldDecl *, 4> *out;
    void take(const Expr *e) {
      if (const FieldDecl *f = memberOn(e, nullptr); f && f->getType()->isPointerType())
        out->insert(f);
    }
    bool VisitCXXDeleteExpr(CXXDeleteExpr *d) {
      take(d->getArgument());
      return true;
    }
    bool VisitCallExpr(CallExpr *c) {
      const FunctionDecl *fd = c->getDirectCallee();
      if (!fd || !fd->getIdentifier())
        return true;
      const llvm::StringRef n = fd->getName();
      if (n == "free" || n.contains("dealloc") || n.starts_with("release") || n.starts_with("destroy"))
        for (const Expr *a : c->arguments())
          take(a);
      return true;
    }
  } v;
  v.out = &out;
  v.TraverseStmt(dd->getBody());
  return out;
}

// Whether `body` names `o.m` anywhere (an exchange, a swap, a reset of the source).
bool namesSourceMember(const Stmt *body, const ParmVarDecl *o, const FieldDecl *m) {
  if (!body)
    return false;
  struct V : RecursiveASTVisitor<V> {
    const ParmVarDecl *o;
    const FieldDecl *m;
    bool found = false;
    bool VisitMemberExpr(MemberExpr *me) {
      found |= memberOn(me, o) == m;
      return !found;
    }
  } v;
  v.o = o;
  v.m = m;
  v.TraverseStmt(const_cast<Stmt *>(body));
  return v.found;
}
} // namespace

// Rule C6: a class whose destructor releases a member owns it. The compiler's memberwise copy would make two
// owners (Rust: a Drop type cannot be Copy, E0184), and a move that copies the member without taking it from the
// source leaves both owning it (Rust: a moved-from value is never dropped).
void BorrowCheck::checkOwner(const CXXRecordDecl *rd) {
  if (rd->isLambda() || rd->isDependentContext() || rd->isUnion())
    return;
  const auto released = releasedMembers(rd->getDestructor());
  if (released.empty())
    return;
  const SourceManager &sm = rd->getASTContext().getSourceManager();
  auto once = [&](SourceLocation at) {
    return at.isValid() && memberReported_.insert(sm.getExpansionLoc(at).getRawEncoding()).second;
  };
  const FieldDecl *m = *released.begin();
  bool memberwiseCopy = (rd->needsImplicitCopyConstructor() && !rd->defaultedCopyConstructorIsDeleted()) ||
                        (rd->needsImplicitCopyAssignment() && !rd->hasUserDeclaredMoveConstructor() &&
                         !rd->hasUserDeclaredMoveAssignment());
  for (const CXXConstructorDecl *c : rd->ctors())
    memberwiseCopy |= c->isCopyConstructor() && !c->isDeleted() && !c->isUserProvided() && !c->isImplicit();
  for (const CXXMethodDecl *md : rd->methods())
    memberwiseCopy |= md->isCopyAssignmentOperator() && !md->isDeleted() && !md->isUserProvided() && !md->isImplicit();
  if (memberwiseCopy && once(rd->getLocation()))
    diag(rd->getLocation(), "%0 releases %1 in its destructor, but the compiler copies it member by member: the copy "
                            "would own %1 too, and both would release it; delete its copy operations or write them")
        << rd << m;
  // A move the class writes must take each released member from the source.
  auto movedWithoutTaking = [&](const ParmVarDecl *o, const FieldDecl *f, const Expr *copiedFrom, const Stmt *rest) {
    return memberOn(copiedFrom, o) == f && !namesSourceMember(rest, o, f);
  };
  for (const CXXConstructorDecl *c : rd->ctors()) {
    if (!c->isMoveConstructor() || !c->isUserProvided() || !c->hasBody() || c->getNumParams() != 1)
      continue;
    const ParmVarDecl *o = c->getParamDecl(0);
    for (const CXXCtorInitializer *init : c->inits()) {
      const FieldDecl *f = init->getMember();
      if (!f || !released.count(f) || !init->getInit())
        continue;
      if (movedWithoutTaking(o, f, init->getInit(), c->getBody()) && once(init->getSourceLocation()))
        diag(init->getSourceLocation(), "%0 is copied from the source, which still owns it after the move: both "
                                        "objects release it; take it (std::exchange(%1.%0, nullptr))")
            << f << o;
    }
  }
}

namespace {
// `std::unique_ptr<T>` with the default deleter: the pointee type it deletes as.
const CXXRecordDecl *uniquePointee(QualType t) {
  const auto *spec = llvm::dyn_cast_or_null<ClassTemplateSpecializationDecl>(t->getAsCXXRecordDecl());
  if (!spec || !spec->isInStdNamespace() || !spec->getIdentifier() || spec->getName() != "unique_ptr")
    return nullptr;
  const TemplateArgumentList &args = spec->getTemplateArgs();
  if (args.size() < 2 || args[0].getKind() != TemplateArgument::Type)
    return nullptr;
  const auto *del = args[1].getAsType()->getAsCXXRecordDecl();
  if (!del || !del->isInStdNamespace() || !del->getIdentifier() || del->getName() != "default_delete")
    return nullptr;
  return args[0].getAsType()->getAsCXXRecordDecl();
}
} // namespace

// Rule C7: an owner deletes its object as the type it was created as. `unique_ptr<Base>` taking a `Derived` deletes
// it through Base's destructor, which must then be virtual (Rust: `Box<dyn Trait>` always drops through the vtable).
// shared_ptr, rc and unique_polymorphic_ptr keep the creating type's deleter and are not affected.
void BorrowCheck::checkOwnerConversions(const FunctionDecl *fn) {
  struct V : RecursiveASTVisitor<V> {
    BorrowCheck *check;
    void conversion(const CXXRecordDecl *to, const Expr *from, SourceLocation at) {
      const CXXRecordDecl *src = from ? uniquePointee(from->getType().getNonReferenceType()) : nullptr;
      if (!to || !src || src == to || !to->hasDefinition() || !src->hasDefinition() || !src->isDerivedFrom(to))
        return;
      const CXXDestructorDecl *dd = to->getDestructor();
      if (dd && dd->isVirtual())
        return;
      check->diag(at, "a %0 becomes an owner of %1, which deletes it as %1, but %1's destructor is not virtual: the "
                      "%0 part is never destroyed; give %1 a virtual destructor, or keep owning it as %0")
          << src << to;
    }
    bool VisitCXXConstructExpr(CXXConstructExpr *ce) {
      if (ce->getNumArgs() >= 1)
        conversion(uniquePointee(ce->getType()), ce->getArg(0), ce->getBeginLoc());
      return true;
    }
    bool VisitCXXOperatorCallExpr(CXXOperatorCallExpr *oc) {
      if (oc->getOperator() == OO_Equal && oc->getNumArgs() == 2)
        conversion(uniquePointee(oc->getArg(0)->getType()), oc->getArg(1), oc->getOperatorLoc());
      return true;
    }
  } v;
  v.check = this;
  v.TraverseStmt(fn->getBody());
}

void BorrowCheck::check(const MatchFinder::MatchResult &result) {
  if (const auto *rd = result.Nodes.getNodeAs<CXXRecordDecl>("rec")) {
    checkMembers(rd);
    checkOwner(rd);
    return;
  }
  const auto *fn = result.Nodes.getNodeAs<FunctionDecl>("fn");
  // A template is checked in its instantiations, where its types are known (Rust checks a generic body once, against
  // its bounds; C++ templates have none to check against).
  if (!fn || !fn->hasBody() || fn->isDependentContext())
    return;
  const SourceManager &sm = *result.SourceManager;
  // Header code too: clang-tidy's header filter decides which headers' reports are shown.
  if (sm.isInSystemHeader(sm.getExpansionLoc(fn->getLocation())))
    return;
  checkOwnerConversions(fn);
  regions_->collect(*result.Context);
  fn_ = fn;
  Body body;
  if (!lower(fn, *result.Context, facts_, body))
    return;
  if (std::getenv("RELOCO_TIDY_DUMP_MIR")) {
    llvm::errs() << fn->getQualifiedNameAsString() << ":\n";
    dump(body, sm);
  }
  Analysis(body, *this, facts_).run();
}

} // namespace reloco::tidy
