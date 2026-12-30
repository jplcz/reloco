// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "AnnotationCheck.h"
#include "AtomicContextCheck.h"
#include "BorrowCheck.h"
#include "FactDb.h"
#include "FactsCheck.h"
#include "IndexCheck.h"
#include "SendSyncCheck.h"
#include "StaticString.h"
#include "SurpriseCheck.h"
#include "UninitCheck.h"
#include "UnsafeCheck.h"

#include "clang-tidy/ClangTidyModule.h"
#if __has_include("clang-tidy/ClangTidyModuleRegistry.h")
#include "clang-tidy/ClangTidyModuleRegistry.h"
#endif

namespace reloco::tidy {
namespace {

// Every check reads the facts files (FactDb), whichever of them a run enables: each one names them to the shared
// database as it is created, for the translation unit it is created for.
template <typename Check> void add(clang::tidy::ClangTidyCheckFactories &f, llvm::StringRef name) {
  f.registerCheckFactory(name, [](llvm::StringRef n, clang::tidy::ClangTidyContext *context) {
    const clang::tidy::ClangTidyOptions::OptionMap &options = context->getOptions().CheckOptions;
    if (auto it = options.find("reloco.FactFiles"); it != options.end())
      FactDb::get().configure(it->getValue().Value);
    else
      FactDb::get().configure("");
    return std::make_unique<Check>(n, context);
  });
}

class Module : public clang::tidy::ClangTidyModule {
public:
  void addCheckFactories(clang::tidy::ClangTidyCheckFactories &f) override {
    add<AnnotationCheck>(f, "reloco-annotation");
    add<AtomicContextCheck>(f, "reloco-atomic-context");
    add<BorrowCheck>(f, "reloco-borrow");
    add<FactsCheck>(f, "reloco-facts"); // which configures it again, with its std validation switch
    add<IndexCheck>(f, "reloco-index");
    add<SendSyncCheck>(f, "reloco-send-sync");
    add<StaticStringCheck>(f, "reloco-static-string");
    add<SurpriseCheck>(f, "reloco-surprise");
    add<UninitCheck>(f, "reloco-uninit");
    add<UnsafeCheck>(f, "reloco-unsafe");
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
