// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

#include "RelocoCheckBase.h"

#include <map>
#include <set>
#include <string>

// AttributedType::getAttr() exists from LLVM 20; LLVM 19 cannot expose the annotate_type payload,
// so annotation-based type matching degrades to "not annotated" there.
#if RELOCO_TIDY_LLVM_MAJOR >= 20
#define RELOCO_TYPE_ATTR(at) ((at)->getAttr())
#else
#define RELOCO_TYPE_ATTR(at) (static_cast<const clang::Attr *>(nullptr))
#endif

namespace reloco::tidy {

#define RELOCO_TIDY_CHECK(Name)                                                                                        \
  class Name : public RelocoCheck {                                                                                    \
  public:                                                                                                              \
    using RelocoCheck::RelocoCheck;                                                                                    \
    void registerMatchers(MatchFinder *finder) override;                                                               \
    void check(const MatchFinder::MatchResult &result) override;                                                       \
    bool isLanguageVersionSupported(const LangOptions &lo) const override { return lo.CPlusPlus; }                     \
  }

// Non-static members must be &/const&-qualified (or have an explicit &&
// overload) so they cannot be called on temporaries.
class RefQualifiedMemberCheck : public RelocoCheck {
public:
  RefQualifiedMemberCheck(llvm::StringRef name, clang::tidy::ClangTidyContext *ctx)
      : RelocoCheck(name, ctx), strict_(Options.get("StrictNonConst", false)) {}
  void storeOptions(clang::tidy::ClangTidyOptions::OptionMap &opts) override {
    RelocoCheck::storeOptions(opts);
    Options.store(opts, "StrictNonConst", strict_);
  }
  void registerMatchers(MatchFinder *finder) override;
  void check(const MatchFinder::MatchResult &result) override;
  bool isLanguageVersionSupported(const LangOptions &lo) const override { return lo.CPlusPlus; }

private:
  // Also require '&' on non-const members that return no alias (default: only aliasing ones are a hazard).
  bool strict_;
};
// Raw pointers only inside gsl::pointer/gsl::owner types, the unsafe tier,
// vtables, function pointers and extern "C"; everything else uses value_ptr/value_ref/span.
RELOCO_TIDY_CHECK(NoRawPointerCheck);
// A pointer marked RELOCO_STATIC_STR (const char *RELOCO_STATIC_STR) must only ever receive string literals
// or other static-lifetime strings: checks returns, arguments, initialisers and assignments.
RELOCO_TIDY_CHECK(StaticStringCheck);

// True when the pointer type carries RELOCO_STATIC_STR (looks through typedef sugar).
bool isStaticStrType(clang::QualType t, const clang::ASTContext &ctx);
// Every function (and lambda) must be noexcept.
RELOCO_TIDY_CHECK(NoexceptCheck);
// Classes are move-only unless marked RELOCO_COPYABLE (Rust's Copy): implicit copies are flagged,
// explicit copies T(x) / T y(x) / static_cast<T>(x) (Rust's .clone()) are allowed.
RELOCO_TIDY_CHECK(ImplicitCopyCheck);
// Aliasing accessors need [[clang::lifetimebound]]; handle constructors need
// lifetimebound or lifetime_capture_by on borrowed parameters; a function returning an alias of a parameter needs
// lifetimebound on that parameter.
class LifetimeAnnotationsCheck : public RelocoCheck {
public:
  using RelocoCheck::RelocoCheck;
  void registerMatchers(MatchFinder *finder) override;
  void check(const MatchFinder::MatchResult &result) override;
  bool isLanguageVersionSupported(const LangOptions &lo) const override { return lo.CPlusPlus; }

private:
  void checkReturnedParameters(const clang::FunctionDecl *fd, const MatchFinder::MatchResult &result);
};
// Classes that hold borrowed storage must be gsl::pointer, owners gsl::owner.
RELOCO_TIDY_CHECK(PointerAnnotationCheck);
// std:: facilities that have a reloco/microfmt/structo equivalent are banned.
RELOCO_TIDY_CHECK(BannedStdTypeCheck);
// throw/try/catch, new/delete, const_cast, reinterpret_cast, C-style casts, C string/memory functions.
RELOCO_TIDY_CHECK(BannedConstructCheck);

// Best-effort Rust-style borrow checking inside one function: a live borrow of a place excludes
// conflicting access to it (shared borrows exclude mutation, mutable borrows exclude every use).
class BorrowCheck : public RelocoCheck {
public:
  using RelocoCheck::RelocoCheck;
  void registerMatchers(MatchFinder *finder) override;
  void check(const MatchFinder::MatchResult &result) override;
  bool isLanguageVersionSupported(const LangOptions &lo) const override { return lo.CPlusPlus; }
  bool honorsUnsafeBufferUsage() const override { return true; }
};

// A call may not receive overlapping places when one argument is a mutable reference/pointer/this
// (Rust's "cannot borrow as mutable more than once"): f(x, x), x.m(x.field), f(&x, x).
class AliasedArgumentsCheck : public RelocoCheck {
public:
  using RelocoCheck::RelocoCheck;
  void registerMatchers(MatchFinder *finder) override;
  void check(const MatchFinder::MatchResult &result) override;
  bool isLanguageVersionSupported(const LangOptions &lo) const override { return lo.CPlusPlus; }
  bool honorsUnsafeBufferUsage() const override { return true; }
};

// Rust-style named lifetimes: RELOCO_LT(a) on parameters, RELOCO_LT_RETURN(a) on the function and RELOCO_LT_THIS(a) on
// the receiver. Validates declarations, 'return' statements and 'static requirements at call sites.
class LifetimeNamesCheck : public RelocoCheck {
public:
  using RelocoCheck::RelocoCheck;
  void registerMatchers(MatchFinder *finder) override;
  void check(const MatchFinder::MatchResult &result) override;
  bool isLanguageVersionSupported(const LangOptions &lo) const override { return lo.CPlusPlus; }
  bool honorsUnsafeBufferUsage() const override { return true; }
};

// Storing a pointer/view into a local through a pointer or reference parameter ('*out = &x;',
// 'out->p = buf;') leaves the caller with a dangling pointer once the function returns.
class EscapingLocalCheck : public RelocoCheck {
public:
  using RelocoCheck::RelocoCheck;
  void registerMatchers(MatchFinder *finder) override;
  void check(const MatchFinder::MatchResult &result) override;
  bool isLanguageVersionSupported(const LangOptions &lo) const override { return lo.CPlusPlus; }
  bool honorsUnsafeBufferUsage() const override { return true; }
};

// Rust's Iterator rule: an item next() hands out may not borrow storage the iterator owns (a buffer, a held inner
// range), directly or through a member iterator/pointer set to point into it: the next call overwrites or destroys it.
class LendingIteratorCheck : public RelocoCheck {
public:
  using RelocoCheck::RelocoCheck;
  void registerMatchers(MatchFinder *finder) override;
  void check(const MatchFinder::MatchResult &result) override;
  bool isLanguageVersionSupported(const LangOptions &lo) const override { return lo.CPlusPlus; }

private:
  std::set<unsigned> reported_;
};

// Member initialisation/destruction order and self-referential objects: a member may not use a member declared
// after it (not yet constructed, destroyed first), and a pointer/view into a sibling member makes the class
// unsafe to copy or move.
class MemberOrderCheck : public RelocoCheck {
public:
  using RelocoCheck::RelocoCheck;
  void registerMatchers(MatchFinder *finder) override;
  void check(const MatchFinder::MatchResult &result) override;
  bool isLanguageVersionSupported(const LangOptions &lo) const override { return lo.CPlusPlus; }
  bool honorsUnsafeBufferUsage() const override { return true; }
};

// Parameters marked RELOCO_OUT must be written on every path that returns, and not read before.
RELOCO_TIDY_CHECK(OutParamCheck);
// Locals must be initialised at declaration (no indeterminate scalars/arrays/trivial aggregates).
RELOCO_TIDY_CHECK(UninitLocalCheck);

// Raw C arrays (variables, members) are banned in favour of reloco::span/array/inline_vector.
RELOCO_TIDY_CHECK(NoCArrayCheck);

// Use of a local/parameter after std::move(x) without reassigning it (Rust's "borrow of moved value").
class UseAfterMoveCheck : public RelocoCheck {
public:
  using RelocoCheck::RelocoCheck;
  void registerMatchers(MatchFinder *finder) override;
  void check(const MatchFinder::MatchResult &result) override;
  bool isLanguageVersionSupported(const LangOptions &lo) const override { return lo.CPlusPlus; }

private:
  llvm::DenseSet<const FunctionDecl *> seen_;
};

// Functions that might sleep must not be called in atomic context (RAII guards, enter/leave calls, tokens, atomic
// callbacks); RELOCO_ATOMIC_ONLY functions (per-CPU data) must only be called inside it. Flow-sensitive, with
// transitive "might sleep" inference over function bodies visible in the translation unit.
class AtomicContextCheck : public RelocoCheck {
public:
  using RelocoCheck::RelocoCheck;
  void registerMatchers(MatchFinder *finder) override;
  void check(const MatchFinder::MatchResult &result) override;
  bool isLanguageVersionSupported(const LangOptions &lo) const override { return lo.CPlusPlus; }

private:
  class Analysis;
  std::set<unsigned> reported_;
  std::map<const FunctionDecl *, std::string> sleepMemo_;
  std::set<const FunctionDecl *> sleepBusy_;
};

// Pointers to, and addresses of, locks are banned: they alias a lock where lock tracking cannot follow.
RELOCO_TIDY_CHECK(LockAliasCheck);

// Every lock()/lock_shared()/write_lock() must be unlocked on all paths out of the function (try_lock resolved on
// branch edges); only lock implementations may leave a lock held.
class LockBalanceCheck : public RelocoCheck {
public:
  using RelocoCheck::RelocoCheck;
  void registerMatchers(MatchFinder *finder) override;
  void check(const MatchFinder::MatchResult &result) override;
  bool isLanguageVersionSupported(const LangOptions &lo) const override { return lo.CPlusPlus; }

private:
  class Analysis;
  std::set<unsigned> reported_;
};

// Structural modification of a container inside a range-for over it (hidden iterators invalidated).
RELOCO_TIDY_CHECK(IteratorInvalidationCheck);

// RELOCO_MUST_CONSUME values (linear resources) must be consumed on every path (Rust's explicit drop / must-use values).
RELOCO_TIDY_CHECK(LeakCheck);

// Members of a class that owns a mutex must be RELOCO_GUARDED_BY it (or RELOCO_UNGUARDED / const / atomic).
RELOCO_TIDY_CHECK(LockGuardCheck);

// Explicit integer casts must be provably lossless by value-range analysis (masks, modulo, shifts, constants).
RELOCO_TIDY_CHECK(NarrowingFlowCheck);

// Arguments to RELOCO_REQUIRE_SEND / RELOCO_REQUIRE_SYNC parameters (thread/task spawn points) must be Send / Sync.
RELOCO_TIDY_CHECK(SendSyncCheck);

// Indexing ([] and at) with a signed type whose value range may be negative.
RELOCO_TIDY_CHECK(SignedIndexCheck);

// Pointers tagged RELOCO_NS(tag) (foreign address spaces) cannot be dereferenced, mixed or cast outside a
// RELOCO_NS_TRANSLATOR function.
RELOCO_TIDY_CHECK(NsPointerCheck);

// RELOCO_EARLY_STATIC types need constexpr construction and trivial destruction, and their static objects must be
// constant-initialised (bare-metal startup, before the C++ runtime runs).
RELOCO_TIDY_CHECK(EarlyStaticCheck);

// Implicit narrowing / sign-changing / lossy float conversions need an explicit cast.
RELOCO_TIDY_CHECK(ImplicitConversionCheck);
// Single-argument constructors and conversion operators must be explicit.
RELOCO_TIDY_CHECK(ExplicitConversionCheck);
// Functions returning expected/result/error/optional/status types must be [[nodiscard]].
RELOCO_TIDY_CHECK(MustUseResultCheck);
// A discarded call result of such a type is an error.
RELOCO_TIDY_CHECK(UnusedResultCheck);
// Locals that are never mutated must be const.
RELOCO_TIDY_CHECK(ConstLocalCheck);
// A local must not shadow another local or parameter.
RELOCO_TIDY_CHECK(NoShadowCheck);
// Enum switches are exhaustive and have no default.
RELOCO_TIDY_CHECK(EnumSwitchCheck);
// goto, setjmp/longjmp, unions, volatile.
RELOCO_TIDY_CHECK(BannedLowLevelCheck);
// Mutable namespace-scope/static variables.
RELOCO_TIDY_CHECK(MutableGlobalCheck);
// Virtual calls on `this` from constructors and destructors dispatch statically to the class being built.
RELOCO_TIDY_CHECK(VirtualCallInCtorCheck);
// Copy/move-constructing a polymorphic base from a derived object slices it.
RELOCO_TIDY_CHECK(SlicingCheck);
// A lambda stored in an owning callable wrapper (reloco::function, reloco::inplace_function, std::function) may not
// reset, reassign or move that same wrapper: that destroys the running callable and its captures mid-call.
class DoubleOwnerCheck : public RelocoCheck {
public:
  DoubleOwnerCheck(llvm::StringRef name, clang::tidy::ClangTidyContext *ctx);
  void storeOptions(clang::tidy::ClangTidyOptions::OptionMap &opts) override;
  void registerMatchers(MatchFinder *finder) override;
  void check(const MatchFinder::MatchResult &result) override;
  bool isLanguageVersionSupported(const LangOptions &lo) const override { return lo.CPlusPlus; }

private:
  [[nodiscard]] bool isOwner(QualType t) const;
  [[nodiscard]] const Expr *stillOwnedBy(const Expr *e) const;
  void report(const Expr *arg, const Expr *source, const Expr *newOwner, const SourceManager &sm);

  // Semicolon-separated qualified names of owning pointer class templates, and of free functions that adopt a pointer.
  std::string ownersOpt_;
  std::string adoptersOpt_;
  std::vector<std::string> owners_;
  std::vector<std::string> adopters_;
  std::set<unsigned> reported_;
};

class SelfResetCallableCheck : public RelocoCheck {
public:
  SelfResetCallableCheck(llvm::StringRef name, clang::tidy::ClangTidyContext *ctx);
  void storeOptions(clang::tidy::ClangTidyOptions::OptionMap &opts) override;
  void registerMatchers(MatchFinder *finder) override;
  void check(const MatchFinder::MatchResult &result) override;
  bool isLanguageVersionSupported(const LangOptions &lo) const override { return lo.CPlusPlus; }

private:
  // Semicolon-separated qualified names of the wrapper class templates.
  std::string wrappersOpt_;
  std::vector<std::string> wrappers_;
  std::set<unsigned> reported_;
};
// Pointers, integers and floats used as conditions must be compared explicitly.
RELOCO_TIDY_CHECK(ImplicitBoolCheck);
// Lambdas must list their captures; `[=]` and `[&]` are banned.
RELOCO_TIDY_CHECK(LambdaDefaultCaptureCheck);
// std::move of a const non-trivial object silently copies.
RELOCO_TIDY_CHECK(MoveConstCheck);
// Virtual functions must not have default arguments (bound statically).
RELOCO_TIDY_CHECK(VirtualDefaultArgumentCheck);
// `mutable` members (interior mutability) must be atomics, locks or reloco cells, or be RELOCO_GUARDED_BY a lock.
RELOCO_TIDY_CHECK(MutableMemberCheck);
// operator[], unary operator* and operator-> must be RELOCO_CHECKED, and only checked ones may be used.
RELOCO_TIDY_CHECK(CheckedOperatorCheck);
// Inside RELOCO_SAFE_MATH code, raw integer arithmetic is rejected.
RELOCO_TIDY_CHECK(SafeMathCheck);
// Every field has a default member initializer.
RELOCO_TIDY_CHECK(MemberInitCheck);
// Declaring any special member means declaring all five.
RELOCO_TIDY_CHECK(RuleOfFiveCheck);

// Calls to unsafe-tier functions (unsafe_*, [[unsafe_buffer_usage]]) are only allowed from the unsafe tier
// or inside unsafe regions (including Clang's unsafe_buffer_usage blocks).
class UnsafeCallScopeCheck : public RelocoCheck {
public:
  using RelocoCheck::RelocoCheck;
  void registerMatchers(MatchFinder *finder) override;
  void check(const MatchFinder::MatchResult &result) override;
  bool isLanguageVersionSupported(const LangOptions &lo) const override { return lo.CPlusPlus; }
  bool honorsUnsafeBufferUsage() const override { return true; }
};

#undef RELOCO_TIDY_CHECK

} // namespace reloco::tidy
