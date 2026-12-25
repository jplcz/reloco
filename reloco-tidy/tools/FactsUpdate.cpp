// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "FactsUpdate.h"

#include "BodyFacts.h"
#include "FactDb.h"
#include "FactsDsl.h"
#include "FactsDump.h"

#include "clang/AST/ASTConsumer.h"
#include "clang/AST/ASTContext.h"
#include "clang/AST/DeclTemplate.h"
#include "clang/Frontend/CompilerInstance.h"
#include "clang/Frontend/FrontendActions.h"
#include "clang/Tooling/Tooling.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"

#include <map>
#include <set>

using namespace clang;

namespace reloco::tidy::update {

namespace {

// Where an entry is in the file's text: from its first character to just past its `;` or its body's `}`.
struct Span {
  size_t begin = 0, end = 0;
  facts::Pos pos;      // the entry's own position, as the parser gives it (and FnEntry carries)
  bool member = false; // a member of a class entry
  size_t owner = 0;    // a member's class, as an index into the spans
  std::string name;    // a class entry's qualified name
  bool body = false;   // a class entry with members
  std::vector<std::string> reasons;
};

size_t offsetOf(const std::string &text, facts::Pos p) {
  size_t off = 0;
  for (unsigned line = 1; line < p.line && off < text.size(); ++line) {
    const size_t nl = text.find('\n', off);
    off = nl == std::string::npos ? text.size() : nl + 1;
  }
  return std::min(text.size(), off + (p.column ? p.column - 1 : 0));
}

// Past the end of the entry that starts at `i`: its `;` outside brackets, or the `}` that closes its body.
size_t endOf(const std::string &t, size_t i) {
  int depth = 0;
  bool braced = false;
  for (; i < t.size(); ++i) {
    const char c = t[i];
    if (c == '/' && i + 1 < t.size() && t[i + 1] == '/') {
      i = t.find('\n', i);
      if (i == std::string::npos)
        return t.size();
    } else if (c == '/' && i + 1 < t.size() && t[i + 1] == '*') {
      i = t.find("*/", i + 2);
      if (i == std::string::npos)
        return t.size();
      ++i;
    } else if (c == '"') {
      for (++i; i < t.size() && t[i] != '"'; ++i)
        if (t[i] == '\\')
          ++i;
    } else if (c == '(' || c == '[') {
      ++depth;
    } else if (c == ')' || c == ']') {
      --depth;
    } else if (c == '{') {
      ++depth;
      braced = true;
    } else if (c == '}') {
      if (--depth == 0 && braced)
        return i + 1;
    } else if (c == ';' && depth == 0 && !braced) {
      return i + 1;
    }
  }
  return t.size();
}

size_t lineStart(const std::string &t, size_t i) {
  const size_t nl = i ? t.rfind('\n', i - 1) : std::string::npos;
  return nl == std::string::npos ? 0 : nl + 1;
}

size_t lineEnd(const std::string &t, size_t i) {
  const size_t nl = t.find('\n', i);
  return nl == std::string::npos ? t.size() : nl + 1;
}

// The file, parsed, with where each entry and block is.
struct Layout {
  std::string text;
  facts::File tree;
  std::vector<Span> spans;
  struct BlockSpan {
    dump::BlockKey key;
    size_t close = 0; // where the line with the block's closing `}` starts
  };
  std::vector<BlockSpan> blocks;
  std::set<std::string> cTypes; // the C types the file names

  bool build() {
    for (const facts::TopItem &item : tree.items) {
      const auto *b = std::get_if<facts::Block>(&item);
      if (!b)
        continue;
      const size_t bb = offsetOf(text, b->pos);
      blocks.push_back({{b->abi, b->ns, b->header}, lineStart(text, endOf(text, bb) - 1)});
      for (const facts::Item &i : b->items) {
        if (const auto *c = std::get_if<facts::Class>(&i)) {
          Span s;
          s.pos = c->pos;
          s.begin = offsetOf(text, c->pos);
          s.end = endOf(text, s.begin);
          s.name = c->cType || b->ns.empty() ? c->name.text : b->ns + "::" + c->name.text;
          s.body = c->members.has_value();
          if (c->cType)
            cTypes.insert(c->name.text);
          const size_t owner = spans.size();
          spans.push_back(s);
          if (c->members)
            for (const facts::Member &m : *c->members)
              if (const auto *f = std::get_if<facts::Fn>(&m)) {
                Span ms;
                ms.pos = f->pos;
                ms.begin = offsetOf(text, f->pos);
                ms.end = endOf(text, ms.begin);
                ms.member = true;
                ms.owner = owner;
                spans.push_back(ms);
              }
        } else if (const auto *f = std::get_if<facts::Fn>(&i)) {
          Span s;
          s.pos = f->pos;
          s.begin = offsetOf(text, f->pos);
          s.end = endOf(text, s.begin);
          spans.push_back(s);
        }
      }
    }
    return true;
  }

  // The innermost entry a position is in, or null.
  Span *at(facts::Pos p) {
    const size_t off = offsetOf(text, p);
    Span *best = nullptr;
    for (Span &s : spans)
      if (s.begin <= off && off < s.end && (!best || s.begin >= best->begin))
        best = &s;
    return best;
  }

  // Whether the entry at this position is being commented out: its own problems, or its class's.
  bool doomed(facts::Pos p) const {
    for (const Span &s : spans)
      if (s.pos.line == p.line && s.pos.column == p.column)
        return !s.reasons.empty() || (s.member && !spans[s.owner].reasons.empty());
    return false;
  }
  const Span *classNamed(const std::string &q) const {
    for (const Span &s : spans)
      if (!s.member && !s.name.empty() && s.name == q && s.reasons.empty())
        return &s;
    return nullptr;
  }
};

class Consumer : public ASTConsumer {
public:
  Consumer(Layout &layout, const std::string &path, std::vector<std::string> &unplaced,
           std::unique_ptr<ASTConsumer> draft, std::map<const Decl *, std::vector<std::string>> &typedefs)
      : layout_(layout), path_(path), unplaced_(unplaced), draft_(std::move(draft)), typedefs_(typedefs) {}

  void HandleTranslationUnit(ASTContext &ctx) override {
    const SourceManager &sm = ctx.getSourceManager();
    std::string main;
    if (OptionalFileEntryRef f = sm.getFileEntryRefForID(sm.getMainFileID()))
      main = f->getName().str();
    FactDb::get().validate(
        ctx, [&](llvm::StringRef file) { return file == main; },
        [&](const FactDb::Problem &p) {
          // A contradiction is the reviewer's to settle: reported, the entry left as written.
          Span *s = p.path == path_ && p.pos.line && !p.contradiction ? layout_.at(p.pos) : nullptr;
          if (s && !llvm::is_contained(s->reasons, p.message))
            s->reasons.push_back(p.message);
          else if (!s)
            unplaced_.push_back(
                p.path + (p.pos.line ? ":" + std::to_string(p.pos.line) + ":" + std::to_string(p.pos.column) : "") +
                ": warning: " + p.message + " (not changed)");
        },
        [&](const facts::Fn &f, const clang::FunctionDecl *fd,
            llvm::function_ref<void(facts::Pos, const std::string &)> report) { contradictions(f, fd, report); });
    typedefs_.clear();
    collectTypedefs(ctx.getTranslationUnitDecl());
    draft_->HandleTranslationUnit(ctx);
  }

private:
  // The typedef names of C structs (`typedef struct z_stream_s z_stream;`): a file may name the struct by either.
  void collectTypedefs(const DeclContext *dc) {
    for (const Decl *d : dc->decls()) {
      if (llvm::isa<LinkageSpecDecl>(d) || llvm::isa<NamespaceDecl>(d)) {
        collectTypedefs(llvm::cast<DeclContext>(d));
      } else if (const auto *td = llvm::dyn_cast<TypedefNameDecl>(d)) {
        if (const RecordDecl *rd = td->getUnderlyingType()->getAsRecordDecl())
          typedefs_[rd->getCanonicalDecl()].push_back(td->getName().str());
      }
    }
  }

  Layout &layout_;
  const std::string &path_;
  std::vector<std::string> &unplaced_;
  std::unique_ptr<ASTConsumer> draft_;
  std::map<const Decl *, std::vector<std::string>> &typedefs_;
};

template <typename MakeConsumer> class Factory : public tooling::FrontendActionFactory {
public:
  explicit Factory(MakeConsumer make) : make_(std::move(make)) {}
  std::unique_ptr<FrontendAction> create() override { return std::make_unique<Action>(make_); }

private:
  class Action : public ASTFrontendAction {
  public:
    explicit Action(MakeConsumer &make) : make_(make) {}
    std::unique_ptr<ASTConsumer> CreateASTConsumer(CompilerInstance &ci, llvm::StringRef) override { return make_(ci); }

  private:
    MakeConsumer &make_;
  };
  MakeConsumer make_;
};

// Comments an entry out, each of its lines behind `// ` at the entry's indentation, under a line saying why.
std::string commentedOut(const std::string &text, const std::vector<std::string> &reasons) {
  const size_t indent = text.find_first_not_of(' ');
  const std::string pad(indent == std::string::npos ? 0 : indent, ' ');
  std::string out = pad + "// reloco-facts update: no longer fits: " + llvm::join(reasons, "; ") + "\n";
  llvm::SmallVector<llvm::StringRef, 16> lines;
  llvm::StringRef(text).split(lines, '\n');
  for (size_t i = 0; i < lines.size(); ++i) {
    if (i + 1 == lines.size() && lines[i].empty())
      break;
    const llvm::StringRef l = lines[i];
    out += l.starts_with(pad) ? pad + "// " + l.drop_front(pad.size()).str() : "// " + l.str();
    out += "\n";
  }
  return out;
}

} // namespace

int run(const Options &options, const tooling::CompilationDatabase &db, const std::vector<std::string> &sources) {
  auto buffer = llvm::MemoryBuffer::getFile(options.file, /*IsText=*/true);
  if (!buffer) {
    llvm::errs() << options.file << ": error: " << buffer.getError().message() << "\n";
    return 1;
  }
  Layout layout;
  layout.text = (*buffer)->getBuffer().str();
  auto parsed = facts::parse(layout.text);
  if (const auto *e = std::get_if<facts::Error>(&parsed)) {
    llvm::errs() << options.file << ":" << e->pos.line << ":" << e->pos.column << ": error: " << e->message << "\n";
    return 1;
  }
  layout.tree = std::move(std::get<facts::File>(parsed));
  layout.build();

  FactDb::get().configure(options.file);
  std::map<const Decl *, std::vector<std::string>> typedefs;
  dump::Options dopts;
  dopts.all = options.all;
  dopts.mark = true;
  for (const Layout::BlockSpan &b : layout.blocks)
    if (!b.key.header.empty())
      dopts.only.push_back(b.key);
  if (dopts.only.empty())
    dopts.only.push_back({"none", "", "\n"}); // a file without `in` clauses takes no new entries
  // Whether an entry of the file, other than those being commented out, describes the declaration.
  dopts.coverage = [&](const Decl *d) -> int {
    if (const auto *fd = llvm::dyn_cast<FunctionDecl>(d)) {
      for (const FnEntry &e : FactDb::get().rulesOf(fd))
        if (e.from == FnEntry::From::declared && e.file && e.file->path == options.file && !layout.doomed(e.entry->pos))
          return 2;
      return 0;
    }
    if (const auto *td = llvm::dyn_cast<TypedefNameDecl>(d))
      return layout.cTypes.count(td->getName().str()) ? 2 : 0;
    if (const auto *rd = llvm::dyn_cast<RecordDecl>(d)) {
      if (!llvm::isa<CXXRecordDecl>(rd) || rd->getLexicalDeclContext()->isExternCContext() ||
          rd->getDeclContext()->isExternCContext()) {
        if (layout.cTypes.count(rd->getName().str()))
          return 2;
        for (const std::string &n : typedefs[rd->getCanonicalDecl()])
          if (layout.cTypes.count(n))
            return 2;
        return 0;
      }
      const Span *s = layout.classNamed(FactDb::qualifiedName(rd));
      return !s ? 0 : s->body ? 1 : 2;
    }
    return 0;
  };
  dump::Draft draft(dopts);
  std::vector<std::string> unplaced;
  auto make = [&](CompilerInstance &ci) {
    return std::make_unique<Consumer>(layout, options.file, unplaced, draft.consumer(ci), typedefs);
  };
  Factory<decltype(make)> factory(make);
  tooling::ClangTool tool(db, sources);
  if (const int status = tool.run(&factory))
    return status;

  // The edits, applied from the end of the file back so that earlier offsets stay put.
  struct Edit {
    size_t begin, end;
    std::string text;
  };
  std::vector<Edit> edits;
  size_t gone = 0, added = 0;
  for (const Span &s : layout.spans) {
    if (s.reasons.empty() || (s.member && !layout.spans[s.owner].reasons.empty()))
      continue; // fits, or goes with its class
    const size_t b = lineStart(layout.text, s.begin), e = lineEnd(layout.text, s.end - 1);
    edits.push_back({b, e, commentedOut(layout.text.substr(b, e - b), s.reasons)});
    ++gone;
  }
  for (auto &[key, block] : draft.blocks()) {
    const Layout::BlockSpan *target = nullptr;
    for (const Layout::BlockSpan &b : layout.blocks)
      if (dump::sameBlock(b.key, key))
        target = &b;
    if (!target)
      continue;
    for (auto &[name, c] : block.classes) {
      if (!c.existing || c.members.empty())
        continue;
      if (const Span *s = layout.classNamed(name)) {
        edits.push_back({lineStart(layout.text, s->end - 1), lineStart(layout.text, s->end - 1), draft.membersText(c)});
        added += c.members.size();
      }
    }
    const std::string items = draft.itemsText(block);
    if (!items.empty()) {
      edits.push_back({target->close, target->close, "\n" + items});
      added +=
          llvm::count_if(block.classes, [](const auto &kv) { return !kv.second.existing; }) + block.functions.size();
    }
  }
  std::stable_sort(edits.begin(), edits.end(), [](const Edit &a, const Edit &b) { return a.begin > b.begin; });
  std::string out = layout.text;
  for (const Edit &e : edits)
    out.replace(e.begin, e.end - e.begin, e.text);

  const std::string target = options.output.empty() ? options.file : options.output;
  std::error_code ec;
  llvm::raw_fd_ostream os(target, ec, llvm::sys::fs::OF_Text);
  if (ec) {
    llvm::errs() << target << ": error: " << ec.message() << "\n";
    return 1;
  }
  os << out;
  for (const std::string &u : std::set<std::string>(unplaced.begin(), unplaced.end()))
    llvm::errs() << u << "\n";
  const size_t kept = llvm::count_if(layout.spans, [&](const Span &s) { return !layout.doomed(s.pos); });
  llvm::errs() << target << ": " << kept << " entries kept, " << gone << " commented out, " << added << " added\n";
  return 0;
}

} // namespace reloco::tidy::update
