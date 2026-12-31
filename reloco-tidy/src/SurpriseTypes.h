// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// What the parts of reloco-surprise ask about types and expressions.
#pragma once

#include "clang/AST/Decl.h"
#include "clang/AST/DeclCXX.h"
#include "clang/AST/Expr.h"

#include "llvm/ADT/ArrayRef.h"

namespace reloco::tidy {

bool stdFunction(const clang::FunctionDecl *fd, llvm::ArrayRef<llvm::StringRef> names);
const clang::CXXRecordDecl *stdClass(clang::QualType t, llvm::ArrayRef<llvm::StringRef> names);

// Without the wrappers that say nothing about where a value comes from.
const clang::Expr *plain(const clang::Expr *e);

// A type for text; `std::uint8_t` is an unsigned char, and a number.
bool isText(clang::QualType t);

// Bytes of @p t that belong to no member.
bool hasPadding(clang::QualType t, const clang::ASTContext &ctx);

// How many bytes memcpy and its like are to take; nothing for other functions.
const clang::Expr *bytesTaken(const clang::CallExpr *c);

// Whether @p body has `of[index]`.
bool subscripts(const clang::Stmt *body, const clang::ValueDecl *of, const clang::ValueDecl *index);

} // namespace reloco::tidy
