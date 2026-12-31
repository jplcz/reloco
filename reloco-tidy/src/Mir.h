// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// A function lowered to what the borrow rules need: locals (variables, `this`, temporaries), places inside them,
// loans of places, and per CFG block a list of operations in evaluation order.
#pragma once

#include "Facts.h"

#include "clang/AST/ASTContext.h"
#include "clang/AST/Type.h"
#include "clang/Basic/SourceLocation.h"

#include "llvm/ADT/SmallVector.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace reloco::tidy {

using LocalId = unsigned;
using LoanId = unsigned;

struct Local {
  const clang::ValueDecl *decl = nullptr; // a variable or parameter
  const clang::Expr *temp = nullptr;      // a temporary object
  bool isThis = false;
  std::string label; // what the local stands for when it is neither (an argument held during a call)
  // What outlives the function (rule B4): its result, what its parameters refer to, a global. The exit block uses
  // it after every local and by-value parameter died, so a loan of one of those it holds escapes the function.
  bool escapes = false;
  // What lives as long as the program (Rust's 'static): a thread a value is handed to. Only a loan of a global may
  // flow into it.
  bool staticOnly = false;
  // A raw pointer argument held for a call: in unsafe code it holds no borrow that conflicts.
  bool rawPointer = false;
  std::string name() const;
};

// One step of a place's path: a member, or an element of an array at a constant index (`a[2]`). Moves track
// constant elements apart, as Rust's slice patterns do (`let [x, .., y] = a;` moves two distinct elements); borrows
// of two elements still conflict, as Rust's indexing borrows the whole array (overlap()).
class PathStep {
public:
  PathStep(const clang::FieldDecl *field) : field_(field) {} // NOLINT(google-explicit-constructor): a member
  static PathStep element(uint64_t index, clang::QualType type) {
    PathStep s(nullptr);
    s.index_ = index;
    s.type_ = type;
    return s;
  }
  // What a structured binding names in a tuple or an array: unlike what an index names, it is known to be another
  // part than its neighbours (Rust: the parts of a pattern, `let (a, b) = &mut pair;`).
  static PathStep part(uint64_t index, clang::QualType type) {
    PathStep s = element(index, type);
    s.part_ = true;
    return s;
  }
  // The member, or null for an element.
  const clang::FieldDecl *field() const { return field_; }
  bool isElement() const { return field_ == nullptr; }
  bool isPart() const { return part_; }
  uint64_t index() const { return index_; }
  clang::QualType type() const { return field_ ? field_->getType() : type_; }
  // A `mutable` member (Rust: an `UnsafeCell` inside the object).
  bool isMutable() const { return field_ && field_->isMutable(); }
  // A member of a union: other members of the same union share its storage.
  const clang::RecordDecl *unionOf() const {
    return field_ && field_->getParent()->isUnion() ? field_->getParent() : nullptr;
  }
  // A closure's capture member.
  bool isCapture() const;
  friend bool operator==(const PathStep &a, const PathStep &b) { return a.field_ == b.field_ && a.index_ == b.index_ && a.part_ == b.part_; }
  friend bool operator!=(const PathStep &a, const PathStep &b) { return !(a == b); }
  friend bool operator<(const PathStep &a, const PathStep &b) {
    if (a.field_ != b.field_)
      return std::less<const clang::FieldDecl *>()(a.field_, b.field_);
    return a.index_ != b.index_ ? a.index_ < b.index_ : a.part_ < b.part_;
  }

private:
  const clang::FieldDecl *field_ = nullptr;
  uint64_t index_ = 0;
  bool part_ = false;
  clang::QualType type_;
};

// A place: a local, a member path inside it, or (deref) something the local points to.
struct Place {
  LocalId root = 0;
  llvm::SmallVector<PathStep, 2> path;
  bool deref = false;
};

// Whether an access of one place conflicts with a loan of the other.
bool overlap(const Place &a, const Place &b);

struct Loan {
  Place place;
  // A loan a closure holds for a by-reference capture: the closure touches the place only when called, and its
  // calls are lowered to the accesses its body makes. It must not outlive the place, but it does not conflict with
  // other accesses in between.
  bool weak = false;
  LoanId strongTwin = 0; // for a weak loan: the loan a reference returned by the closure holds
  // Held through a shared borrow (Rust: what `&'a self` or a `&'a T` parameter lends): the holder may read the place
  // but writing through the holder does not write it, as Rust's `fn alloc(&self) -> &mut T` hands out memory that
  // is not `self`. Writing the place itself still conflicts with the loan. Every loan has one twin of each kind.
  bool shared = false;
  LoanId sharedTwin = 0;
  // The loan as a raw pointer member keeps it (Rust's `*mut T`): weak, so it conflicts with nothing, but the place
  // must still outlive it. Every loan has one; a raw twin is its own.
  LoanId rawTwin = 0;
  // A borrow of what a raw pointer local points to (`&*p`): weak, but releasing the pointee (`delete p`) while it
  // lives still dangles it.
  bool throughRaw = false;
  // A closure's by-reference capture (rule B7): the closure borrows the place from its creation, mutably when its
  // body writes it (exclusive), shared otherwise. Its own calls access the place through it.
  const clang::LambdaExpr *closure = nullptr;
  bool exclusive = false; // written through from creation (a capture the closure writes)
  clang::SourceLocation origin;
};

// Where a value's loans come from: a new loan, or every loan some local holds.
struct Source {
  // loan: a new loan; copy: every loan the local holds; copyStrong: the same, a closure's weak loans made strong;
  // deref: what the local's referents carry (a copy made through a reference).
  enum Kind { loan, copy, copyStrong, deref } kind;
  unsigned id;
  // Rust's lifetime parameters of a struct (Facts::Slot). select: only the loans the local holds in this slot (or
  // in no known slot). into: where the new value keeps them; keepSlots: in the slots they had (a copy of the value).
  llvm::SmallVector<const clang::FieldDecl *, 1> select; // any of these; empty: all of them
  const clang::CXXRecordDecl *selectIn = nullptr; // the class whose slots select tells apart
  llvm::SmallVector<const clang::FieldDecl *, 1> into; // each of these
  bool keepSlots = true;
  bool shared = false; // the loans are held through a shared borrow (Loan::shared)
  bool raw = false;    // held by a raw pointer (Rust's `&raw mut x`): must not dangle, conflicts with nothing
  // copy: of what this part of a structured binding's hidden object holds (`y.subspan(1)` in `auto [x, y] = f();`).
  std::optional<PathStep> part;
};
using Sources = llvm::SmallVector<Source, 2>;

enum class AccessKind { write, move, drop };

struct Op {
  enum Kind {
    use,           // the local's value is used
    assign,        // the local gets a new value (its old loans are gone) with these sources
    assignPartial, // part of the local gets a value with these sources
    write,         // the place is written, moved from or destroyed; a deref place is written through its local:
                   // what that local borrows is written
    storageDead,   // the local is destroyed
    dropUse,       // the local's destructor runs: a use of what it carries (Rust's drop check)
    assignThrough, // a value is stored through the local (a reference, pointer or view): what the local borrows
                   // gets these sources, as Rust's `*r = x` requires `x` to outlive the referent's lifetime
  } kind;
  LocalId local = 0;
  Place place;
  AccessKind access = AccessKind::write;
  Sources sources;
  clang::SourceLocation loc;
  // The value is kept where code the analyzer does not see may call it (stored into an object, handed past the
  // function): a closure's by-reference captures are borrows from now on, not only when this function calls it.
  bool strong = false;
  // Raw pointers handed to an unsafe function (an allocator's deallocate): they carry no lifetime in Rust, so what
  // they borrow of the object itself is not kept by it (the object cannot borrow from itself). Their other loans
  // are kept, as an owner adopting a block keeps borrowing the heap it came from.
  bool noSelf = false;
  // The access is a closure's call reaching its capture: the closure's own loans of it do not conflict with it.
  const clang::LambdaExpr *via = nullptr;
  // The closure local the call goes through, when it is one: nothing it holds conflicts with the call's own accesses
  // (a capture of a reference variable copies what that reference holds).
  std::optional<LocalId> viaHolder;
  // A move out of what the function does not own (Rust: E0507, E0509), reported outside unsafe code.
  enum class MoveOut {
    none,
    behindRef,
    ofSelf,
    ofCapture,
    withDestructor,
    element,
    ofShared,
    returned
  } moveOut = MoveOut::none;
  const clang::NamedDecl *moved = nullptr; // the member or capture moved, for the message
  const clang::CXXRecordDecl *movedOptional = nullptr; // the optional that is moved, or moved out of (`std::move(*o)`)
  // A write or mutable lend through this reference member, reached through shared (const) access (Rust: E0594,
  // E0596 through `&&mut T`): reported, nothing else is checked for the op.
  const clang::FieldDecl *throughShared = nullptr;
  bool lend = false; // with throughShared: a mutable lend (E0596) rather than a write (E0594)
  // A closure that writes its captures (Rust's FnMut) called through shared access, as an `Fn` (E0596).
  bool sharedFnMutCall = false;
  // Stored into a raw pointer member (`root_.next = &root_`, `data_ = inline_buf_`): it carries no borrow of the
  // object it is stored in (Rust's `*mut T` holds no lifetime; dereferencing it is unsafe code's to justify), so a
  // sentinel linking to itself does not lock its own object.
  bool rawMember = false;
  LocalId rawRoot = 0; // for a store escaping through a parameter: the parameter whose own loans it does not keep
  bool atExit = false; // the exit's use of what outlives the function: an escape check, not a read of its value
};

struct Block {
  std::vector<Op> ops;
  llvm::SmallVector<unsigned, 2> succs;
  llvm::SmallVector<unsigned, 2> preds;
};

struct Body {
  std::vector<Local> locals;
  std::vector<Loan> loans;
  std::vector<Block> blocks;
  unsigned entry = 0;
  // Each range-for's hidden begin and end iterators: one borrow, as Rust's iter_mut.
  std::vector<std::pair<LocalId, LocalId>> rangeFor;
  // A range-for's element variable (`for (T &x : v)`), to its begin iterator: each element is a fresh `&'a mut T`
  // from the iterator's loan (Rust's `IterMut`), disjoint from the elements of other iterations.
  llvm::DenseMap<LocalId, LocalId> rangeElement;
};

// Prints the body to stderr (debugging: RELOCO_TIDY_DUMP_MIR=1).
void dump(const Body &body, const clang::SourceManager &sm);

// Lowers the definition `fn`; false when its CFG cannot be built.
bool lower(const clang::FunctionDecl *fn, clang::ASTContext &ctx, Facts &facts, Body &out);

} // namespace reloco::tidy
