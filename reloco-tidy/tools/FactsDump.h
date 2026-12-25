// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// `reloco-facts dump`: a first draft of a facts file for a library's declarations (docs/reloco-tidy-facts.md, "What a
// draft contains"). Every entry is as strict as reloco-tidy is without it: a function that trusts a raw pointer is
// `unsafe("review: ...")`, and what only a person can know (a class's kind, a pointer and its length forming a slice,
// a creation function paired with its destroying one) is a `// suggest:` comment under the entry, never the entry.

#pragma once

#include "clang/AST/ASTConsumer.h"
#include "clang/Frontend/CompilerInstance.h"

#include "llvm/Support/raw_ostream.h"

#include <map>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

namespace reloco::tidy::dump {

struct Options {
  std::string header;    // a regular expression the declaring file's path matches; empty: any
  std::string ns;        // the namespace the declarations are in, nested ones included; empty: any
  bool all = false;      // every declaration selected, not only those the sources use
  std::string selection; // how the selection was given, for the draft's heading
};

// A parameter as the draft writes it, with what the suggestions need.
struct ParamDraft {
  std::string name;
  std::string type; // the DSL type: `c_int`, `*const c_char`, `&mut element`
  bool raw = false; // a raw data pointer
  bool constPointee = false;
  std::string pointee;    // a raw pointer's pointee as a DSL type (`u8` for void)
  std::string pointeeKey; // the pointee's canonical type, to pair creation and destruction functions
  bool cString = false;   // `const char *`
  bool record = false;    // a pointer to a class or struct: a handle, unless a length follows it
  bool integer = false;
};

struct FnDraft {
  std::string file; // where it is declared, for the location comment and the order
  unsigned line = 0;
  std::string selector; // `crc32`, `"find(const char*, size_t)"`
  std::string name;     // the plain name, for the creation/destruction pairing
  std::string generics; // `<T>`
  std::string receiver; // `&self`, `&mut self`, `self`, or empty
  std::vector<ParamDraft> params;
  bool variadic = false;
  std::string result;    // empty for void
  std::string resultKey; // a returned raw pointer's pointee, canonical
  std::string resultPointee;
  bool isConst = false; // a const member, ordered before its non-const overload
};

struct ClassDraft {
  std::string file;
  unsigned line = 0;
  std::string head; // `class small_vector<T, N>`, `type z_stream`
  std::string suggestion;
  std::map<std::string, FnDraft> members; // by selector
};

struct BlockKey {
  std::string abi, ns, header;
  bool operator<(const BlockKey &o) const { return std::tie(abi, ns, header) < std::tie(o.abi, o.ns, o.header); }
};

struct BlockDraft {
  std::map<std::string, ClassDraft> classes; // by qualified name
  std::map<std::string, FnDraft> functions;  // by selector
};

class Draft {
public:
  explicit Draft(Options options) : options_(std::move(options)) {}

  // Collects what one translation unit declares and uses.
  std::unique_ptr<clang::ASTConsumer> consumer(clang::CompilerInstance &ci);

  void write(llvm::raw_ostream &os) const;

  const Options &options() const { return options_; }
  std::map<BlockKey, BlockDraft> &blocks() { return blocks_; }

private:
  Options options_;
  std::map<BlockKey, BlockDraft> blocks_;
};

} // namespace reloco::tidy::dump
