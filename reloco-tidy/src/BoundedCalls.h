// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Calls to functions a facts entry declares safe over raw pointers (docs/reloco-tidy-facts.md, "Bounded pointers"):
// the call is safe where each pointer argument shows what its parameter's form promises, as Rust's
// `slice::from_raw_parts`, `CStr::from_ptr` and `&*p` contracts are checked at each call site instead of written once
// in a wrapper.
//
//   &[T; n], &mut [T; n]   `x.data()` with `x.size()` of one std or reloco container, string, array or span; a
//                          subspan's (`x.subspan(o, n).data()`, `n`); a C array with `std::size(a)` or its length;
//                          `&x` with `sizeof x` for bytes. The elements the argument points to are the parameter's
//                          size (no `vector<int>` as bytes counted by its size()).
//   &CStr                  a string literal, a std string's `c_str()` or `data()`, a static string.
//   &T, &mut T, Out<T>     `&x` of an object the code names, `std::addressof(x)`, `this`, or a handle (below).
//   Option<&T>             as `&T`, or null, or a handle that may be null.
//   Owned<T>               a handle that is not null.
//   *const T, *mut T       anything: the entry states the function takes any pointer.
//
// A handle is a local pointer variable initialized from a call whose entry returns `Owned<T>` (never null) or
// `Option<Owned<T>>` (null until tested), never assigned again nor having its address taken. A handle that may be
// null is valid where the code tested it first: inside `if (h)`, `h && ...`, `h ? ... :`, or after
// `if (!h) return;`. Its release (an `Owned<T>` parameter) moves it: the borrow check reports later uses.
#pragma once

#include "clang/AST/ASTContext.h"
#include "clang/AST/Expr.h"

#include <optional>
#include <string>

namespace reloco::tidy {

// nullopt: no facts entry declares the function safe, and the call is judged as without facts. Empty: the call is
// safe. Otherwise: what the arguments fail to show, for the diagnostic.
std::optional<std::string> boundedCall(const clang::CallExpr *call, const clang::FunctionDecl *fd,
                                       clang::ASTContext &ctx);

// The handle variable the argument names (see above), or null.
const clang::VarDecl *ownedHandle(const clang::Expr *arg, clang::ASTContext &ctx);

} // namespace reloco::tidy
