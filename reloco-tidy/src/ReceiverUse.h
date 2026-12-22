// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

#include "clang/AST/ASTContext.h"
#include "clang/AST/ExprCXX.h"
#include "clang/AST/ParentMap.h"
#include "clang/AST/StmtCXX.h"

namespace reloco::tidy {

class Facts;

// Which of Rust's receivers a call of a non-const member takes, from how its result is used (Rust picks `Index` or
// `IndexMut`, `Deref` or `DerefMut`, `iter` or `iter_mut` by use). Where the class has a const overload with the
// same parameters, a result only read, copied or lent shared needs only `&self`.
class ReceiverUse {
public:
  // fnReturn: the return type of the function the body belongs to (null: unknown, a return lends mutably).
  ReceiverUse(clang::ASTContext &ctx, Facts &facts, const clang::ParentMap &pm, clang::QualType fnReturn)
      : ctx_(ctx), facts_(facts), pm_(pm), fnReturn_(fnReturn) {}

  // Whether calling md as callExpr lends its object mutably (Rust's `&mut self`).
  bool writes(const clang::CXXMethodDecl *md, const clang::Expr *callExpr);

private:
  const clang::CXXMethodDecl *constOverload(const clang::CXXMethodDecl *md) const;
  clang::QualType finalValueType(const clang::Expr *e);
  const clang::CXXForRangeStmt *rangeForOf(const clang::Expr *call, bool &end);
  bool onlyCompared(const clang::Expr *call);
  bool usedMutably(const clang::Expr *e);

  clang::ASTContext &ctx_;
  Facts &facts_;
  const clang::ParentMap &pm_;
  clang::QualType fnReturn_;
};

} // namespace reloco::tidy
