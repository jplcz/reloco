// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include "Checks.h"

#include "clang-tidy/ClangTidyModule.h"
#if __has_include("clang-tidy/ClangTidyModuleRegistry.h")
#include "clang-tidy/ClangTidyModuleRegistry.h"
#endif

namespace reloco::tidy {

namespace {

class RelocoTidyModule : public clang::tidy::ClangTidyModule {
public:
  void addCheckFactories(clang::tidy::ClangTidyCheckFactories &f) override {
    f.registerCheck<RefQualifiedMemberCheck>("reloco-ref-qualified-member");
    f.registerCheck<NoRawPointerCheck>("reloco-no-raw-pointer");
    f.registerCheck<StaticStringCheck>("reloco-static-string");
    f.registerCheck<NoCArrayCheck>("reloco-no-c-array");
    f.registerCheck<NoexceptCheck>("reloco-noexcept");
    f.registerCheck<ImplicitConversionCheck>("reloco-implicit-conversion");
    f.registerCheck<ExplicitConversionCheck>("reloco-explicit-conversion");
    f.registerCheck<MustUseResultCheck>("reloco-must-use-result");
    f.registerCheck<UnusedResultCheck>("reloco-unused-result");
    f.registerCheck<ConstLocalCheck>("reloco-const-local");
    f.registerCheck<NoShadowCheck>("reloco-no-shadow");
    f.registerCheck<EnumSwitchCheck>("reloco-enum-switch");
    f.registerCheck<BannedLowLevelCheck>("reloco-banned-low-level");
    f.registerCheck<MutableGlobalCheck>("reloco-mutable-global");
    f.registerCheck<MutableMemberCheck>("reloco-mutable-member");
    f.registerCheck<SlicingCheck>("reloco-slicing");
    f.registerCheck<SelfResetCallableCheck>("reloco-self-reset-callable");
    f.registerCheck<DoubleOwnerCheck>("reloco-double-owner");
    f.registerCheck<VirtualDefaultArgumentCheck>("reloco-virtual-default-argument");
    f.registerCheck<MoveConstCheck>("reloco-move-const");
    f.registerCheck<LambdaDefaultCaptureCheck>("reloco-lambda-default-capture");
    f.registerCheck<ImplicitBoolCheck>("reloco-implicit-bool");
    f.registerCheck<VirtualCallInCtorCheck>("reloco-virtual-call-in-ctor");
    f.registerCheck<CheckedOperatorCheck>("reloco-checked-operator");
    f.registerCheck<SafeMathCheck>("reloco-safe-math");
    f.registerCheck<MemberInitCheck>("reloco-member-init");
    f.registerCheck<RuleOfFiveCheck>("reloco-rule-of-five");
    f.registerCheck<UnsafeCallScopeCheck>("reloco-unsafe-call-scope");
    f.registerCheck<OutParamCheck>("reloco-out-param");
    f.registerCheck<UninitLocalCheck>("reloco-uninit-local");
    f.registerCheck<ImplicitCopyCheck>("reloco-implicit-copy");
    f.registerCheck<LifetimeAnnotationsCheck>("reloco-lifetime-annotations");
    f.registerCheck<PointerAnnotationCheck>("reloco-pointer-annotation");
    f.registerCheck<BannedStdTypeCheck>("reloco-banned-std-type");
    f.registerCheck<BannedConstructCheck>("reloco-banned-construct");
    f.registerCheck<BorrowCheck>("reloco-borrow-check");
    f.registerCheck<AliasedArgumentsCheck>("reloco-aliased-arguments");
    f.registerCheck<EscapingLocalCheck>("reloco-escaping-local");
    f.registerCheck<LendingIteratorCheck>("reloco-lending-iterator");
    f.registerCheck<LifetimeNamesCheck>("reloco-lifetime-names");
    f.registerCheck<MemberOrderCheck>("reloco-member-order");
    f.registerCheck<LeakCheck>("reloco-leak");
    f.registerCheck<LockAliasCheck>("reloco-lock-alias");
    f.registerCheck<LockBalanceCheck>("reloco-lock-balance");
    f.registerCheck<LockGuardCheck>("reloco-lock-guard");
    f.registerCheck<NarrowingFlowCheck>("reloco-narrowing-flow");
    f.registerCheck<SendSyncCheck>("reloco-send-sync");
    f.registerCheck<AtomicContextCheck>("reloco-atomic-context");
    f.registerCheck<SignedIndexCheck>("reloco-signed-index");
    f.registerCheck<NsPointerCheck>("reloco-ns-pointer");
    f.registerCheck<EarlyStaticCheck>("reloco-early-static");
    f.registerCheck<UseAfterMoveCheck>("reloco-use-after-move");
    f.registerCheck<IteratorInvalidationCheck>("reloco-iterator-invalidation");
  }
};

} // namespace

} // namespace reloco::tidy

// Registers the module when the plugin is loaded with `clang-tidy --load`.
static clang::tidy::ClangTidyModuleRegistry::Add<reloco::tidy::RelocoTidyModule>
    relocoTidyModule("reloco-module", "Reloco safe-coding rules.");

// Anchor so the linker keeps the registration when linked statically.
volatile int relocoTidyModuleAnchorSource = 0;
