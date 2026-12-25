// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// What a static string is (RELOCO_STATIC_STR, docs in StaticString.h), without the check that proves it: the
// analysis uses it too, inside the plugin and in reloco-facts.
#pragma once

#include "clang/AST/Expr.h"
#include "clang/AST/Type.h"

namespace reloco::tidy {

// The type, or the type a typedef of it names, carries the static-string mark.
bool isStaticString(clang::QualType t);

// The value has static storage: a string literal, __func__, a null pointer, the address of a static object, or
// a value of a static-string type.
bool isStaticValue(const clang::Expr *e, int depth = 0);

// Parts of the proof the check reuses: the object a member call is made on; whether a static-string type argument
// marks that object's type; whether an element access reads a static-string element.
const clang::Expr *callObject(const clang::Expr *e);
bool markedArgument(const clang::Expr *obj, clang::QualType t);
bool staticElement(const clang::Expr *e);

} // namespace reloco::tidy
