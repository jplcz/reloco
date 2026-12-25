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

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

namespace reloco::tidy::dump {

struct BlockKey {
  std::string abi, ns, header;
  bool operator<(const BlockKey &o) const { return std::tie(abi, ns, header) < std::tie(o.abi, o.ns, o.header); }
};

struct Options {
  std::string header;    // a regular expression the declaring file's path matches; empty: any
  std::string ns;        // the namespace the declarations are in, nested ones included; empty: any
  bool all = false;      // every declaration selected, not only those the sources use
  std::string selection; // how the selection was given, for the draft's heading
  // `update`: the blocks of the file being updated, which limit the selection to their headers and namespaces;
  // whether an entry of it describes a declaration (0: none; 1: a class entry with a body, which takes new
  // members; 2: an entry that describes it whole); and a `// new in this update` line above each new entry.
  std::vector<BlockKey> only;
  std::function<int(const clang::Decl *)> coverage;
  bool mark = false;
};

// Whether a block of a facts file describes the declarations of a drafted block: the same language and namespace,
// and the same header, named from the same directory or from one above it.
bool sameBlock(const BlockKey &file, const BlockKey &drafted);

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
  bool kept = false;  // the visible body keeps it past the call
  bool flows = false; // the visible body returns a borrow of it
  bool onlyWritten = false; // the visible body only writes it whole: `Out<T>`
  bool nullTested = false;  // the visible body tests it for null before using it: `Option<&T>`
  bool released = false;    // the visible body frees, closes or releases it: `Owned<T>`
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
  bool body = false;    // its body is visible: the flags below are what it does
  bool fromObject = false;
  bool fromObjectsBorrows = false;
  bool member = false; // of a class
  bool returnsOwnField = false; // every `return` is the address of one of its own fields: `-> &T`
};

struct ClassDraft {
  std::string file;
  unsigned line = 0;
  std::string head; // `class small_vector<T, N>`, `type z_stream`
  std::string suggestion;
  bool existing = false;                  // `update`: the file has its entry; these are members to add to it
  std::map<std::string, FnDraft> members; // by selector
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
  // `update`: the new classes and functions of a block, as a block's items; the new members of a class the file
  // has, as its members.
  std::string itemsText(const BlockDraft &b) const;
  std::string membersText(const ClassDraft &c) const;

  const Options &options() const { return options_; }
  std::map<BlockKey, BlockDraft> &blocks() { return blocks_; }
  // Every selected free function, described or not: what pairs creation and destruction functions.
  std::map<std::string, FnDraft> &pairing() { return pairing_; }

private:
  Options options_;
  std::map<BlockKey, BlockDraft> blocks_;
  std::map<std::string, FnDraft> pairing_;
};

} // namespace reloco::tidy::dump
