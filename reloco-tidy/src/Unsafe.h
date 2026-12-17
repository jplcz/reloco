// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Unsafe code: where a person, not the analyzer, vouches for soundness (Rust's `unsafe`).
//
//  * a block marked RELOCO_UNSAFE("reason"), `[[clang::annotate("reloco_unsafe", "reason")]] { ... }` (Rust:
//    `unsafe { ... }`);
//  * a function marked the same way (Rust: `unsafe fn`): its body is unsafe code, and calling it is unsafe;
//  * a region between `#pragma region reloco_unsafe_begin` and `#pragma endregion reloco_unsafe_end` (however the
//    pragma is spelled: directly, through _Pragma, or through a macro that stringizes its argument);
//  * the unsafe tier: a declaration named `unsafe_*`, inside a namespace `unsafe`, or marked
//    [[clang::unsafe_buffer_usage]], and everything nested in one.
//
// The markers are recognised by their spelling, so no header has to be read to know them. Clang's
// `#pragma clang unsafe_buffer_usage` region is not one: it silences a warning about pointer arithmetic and
// vouches for nothing else.
#pragma once

#include "clang/AST/ASTContext.h"
#include "clang/AST/Attr.h"
#include "clang/AST/Decl.h"
#include "clang/Basic/SourceManager.h"
#include "clang/Lex/PPCallbacks.h"

#include "llvm/ADT/DenseMap.h"

#include <memory>
#include <vector>

namespace reloco::tidy {

class UnsafeRegions {
public:
  // Called by the preprocessor callbacks: a region opens or closes at `loc`.
  void mark(const clang::SourceManager &sm, clang::SourceLocation loc, bool open);

  // `loc` (its expansion) lies in an unsafe region or an unsafe block.
  bool contains(const clang::SourceManager &sm, clang::SourceLocation loc) const;

  // Finds the unsafe blocks of the translation unit; once, before the first `contains`.
  void collect(clang::ASTContext &ctx);

  // Records region markers on `pp`'s pragmas into `regions`.
  static std::unique_ptr<clang::PPCallbacks> callbacks(const clang::SourceManager &sm,
                                                       std::shared_ptr<UnsafeRegions> regions);

private:
  struct Mark {
    unsigned offset;
    bool open;
  };
  struct Range {
    unsigned begin;
    unsigned end;
  };
  llvm::DenseMap<clang::FileID, std::vector<Mark>> marks_;
  llvm::DenseMap<clang::FileID, std::vector<Range>> blocks_;
  bool collected_ = false;
};

// The RELOCO_UNSAFE mark among `attrs`, or null.
const clang::AnnotateAttr *unsafeMark(llvm::ArrayRef<const clang::Attr *> attrs);
const clang::AnnotateAttr *unsafeMark(const clang::Decl *d);

// The reason a RELOCO_UNSAFE mark gives, trimmed; empty when it gives none.
llvm::StringRef unsafeReason(const clang::AnnotateAttr *a);

// The declaration or one that encloses it is in the unsafe tier.
bool inUnsafeTier(const clang::Decl *d);

} // namespace reloco::tidy
