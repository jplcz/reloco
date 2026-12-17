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

#include <optional>

namespace reloco::tidy {

// Where a borrow may come from: a parameter, a field of `this`, or (anyThis) anything of `this`.
struct Origin {
  const clang::ParmVarDecl *param = nullptr;
  const clang::FieldDecl *field = nullptr;
  bool anyThis = false;
  // False: only what refers to the origin itself; a copy of it (a class passed or built by value) carries the
  // origin's borrows but does not borrow the origin.
  bool throughCopies = true;
};

class Facts {
public:
  // A value of the type may refer to memory it does not own: a reference, a pointer the type does not release,
  // or a class with such a member (closures included). An owned pointer carries what its target carries.
  bool carrier(clang::QualType t);

  // The member is released by its class: some member function passes its value (directly, through accessors or
  // locals) to something that frees it. A borrow of what it points to is then a borrow of the object.
  bool ownedField(const clang::FieldDecl *fd);

  // The member may be released by its class: proven (ownedField), or its value reaches code the analyzer cannot
  // see. What it points to may then be the object's own memory.
  bool mayOwnField(const clang::FieldDecl *fd);

  // The function frees what parameter `i` points to: `delete`, the global deallocation functions, or a call that
  // passes it on to a function that does (deleters, allocators).
  bool releasesParam(const clang::FunctionDecl *fd, unsigned i);

  // The member function changes the object's own state: assigns, increments or frees a member, calls a mutating
  // member, or passes a member on by non-const reference. Writes through pointer members change the pointee, not
  // the object. Without a body: true for a non-const member.
  bool writesObject(const clang::CXXMethodDecl *md);

  // The function may change the argument bound to parameter `i` (a non-const reference parameter it writes through).
  bool writesParam(const clang::FunctionDecl *fd, unsigned i);

  // How a member function's result relates to its object.
  // A set: the result may borrow the object itself, carry what the object borrows, or both.
  enum class ResultFrom { nothing = 0, object = 1, objectsBorrows = 2, both = 3 };
  ResultFrom memberResult(const clang::CXXMethodDecl *md);

  // A borrow carried by parameter `i` may reach the result (a reference, pointer or carrier); for a constructor,
  // the object being built. Without a body: whenever both can carry one.
  // itself: the argument itself (what a reference parameter refers to, what a pointer points to) reaches it, not
  // only what the argument carries (a splice moves another list's borrows; it does not borrow the list).
  bool paramFlows(const clang::FunctionDecl *fd, unsigned i, bool itself = false);

  // The member function stores a borrow carried by parameter `i` into its object (rule A2).
  bool storesParam(const clang::FunctionDecl *fd, unsigned i, bool itself = false);

  // The value of `e` may carry a borrow that comes from `o`.
  bool flowsFrom(const clang::Expr *e, const Origin &o);

  // What a lambda's body does to a by-reference capture when it is called.
  bool lambdaWritesCapture(const clang::LambdaExpr *le, const clang::ValueDecl *captured);

  // The standard library's classes, as StdModel.cpp states them.
  enum class StdKind { none, owner, erased, shared, view };
  static StdKind stdKind(const clang::CXXRecordDecl *rd);

private:
  // Stated facts for the standard library (StdModel.cpp); nullopt: derive from the body.
  std::optional<bool> stdCarrier(const clang::CXXRecordDecl *rd);
  std::optional<ResultFrom> stdMemberResult(const clang::CXXMethodDecl *md);
  std::optional<bool> stdWritesObject(const clang::CXXMethodDecl *md);
  std::optional<bool> stdWritesParam(const clang::FunctionDecl *fd, unsigned i);
  std::optional<bool> stdStoresParam(const clang::FunctionDecl *fd, unsigned i, bool itself);
  std::optional<bool> stdParamFlows(const clang::FunctionDecl *fd, unsigned i, bool itself);
  std::optional<bool> stdReleasesParam(const clang::FunctionDecl *fd, unsigned i);
  static clang::QualType getRecordType(const clang::CXXRecordDecl *rd);

  bool ownedCarrier(clang::QualType t);
  bool exprWritesObject(const clang::Stmt *s, int depth);
  bool writesVia(const clang::Stmt *body, const clang::ValueDecl *root, int depth);
  bool flows(const clang::Expr *e, const Origin &o, int depth);
  bool storesInto(const clang::Stmt *body, const Origin &o, int depth);
  bool releases(const clang::Stmt *body, const Origin &o);
  // The function overwrites `field` of the argument bound to `param`: what it read from there was taken.
  bool takenFrom(const clang::ParmVarDecl *param, const clang::FieldDecl *field);
  void ownedFields(const clang::CXXRecordDecl *rd);

  llvm::DenseMap<const clang::Type *, bool> carrier_;
  llvm::DenseMap<const clang::FieldDecl *, bool> owned_;
  // Members whose value reaches code the analyzer cannot see (no body, a virtual call): they may be released.
  llvm::DenseMap<const clang::FieldDecl *, bool> maybeReleased_;
  // Classes whose members call member functions the analyzer cannot see on the object itself.
  llvm::DenseMap<const clang::CXXRecordDecl *, bool> opaque_;
  llvm::DenseMap<const clang::CXXRecordDecl *, bool> ownedScanned_;
  llvm::DenseMap<std::pair<const clang::FunctionDecl *, unsigned>, bool> releases_;
  llvm::DenseMap<std::pair<const clang::FunctionDecl *, unsigned>, bool> flows_;
  llvm::DenseMap<std::pair<const clang::FunctionDecl *, unsigned>, bool> stores_;
  llvm::DenseMap<std::pair<const clang::FunctionDecl *, const clang::FieldDecl *>, bool> memberFlows_;
  llvm::DenseMap<const clang::CXXMethodDecl *, bool> writes_;
  llvm::DenseMap<std::pair<const clang::ParmVarDecl *, const clang::FieldDecl *>, bool> taken_;
  llvm::DenseMap<const clang::CXXMethodDecl *, ResultFrom> result_;
  int depth_ = 0;
};

// The expression with parentheses, implicit casts, temporaries and cleanups looked through.
const clang::Expr *strip(const clang::Expr *e);

// The member expression's chain ends at `this` (implicitly or explicitly): `m_`, `this->m_.x`.
bool rootedAtThis(const clang::Expr *e);
// `fd` is std::`name`.
bool isStd(const clang::FunctionDecl *fd, llvm::StringRef name);

} // namespace reloco::tidy
