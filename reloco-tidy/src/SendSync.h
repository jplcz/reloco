// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Send and Sync, as Rust derives them (rules T1, T2). A value is Send when moving it to another thread is sound, and
// Sync when sharing it between threads by reference is.
//
// Derived from the type, as Rust's auto traits are from fields:
// - scalars, enums and function pointers are both;
// - a raw pointer is neither, unless its class owns what it points to (frees it, as Rust's Unique<T>): it is then
//   what the pointee is, and neither when the pointee is polymorphic (its dynamic type is unknown, as dyn Trait);
// - `T &` and `const T &` are Rust's &mut T and &T: Send when T is Send (mutable) or Sync (const), Sync when T is;
// - a class is what all its members and bases are; a `mutable` member (Rust's UnsafeCell) is Sync only when its type
//   synchronizes its own changes (atomics, mutexes, a class declared Sync);
// - a closure is what its captures are: by copy, the copy; by reference, a mutable reference when its body writes
//   the variable, a const one otherwise;
// - the standard library's classes as StdModel states them (atomics and mutexes are both, a lock guard is Sync but
//   not Send, shared_ptr<T> needs T to be both, type-erased callables are neither).
//
// Declared, as Rust's `unsafe impl Send for X` and `impl !Send for X`: a specialization of reloco::is_send or
// reloco::is_sync for the class replaces the derivation. Its base states the bounds (`: is_send<T>`,
// `: std::bool_constant<is_send_v<T> && is_sync_v<T>>`, `: std::true_type`), evaluated with this derivation; one
// that can be true is an unsafe impl (rule C16). RELOCO_NOT_SEND on a class is a negative impl.
#pragma once

#include "Facts.h"

#include "clang/AST/ASTContext.h"

#include "llvm/ADT/DenseMap.h"

#include <optional>
#include <string>

namespace reloco::tidy {

class SendSync {
public:
  explicit SendSync(Facts &facts) : facts_(facts) {}

  enum Trait { send = 0, sync = 1 };

  // The type has the trait. `why`, when the answer is no, gets the reason: the member, capture or declaration that
  // denies it.
  bool holds(Trait k, clang::QualType t, std::string *why = nullptr);

  // Writes to a `mutable` member of this type are synchronized: atomics, mutexes, classes declared Sync, and classes
  // made only of those.
  bool interior(clang::QualType t, int depth = 0);

  // A synchronization primitive of the standard or C library (an atomic, a mutex, a condition variable, a
  // semaphore), or an array of them: its non-const operations synchronize themselves, so a `mutable` one is sound.
  static bool selfSynchronizing(clang::QualType t);

private:
  using Bindings = llvm::DenseMap<const clang::Type *, clang::QualType>; // template parameter -> argument
  bool derive(Trait k, clang::QualType t, std::string *why, int depth);
  bool record(Trait k, const clang::CXXRecordDecl *rd, clang::QualType t, std::string *why, int depth);
  bool closure(Trait k, const clang::CXXRecordDecl *rd, std::string *why, int depth);
  bool field(Trait k, const clang::FieldDecl *f, std::string *why, int depth);
  std::optional<bool> stdClass(Trait k, const clang::CXXRecordDecl *rd, std::string *why, int depth);
  // A specialization of reloco::is_send / reloco::is_sync for the class: its value, when it can be evaluated.
  std::optional<bool> declared(Trait k, const clang::CXXRecordDecl *rd, clang::QualType t, std::string *why,
                               int depth);
  std::optional<bool> base(clang::QualType b, const Bindings &bind, std::string *why, int depth);
  std::optional<bool> expr(const clang::Expr *e, const Bindings &bind, std::string *why, int depth);
  bool deduce(clang::QualType written, clang::QualType actual, Bindings &bind);
  std::optional<clang::QualType> subst(clang::QualType t, const Bindings &bind);
  const clang::ClassTemplateDecl *traitTemplate(Trait k, const clang::ASTContext &ctx);

  Facts &facts_;
  llvm::DenseMap<std::pair<const clang::Type *, int>, bool> memo_;
  llvm::DenseMap<const clang::Type *, bool> interior_;
  const clang::ASTContext *ctx_ = nullptr;
  const clang::ClassTemplateDecl *traits_[2] = {nullptr, nullptr};
};

} // namespace reloco::tidy
