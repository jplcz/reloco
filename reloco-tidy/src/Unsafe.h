// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Unsafe code: where a person, not the analyzer, vouches for soundness (Rust's `unsafe`).
//
//  * a block marked RELOCO_UNSAFE("reason"), `[[clang::annotate("reloco_unsafe", "reason")]] { ... }` (Rust:
//    `unsafe { ... }`);
//  * a function marked the same way (Rust: `unsafe fn`): calling it is unsafe. Its body is not unsafe code (Rust 2024:
//    `unsafe_op_in_unsafe_fn`): an unsafe operation there needs its own block, which says why that operation is sound;
//
// Nothing else is unsafe code: not a function's name or namespace, not Clang's `unsafe_buffer_usage` attribute or
// pragma (they silence a warning about pointer arithmetic and vouch for nothing else). Unsafe code only permits the
// operations reloco-unsafe reports; every other check applies to it, as in Rust.
//
// The mark is recognised by its spelling, so no header has to be read to know it.
#pragma once

#include "clang/AST/ASTContext.h"
#include "clang/AST/Attr.h"
#include "clang/AST/Decl.h"
#include "clang/Basic/SourceManager.h"

#include "llvm/ADT/DenseMap.h"

#include <memory>
#include <vector>

namespace reloco::tidy {

class UnsafeRegions {
public:
  // `loc` (its expansion) lies in an unsafe block.
  bool contains(const clang::SourceManager &sm, clang::SourceLocation loc) const;

  // Finds the unsafe blocks of the translation unit; once, before the first `contains`.
  void collect(clang::ASTContext &ctx);

private:
  struct Range {
    unsigned begin;
    unsigned end;
  };
  llvm::DenseMap<clang::FileID, std::vector<Range>> blocks_;
  bool collected_ = false;
};

// The RELOCO_UNSAFE mark among `attrs`, or null.
const clang::AnnotateAttr *unsafeMark(llvm::ArrayRef<const clang::Attr *> attrs);
const clang::AnnotateAttr *unsafeMark(const clang::Decl *d);

// The reason a RELOCO_UNSAFE mark gives, trimmed; empty when it gives none.
llvm::StringRef unsafeReason(const clang::AnnotateAttr *a);

// The declaration is an unsafe function (RELOCO_UNSAFE), or is inside one: what its signature states (raw handles carry
// no lifetime) and what calling it needs. Not an unsafe context for its body (Rust 2024).
bool inUnsafeTier(const clang::Decl *d);

// The unsafe function the declaration is, or is written inside (its body, a lambda or local class there), and its
// mark; null when there is none. The definition, when one is visible.
struct UnsafeFn {
  const clang::FunctionDecl *fn = nullptr;
  const clang::AnnotateAttr *mark = nullptr;
};
UnsafeFn unsafeFunctionOf(const clang::Decl *d);

// Calling @p fd needs unsafe code: it is itself an unsafe function (RELOCO_UNSAFE on a declaration of it or of its
// pattern). Being written inside one does not count: a closure or a local class's member there is safe to call, as
// a Rust closure or nested fn item inside an `unsafe fn` is.
bool unsafeToCall(const clang::FunctionDecl *fd);

// A raw pointer, or a plain struct of them (a C handle such as `{void *ptr; size_t size;}`): in an unsafe
// function's signature it carries no lifetime, as `*mut T` in Rust.
bool rawHandle(clang::QualType t);

// A pointer class that is a safe mutable reference (Rust's `&mut T`, as `value_ref<T>`): its `operator->` is safe and
// reaches a non-const object. A raw pointer class (`value_ptr`, whose deref is unsafe) is Copy, as `*mut T` is; an
// iterator (std's or a library's, as it moves) is a position; a guard (with a destructor) is moved.
bool mutableHandle(clang::QualType t);

} // namespace reloco::tidy
