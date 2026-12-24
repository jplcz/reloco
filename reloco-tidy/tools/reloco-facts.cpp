// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// reloco-facts: works with reloco-tidy facts files (docs/reloco-tidy-facts.md).
//
//   reloco-facts parse FILE...   parses each file and prints it in canonical form; a syntax error is reported as
//                                FILE:LINE:COLUMN: error: MESSAGE, and the tool exits with 1.
//
// `dump`, `update` and `check`, which read a project's compile_commands.json, come with the resolver.

#include "FactsDsl.h"

#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"

#include <cstring>

namespace {

int usage() {
  llvm::errs() << "usage: reloco-facts parse FILE...\n";
  return 2;
}

int parseFiles(int argc, char **argv) {
  int status = 0;
  for (int i = 2; i < argc; ++i) {
    auto buffer = llvm::MemoryBuffer::getFile(argv[i], /*IsText=*/true);
    if (!buffer) {
      llvm::errs() << argv[i] << ": error: " << buffer.getError().message() << "\n";
      status = 1;
      continue;
    }
    auto parsed = reloco::tidy::facts::parse((*buffer)->getBuffer());
    if (const auto *e = std::get_if<reloco::tidy::facts::Error>(&parsed)) {
      llvm::errs() << argv[i] << ":" << e->pos.line << ":" << e->pos.column << ": error: " << e->message << "\n";
      status = 1;
      continue;
    }
    reloco::tidy::facts::print(std::get<reloco::tidy::facts::File>(parsed), llvm::outs());
  }
  return status;
}

} // namespace

int main(int argc, char **argv) {
  if (argc < 3)
    return usage();
  if (std::strcmp(argv[1], "parse") == 0)
    return parseFiles(argc, argv);
  return usage();
}
