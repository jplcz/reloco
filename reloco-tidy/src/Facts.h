// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Facts derived from code: what a type can hold, what a function does to its object and parameters, and what its
// result refers to. Nothing here reads an annotation; each answer comes from fields and bodies. Where a body is not
// available the answer is the conservative one (the function may do anything a signature allows).
#pragma once

#include "clang/AST/Decl.h"
#include "clang/AST/DeclCXX.h"
#include "clang/AST/Expr.h"
#include "clang/AST/ExprCXX.h"

#include "llvm/ADT/DenseMap.h"

namespace reloco::tidy {

class Facts {
public:
  // A value of the type may refer to memory it does not own: a reference, a pointer, or a class with such a field
  // (closures included).
  bool carrier(clang::QualType t);

  // The pointer field is released by its class (`delete`/`delete[]` in a member): the object owns what it points
  // to, so a borrow of the pointee is a borrow of the object.
  bool ownedField(const clang::FieldDecl *fd);

  // The member function changes the object's own state: assigns, increments or frees a member, calls a mutating
  // member, or passes a member on by non-const reference. Writes through pointer members change the pointee, not
  // the object. Without a body: true for a non-const member.
  bool writesObject(const clang::CXXMethodDecl *md);

  // The function may change the argument bound to parameter `i` (a non-const reference parameter it writes through).
  bool writesParam(const clang::FunctionDecl *fd, unsigned i);

  // How a member function's result relates to its object.
  enum class ResultFrom { nothing, object, objectsBorrows };
  ResultFrom memberResult(const clang::CXXMethodDecl *md);

  // Whether parameter `i` flows into the result (a function returning a reference, pointer or carrier) or, for a
  // constructor, into the object being built.
  bool paramFlows(const clang::FunctionDecl *fd, unsigned i);

  // What a lambda's body does to a by-reference capture when it is called.
  bool lambdaWritesCapture(const clang::LambdaExpr *le, const clang::ValueDecl *captured);

private:
  bool exprWritesObject(const clang::Stmt *s, int depth);
  bool writesVia(const clang::Stmt *body, const clang::ValueDecl *root, int depth);
  bool mentionsParam(const clang::Stmt *s, const clang::ParmVarDecl *p);

  llvm::DenseMap<const clang::Type *, bool> carrier_;
  llvm::DenseMap<const clang::FieldDecl *, bool> owned_;
  llvm::DenseMap<const clang::CXXMethodDecl *, bool> writes_;
  llvm::DenseMap<const clang::CXXMethodDecl *, ResultFrom> result_;
  int depth_ = 0;
};

// The expression with parentheses, implicit casts, temporaries and cleanups looked through.
const clang::Expr *strip(const clang::Expr *e);

// The member expression's chain ends at `this` (implicitly or explicitly): `m_`, `this->m_.x`.
bool rootedAtThis(const clang::Expr *e);

} // namespace reloco::tidy
