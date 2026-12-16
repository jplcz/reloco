// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// A function lowered to what the borrow rules need: locals (variables, `this`, temporaries), places inside them,
// loans of places, and per CFG block a list of operations in evaluation order.
#pragma once

#include "Facts.h"

#include "clang/AST/ASTContext.h"
#include "clang/Basic/SourceLocation.h"

#include "llvm/ADT/SmallVector.h"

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
  std::string name() const;
};

// A place: a local, a member path inside it, or (deref) something the local points to.
struct Place {
  LocalId root = 0;
  llvm::SmallVector<const clang::FieldDecl *, 2> path;
  bool deref = false;
};

struct Loan {
  Place place;
  // A loan a closure holds for a by-reference capture: the closure touches the place only when called, and its
  // calls are lowered to the accesses its body makes. It must not outlive the place, but it does not conflict with
  // other accesses in between.
  bool weak = false;
  LoanId strongTwin = 0; // for a weak loan: the loan a reference returned by the closure holds
  clang::SourceLocation origin;
};

// Where a value's loans come from: a new loan, or every loan some local holds.
struct Source {
  enum Kind { loan, copy, copyStrong } kind;
  unsigned id;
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
  } kind;
  LocalId local = 0;
  Place place;
  AccessKind access = AccessKind::write;
  Sources sources;
  clang::SourceLocation loc;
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
};

// Prints the body to stderr (debugging: RELOCO_TIDY_DUMP_MIR=1).
void dump(const Body &body, const clang::SourceManager &sm);

// Lowers the definition `fn`; false when its CFG cannot be built.
bool lower(const clang::FunctionDecl *fn, clang::ASTContext &ctx, Facts &facts, Body &out);

} // namespace reloco::tidy
