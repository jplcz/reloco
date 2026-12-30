// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "FactDb.h"

#include "clang/AST/DeclTemplate.h"
#include "clang/Basic/SourceManager.h"

#include "clang/AST/Attr.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"

using namespace clang;

namespace {
#include "StdFacts.inc" // stdFactsPath, stdFactsText: facts/std.rfacts, built in
} // namespace

namespace reloco::tidy {
namespace {

constexpr int maxUseDepth = 16;

// The kinds and traits the language knows (docs/reloco-tidy-facts.md, "Class kinds").
bool builtinKind(llvm::StringRef n) {
  return llvm::is_contained({"owner", "shared", "view", "writer", "erased", "guard", "pinned", "plain"}, n);
}
bool builtinTrait(llvm::StringRef n) {
  return llvm::is_contained({"Send", "Sync", "sync_primitive", "stays_on_thread", "drop_uses", "inline_values"}, n);
}
bool knownPredicate(llvm::StringRef n) {
  return llvm::is_contained({"const", "non_const", "static", "ctor", "dtor", "member", "operator", "returns", "takes",
                             "element", "position", "count", "allocator", "same_family", "forwarding", "named"},
                            n);
}
bool primitive(llvm::StringRef n) {
  return llvm::is_contained({"u8",         "u16",         "u32",      "u64",   "u128",   "i8",     "i16",
                             "i32",        "i64",         "i128",     "usize", "isize",  "c_char", "c_schar",
                             "c_uchar",    "c_short",     "c_ushort", "c_int", "c_uint", "c_long", "c_ulong",
                             "c_longlong", "c_ulonglong", "bool",     "f32",   "f64",    "char",   "int"},
                            n);
}

// Where an overload pattern's parameter list starts: the first `(`, after `operator()` itself.
size_t patternStart(llvm::StringRef text) {
  const size_t from = text.starts_with("operator()") ? llvm::StringRef("operator()").size() : 0;
  return text.find('(', from);
}

// The name part of a selector name: `find` of `"find(const char*, size_t)"`, `operator()` of `"operator()(int)"`.
llvm::StringRef baseName(llvm::StringRef text) {
  const size_t paren = patternStart(text);
  return paren == llvm::StringRef::npos ? text : text.take_front(paren).rtrim();
}

std::string squeeze(llvm::StringRef s) {
  std::string out;
  for (char c : s)
    if (!llvm::isSpace(c))
      out += c;
  return out;
}

// The parameter types of an overload pattern, `"find(const char*, size_t)"`, squeezed; nullopt without parentheses.
// An overload pattern may end in `const`: `"first_child() const"` names only the const overload.
llvm::StringRef withoutConst(llvm::StringRef text) {
  llvm::StringRef t = text.rtrim();
  if (t.consume_back("const") && t.rtrim().ends_with(")"))
    return t.rtrim();
  return text;
}
bool patternConst(llvm::StringRef text) { return withoutConst(text).size() != text.size(); }

std::optional<std::vector<std::string>> patternParams(llvm::StringRef text) {
  text = withoutConst(text);
  const size_t open = patternStart(text);
  if (open == llvm::StringRef::npos || !text.ends_with(")"))
    return std::nullopt;
  const llvm::StringRef inner = text.slice(open + 1, text.size() - 1);
  std::vector<std::string> out;
  int depth = 0;
  size_t start = 0;
  for (size_t i = 0; i <= inner.size(); ++i) {
    const char c = i < inner.size() ? inner[i] : ',';
    if (c == '<' || c == '(')
      ++depth;
    else if (c == '>' || c == ')')
      --depth;
    else if (c == ',' && depth == 0) {
      const std::string piece = squeeze(inner.slice(start, i));
      if (!piece.empty() || i < inner.size())
        out.push_back(piece);
      start = i + 1;
    }
  }
  return out;
}

// A squeezed type without its scope qualifiers: `std::vector<std::byte>` is `vector<byte>`.
std::string unscope(llvm::StringRef text) {
  std::string out;
  size_t word = 0; // where the identifier being copied starts in out
  for (size_t i = 0; i < text.size(); ++i) {
    if (text[i] == ':' && i + 1 < text.size() && text[i + 1] == ':') {
      out.resize(word); // drop the qualifier just copied
      ++i;
      continue;
    }
    if (!llvm::isAlnum(text[i]) && text[i] != '_')
      word = out.size() + 1;
    out += text[i];
  }
  return out;
}

// A type as an overload pattern may write it: as declared (`std::size_t`), or without scopes (`size_t`).
std::string typeText(QualType t, const ASTContext &ctx, bool unscoped) {
  PrintingPolicy pp(ctx.getLangOpts());
  pp.SuppressTagKeyword = true;
  const std::string text = squeeze(t.getAsString(pp));
  return unscoped ? unscope(text) : text;
}

// Whether the declaration's parameters match an overload pattern (`_` any one type, `..` any rest).
bool matchesPattern(const FunctionDecl *fd, const std::vector<std::string> &pattern, bool constOnly) {
  if (constOnly) {
    const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd);
    if (!md || !md->isConst())
      return false;
  }
  const ASTContext &ctx = fd->getASTContext();
  const unsigned n = fd->getNumParams();
  for (unsigned i = 0; i < pattern.size(); ++i) {
    if (pattern[i] == "..")
      return true;
    if (i >= n)
      return false;
    if (pattern[i] == "_")
      continue;
    const QualType t = fd->getParamDecl(i)->getOriginalType();
    if (pattern[i] != typeText(t, ctx, false) && unscope(pattern[i]) != typeText(t, ctx, true) &&
        pattern[i] != typeText(t.getCanonicalType(), ctx, false))
      return false;
  }
  return pattern.size() == n;
}

} // namespace

std::string FactDb::patternText(const FunctionDecl *fd, llvm::StringRef name) {
  const ASTContext &ctx = fd->getASTContext();
  PrintingPolicy pp(ctx.getLangOpts());
  pp.SuppressTagKeyword = true;
  std::string out = name.str() + "("; // spaced for reading: the resolver compares patterns squeezed
  for (unsigned i = 0; i < fd->getNumParams(); ++i)
    out += (i ? ", " : "") + fd->getParamDecl(i)->getOriginalType().getAsString(pp);
  if (fd->isVariadic())
    out += fd->getNumParams() ? ", .." : "..";
  out += ")";
  if (const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd); md && md->isConst())
    out += " const";
  return out;
}

namespace {

// What a member is called in facts files: `operator*`, `~T` for a destructor, the class name for a constructor. (A
// class template's pattern names its constructors with the injected type, `span<_Type, _Extent>`.)
std::string memberName(const FunctionDecl *fd) {
  if (const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd); md && md->getParent()->getIdentifier()) {
    if (llvm::isa<CXXConstructorDecl>(md))
      return md->getParent()->getName().str();
    if (llvm::isa<CXXDestructorDecl>(md))
      return "~" + md->getParent()->getName().str();
  }
  return fd->getNameAsString();
}

// `..` or `args: ..`: any further parameters.
bool isRest(const facts::Param &p) {
  return p.kind == facts::Param::Kind::rest ||
         (p.kind == facts::Param::Kind::named && p.type && p.type->kind == facts::Type::Kind::rest);
}
bool hasRest(const facts::Fn &f) { return f.params && llvm::any_of(*f.params, isRest); }
bool hasSelf(const facts::Fn &f) {
  return f.params && !f.params->empty() && f.params->front().kind != facts::Param::Kind::named &&
         f.params->front().kind != facts::Param::Kind::rest;
}
// The entry's parameters other than self and the rest (`..`, `args: ..`).
std::vector<const facts::Param *> plainParams(const facts::Fn &f) {
  std::vector<const facts::Param *> out;
  if (f.params)
    for (const facts::Param &p : *f.params)
      if (p.kind == facts::Param::Kind::named && !isRest(p))
        out.push_back(&p);
  return out;
}

// A `named(result, dest)` parameter: it selects the C++ parameter by the name the library gives it.
bool namedSelector(const facts::Param &p) {
  return p.kind == facts::Param::Kind::named && p.type && p.type->kind == facts::Type::Kind::path &&
         p.type->path == "named" && p.type->call;
}

// The name of a function's parameter `k`, from whichever declaration gives one (a library's forward declarations
// often leave them unnamed), lowercased; empty without one.
std::string paramName(const FunctionDecl *fd, unsigned k) {
  const FunctionDecl *pattern = fd->getTemplateInstantiationPattern() ? fd->getTemplateInstantiationPattern() : fd;
  for (const FunctionDecl *r : pattern->redecls())
    if (k < r->getNumParams() && r->getParamDecl(k)->getIdentifier())
      return r->getParamDecl(k)->getName().lower();
  return {};
}

bool nameSelects(const facts::Param &p, const FunctionDecl *fd, unsigned k) {
  const std::string n = paramName(fd, k);
  return !n.empty() && llvm::any_of(*p.type->call, [&](const facts::Name &m) {
    return n.find(llvm::StringRef(m.text).lower()) != std::string::npos;
  });
}

// The entry parameter C++ parameter `i` of `fd` corresponds to, or null (no such parameter). A `named(...)`
// parameter takes the C++ parameters its names select; when no declaration names any of them, it takes every
// parameter, as nothing tells which is which. Otherwise parameters correspond in order, and a rest takes all from
// its position on.
const facts::Param *entryParam(const facts::Fn &f, const FunctionDecl *fd, unsigned i) {
  if (!f.params)
    return nullptr;
  const facts::Param *named = nullptr;
  const facts::Param *rest = nullptr;
  for (const facts::Param &p : *f.params) {
    if (namedSelector(p) && !named)
      named = &p;
    else if (isRest(p) && !rest)
      rest = &p;
  }
  if (named) {
    bool any = false;
    for (unsigned k = 0; k < fd->getNumParams() && !any; ++k)
      any = nameSelects(*named, fd, k);
    if (!any || nameSelects(*named, fd, i))
      return named;
    return rest;
  }
  unsigned k = 0;
  for (const facts::Param &p : *f.params) {
    if (p.kind != facts::Param::Kind::named && p.kind != facts::Param::Kind::rest)
      continue; // self
    if (isRest(p))
      return &p;
    if (k++ == i)
      return &p;
  }
  return nullptr;
}

// Whether an explicit entry's parameter list selects the declaration: same count (at least, with `..`).
bool arityFits(const facts::Fn &f, const FunctionDecl *fd) {
  if (!f.params)
    return true;
  const size_t n = plainParams(f).size();
  return hasRest(f) ? fd->getNumParams() >= n : fd->getNumParams() == n;
}

} // namespace

// Matching of entries to declarations, with access to the database's indexes.
class FactMatcher {
public:
  explicit FactMatcher(FactDb &db) : db_(db) {}

  // Whether a selector picks the member function `fd`. A bare name may name a set.
  bool selects(const facts::Selector &s, const FunctionDecl *fd) const {
    const std::string name = memberName(fd);
    switch (s.kind) {
    case facts::Selector::Kind::name:
      return nameSelects(s.names.front(), fd, name);
    case facts::Selector::Kind::names:
      return llvm::any_of(s.names, [&](const facts::Name &n) { return nameSelects(n, fd, name); });
    case facts::Selector::Kind::predicates:
      return llvm::all_of(s.predicates, [&](const facts::Predicate &p) { return holds(p, fd); });
    }
    return false;
  }

  bool nameSelects(const facts::Name &n, const FunctionDecl *fd, const std::string &name) const {
    if (!n.quoted)
      if (auto it = db_.sets_.find(n.text); it != db_.sets_.end())
        return llvm::any_of(it->second->names, [&](const facts::Name &m) { return nameSelects(m, fd, name); });
    if (baseName(n.text) != name)
      return false;
    if (auto pattern = patternParams(n.text))
      return matchesPattern(fd, *pattern, patternConst(n.text));
    return true;
  }

  bool holds(const facts::Predicate &p, const FunctionDecl *fd) const {
    const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd);
    const llvm::StringRef n = p.name;
    if (n == "const")
      return md && md->isConst();
    if (n == "non_const")
      return md && !md->isConst() && !md->isStatic() && !llvm::isa<CXXConstructorDecl>(md) &&
             !llvm::isa<CXXDestructorDecl>(md);
    if (n == "static")
      return md && md->isStatic();
    if (n == "ctor")
      return llvm::isa<CXXConstructorDecl>(fd);
    if (n == "dtor")
      return llvm::isa<CXXDestructorDecl>(fd);
    if (n == "operator")
      return fd->isOverloadedOperator();
    if (n == "member") // a member function other than a constructor or destructor
      return md && !llvm::isa<CXXConstructorDecl>(md) && !llvm::isa<CXXDestructorDecl>(md);
    if (n == "takes") // a parameter of the kind: `ptr` a raw (not function) pointer, `iterator` a standard iterator
      return llvm::any_of(fd->parameters(), [&](const ParmVarDecl *pd) {
        const QualType t = pd->getType();
        return llvm::any_of(p.args, [&](const facts::Name &a) {
          if (a.text == "ptr")
            return t->isPointerType() && !t->isFunctionPointerType();
          if (a.text == "iterator")
            return FactDb::systemIterator(t);
          return false;
        });
      });
    if (n == "returns") {
      const QualType r = fd->getReturnType();
      return llvm::any_of(p.args, [&](const facts::Name &a) {
        if (a.text == "ref")
          return r->isReferenceType();
        if (a.text == "ptr")
          return r->isPointerType();
        if (a.text == "value")
          return !r->isReferenceType() && !r->isPointerType() && !r->isVoidType();
        const CXXRecordDecl *rrd = r->isReferenceType() || r->isPointerType() ? nullptr : r->getAsCXXRecordDecl();
        if (a.text == "class")
          return rrd != nullptr;
        if (a.text == "owner")
          return rrd && llvm::is_contained({"owner", "shared", "erased"}, db_.kindOf(rrd));
        if (a.text == "element") {
          // One of the class's type arguments, by value: `value_or`, a popped element.
          const auto *cs = md ? llvm::dyn_cast<ClassTemplateSpecializationDecl>(md->getParent()) : nullptr;
          if (!cs || r->isReferenceType() || r->isPointerType())
            return false;
          const QualType want = r.getCanonicalType().getUnqualifiedType();
          for (const TemplateArgument &t : cs->getTemplateArgs().asArray())
            if (t.getKind() == TemplateArgument::Type && t.getAsType().getCanonicalType().getUnqualifiedType() == want)
              return true;
          return false;
        }
        return false;
      });
    }
    return false; // parameter predicates select parameters, not members
  }

  // The kinds a class's bounds name, transitively (a kind's own bounds), outermost first.
  void kindsOf(const std::vector<facts::Bound> &bounds, std::vector<const FactDb::KindEntry *> &out,
               int depth = 0) const {
    if (depth > 8)
      return;
    for (const facts::Bound &b : bounds) {
      if (b.negated || !b.type)
        continue;
      auto it = db_.kinds_.find(b.type->path);
      if (it == db_.kinds_.end() || llvm::is_contained(out, &it->second))
        continue;
      out.push_back(&it->second);
      kindsOf(it->second.entry->bounds, out, depth + 1);
    }
  }

  // Whether a blanket rule's `where` clauses hold for a class.
  static bool whereHolds(const std::vector<std::vector<std::string>> &where, const CXXRecordDecl *rd) {
    const CXXRecordDecl *def = rd->getDefinition();
    for (const std::vector<std::string> &clause : where) {
      // `I has type x`, `I has member x`, `I derives from x`
      if (clause.size() == 4 && clause[1] == "has" && (clause[2] == "type" || clause[2] == "member")) {
        if (!def)
          return false;
        const IdentifierInfo &id = rd->getASTContext().Idents.get(clause[3]);
        bool found = false;
        for (const CXXRecordDecl *r = def; r && !found;) {
          found = !r->lookup(DeclarationName(&id)).empty();
          const CXXRecordDecl *next = nullptr;
          for (const CXXBaseSpecifier &b : r->bases())
            if (const CXXRecordDecl *br = b.getType()->getAsCXXRecordDecl(); br && br->hasDefinition()) {
              next = br->getDefinition();
              break;
            }
          r = next;
        }
        if (!found)
          return false;
        continue;
      }
      if (clause.size() == 4 && clause[1] == "derives" && clause[2] == "from") {
        if (!def)
          return false;
        const std::string base = llvm::StringRef(clause[3]).trim('"').str();
        bool found = false;
        def->forallBases([&](const CXXRecordDecl *b) {
          if (FactDb::qualifiedName(b) == base || b->getNameAsString() == base)
            found = true;
          return true;
        });
        if (!found)
          return false;
        continue;
      }
      return false; // an unknown clause holds for nothing (validate reports it)
    }
    return true;
  }

private:
  FactDb &db_;
};

FactDb::FactDb() {
  auto parsed = facts::parse(stdFactsText);
  if (const auto *e = std::get_if<facts::Error>(&parsed)) {
    stdProblem_ = Problem{stdFactsPath, e->pos, e->message};
    return;
  }
  auto file = std::make_unique<FactFile>();
  file->path = stdFactsPath;
  file->text = stdFactsText;
  file->tree = std::move(std::get<facts::File>(parsed));
  std_ = file.get();
  files_[file->path] = std::move(file);
}

bool FactDb::systemIterator(QualType t) {
  t = t.getNonReferenceType().getCanonicalType();
  const auto *rd = t->getAsCXXRecordDecl();
  if (!rd || !rd->hasDefinition())
    return false;
  const SourceManager &sm = rd->getASTContext().getSourceManager();
  if (!sm.isInSystemHeader(sm.getExpansionLoc(rd->getLocation())))
    return false;
  const IdentifierInfo &id = rd->getASTContext().Idents.get("iterator_category");
  for (const CXXRecordDecl *r = rd->getDefinition(); r;) {
    if (!r->lookup(DeclarationName(&id)).empty())
      return true;
    const CXXRecordDecl *next = nullptr;
    for (const CXXBaseSpecifier &b : r->bases())
      if (const auto *br = b.getType()->getAsCXXRecordDecl(); br && br->hasDefinition()) {
        next = br->getDefinition();
        break;
      }
    r = next;
  }
  return false;
}

FactDb &FactDb::get() {
  static FactDb db; // shared by every check of the process, as clang-tidy runs them on one thread
  return db;
}

std::optional<llvm::StringRef> FactDb::textOf(llvm::StringRef path) const {
  auto it = files_.find(path);
  if (it == files_.end())
    return std::nullopt;
  return llvm::StringRef(it->second->text);
}

void FactDb::configure(llvm::StringRef option, std::optional<bool> validateStd) {
  if (validateStd)
    validateStd_ = *validateStd;
  if (option == option_)
    return;
  option_ = option.str();
  bound_ = nullptr; // the next query binds again, with the new files
}

std::string FactDb::qualifiedName(const NamedDecl *d) {
  llvm::SmallVector<std::string, 6> parts;
  if (!d->getIdentifier() && !llvm::isa<CXXConstructorDecl>(d) && !llvm::isa<CXXDestructorDecl>(d) &&
      !d->getDeclName().isIdentifier()) {
    // operators and the like: their own name, under their context
  }
  parts.push_back(d->getNameAsString());
  for (const DeclContext *dc = d->getDeclContext(); dc; dc = dc->getParent()) {
    if (const auto *ns = llvm::dyn_cast<NamespaceDecl>(dc)) {
      if (ns->isAnonymousNamespace())
        return {};
      if (ns->isInline())
        continue;
      parts.push_back(ns->getNameAsString());
    } else if (const auto *rd = llvm::dyn_cast<CXXRecordDecl>(dc)) {
      if (!rd->getIdentifier())
        return {};
      parts.push_back(rd->getNameAsString());
    } else if (llvm::isa<LinkageSpecDecl>(dc) || llvm::isa<ExportDecl>(dc)) {
      continue;
    } else if (!llvm::isa<TranslationUnitDecl>(dc)) {
      return {}; // a local class or function
    }
  }
  std::reverse(parts.begin(), parts.end());
  return llvm::join(parts, "::");
}

const FactFile *FactDb::load(const std::string &path, std::vector<Problem> &problems, int depth) {
  if (auto it = files_.find(path); it != files_.end())
    return it->second.get();
  auto buffer = llvm::MemoryBuffer::getFile(path, /*IsText=*/true);
  if (!buffer) {
    problems.push_back({path, {}, "cannot read the facts file: " + buffer.getError().message()});
    return nullptr;
  }
  auto parsed = facts::parse((*buffer)->getBuffer());
  if (const auto *e = std::get_if<facts::Error>(&parsed)) {
    problems.push_back({path, e->pos, e->message});
    return nullptr;
  }
  auto file = std::make_unique<FactFile>();
  file->path = path;
  file->text = (*buffer)->getBuffer().str();
  file->tree = std::move(std::get<facts::File>(parsed));
  const FactFile *raw = file.get();
  files_[path] = std::move(file);
  for (const facts::TopItem &item : raw->tree.items)
    if (const auto *u = std::get_if<facts::Use>(&item)) {
      if (depth >= maxUseDepth) {
        problems.push_back({path, u->pos, "facts files `use` each other too deeply"});
        continue;
      }
      llvm::SmallString<256> p(u->path);
      if (!llvm::sys::path::is_absolute(p)) {
        p = llvm::sys::path::parent_path(path);
        llvm::sys::path::append(p, u->path);
      }
      llvm::sys::path::remove_dots(p, /*remove_dot_dot=*/true);
      const std::string used = p.str().str();
      if (auto it = files_.find(used); it == files_.end()) {
        std::vector<Problem> nested;
        load(used, nested, depth + 1);
        for (Problem &pr : nested) {
          if (pr.pos.line == 0)
            pr = {path, u->pos, pr.message}; // a file that cannot be read: reported at the `use`
          problems.push_back(std::move(pr));
        }
      }
    }
  return raw;
}

void FactDb::bind(ASTContext &ctx) {
  if (bound_ == &ctx)
    return;
  bound_ = &ctx;
  // One process may analyze many files, and the next context may get the address of this one: what is remembered about
  // this one's declarations ends with it.
  ctx.AddDeallocation([](void *) { get().bound_ = nullptr; }, nullptr);
  classCache_.clear();
  fnCache_.clear();
  classStore_.clear();
  fnStore_.clear();
  active_.clear();
  loadProblems_.clear();
  if (std_)
    active_.push_back(std_);
  if (option_.empty()) {
    index();
    return;
  }
  // Relative paths start at the nearest `.clang-tidy` above the main file, as clang-tidy finds its configuration.
  const SourceManager &sm = ctx.getSourceManager();
  llvm::SmallString<256> dir;
  if (OptionalFileEntryRef main = sm.getFileEntryRefForID(sm.getMainFileID())) {
    dir = main->getName();
    llvm::sys::fs::make_absolute(dir);
    llvm::sys::path::remove_filename(dir);
  }
  base_ = dir.str().str();
  for (llvm::SmallString<256> d = dir; !d.empty(); d = llvm::sys::path::parent_path(d)) {
    llvm::SmallString<256> cfg = d;
    llvm::sys::path::append(cfg, ".clang-tidy");
    if (llvm::sys::fs::exists(cfg)) {
      base_ = d.str().str();
      break;
    }
    if (llvm::sys::path::parent_path(d) == d)
      break;
  }
  llvm::SmallVector<llvm::StringRef, 4> names;
  llvm::StringRef(option_).split(names, ';', -1, false);
  for (llvm::StringRef n : names) {
    n = n.trim();
    if (n.empty())
      continue;
    llvm::SmallString<256> p(n);
    if (!llvm::sys::path::is_absolute(p)) {
      p = base_;
      llvm::sys::path::append(p, n);
    }
    llvm::sys::path::remove_dots(p, /*remove_dot_dot=*/true);
    load(p.str().str(), loadProblems_, 0);
  }
  // Every file reachable from the named ones, each once, in the order `use`s reach them.
  std::vector<const FactFile *> pending;
  for (llvm::StringRef n : names) {
    llvm::SmallString<256> p(n.trim());
    if (p.empty())
      continue;
    if (!llvm::sys::path::is_absolute(p)) {
      p = base_;
      llvm::sys::path::append(p, n.trim());
    }
    llvm::sys::path::remove_dots(p, true);
    if (auto it = files_.find(p.str()); it != files_.end())
      pending.push_back(it->second.get());
  }
  while (!pending.empty()) {
    const FactFile *f = pending.front();
    pending.erase(pending.begin());
    if (llvm::is_contained(active_, f))
      continue;
    active_.push_back(f);
    for (const facts::TopItem &item : f->tree.items)
      if (const auto *u = std::get_if<facts::Use>(&item)) {
        llvm::SmallString<256> p(u->path);
        if (!llvm::sys::path::is_absolute(p)) {
          p = llvm::sys::path::parent_path(f->path);
          llvm::sys::path::append(p, u->path);
        }
        llvm::sys::path::remove_dots(p, true);
        if (auto it = files_.find(p.str()); it != files_.end())
          pending.push_back(it->second.get());
      }
  }
  index();
}

void FactDb::index() {
  classes_.clear();
  functions_.clear();
  wildcards_.clear();
  kinds_.clear();
  sets_.clear();
  blankets_.clear();
  traitImpls_.clear();
  auto qualify = [](const std::string &ns, llvm::StringRef name) {
    return ns.empty() ? name.str() : ns + "::" + name.str();
  };
  // Kinds and sets first: selectors refer to sets by name wherever they are declared.
  for (const FactFile *f : active_)
    for (const facts::TopItem &item : f->tree.items) {
      if (const auto *k = std::get_if<facts::Kind>(&item))
        kinds_[k->name] = {k, f};
      else if (const auto *s = std::get_if<facts::Set>(&item))
        sets_[s->name] = s;
      else if (const auto *b = std::get_if<facts::Block>(&item))
        for (const facts::Item &i : b->items) {
          if (const auto *k = std::get_if<facts::Kind>(&i))
            kinds_[k->name] = {k, f};
          else if (const auto *s = std::get_if<facts::Set>(&i))
            sets_[s->name] = s;
        }
    }
  auto member = [&](const std::string &cls, const facts::Fn &fn, const FactFile *f) {
    const facts::Selector &s = fn.selector;
    auto byName = [&](const facts::Name &n) {
      if (!n.quoted && sets_.count(n.text))
        wildcards_[cls].push_back({&fn, f});
      else
        functions_[cls + "::" + baseName(n.text).str()].push_back({&fn, f});
    };
    if (s.kind == facts::Selector::Kind::predicates)
      wildcards_[cls].push_back({&fn, f});
    else
      for (const facts::Name &n : s.names)
        byName(n);
  };
  for (const FactFile *f : active_)
    for (const facts::TopItem &item : f->tree.items) {
      const auto *b = std::get_if<facts::Block>(&item);
      if (!b)
        continue;
      for (const facts::Item &i : b->items) {
        if (const auto *c = std::get_if<facts::Class>(&i)) {
          const std::string name = qualify(b->ns, c->name.text);
          classes_[name].push_back({c, f, name});
          if (c->members)
            for (const facts::Member &m : *c->members)
              if (const auto *fn = std::get_if<facts::Fn>(&m))
                member(name, *fn, f);
        } else if (const auto *im = std::get_if<facts::Impl>(&i)) {
          if (im->trait)
            continue; // indexed below, the later files' first
          if (llvm::is_contained(im->generics, im->target->path)) {
            blankets_.push_back({im, f, b->ns});
            continue;
          }
          const std::string name = qualify(b->ns, im->target->path);
          for (const facts::Member &m : im->members)
            if (const auto *fn = std::get_if<facts::Fn>(&m))
              member(name, *fn, f);
        } else if (const auto *fn = std::get_if<facts::Fn>(&i)) {
          for (const facts::Name &n : fn->selector.names)
            functions_[qualify(b->ns, baseName(n.text))].push_back({fn, f});
        }
      }
    }
  indexTraitImpls();
}

void FactDb::indexTraitImpls() {
  for (auto f = active_.rbegin(); f != active_.rend(); ++f)
    for (const facts::TopItem &item : (*f)->tree.items)
      if (const auto *b = std::get_if<facts::Block>(&item))
        for (const facts::Item &i : b->items)
          if (const auto *im = std::get_if<facts::Impl>(&i); im && im->trait)
            traitImpls_[b->ns.empty() ? im->target->path : b->ns + "::" + im->target->path].push_back({im, *f});
}

namespace {
bool polymorphicType(QualType t) {
  const CXXRecordDecl *rd = t->getAsCXXRecordDecl();
  rd = rd ? rd->getDefinition() : nullptr;
  return rd && rd->isPolymorphic() && !rd->hasAttr<FinalAttr>();
}
} // namespace

std::optional<bool> FactDb::implTrait(const CXXRecordDecl *rd, llvm::StringRef trait, TraitBound bound, TypeNamer name,
                                      std::string *why) {
  const auto *cs = llvm::dyn_cast<ClassTemplateSpecializationDecl>(rd);
  if (!cs)
    return std::nullopt;
  auto it = traitImpls_.find(qualifiedName(rd));
  if (it == traitImpls_.end())
    return std::nullopt;
  const llvm::ArrayRef<TemplateArgument> args = cs->getTemplateArgs().asArray();
  for (const TraitImpl &ti : it->second) {
    const facts::Impl &im = *ti.entry;
    if (im.trait->type->path != trait)
      continue;
    // The pattern: its arguments, lifetimes aside, are the leading template arguments.
    llvm::StringMap<QualType> bindings;
    bool matches = true;
    unsigned at = 0;
    for (const facts::TypeArg &a : im.target->args) {
      if (!a.type)
        continue; // a lifetime
      if (at >= args.size()) {
        matches = false;
        break;
      }
      const TemplateArgument &arg = args[at++];
      if (a.type->kind == facts::Type::Kind::infer)
        continue;
      if (arg.getKind() != TemplateArgument::Type) {
        matches = false;
        break;
      }
      QualType t = arg.getAsType().getCanonicalType();
      if (a.type->constant) {
        if (!t.isConstQualified()) {
          matches = false;
          break;
        }
        t.removeLocalConst();
      }
      bindings[a.type->path] = t;
    }
    if (!matches)
      continue;
    const bool negated = im.trait->negated;
    bool holds = true;
    for (const std::vector<std::string> &clause : im.where) {
      auto b = bindings.find(clause.front());
      if (b == bindings.end())
        continue; // the validator reports it
      for (size_t w = 2; w < clause.size() && holds; w += 2)
        holds = clause[w] == "polymorphic" ? polymorphicType(b->second) : bound(b->second, clause[w], !negated);
      if (!holds)
        break;
    }
    if (!negated)
      return holds;
    if (!holds)
      continue;
    if (why) {
      std::string r = im.trait->reason;
      for (const auto &b : bindings)
        for (size_t p; (p = r.find("{" + b.getKey().str() + "}")) != std::string::npos;)
          r.replace(p, b.getKey().size() + 2, name(b.getValue()));
      *why = r.empty() ? "'" + name(rd->getASTContext().getCanonicalTagType(rd)) + "' is not " + trait.str() : r;
    }
    return false;
  }
  return std::nullopt;
}

std::optional<bool> FactDb::traitIn(const facts::Class &c, llvm::StringRef trait, std::string *reason) {
  // The class's own bounds first, then those of the kinds it names, breadth first.
  std::vector<const std::vector<facts::Bound> *> pending{&c.bounds};
  for (size_t i = 0; i < pending.size() && i < 32; ++i)
    for (const facts::Bound &b : *pending[i]) {
      if (!b.type)
        continue;
      if (b.type->path == trait) {
        if (b.negated && reason)
          *reason = b.reason;
        return !b.negated;
      }
      if (auto k = kinds_.find(b.type->path); !b.negated && k != kinds_.end())
        pending.push_back(&k->second.entry->bounds);
    }
  return std::nullopt;
}

std::optional<bool> FactDb::traitOf(const CXXRecordDecl *rd, llvm::StringRef trait, std::string *reason) {
  const ClassEntry *e = classOf(rd);
  return e ? traitIn(*e->entry, trait, reason) : std::nullopt;
}

std::optional<unsigned> FactDb::allocatorParam(const CXXRecordDecl *rd) {
  const ClassEntry *e = classOf(rd);
  if (!e)
    return std::nullopt;
  for (const facts::Bound &b : e->entry->bounds) {
    if (b.negated || !b.type || b.type->path != "owner")
      continue;
    for (const facts::TypeArg &a : b.type->args) {
      if (a.key != "alloc" || !a.type || a.type->kind != facts::Type::Kind::path)
        continue;
      unsigned index = 0; // among the entry's generic parameters other than lifetimes: the template's
      for (const std::string &g : e->entry->generics) {
        if (g.front() == '\'')
          continue;
        if (g == a.type->path)
          return index;
        ++index;
      }
    }
  }
  return std::nullopt;
}

std::optional<unsigned> FactDb::boxedParam(const CXXRecordDecl *rd) {
  const ClassEntry *e = classOf(rd);
  if (!e)
    return std::nullopt;
  for (const facts::Bound &b : e->entry->bounds) {
    if (b.negated || !b.type || b.type->path != "owner")
      continue;
    for (const facts::TypeArg &a : b.type->args) {
      const facts::Type *t = a.type.get();
      if (!a.key.empty() || !t || t->kind != facts::Type::Kind::path || t->path != "Box" || t->args.size() != 1 ||
          !t->args.front().type)
        continue;
      unsigned index = 0; // among the entry's generic parameters other than lifetimes: the template's
      for (const std::string &g : e->entry->generics) {
        if (g.front() == '\'')
          continue;
        if (g == t->args.front().type->path)
          return index;
        ++index;
      }
    }
  }
  return std::nullopt;
}

bool FactDb::hasTrait(const CXXRecordDecl *rd, llvm::StringRef trait) { return traitOf(rd, trait).value_or(false); }

std::optional<bool> FactDb::typeTrait(QualType t, llvm::StringRef trait) {
  auto byName = [&](const std::string &name) -> std::optional<bool> {
    auto it = classes_.find(name);
    if (name.empty() || it == classes_.end())
      return std::nullopt;
    // By name (a C typedef): the plain entry, as no specialization is named.
    for (auto e = it->second.rbegin(); e != it->second.rend(); ++e)
      if (e->entry->pattern.empty())
        return traitIn(*e->entry, trait, nullptr);
    return std::nullopt;
  };
  // A C type is named by its typedef as often as by its tag (`pthread_mutex_t`, a typedef of an anonymous union).
  for (QualType cur = t; !cur.isNull();) {
    const auto *tt = cur->getAs<TypedefType>();
    if (!tt)
      break;
    bind(tt->getDecl()->getASTContext());
    if (auto r = byName(qualifiedName(tt->getDecl())))
      return r;
    cur = tt->getDecl()->getUnderlyingType();
  }
  const RecordDecl *rd = t->getAsRecordDecl();
  if (!rd)
    return std::nullopt;
  if (const auto *crd = llvm::dyn_cast<CXXRecordDecl>(rd); crd && crd->getIdentifier())
    return traitOf(crd, trait);
  bind(rd->getASTContext());
  if (rd->getIdentifier())
    return byName(qualifiedName(rd));
  if (const TypedefNameDecl *td = rd->getTypedefNameForAnonDecl())
    return byName(qualifiedName(td));
  return std::nullopt;
}

std::optional<bool> FactDb::resultFlows(const FunctionDecl *fd, unsigned i, bool itself) {
  const FnEntry *e = resultRule(fd);
  if (!e || !e->entry->params)
    return std::nullopt;
  const facts::Fn &f = *e->entry;
  const facts::Param *p = entryParam(f, fd, i);
  if (f.borrows && f.borrows->kind == facts::Borrows::Kind::param) // the result is that argument itself
    return p && p->kind == facts::Param::Kind::named && p->name == f.borrows->param;
  if (f.result && f.result->kind == facts::Type::Kind::path) // a value: it carries what its named arguments carry
    return !itself && p && p->kind == facts::Param::Kind::named;
  return std::nullopt;
}

bool FactDb::releasesParam(const FunctionDecl *fd, unsigned i) {
  const FnEntry *e = paramsRule(fd);
  if (!e)
    return false;
  const facts::Param *p = entryParam(*e->entry, fd, i);
  return p && p->kind == facts::Param::Kind::named && p->type && p->type->kind == facts::Type::Kind::path &&
         p->type->path == "Owned";
}

bool FactDb::sharedParam(const FunctionDecl *fd, unsigned i) {
  const FnEntry *e = paramsRule(fd);
  if (!e)
    return false;
  const facts::Param *p = entryParam(*e->entry, fd, i);
  return p && p->kind == facts::Param::Kind::named && p->type && p->type->kind == facts::Type::Kind::ref &&
         !p->type->mut;
}

const facts::Param *FactDb::paramOf(const FunctionDecl *fd, unsigned i) {
  const FnEntry *e = paramsRule(fd);
  return e ? entryParam(*e->entry, fd, i) : nullptr;
}

FactDb::Ownership FactDb::resultOwnership(const FunctionDecl *fd) {
  const FnEntry *e = resultRule(fd);
  const facts::Type *t = e ? e->entry->result.get() : nullptr;
  if (t && t->kind == facts::Type::Kind::ref)
    return Ownership::borrowed; // `-> &T`: a live object the library lends
  if (!t || t->kind != facts::Type::Kind::path)
    return Ownership::none;
  if (t->path == "Owned")
    return Ownership::owned;
  if (t->path == "Option" && !t->args.empty() && t->args.front().type &&
      t->args.front().type->kind == facts::Type::Kind::path && t->args.front().type->path == "Owned")
    return Ownership::maybeNull;
  // `Option<&T>`: a live object or null (Rust's `let info = md_info_from_type(t)?;`).
  if (t->path == "Option" && !t->args.empty() && t->args.front().type &&
      t->args.front().type->kind == facts::Type::Kind::ref)
    return Ownership::maybeBorrowed;
  return Ownership::none;
}

bool FactDb::staticParam(const FunctionDecl *fd, unsigned i) {
  const FnEntry *e = paramsRule(fd);
  if (!e)
    return false;
  const facts::Param *p = entryParam(*e->entry, fd, i);
  return p && p->kind == facts::Param::Kind::named && p->type && p->type->kind == facts::Type::Kind::ref &&
         p->type->lifetime == "static";
}

bool FactDb::modified(const FunctionDecl *fd, llvm::StringRef modifier) {
  for (const FnEntry &e : rulesOf(fd))
    if (llvm::any_of(e.entry->modifiers, [&](const facts::Modifier &m) { return m.name == modifier; }))
      return true;
  return false;
}

bool FactDb::keepsParam(const facts::Fn &f, unsigned i) {
  const std::vector<const facts::Param *> ps = plainParams(f);
  if (i >= ps.size())
    return false;
  const facts::Type *t = ps[i]->type.get();
  return t && t->kind == facts::Type::Kind::ref && !t->lifetime.empty() && t->lifetime != "static" &&
         t->lifetime != "_" && !llvm::is_contained(f.generics, "'" + t->lifetime);
}

llvm::StringRef FactDb::kindOf(const CXXRecordDecl *rd) {
  const ClassEntry *e = classOf(rd);
  if (!e)
    return {};
  // The class's own bounds first, then those of the kinds it names, breadth first.
  std::vector<const std::vector<facts::Bound> *> pending{&e->entry->bounds};
  for (size_t i = 0; i < pending.size() && i < 32; ++i)
    for (const facts::Bound &b : *pending[i]) {
      if (b.negated || !b.type)
        continue;
      if (builtinKind(b.type->path))
        return b.type->path;
      if (auto k = kinds_.find(b.type->path); k != kinds_.end())
        pending.push_back(&k->second.entry->bounds);
    }
  return {};
}

// The specialization's template arguments, lifetimes aside, match the entry's patterns: `&T` a reference to const,
// `&mut T` a reference to non-const.
static bool matchesClassPattern(const facts::Class &c, const CXXRecordDecl *rd) {
  const auto *cs = llvm::dyn_cast<ClassTemplateSpecializationDecl>(rd);
  if (!cs)
    return false;
  const llvm::ArrayRef<TemplateArgument> args = cs->getTemplateArgs().asArray();
  unsigned at = 0;
  for (size_t g = 0; g < c.generics.size(); ++g) {
    if (c.generics[g].front() == '\'')
      continue;
    if (at >= args.size())
      return false;
    const TemplateArgument &arg = args[at++];
    const facts::Type *p = g < c.pattern.size() ? c.pattern[g].get() : nullptr;
    if (!p)
      continue;
    if (arg.getKind() != TemplateArgument::Type)
      return false;
    const QualType t = arg.getAsType().getCanonicalType();
    if (!t->isLValueReferenceType() || t->getPointeeType().isConstQualified() == p->mut)
      return false;
  }
  return true;
}

const ClassEntry *FactDb::classOf(const CXXRecordDecl *rd) {
  if (!rd)
    return nullptr;
  bind(rd->getASTContext());
  if (active_.empty())
    return nullptr;
  const Decl *key = rd->getCanonicalDecl();
  if (auto it = classCache_.find(key); it != classCache_.end())
    return it->second;
  const ClassEntry *found = nullptr;
  const std::string name = qualifiedName(rd);
  if (auto it = classes_.find(name); !name.empty() && it != classes_.end() && !it->second.empty()) {
    // An entry whose pattern the specialization matches (`class optional<&T>`), as a partial specialization is
    // chosen over its template; else the plain entry. A later file's entry replaces an earlier one.
    const ClassEntry *plain = nullptr, *special = nullptr;
    for (auto e = it->second.rbegin(); e != it->second.rend(); ++e) {
      if (e->entry->pattern.empty()) {
        if (!plain)
          plain = &*e;
      } else if (!special && matchesClassPattern(*e->entry, rd)) {
        special = &*e;
      }
    }
    if (const ClassEntry *chosen = special ? special : plain) {
      classStore_.push_back(*chosen);
      found = &classStore_.back();
    }
  }
  classCache_[key] = found;
  return found;
}

const FnEntry *FactDb::fnOf(const FunctionDecl *fd) {
  const llvm::ArrayRef<FnEntry> rules = rulesOf(fd);
  return rules.empty() ? nullptr : &rules.front();
}

llvm::ArrayRef<FnEntry> FactDb::rulesOf(const FunctionDecl *fd) {
  if (!fd)
    return {};
  bind(fd->getASTContext());
  if (active_.empty())
    return {};
  const Decl *key = fd->getCanonicalDecl();
  if (auto it = fnCache_.find(key); it != fnCache_.end())
    return it->second ? llvm::ArrayRef<FnEntry>(*it->second) : llvm::ArrayRef<FnEntry>();
  const FactMatcher m(*this);
  std::vector<FnEntry> found;
  auto add = [&](FnEntry::From from, const facts::Fn *fn, const FactFile *file) {
    if (arityFits(*fn, fd) && m.selects(fn->selector, fd))
      found.push_back(FnEntry{from, fn, file});
  };
  auto declared = [&](const std::string &name) {
    if (auto it = functions_.find(name); it != functions_.end())
      for (auto e = it->second.rbegin(); e != it->second.rend(); ++e) // a later file's entry first
        add(FnEntry::From::declared, e->entry, e->file);
  };
  const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd);
  if (!md) {
    declared(qualifiedName(fd));
  } else if (const CXXRecordDecl *rd = md->getParent(); !qualifiedName(rd).empty()) {
    const std::string cls = qualifiedName(rd);
    declared(cls + "::" + memberName(md));
    if (auto it = wildcards_.find(cls); it != wildcards_.end())
      for (const FnIndexEntry &e : it->second)
        add(FnEntry::From::declared, e.entry, e.file);
    if (const ClassEntry *ce = classOf(rd)) {
      std::vector<const KindEntry *> kinds;
      m.kindsOf(ce->entry->bounds, kinds);
      for (const KindEntry *k : kinds)
        for (const facts::Member &mem : k->entry->members)
          if (const auto *fn = std::get_if<facts::Fn>(&mem))
            add(FnEntry::From::kind, fn, k->file);
    }
    // Blanket rules apply only to classes declared in the block's namespace itself, not in one nested in it nor in
    // a class; inline namespaces (libc++'s `std::__1`) are part of the one around them.
    const DeclContext *dc = rd->getDeclContext()->getRedeclContext();
    for (const auto *in = llvm::dyn_cast<NamespaceDecl>(dc); in && in->isInline();
         in = llvm::dyn_cast<NamespaceDecl>(dc))
      dc = in->getParent()->getRedeclContext();
    const auto *ns = llvm::dyn_cast<NamespaceDecl>(dc);
    for (const Blanket &b : blankets_) {
      if (b.ns.empty() ? !dc->isTranslationUnit() : !ns || qualifiedName(ns) != b.ns)
        continue;
      if (!FactMatcher::whereHolds(b.entry->where, rd))
        continue;
      for (const facts::Member &mem : b.entry->members)
        if (const auto *fn = std::get_if<facts::Fn>(&mem))
          add(FnEntry::From::blanket, fn, b.file);
    }
  }
  const std::vector<FnEntry> *result = nullptr;
  if (!found.empty()) {
    fnStore_.push_back(std::move(found));
    result = &fnStore_.back();
  }
  fnCache_[key] = result;
  return result ? llvm::ArrayRef<FnEntry>(*result) : llvm::ArrayRef<FnEntry>();
}

const FnEntry *FactDb::receiverRule(const FunctionDecl *fd) {
  for (const FnEntry &e : rulesOf(fd))
    if (hasSelf(*e.entry))
      return &e;
  return nullptr;
}

const FnEntry *FactDb::paramsRule(const FunctionDecl *fd) {
  for (const FnEntry &e : rulesOf(fd))
    if (e.entry->params)
      return &e;
  return nullptr;
}

const FnEntry *FactDb::resultRule(const FunctionDecl *fd) {
  for (const FnEntry &e : rulesOf(fd))
    if (e.entry->borrows || e.entry->result)
      return &e;
  return nullptr;
}

const FnEntry *FactDb::safetyRule(const FunctionDecl *fd) {
  for (const FnEntry &e : rulesOf(fd))
    if (e.entry->safety != facts::Fn::Safety::unstated)
      return &e;
  return nullptr;
}

// ---------------------------------------------------------------------------------------------------------------
// Validation

namespace {

// The translation unit's declarations by qualified name, and the files it includes.
struct TuIndex {
  llvm::StringSet<> namespaces;
  llvm::StringMap<std::vector<const CXXRecordDecl *>> classes;
  llvm::StringMap<std::vector<const RecordDecl *>> cTypes; // C structs and typedefs of them
  llvm::StringMap<std::vector<const FunctionDecl *>> functions;
  std::vector<std::string> includedFiles;

  void add(const DeclContext *dc, int depth) {
    if (depth > 64)
      return;
    for (const Decl *d : dc->decls()) {
      if (const auto *ns = llvm::dyn_cast<NamespaceDecl>(d)) {
        if (ns->isAnonymousNamespace())
          continue;
        if (!ns->isInline())
          namespaces.insert(FactDb::qualifiedName(ns));
        add(ns, depth + 1);
      } else if (const auto *ls = llvm::dyn_cast<LinkageSpecDecl>(d)) {
        add(ls, depth + 1);
      } else if (const auto *ct = llvm::dyn_cast<ClassTemplateDecl>(d)) {
        if (const CXXRecordDecl *rd = ct->getTemplatedDecl())
          record(rd, depth);
      } else if (const auto *rd = llvm::dyn_cast<CXXRecordDecl>(d)) {
        if (!llvm::isa<ClassTemplateSpecializationDecl>(rd))
          record(rd, depth);
      } else if (const auto *ft = llvm::dyn_cast<FunctionTemplateDecl>(d)) {
        function(ft->getTemplatedDecl());
      } else if (const auto *fd = llvm::dyn_cast<FunctionDecl>(d)) {
        function(fd);
      } else if (const auto *td = llvm::dyn_cast<TypedefNameDecl>(d)) {
        if (const RecordDecl *r = td->getUnderlyingType()->getAsRecordDecl())
          cTypes[FactDb::qualifiedName(td)].push_back(r);
      }
    }
  }
  void record(const CXXRecordDecl *rd, int depth) {
    const std::string name = FactDb::qualifiedName(rd);
    if (name.empty())
      return;
    classes[name].push_back(rd);
    cTypes[name].push_back(rd);
    if (rd->isThisDeclarationADefinition())
      add(rd, depth + 1);
  }
  void function(const FunctionDecl *fd) {
    const std::string name = FactDb::qualifiedName(fd);
    if (!name.empty())
      functions[name].push_back(fd);
  }
};

class Validator {
public:
  Validator(FactDb &db, ASTContext &ctx, const TuIndex &tu, llvm::function_ref<bool(llvm::StringRef)> checked,
            llvm::function_ref<void(const FactDb::Problem &)> report, FactDb::Fitted fitted)
      : db_(db), ctx_(ctx), tu_(tu), checked_(checked), report_(report), fitted_(fitted) {}

  void file(const FactFile &f, const llvm::StringMap<FactDb::KindEntry> &kinds,
            const llvm::StringMap<const facts::Set *> &sets) {
    file_ = &f;
    kinds_ = &kinds;
    sets_ = &sets;
    for (const facts::TopItem &item : f.tree.items) {
      if (const auto *k = std::get_if<facts::Kind>(&item))
        kind(*k);
      else if (const auto *b = std::get_if<facts::Block>(&item))
        block(*b);
    }
  }

private:
  void problem(facts::Pos pos, const std::string &message) { report_({file_->path, pos, message}); }

  std::string qualify(llvm::StringRef name) const {
    return block_->ns.empty() ? name.str() : block_->ns + "::" + name.str();
  }

  // Whether the translation unit includes the block's header: some included file's path ends with its name.
  bool headerIncluded() const {
    if (block_->header.empty())
      return false;
    const llvm::StringRef h = llvm::StringRef(block_->header).trim("<>");
    for (const std::string &f : tu_.includedFiles) {
      const llvm::StringRef p(f);
      if (p == h ||
          (p.ends_with(h) && p.size() > h.size() && llvm::sys::path::is_separator(p[p.size() - h.size() - 1])))
        return true;
    }
    return false;
  }

  // Whether reloco-tidy checks the code the declaration is in.
  bool inCheckedCode(const Decl *d) const {
    const SourceManager &sm = ctx_.getSourceManager();
    const SourceLocation loc = sm.getExpansionLoc(d->getLocation());
    if (sm.isInMainFile(loc))
      return true;
    if (sm.isInSystemHeader(loc))
      return false;
    const OptionalFileEntryRef file = sm.getFileEntryRefForID(sm.getFileID(loc));
    return file && checked_(file->getName());
  }

  void bounds(const std::vector<facts::Bound> &bs) {
    for (const facts::Bound &b : bs) {
      const std::string &n = b.type->path;
      if (b.negated) {
        if (n != "Send" && n != "Sync")
          problem(b.type->pos, "only `Send` and `Sync` can be negated");
        continue;
      }
      if (!builtinKind(n) && !builtinTrait(n) && !kinds_->count(n))
        problem(b.type->pos, "`" + n +
                                 "` is no kind or trait: a kind is one of owner, shared, view, writer, erased, "
                                 "guard, pinned, plain, or one a `kind` item declares");
    }
  }

  void kind(const facts::Kind &k) {
    bounds(k.bounds);
    for (const facts::Member &m : k.members)
      member(m, nullptr, k.generics, {});
  }

  void block(const facts::Block &b) {
    block_ = &b;
    const bool present = headerIncluded();
    for (const facts::Item &i : b.items) {
      if (const auto *c = std::get_if<facts::Class>(&i))
        klass(*c, present);
      else if (const auto *im = std::get_if<facts::Impl>(&i))
        impl(*im, present);
      else if (const auto *fn = std::get_if<facts::Fn>(&i))
        freeFunction(*fn, present);
      else if (const auto *k = std::get_if<facts::Kind>(&i))
        kind(*k);
    }
  }

  // The definition, or the declarations, the translation unit has of a class; empty when it has none.
  std::vector<const CXXRecordDecl *> classDecls(const std::string &name) const {
    auto it = tu_.classes.find(name);
    return it == tu_.classes.end() ? std::vector<const CXXRecordDecl *>{} : it->second;
  }

  void klass(const facts::Class &c, bool present) {
    bounds(c.bounds);
    const std::string name = qualify(c.name.text);
    if (c.cType) {
      auto it = tu_.cTypes.find(name);
      if (it == tu_.cTypes.end()) {
        if (present)
          problem(c.name.pos, "names no C type of its header: `" + name + "`");
        return;
      }
      for (const RecordDecl *r : it->second)
        if (inCheckedCode(r)) {
          checkedCode(c.name.pos, name);
          break;
        }
      return;
    }
    const auto decls = classDecls(name);
    if (decls.empty()) {
      if (present)
        problem(c.name.pos, "names no class of its header: `" + name + "`");
      return;
    }
    const CXXRecordDecl *rd = decls.front();
    if (llvm::any_of(decls, [&](const CXXRecordDecl *d) { return inCheckedCode(d); }))
      checkedCode(c.name.pos, name);
    // Generic parameters other than lifetimes are the template's.
    const size_t typeParams = llvm::count_if(c.generics, [](const std::string &g) { return g.front() != '\''; });
    const ClassTemplateDecl *ct = rd->getDescribedClassTemplate();
    const size_t templateParams = ct ? ct->getTemplateParameters()->size() : 0;
    // Without generic parameters the entry applies to the template whatever its parameters (libstdc++ and libc++
    // differ in some); with them, they are the template's.
    if (!c.generics.empty() && typeParams != templateParams)
      problem(c.name.pos, "`" + name + "` has " + std::to_string(templateParams) + " template parameter" +
                              (templateParams == 1 ? "" : "s") + ", the entry names " + std::to_string(typeParams));
    if (c.members)
      for (const facts::Member &m : *c.members)
        member(m, rd, c.generics, name);
  }

  // `impl<T> Send for span<T> where T: Send;`: a trait, a class with a pattern of its template arguments (generic
  // parameters, `const T`, `_`), and bounds on what the parameters are.
  void traitImpl(const facts::Impl &im, bool present) {
    const facts::Bound &t = *im.trait;
    if (t.negated ? t.type->path != "Send" && t.type->path != "Sync" : !builtinTrait(t.type->path))
      problem(t.type->pos, t.negated ? "only `Send` and `Sync` can be negated"
                                     : "`" + t.type->path +
                                           "` is no trait: a trait impl is for Send, Sync, "
                                           "sync_primitive, stays_on_thread, drop_uses or inline_values");
    llvm::StringSet<> used;
    size_t patternArgs = 0;
    for (const facts::TypeArg &a : im.target->args) {
      if (!a.type)
        continue;
      ++patternArgs;
      if (!a.key.empty())
        problem(a.type->pos, "a type pattern names no parameter: `" + a.key + " =`");
      if (a.type->kind == facts::Type::Kind::infer)
        continue;
      if (a.type->kind != facts::Type::Kind::path || !a.type->args.empty() ||
          !llvm::is_contained(im.generics, a.type->path)) {
        problem(a.type->pos, "a type pattern argument is a generic parameter of the impl, `const` one, or `_`");
        continue;
      }
      if (!used.insert(a.type->path).second)
        problem(a.type->pos, "`" + a.type->path + "` stands for one template argument only");
    }
    for (const std::string &g : im.generics)
      if (g.front() != '\'' && !used.count(g))
        problem(im.pos, "the generic parameter `" + g + "` is in no template argument of the pattern");
    for (const std::vector<std::string> &clause : im.where) {
      bool ok = clause.size() >= 3 && clause.size() % 2 == 1 && used.count(clause[0]) && clause[1] == ":";
      for (size_t w = 2; ok && w < clause.size(); w += 2)
        ok =
            (builtinTrait(clause[w]) || clause[w] == "polymorphic") && (w + 1 == clause.size() || clause[w + 1] == "+");
      if (!ok)
        problem(im.pos, "a trait impl's `where` clause is `T: Trait + ...`, T a parameter of the pattern and each "
                        "bound a trait or `polymorphic`");
    }
    for (size_t p = t.reason.find('{'); p != std::string::npos; p = t.reason.find('{', p + 1)) {
      const size_t e = t.reason.find('}', p);
      if (e == std::string::npos || !used.count(t.reason.substr(p + 1, e - p - 1)))
        problem(t.type->pos, "a reason names a parameter of the pattern as `{T}`");
    }
    const std::string name = qualify(im.target->path);
    const auto decls = classDecls(name);
    if (decls.empty()) {
      if (present)
        problem(im.target->pos, "names no class of its header: `" + name + "`");
      return;
    }
    if (llvm::any_of(decls, [&](const CXXRecordDecl *d) { return inCheckedCode(d); }))
      checkedCode(im.target->pos, name);
    const ClassTemplateDecl *ct = decls.front()->getDescribedClassTemplate();
    const size_t templateParams = ct ? ct->getTemplateParameters()->size() : 0;
    if (patternArgs > templateParams)
      problem(im.target->pos, "`" + name + "` has " + std::to_string(templateParams) + " template parameter" +
                                  (templateParams == 1 ? "" : "s") + ", the pattern names " +
                                  std::to_string(patternArgs));
  }

  void impl(const facts::Impl &im, bool present) {
    if (im.trait)
      return traitImpl(im, present);
    if (llvm::is_contained(im.generics, im.target->path)) {
      for (const std::vector<std::string> &clause : im.where) {
        const bool known =
            (clause.size() == 4 && clause[1] == "has" && (clause[2] == "type" || clause[2] == "member")) ||
            (clause.size() == 4 && clause[1] == "derives" && clause[2] == "from");
        if (!known || clause[0] != im.target->path)
          problem(im.pos, "a `where` clause is `" + im.target->path + " has type NAME`, `" + im.target->path +
                              " has member NAME` or `" + im.target->path + " derives from NAME`");
      }
      for (const facts::Member &m : im.members)
        member(m, nullptr, im.generics, {});
      return;
    }
    if (!im.where.empty())
      problem(im.pos, "only a blanket rule (`impl<I> I where ...`) has `where` clauses");
    const std::string name = qualify(im.target->path);
    const auto decls = classDecls(name);
    if (decls.empty()) {
      if (present)
        problem(im.target->pos, "names no class of its header: `" + name + "`");
      return;
    }
    if (llvm::any_of(decls, [&](const CXXRecordDecl *d) { return inCheckedCode(d); }))
      checkedCode(im.target->pos, name);
    for (const facts::Member &m : im.members)
      member(m, decls.front(), im.generics, name);
  }

  void checkedCode(facts::Pos pos, const std::string &name) {
    problem(pos, "`" + name +
                     "` is declared in the code being checked: facts files describe only code reloco-tidy does not "
                     "check; annotate it in its source instead");
  }

  // The class's member functions named `name` (any, for an empty name).
  static std::vector<const FunctionDecl *> members(const CXXRecordDecl *rd, llvm::StringRef name) {
    std::vector<const FunctionDecl *> out;
    const CXXRecordDecl *def = rd->getDefinition();
    if (!def)
      return out;
    for (const Decl *d : def->decls()) {
      const FunctionDecl *fd = llvm::dyn_cast<FunctionDecl>(d);
      if (const auto *ft = llvm::dyn_cast<FunctionTemplateDecl>(d))
        fd = ft->getTemplatedDecl();
      if (fd && (name.empty() || memberName(fd) == name))
        out.push_back(fd);
    }
    return out;
  }

  // A member entry of a class (rd set), of a kind or of a blanket rule (rd null: nothing to match against).
  void member(const facts::Member &m, const CXXRecordDecl *rd, const std::vector<std::string> &outer,
              const std::string &cls) {
    if (const auto *r = std::get_if<facts::ParamRule>(&m)) {
      for (const facts::Predicate &p : r->selector.predicates)
        if (!knownPredicate(p.name))
          problem(p.pos, "unknown predicate `" + p.name + "`");
      return;
    }
    const facts::Fn &f = std::get<facts::Fn>(m);
    selector(f.selector);
    lifetimes(f, outer);
    if (!rd || f.selector.kind == facts::Selector::Kind::predicates)
      return;
    for (const facts::Name &n : f.selector.names) {
      if (!n.quoted && sets_->count(n.text))
        continue; // a set: whichever members it names
      const std::string base = baseName(n.text).str();
      std::vector<const FunctionDecl *> fds = members(rd, base);
      if (fds.empty()) {
        problem(n.pos, "`" + cls + "` has no member `" + base + "`");
        continue;
      }
      std::optional<std::vector<std::string>> pattern = patternParams(n.text);
      std::vector<const FunctionDecl *> chosen;
      for (const FunctionDecl *fd : fds)
        if ((!pattern || matchesPattern(fd, *pattern, patternConst(n.text))) && arityFits(f, fd))
          chosen.push_back(fd);
      if (chosen.empty()) {
        problem(n.pos, pattern ? "no overload of `" + cls + "::" + base + "` has the parameter types the pattern names"
                               : "no overload of `" + cls + "::" + base + "` takes " +
                                     std::to_string(plainParams(f).size()) + " parameter" +
                                     (plainParams(f).size() == 1 ? "" : "s"));
        continue;
      }
      for (const FunctionDecl *fd : chosen)
        fits(f, fd);
    }
  }

  void freeFunction(const facts::Fn &f, bool present) {
    lifetimes(f, {});
    if (f.selector.kind == facts::Selector::Kind::predicates) {
      problem(f.selector.pos, "a free function is named, not selected by predicates");
      return;
    }
    for (const facts::Name &n : f.selector.names) {
      const std::string name = qualify(baseName(n.text));
      auto it = tu_.functions.find(name);
      if (it == tu_.functions.end()) {
        if (present)
          problem(n.pos, "names no function of its header: `" + name + "`");
        continue;
      }
      std::optional<std::vector<std::string>> pattern = patternParams(n.text);
      std::vector<const FunctionDecl *> chosen;
      for (const FunctionDecl *fd : it->second)
        if ((!pattern || matchesPattern(fd, *pattern, patternConst(n.text))) && arityFits(f, fd))
          chosen.push_back(fd);
      if (chosen.empty()) {
        problem(n.pos, pattern ? "no overload of `" + name + "` has the parameter types the pattern names"
                               : "no overload of `" + name + "` takes " + std::to_string(plainParams(f).size()) +
                                     " parameter" + (plainParams(f).size() == 1 ? "" : "s"));
        continue;
      }
      for (const FunctionDecl *fd : chosen) {
        if (inCheckedCode(fd)) {
          checkedCode(n.pos, name);
          break;
        }
        fits(f, fd);
      }
    }
  }

  void selector(const facts::Selector &s) {
    for (const facts::Predicate &p : s.predicates) {
      if (!knownPredicate(p.name))
        problem(p.pos, "unknown predicate `" + p.name + "`");
      if (p.name == "returns")
        for (const facts::Name &a : p.args)
          if (!llvm::is_contained({"ref", "ptr", "value", "class", "owner", "element"}, a.text))
            problem(a.pos, "`returns(" + a.text +
                               ")` is no result shape: ref, ptr, value, class (a class by value), owner (a class of "
                               "an owning kind: owner, shared, erased) or element (a type argument of the class)");
    }
  }

  // Every lifetime the signature uses is declared by it, by its impl or class, or is 'static.
  void lifetimes(const facts::Fn &f, const std::vector<std::string> &outer) {
    auto declared = [&](const std::string &l) {
      const std::string q = "'" + l;
      // `'_`: elided, as Rust's anonymous lifetime (`-> guard<'_>`).
      return l == "static" || l == "_" || llvm::is_contained(f.generics, q) || llvm::is_contained(outer, q);
    };
    auto check = [&](const facts::Type *t, auto &self) -> void {
      if (!t)
        return;
      if (t->kind == facts::Type::Kind::ref && !t->lifetime.empty() && !declared(t->lifetime))
        problem(t->pos, "undeclared lifetime '" + t->lifetime);
      for (const facts::TypeArg &a : t->args) {
        if (!a.lifetime.empty() && !declared(a.lifetime))
          problem(t->pos, "undeclared lifetime '" + a.lifetime);
        self(a.type.get(), self);
      }
      self(t->inner.get(), self);
    };
    if (f.params)
      for (const facts::Param &p : *f.params) {
        if (!p.lifetime.empty() && !declared(p.lifetime))
          problem(p.pos, "undeclared lifetime '" + p.lifetime);
        check(p.type.get(), check);
      }
    check(f.result.get(), check);
  }

  // The signature fits the declaration (docs/reloco-tidy-facts.md, "Signatures").
  void fits(const facts::Fn &f, const FunctionDecl *fd) {
    if (!f.params)
      return;
    const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd);
    const bool instance = md && !md->isStatic() && !llvm::isa<CXXConstructorDecl>(md);
    if (hasSelf(f) && !instance)
      problem(f.params->front().pos, "`" + fd->getQualifiedNameAsString() + "` has no object: drop `self`");
    else if (!hasSelf(f) && instance && !llvm::isa<CXXDestructorDecl>(md))
      problem(f.pos, "`" + fd->getQualifiedNameAsString() +
                         "` is a member function: its first parameter is `&self`, "
                         "`&mut self` or `self`");
    if (hasSelf(f) && md && md->isConst() && f.params->front().kind == facts::Param::Kind::selfMutRef)
      ; // a const member written `&mut self`: stricter than C++ says, which an entry may be
    const std::vector<const facts::Param *> ps = plainParams(f);
    for (size_t i = 0; i < ps.size() && i < fd->getNumParams(); ++i)
      param(*ps[i], fd->getParamDecl(i), fd, ps);
    if (f.borrows && f.borrows->kind == facts::Borrows::Kind::param &&
        llvm::none_of(*f.params, [&](const facts::Param &p) {
          return p.kind == facts::Param::Kind::named && p.name == f.borrows->param;
        }))
      problem(f.pos, "the result borrows `" + f.borrows->param + "`, which is no parameter");
    if (f.result)
      result(*f.result, fd);
    // A project file refines std.rfacts only to make it stricter: what std.rfacts declares unsafe stays so, unless
    // code reloco-tidy checks says otherwise, where a reviewer sees it.
    if (f.safety == facts::Fn::Safety::safe && file_->path != stdFactsPath)
      for (const FnEntry &e : db_.rulesOf(fd))
        if (e.file && e.file->path == stdFactsPath && e.entry->safety != facts::Fn::Safety::unstated) {
          if (e.entry->safety == facts::Fn::Safety::unsafe)
            problem(f.pos, "std.rfacts declares `" + fd->getQualifiedNameAsString() + "` unsafe (" + e.entry->reason +
                               "): a project file may make a std fact stricter, not declare it safe");
          break;
        }
    if (fitted_)
      fitted_(f, fd, [&](facts::Pos pos, const std::string &message) {
        report_({file_->path, pos, message, /*contradiction=*/true});
      });
  }

  // A class the facts make a view or a writer, by value: in Rust terms, a reference (`reference_wrapper<T>`).
  bool byValueBorrow(QualType t) {
    const CXXRecordDecl *rd = t.getNonReferenceType()->getAsCXXRecordDecl();
    if (!rd)
      if (const auto *ts = t->getAs<TemplateSpecializationType>())
        if (const TemplateDecl *td = ts->getTemplateName().getAsTemplateDecl())
          rd = llvm::dyn_cast_or_null<CXXRecordDecl>(td->getTemplatedDecl());
    const llvm::StringRef kind = rd ? db_.kindOf(rd) : llvm::StringRef();
    return kind == "view" || kind == "writer";
  }

  static bool constPointee(QualType t) { return t->getPointeeType().isConstQualified(); }

  void param(const facts::Param &p, const ParmVarDecl *pd, const FunctionDecl *fd,
             const std::vector<const facts::Param *> &all) {
    const QualType t = pd->getType();
    const facts::Type &e = *p.type;
    auto misfit = [&](const std::string &want) {
      problem(e.pos, "parameter `" + p.name + "` is `" + t.getAsString() + "` in C++, which " + want);
    };
    if (t->isDependentType())
      return; // what its arguments make it, as for the result
    switch (e.kind) {
    case facts::Type::Kind::infer:
    case facts::Type::Kind::rest:
      return;
    case facts::Type::Kind::ptr:
      if (!t->isPointerType())
        misfit("is not a raw pointer");
      else if (e.mut && constPointee(t))
        misfit("points to const: write `*const`");
      return;
    case facts::Type::Kind::slice:
      misfit("a bounded slice is written behind a reference: `&[T; n]`");
      return;
    case facts::Type::Kind::ref: {
      const facts::Type &inner = *e.inner;
      if (inner.kind == facts::Type::Kind::slice) {
        if (!t->isPointerType()) {
          misfit("is not a pointer, which `&[T; n]` needs");
          return;
        }
        if (!llvm::all_of(inner.count, llvm::isDigit)) {
          const auto it = llvm::find_if(all, [&](const facts::Param *q) { return q->name == inner.count; });
          if (it == all.end()) {
            problem(inner.pos, "the element count `" + inner.count + "` is no parameter");
            return;
          }
          const unsigned index = static_cast<unsigned>(it - all.begin());
          if (index < fd->getNumParams() && !fd->getParamDecl(index)->getType()->isIntegerType())
            problem(inner.pos, "the element count `" + inner.count + "` is not an integer in C++");
        }
        return;
      }
      if (inner.kind == facts::Type::Kind::path && inner.path == "CStr") {
        if (!t->isPointerType() || !t->getPointeeType()->isAnyCharacterType() || !constPointee(t))
          misfit("is not `const char *`, which `&CStr` needs");
        return;
      }
      // Mutability is the entry's to state: `&` for a non-const pointer asserts the function never writes through
      // it (contradicted only by a visible body), and `&mut` for a const one is stricter than needed.
      if (t->isPointerType() || t->isReferenceType())
        return;
      if (byValueBorrow(t))
        return; // a view or a writer by value is a reference (`&'a T` is Copy)
      misfit("is not a reference or a pointer");
      return;
    }
    case facts::Type::Kind::path:
      break;
    }
    const std::string &n = e.path;
    if (n == "Option") {
      if (!t->isPointerType())
        misfit("is not a pointer, which `Option<&T>` needs");
      return;
    }
    if (n == "Owned") {
      if (t->isLValueReferenceType())
        misfit("is a reference: `Owned<T>` hands ownership over, by pointer or by value");
      return;
    }
    if (n == "Out") {
      if (!(t->isLValueReferenceType() || t->isPointerType()) || constPointee(t))
        misfit("is not a non-const reference or pointer, which `Out<T>` needs");
      return;
    }
    if (n == "named")
      return; // an output parameter of an algorithm, of any type
    if (t->isLValueReferenceType() && !constPointee(t)) {
      misfit("is a non-const reference: write `&mut T` (or `Out<T>`) for it");
      return;
    }
    if (primitive(n) && !t->isDependentType()) { // a dependent type is judged in its instantiations
      const QualType c = t.getNonReferenceType().getCanonicalType();
      const bool ok = (n == "bool")                ? c->isBooleanType()
                      : (n == "f32" || n == "f64") ? c->isRealFloatingType()
                                                   : c->isIntegerType() && !c->isBooleanType();
      if (!ok)
        misfit("is not of the kind `" + n + "` names");
    }
  }

  void result(const facts::Type &r, const FunctionDecl *fd) {
    const QualType t = fd->getReturnType();
    auto misfit = [&](const std::string &want) {
      problem(r.pos, "the result is `" + t.getAsString() + "` in C++, which " + want);
    };
    // A dependent type (`typename _Alloc_traits::reference` in a class template) names what its arguments make it:
    // nothing to compare the entry with here.
    if (r.kind == facts::Type::Kind::infer || t->isDependentType())
      return;
    if (r.kind == facts::Type::Kind::ref) {
      if (!t->isReferenceType() && !t->isPointerType())
        misfit("is not a reference or a pointer");
      return;
    }
    if (r.kind == facts::Type::Kind::ptr) {
      if (!t->isPointerType())
        misfit("is not a raw pointer");
      return;
    }
    if (r.kind != facts::Type::Kind::path)
      return;
    if (r.path == "Option") {
      if (!t->isPointerType())
        misfit("is not a pointer, which `Option<&T>` needs");
      return;
    }
    if (r.path == "Self" || r.path == "Owned")
      return;
    if (t->isReferenceType())
      misfit("is a reference: write `&T` or `&mut T` for it");
  }

  FactDb &db_;
  ASTContext &ctx_;
  const TuIndex &tu_;
  llvm::function_ref<bool(llvm::StringRef)> checked_;
  llvm::function_ref<void(const FactDb::Problem &)> report_;
  FactDb::Fitted fitted_;
  const FactFile *file_ = nullptr;
  const facts::Block *block_ = nullptr;
  const llvm::StringMap<FactDb::KindEntry> *kinds_ = nullptr;
  const llvm::StringMap<const facts::Set *> *sets_ = nullptr;
};

} // namespace

void FactDb::validate(ASTContext &ctx, llvm::function_ref<bool(llvm::StringRef)> checked,
                      llvm::function_ref<void(const Problem &)> report, Fitted fitted) {
  bind(ctx);
  if (stdProblem_)
    report(*stdProblem_);
  for (const Problem &p : loadProblems_)
    report(p);
  std::vector<const FactFile *> files;
  for (const FactFile *f : active_)
    if (f != std_ || validateStd_)
      files.push_back(f);
  if (files.empty())
    return;
  TuIndex tu;
  tu.add(ctx.getTranslationUnitDecl(), 0);
  const SourceManager &sm = ctx.getSourceManager();
  for (auto it = sm.fileinfo_begin(); it != sm.fileinfo_end(); ++it)
    tu.includedFiles.push_back(it->first.getName().str());
  Validator v(*this, ctx, tu, checked, report, fitted);
  for (const FactFile *f : files)
    v.file(*f, kinds_, sets_);
}

} // namespace reloco::tidy
