// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// What a visible body does with its parameters, its object and its result, as the analysis derives it
// (docs/reloco-tidy-facts.md, "Contradictions"). A facts entry may be stricter than this, never laxer: `contradictions`
// reports where it is laxer, and `reloco-facts dump` writes entries no laxer than it.
#pragma once

#include "Facts.h"
#include "FactsDsl.h"

#include "clang/AST/Decl.h"

#include "llvm/ADT/STLFunctionalExtras.h"

#include <optional>
#include <string>
#include <vector>

namespace reloco::tidy {

struct BodyFacts {
  const clang::FunctionDecl *body = nullptr; // the definition the facts come from
  std::vector<bool> flows;                   // by parameter: a borrow it carries reaches the result
  bool fromObject = false;                   // the result borrows the object itself
  bool fromObjectsBorrows = false;           // the result carries what the object borrows
  std::vector<bool> kept;                    // by parameter: kept past the call (in the object, a static, elsewhere)
  std::vector<bool> keptStatic;              // by parameter: kept in a static, so for the whole program
  std::vector<bool> written;                 // by parameter: written through
  bool writesObject = false;                 // a member that changes its object
};

// The facts of the function's definition, when its body is visible and not a template's (whose code is dependent).
std::optional<BodyFacts> deriveBody(Facts &facts, const clang::FunctionDecl *fd);
// The same with the function's own facts entry set aside, in an analysis of its own.
std::optional<BodyFacts> deriveBody(const clang::FunctionDecl *fd);

// Reports what the body does that the entry says it does not: a result borrow it does not declare, a parameter kept
// for no lifetime the entry gives, a write through `&self` or through a `&T` parameter.
void contradictions(const facts::Fn &entry, const clang::FunctionDecl *fd,
                    llvm::function_ref<void(facts::Pos, const std::string &)> report);

} // namespace reloco::tidy
