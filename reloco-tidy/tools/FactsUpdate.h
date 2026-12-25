// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// `reloco-facts update`: keeps a facts file in step with its library (docs/reloco-tidy-facts.md, "Updating after an
// upgrade"). An entry that still fits is kept exactly as written; one that no longer fits is commented out with the
// reason; a declaration no entry describes is added as a draft entry, marked `// new in this update`. Only the
// blocks the file has take new entries: their headers and namespaces are the selection.

#pragma once

#include "clang/Tooling/CompilationDatabase.h"

#include <string>
#include <vector>

namespace reloco::tidy::update {

struct Options {
  std::string file;   // the facts file, absolute
  std::string output; // where to write the result; empty: the file itself
  bool all = false;   // every declaration of the blocks' headers, not only those the sources use
};

// Returns the exit status: 0 when the file was written, 1 when it could not be read, parsed or written.
int run(const Options &options, const clang::tooling::CompilationDatabase &db, const std::vector<std::string> &sources);

} // namespace reloco::tidy::update
