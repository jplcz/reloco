// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "AnnotationCheck.h"
#include "AtomicContextCheck.h"
#include "BorrowCheck.h"
#include "FactsCheck.h"
#include "SendSyncCheck.h"
#include "StaticString.h"
#include "UninitCheck.h"
#include "UnsafeCheck.h"

#include "clang-tidy/ClangTidyModule.h"
#if __has_include("clang-tidy/ClangTidyModuleRegistry.h")
#include "clang-tidy/ClangTidyModuleRegistry.h"
#endif

namespace reloco::tidy {
namespace {

class Module : public clang::tidy::ClangTidyModule {
public:
  void addCheckFactories(clang::tidy::ClangTidyCheckFactories &f) override {
    f.registerCheck<AnnotationCheck>("reloco-annotation");
    f.registerCheck<AtomicContextCheck>("reloco-atomic-context");
    f.registerCheck<BorrowCheck>("reloco-borrow");
    f.registerCheck<FactsCheck>("reloco-facts");
    f.registerCheck<SendSyncCheck>("reloco-send-sync");
    f.registerCheck<StaticStringCheck>("reloco-static-string");
    f.registerCheck<UninitCheck>("reloco-uninit");
    f.registerCheck<UnsafeCheck>("reloco-unsafe");
  }
};

} // namespace
} // namespace reloco::tidy

namespace clang::tidy {
// NOLINTNEXTLINE: the registry needs a static registration object
static ClangTidyModuleRegistry::Add<reloco::tidy::Module> relocoModule("reloco-module",
                                                                       "Proves C++ code memory-safe by Rust's rules.");
// Referenced so the linker keeps the registration.
volatile int RelocoModuleAnchorSource = 0;
} // namespace clang::tidy
