// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// The values an integer expression can have where it is written: from its type, constants, masks, remainders and
// shifts, and from the conditions that hold there (enclosing if, loop, ?: and &&, an earlier `if (...) return;`, an
// assertion). A condition counts only while nothing in between can have changed the variable it is about.
#pragma once

#include "clang/AST/ASTContext.h"
#include "clang/AST/Expr.h"
#include "clang/AST/Stmt.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallVector.h"

#include <optional>
#include <vector>

namespace reloco::tidy {

struct ValueRange {
  using Int = __int128;
  Int lo = 0;
  Int hi = 0;
  // The code itself states `hi` as a constant (a mask, `i < 8`), rather than the type: a value that large is expected.
  bool stated = false;
};

// Where an expression refers to a variable or field other than to read it: it may change there.
class Changes {
public:
  explicit Changes(clang::ASTContext &ctx) : ctx_(ctx) {}
  const std::vector<const clang::Expr *> &of(const clang::Stmt *body, const clang::ValueDecl *d);

private:
  using Map = llvm::DenseMap<const clang::ValueDecl *, std::vector<const clang::Expr *>>;
  clang::ASTContext &ctx_;
  llvm::DenseMap<const clang::Stmt *, Map> bodies_;
};

class Ranges {
public:
  // The ranges as they are at `use`.
  // `calls`: how many functions deep it already is, looking at what they return.
  Ranges(clang::ASTContext &ctx, Changes &changes, const clang::Expr *use, unsigned calls = 0);

  // Nothing for a type that is not an integer of up to 128 bits.
  std::optional<ValueRange> of(const clang::Expr *e) { return eval(e, 0, false); }

  // A condition that holds bounds `e` from above.
  bool checkedAbove(const clang::Expr *e);
  // The function never compares `e` with a constant from below (`e >= 0`, `e < 0`, `e == -1`).
  bool neverComparedBelow(const clang::Expr *e);
  // The variable or field is changed somewhere in the function (its initializer aside).
  bool changed(const clang::Expr *e);

  // A sum, product or difference that is shown to stay within its type: by the ranges of both sides, or by a
  // condition (`n <= size - at` for `at + n`, `at <= size` for `size - at`).
  bool stays(const clang::BinaryOperator *b);

  // The conditions exclude each other, as far as they were needed so far: this code never runs.
  bool neverRuns() const { return never_; }

  static std::optional<ValueRange> ofType(clang::QualType t, const clang::ASTContext &ctx);

private:
  struct Fact {
    const clang::Expr *cond;
    bool truth;
    clang::SourceLocation after; // it holds from here on
    std::size_t loops;           // of loops_, those between it and the use: a change anywhere in them ends it
  };

  void collect(const clang::Expr *use);
  void addExit(const clang::Stmt *s);
  std::optional<ValueRange> eval(const clang::Expr *e, unsigned depth, bool stable);
  std::optional<ValueRange> plain(const clang::Expr *e, unsigned depth, bool stable);
  std::optional<ValueRange> binary(const clang::BinaryOperator *b, unsigned depth, bool stable);
  std::optional<ValueRange> returned(const clang::FunctionDecl *fd, unsigned depth);
  bool atMost(const clang::Expr *e, clang::BinaryOperatorKind op, const clang::Expr *by, unsigned depth);
  // The counter of a loop with a constant step is only ever its first value and whole steps from there.
  void onSteps(const clang::Expr *e, ValueRange &r);
  bool counts(const clang::VarDecl *vd, const std::vector<const clang::Expr *> &changes, unsigned depth);
  std::optional<ValueRange> variable(const clang::VarDecl *vd, unsigned depth);
  bool holds(const Fact &f, const clang::Expr *e, bool stable);
  // Narrows `r`, the values of `e`, by a condition; `above` is set if it bounds e from above.
  void narrow(const clang::Expr *cond, bool truth, const clang::Expr *e, ValueRange &r, bool &above, unsigned depth);

  clang::ASTContext &ctx_;
  Changes &changes_;
  const clang::Expr *use_;
  unsigned calls_;
  bool never_ = false;
  const clang::Stmt *body_ = nullptr; // of the outermost function
  std::vector<Fact> facts_;
  llvm::SmallVector<const clang::Stmt *, 4> loops_; // around the use, the innermost first
};

// Without parentheses, implicit casts, and casts that keep every value.
const clang::Expr *withoutCasts(const clang::Expr *e, const clang::ASTContext &ctx);

bool mentions(const clang::Stmt *s, const clang::ValueDecl *d);

// `ASSERT_GT(a, b)` and the other comparisons of a test.
bool comparesInTest(const clang::CallExpr *c);

// Whether the function compares @p d somewhere before @p at, other than in @p at itself.
bool comparedBefore(const clang::ValueDecl *d, const clang::Expr *at, clang::ASTContext &ctx);

} // namespace reloco::tidy
