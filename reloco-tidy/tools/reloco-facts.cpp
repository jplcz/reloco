// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// reloco-facts: works with reloco-tidy facts files (docs/reloco-tidy-facts.md).
//
//   reloco-facts parse FILE...
//       Parses each file and prints it in canonical form; a syntax error is reported as FILE:LINE:COLUMN: error:
//       MESSAGE, and the tool exits with 1.
//   reloco-facts dump [-p BUILD] (--header REGEX | --namespace NS) [--all] [-o OUT] SOURCE... [-- FLAGS]
//       Writes a first draft for the library declarations the sources use (with --all, every one selected).
//   reloco-facts update [-p BUILD] [--all] [-o OUT] FACTS.rfacts SOURCE... [-- FLAGS]
//       Keeps the entries that still fit as written, comments out those that no longer do with the reason, and adds
//       the declarations of the file's blocks that no entry describes; writes the file in place, or OUT.
//   reloco-facts check [-p BUILD] [--header-filter REGEX] FACTS.rfacts... SOURCE... [-- FLAGS]
//       Validates the facts files against each source's translation unit, as reloco-tidy's reloco-facts check
//       does, and prints each problem once; exits with 1 when there is any.
//
// The sources are compiled as compile_commands.json in BUILD says, or with the flags after `--`.

#include "BodyFacts.h"
#include "FactDb.h"
#include "FactsDsl.h"
#include "FactsDump.h"
#include "FactsUpdate.h"

#include "clang/Frontend/FrontendActions.h"
#include "clang/Tooling/CommonOptionsParser.h"
#include "clang/Tooling/Tooling.h"

#include "llvm/Support/CommandLine.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Regex.h"
#include "llvm/Support/raw_ostream.h"

#include <cstring>
#include <set>

using namespace reloco::tidy;

namespace {

llvm::cl::OptionCategory category("reloco-facts options");
llvm::cl::opt<std::string> headerOpt("header", llvm::cl::desc("dump: the headers to describe (a regular expression)"),
                                     llvm::cl::cat(category));
llvm::cl::opt<std::string> namespaceOpt("namespace", llvm::cl::desc("dump: the namespace to describe"),
                                        llvm::cl::cat(category));
llvm::cl::opt<bool> allOpt("all", llvm::cl::desc("dump: every declaration selected, used or not"),
                           llvm::cl::cat(category));
llvm::cl::opt<std::string> outOpt("o", llvm::cl::desc("dump: the file to write (default: standard output)"),
                                  llvm::cl::cat(category));
llvm::cl::opt<std::string> headerFilterOpt("header-filter",
                                           llvm::cl::desc("check: headers that are checked code, as clang-tidy's"),
                                           llvm::cl::cat(category));

int usage() {
  llvm::errs() << "usage: reloco-facts parse FILE...\n"
                  "       reloco-facts dump [-p BUILD] (--header REGEX | --namespace NS) [--all] [-o OUT] SOURCE...\n"
                  "       reloco-facts update [-p BUILD] [--all] [-o OUT] FACTS.rfacts SOURCE...\n"
                  "       reloco-facts check [-p BUILD] [--header-filter REGEX] FACTS.rfacts... SOURCE...\n";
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
    auto parsed = facts::parse((*buffer)->getBuffer());
    if (const auto *e = std::get_if<facts::Error>(&parsed)) {
      llvm::errs() << argv[i] << ":" << e->pos.line << ":" << e->pos.column << ": error: " << e->message << "\n";
      status = 1;
      continue;
    }
    facts::print(std::get<facts::File>(parsed), llvm::outs());
  }
  return status;
}

// Runs an action per source; the action factory makes each translation unit's consumer.
template <typename MakeConsumer> class Factory : public clang::tooling::FrontendActionFactory {
public:
  explicit Factory(MakeConsumer make) : make_(std::move(make)) {}
  std::unique_ptr<clang::FrontendAction> create() override { return std::make_unique<Action>(make_); }

private:
  class Action : public clang::ASTFrontendAction {
  public:
    explicit Action(MakeConsumer &make) : make_(make) {}
    std::unique_ptr<clang::ASTConsumer> CreateASTConsumer(clang::CompilerInstance &ci, llvm::StringRef) override {
      return make_(ci);
    }

  private:
    MakeConsumer &make_;
  };
  MakeConsumer make_;
};

// The options and sources after the command, as clang tools take them.
std::optional<clang::tooling::CommonOptionsParser> options(std::vector<const char *> &args) {
  int argc = static_cast<int>(args.size());
  auto parsed = clang::tooling::CommonOptionsParser::create(argc, args.data(), category, llvm::cl::OneOrMore);
  if (!parsed) {
    llvm::errs() << llvm::toString(parsed.takeError()) << "\n";
    return std::nullopt;
  }
  return std::move(*parsed);
}

int dumpCommand(std::vector<const char *> args) {
  auto op = options(args);
  if (!op)
    return 2;
  if (headerOpt.empty() && namespaceOpt.empty()) {
    llvm::errs() << "reloco-facts dump: select the declarations with --header REGEX or --namespace NS\n";
    return 2;
  }
  dump::Options o;
  o.header = headerOpt;
  o.ns = namespaceOpt;
  o.all = allOpt;
  if (!o.header.empty())
    o.selection = "the headers matching '" + o.header + "'";
  if (!o.ns.empty())
    o.selection += std::string(o.selection.empty() ? "" : ", ") + "namespace " + o.ns;
  if (std::string err; !o.header.empty() && !llvm::Regex(o.header).isValid(err)) {
    llvm::errs() << "reloco-facts dump: --header: " << err << "\n";
    return 2;
  }
  FactDb::get().configure(""); // std.rfacts only: what the class kinds and traits of the suggestions come from
  dump::Draft draft(o);
  auto make = [&](clang::CompilerInstance &ci) { return draft.consumer(ci); };
  Factory<decltype(make)> factory(make);
  clang::tooling::ClangTool tool(op->getCompilations(), op->getSourcePathList());
  const int status = tool.run(&factory);
  if (outOpt.empty()) {
    draft.write(llvm::outs());
  } else {
    std::error_code ec;
    llvm::raw_fd_ostream out(outOpt, ec, llvm::sys::fs::OF_Text);
    if (ec) {
      llvm::errs() << outOpt << ": error: " << ec.message() << "\n";
      return 1;
    }
    draft.write(out);
  }
  return status;
}

class CheckConsumer : public clang::ASTConsumer {
public:
  CheckConsumer(const llvm::Regex &filter, std::set<std::string> &problems) : filter_(filter), problems_(problems) {}
  void HandleTranslationUnit(clang::ASTContext &ctx) override {
    const clang::SourceManager &sm = ctx.getSourceManager();
    std::string main;
    if (clang::OptionalFileEntryRef f = sm.getFileEntryRefForID(sm.getMainFileID()))
      main = f->getName().str();
    FactDb::get().validate(
        ctx, [&](llvm::StringRef file) { return file == main || (!headerFilter.empty() && filter_.match(file)); },
        [&](const FactDb::Problem &p) {
          std::string line;
          llvm::raw_string_ostream os(line);
          os << p.path;
          if (p.pos.line)
            os << ":" << p.pos.line << ":" << p.pos.column;
          os << ": error: " << p.message;
          problems_.insert(line);
        },
        [&](const facts::Fn &f, const clang::FunctionDecl *fd,
            llvm::function_ref<void(facts::Pos, const std::string &)> report) { contradictions(f, fd, report); });
  }
  std::string headerFilter;

private:
  const llvm::Regex &filter_;
  std::set<std::string> &problems_;
};

// Splits the facts files (the arguments ending in .rfacts, before `--`, made absolute) from the tool's arguments.
void splitFactFiles(const std::vector<const char *> &args, std::vector<std::string> &factFiles,
                    std::vector<const char *> &rest) {
  bool flags = false;
  const char *previous = "";
  for (const char *a : args) {
    if (std::strcmp(a, "--") == 0)
      flags = true;
    // An option's value is not a facts file to read: `-o out.rfacts`.
    const bool value = std::strcmp(previous, "-o") == 0 || std::strcmp(previous, "--o") == 0;
    previous = a;
    if (!flags && !value && llvm::StringRef(a).ends_with(".rfacts")) {
      llvm::SmallString<256> p(a);
      llvm::sys::fs::make_absolute(p);
      llvm::sys::path::remove_dots(p, true);
      factFiles.push_back(p.str().str());
    } else {
      rest.push_back(a);
    }
  }
}

int updateCommand(const std::vector<const char *> &args) {
  std::vector<std::string> factFiles;
  std::vector<const char *> rest;
  splitFactFiles(args, factFiles, rest);
  if (factFiles.size() != 1) {
    llvm::errs() << "reloco-facts update: name the one facts file to update (FILE.rfacts)\n";
    return 2;
  }
  auto op = options(rest);
  if (!op)
    return 2;
  update::Options o;
  o.file = factFiles.front();
  o.output = outOpt;
  o.all = allOpt;
  return update::run(o, op->getCompilations(), op->getSourcePathList());
}

int checkCommand(std::vector<const char *> args) {
  std::vector<std::string> factFiles;
  std::vector<const char *> rest;
  splitFactFiles(args, factFiles, rest);
  if (factFiles.empty()) {
    llvm::errs() << "reloco-facts check: name the facts files to check (FILE.rfacts)\n";
    return 2;
  }
  auto op = options(rest);
  if (!op)
    return 2;
  std::string joined;
  for (const std::string &f : factFiles)
    joined += (joined.empty() ? "" : ";") + f;
  FactDb::get().configure(joined);
  const llvm::Regex filter(headerFilterOpt);
  std::set<std::string> problems;
  auto make = [&](clang::CompilerInstance &) {
    auto c = std::make_unique<CheckConsumer>(filter, problems);
    c->headerFilter = headerFilterOpt;
    return c;
  };
  Factory<decltype(make)> factory(make);
  clang::tooling::ClangTool tool(op->getCompilations(), op->getSourcePathList());
  const int status = tool.run(&factory);
  for (const std::string &p : problems)
    llvm::outs() << p << "\n";
  return status ? status : problems.empty() ? 0 : 1;
}

} // namespace

int main(int argc, char **argv) {
  if (argc < 3)
    return usage();
  // The command's own arguments, with the program name in front, as the options parser takes them.
  std::vector<const char *> args{argv[0]};
  for (int i = 2; i < argc; ++i)
    args.push_back(argv[i]);
  if (std::strcmp(argv[1], "parse") == 0)
    return parseFiles(argc, argv);
  if (std::strcmp(argv[1], "dump") == 0)
    return dumpCommand(std::move(args));
  if (std::strcmp(argv[1], "update") == 0)
    return updateCommand(args);
  if (std::strcmp(argv[1], "check") == 0)
    return checkCommand(std::move(args));
  return usage();
}
