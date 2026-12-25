// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "FactsDsl.h"

#include "llvm/ADT/StringExtras.h"

namespace reloco::tidy::facts {
namespace {

// ---------------------------------------------------------------------------------------------------------------
// Lexer

struct Token {
  enum class Kind { ident, string, lifetime, number, punct, end } kind = Kind::end;
  std::string text; // an identifier, a string's contents (unescaped), a lifetime without its quote, or punctuation
  Pos pos;
};

class Lexer {
public:
  explicit Lexer(llvm::StringRef text) : text_(text) {}

  // All tokens, ending with `end`; or the first lexical error.
  std::variant<std::vector<Token>, Error> run() {
    std::vector<Token> out;
    for (;;) {
      if (auto e = skipSpace())
        return *e;
      Token t;
      t.pos = pos();
      if (at_ >= text_.size()) {
        t.kind = Token::Kind::end;
        out.push_back(std::move(t));
        return out;
      }
      const char c = text_[at_];
      if (llvm::isAlpha(c) || c == '_') {
        const size_t start = at_;
        while (at_ < text_.size() && (llvm::isAlnum(text_[at_]) || text_[at_] == '_'))
          advance();
        t.kind = Token::Kind::ident;
        t.text = text_.slice(start, at_).str();
      } else if (llvm::isDigit(c)) {
        const size_t start = at_;
        while (at_ < text_.size() && llvm::isDigit(text_[at_]))
          advance();
        t.kind = Token::Kind::number;
        t.text = text_.slice(start, at_).str();
      } else if (c == '"') {
        advance();
        t.kind = Token::Kind::string;
        for (;;) {
          if (at_ >= text_.size() || text_[at_] == '\n')
            return Error{t.pos, "unterminated string"};
          const char d = text_[at_];
          advance();
          if (d == '"')
            break;
          if (d == '\\') {
            if (at_ >= text_.size())
              return Error{t.pos, "unterminated string"};
            const char e = text_[at_];
            if (e != '"' && e != '\\')
              return Error{pos(), "unknown escape in a string: only \\\" and \\\\ are allowed"};
            t.text += e;
            advance();
            continue;
          }
          t.text += d;
        }
      } else if (c == '\'') {
        advance();
        const size_t start = at_;
        while (at_ < text_.size() && (llvm::isAlnum(text_[at_]) || text_[at_] == '_'))
          advance();
        if (start == at_)
          return Error{t.pos, "a lifetime needs a name after its quote"};
        t.kind = Token::Kind::lifetime;
        t.text = text_.slice(start, at_).str();
      } else {
        t.kind = Token::Kind::punct;
        for (llvm::StringRef two : {"->", "..", "::"})
          if (text_.substr(at_).starts_with(two)) {
            t.text = two.str();
            advance();
            advance();
            break;
          }
        if (t.text.empty()) {
          if (!llvm::StringRef("&*<>(){}[],;:=!+").contains(c))
            return Error{t.pos, std::string("unexpected character '") + c + "'"};
          t.text = std::string(1, c);
          advance();
        }
      }
      out.push_back(std::move(t));
    }
  }

private:
  Pos pos() const { return Pos{line_, column_}; }

  void advance() {
    if (text_[at_] == '\n') {
      ++line_;
      column_ = 1;
    } else {
      ++column_;
    }
    ++at_;
  }

  std::optional<Error> skipSpace() {
    while (at_ < text_.size()) {
      if (llvm::isSpace(text_[at_])) {
        advance();
      } else if (text_.substr(at_).starts_with("//")) {
        while (at_ < text_.size() && text_[at_] != '\n')
          advance();
      } else if (text_.substr(at_).starts_with("/*")) {
        const Pos start = pos();
        advance();
        advance();
        while (at_ < text_.size() && !text_.substr(at_).starts_with("*/"))
          advance();
        if (at_ >= text_.size())
          return Error{start, "unterminated comment"};
        advance();
        advance();
      } else {
        break;
      }
    }
    return std::nullopt;
  }

  llvm::StringRef text_;
  size_t at_ = 0;
  unsigned line_ = 1;
  unsigned column_ = 1;
};

// ---------------------------------------------------------------------------------------------------------------
// Parser

// Thrown inside the parser only, caught by parse(): the first error ends the parse.
struct Failure {
  Error error;
};

class Parser {
public:
  explicit Parser(std::vector<Token> tokens) : tokens_(std::move(tokens)) {}

  File file() {
    File f;
    while (!atEnd()) {
      if (isWord("use")) {
        f.items.push_back(use());
      } else if (isWord("unsafe")) {
        f.items.push_back(block());
      } else if (isWord("kind")) {
        f.items.push_back(kind());
      } else if (isWord("set")) {
        f.items.push_back(set());
      } else if (isWord("extern")) {
        fail("a block of facts is written `unsafe extern`: each entry in it is an assertion nothing checks");
      } else {
        fail("expected `use`, `unsafe extern`, `kind` or `set`");
      }
    }
    return f;
  }

private:
  // --- tokens ---

  const Token &peek(size_t ahead = 0) const { return tokens_[std::min(at_ + ahead, tokens_.size() - 1)]; }
  bool atEnd() const { return peek().kind == Token::Kind::end; }
  bool isPunct(llvm::StringRef p, size_t ahead = 0) const {
    return peek(ahead).kind == Token::Kind::punct && peek(ahead).text == p;
  }
  bool isWord(llvm::StringRef w, size_t ahead = 0) const {
    return peek(ahead).kind == Token::Kind::ident && peek(ahead).text == w;
  }
  bool isIdent(size_t ahead = 0) const { return peek(ahead).kind == Token::Kind::ident; }

  Token take() {
    Token t = peek();
    if (!atEnd())
      ++at_;
    return t;
  }

  [[noreturn]] void fail(const std::string &message) { throw Failure{Error{peek().pos, message}}; }
  [[noreturn]] void failAt(Pos p, const std::string &message) { throw Failure{Error{p, message}}; }

  static std::string describe(const Token &t) {
    switch (t.kind) {
    case Token::Kind::end:
      return "the end of the file";
    case Token::Kind::string:
      return "a string";
    case Token::Kind::lifetime:
      return "'" + t.text;
    default:
      return "'" + t.text + "'";
    }
  }

  void expect(llvm::StringRef p) {
    if (!isPunct(p))
      fail("expected '" + p.str() + "', found " + describe(peek()));
    take();
  }
  bool accept(llvm::StringRef p) {
    if (!isPunct(p))
      return false;
    take();
    return true;
  }
  void expectWord(llvm::StringRef w) {
    if (!isWord(w))
      fail("expected `" + w.str() + "`, found " + describe(peek()));
    take();
  }
  std::string ident(llvm::StringRef what) {
    if (!isIdent())
      fail("expected " + what.str() + ", found " + describe(peek()));
    return take().text;
  }
  std::string string(llvm::StringRef what) {
    if (peek().kind != Token::Kind::string)
      fail("expected " + what.str() + " (a string), found " + describe(peek()));
    return take().text;
  }
  std::string path(llvm::StringRef what) {
    std::string p = ident(what);
    while (isPunct("::")) {
      take();
      p += "::" + ident("a name after '::'");
    }
    return p;
  }

  // An identifier, a path or a quoted name.
  Name name(llvm::StringRef what) {
    Name n;
    n.pos = peek().pos;
    if (peek().kind == Token::Kind::string) {
      n.text = take().text;
      n.quoted = true;
      return n;
    }
    n.text = path(what);
    return n;
  }

  // `a, b, "c"` up to `close`; empty lists are allowed.
  std::vector<Name> names(llvm::StringRef close, llvm::StringRef what) {
    std::vector<Name> out;
    while (!isPunct(close)) {
      out.push_back(name(what));
      if (!accept(","))
        break;
    }
    expect(close);
    return out;
  }

  // --- top level ---

  Use use() {
    Use u;
    u.pos = take().pos;
    u.path = string("the path of a facts file");
    expect(";");
    return u;
  }

  Block block() {
    Block b;
    b.pos = take().pos;
    expectWord("extern");
    const Pos abi = peek().pos;
    b.abi = string("the language of the declarations, \"C\" or \"C++\"");
    if (b.abi != "C" && b.abi != "C++")
      failAt(abi, "a block declares \"C\" or \"C++\" code, not \"" + b.abi + "\"");
    if (isWord("namespace")) {
      if (b.abi == "C")
        fail("C declarations have no namespace");
      take();
      b.ns = path("a namespace");
    }
    if (isWord("in")) {
      take();
      b.header = string("the header that declares the block's entries");
      if (b.header.empty())
        fail("an empty header name");
    }
    expect("{");
    while (!isPunct("}")) {
      if (atEnd())
        failAt(b.pos, "this block has no closing '}'");
      b.items.push_back(item(b.abi == "C"));
    }
    expect("}");
    return b;
  }

  Item item(bool c) {
    if (isWord("class")) {
      if (c)
        fail("C has no classes: declare a C struct or handle with `type`");
      return klass(false);
    }
    if (isWord("type"))
      return klass(true);
    if (isWord("impl")) {
      if (c)
        fail("C has no member functions: declare free functions");
      return impl();
    }
    if (isWord("kind"))
      return kind();
    if (isWord("set"))
      return set();
    if (isWord("safe") || isWord("unsafe") || isWord("fn")) {
      Fn f = fn(true);
      return f;
    }
    fail("expected `class`, `type`, `impl`, `kind`, `set` or a function, found " + describe(peek()));
  }

  // `<'a, T, N>` after a name.
  std::vector<std::string> generics() {
    std::vector<std::string> out;
    if (!accept("<"))
      return out;
    while (!isPunct(">")) {
      if (peek().kind == Token::Kind::lifetime)
        out.push_back("'" + take().text);
      else
        out.push_back(ident("a generic parameter"));
      if (!accept(","))
        break;
    }
    expect(">");
    return out;
  }

  // `<'a, T, &U, &mut V>` after a class name: parameters, or patterns of the specializations it describes.
  void classGenerics(Class &k) {
    if (!accept("<"))
      return;
    while (!isPunct(">")) {
      if (peek().kind == Token::Kind::lifetime) {
        k.generics.push_back("'" + take().text);
        k.pattern.emplace_back();
      } else {
        TypePtr t = type();
        if (t->kind == Type::Kind::path && t->args.empty() && !t->call && !t->constant) {
          k.generics.push_back(t->path);
          k.pattern.emplace_back();
        } else if (t->kind == Type::Kind::ref && t->lifetime.empty() && t->inner &&
                   t->inner->kind == Type::Kind::path && t->inner->args.empty() && !t->inner->call) {
          k.generics.push_back(t->inner->path);
          k.pattern.push_back(std::move(t));
        } else {
          failAt(t->pos, "a class parameter is a name, a lifetime, or a reference pattern (`&T`, `&mut T`)");
        }
      }
      if (!accept(","))
        break;
    }
    expect(">");
    if (llvm::none_of(k.pattern, [](const TypePtr &p) { return p != nullptr; }))
      k.pattern.clear();
  }

  std::vector<Bound> bounds() {
    std::vector<Bound> out;
    if (!accept(":"))
      return out;
    do
      out.push_back(bound(accept("!"), type()));
    while (accept(","));
    return out;
  }

  // A kind or a trait, its `!` already read; a negated trait may say why (`!Send("why")`).
  Bound bound(bool negated, TypePtr type) {
    Bound b;
    b.negated = negated;
    b.type = std::move(type);
    if (b.type->kind != Type::Kind::path || b.type->constant)
      failAt(b.type->pos, "a bound is a kind or a trait name");
    if (b.type->call) {
      if (!b.negated || b.type->call->size() != 1 || !b.type->call->front().quoted)
        failAt(b.type->pos, "only a negated trait takes an argument: the reason it does not hold, `!Send(\"why\")`");
      b.reason = b.type->call->front().text;
      if (llvm::StringRef(b.reason).trim().empty())
        failAt(b.type->pos, "an empty reason");
      b.type->call.reset();
    }
    return b;
  }

  Class klass(bool cType) {
    Class k;
    k.cType = cType;
    k.pos = take().pos;
    k.name = name(cType ? "a type name" : "a class name");
    if (!cType)
      classGenerics(k);
    k.bounds = bounds();
    if (isPunct("{")) {
      if (cType)
        fail("a C type has no members");
      k.members = members();
    } else {
      expect(";");
    }
    return k;
  }

  Impl impl() {
    Impl i;
    i.pos = take().pos;
    i.generics = generics();
    // `impl<T> Send for span<T>`, `impl<T> !Send("why") for ...`: a trait impl, with no members.
    if (accept("!")) {
      i.trait = bound(true, type());
      if (!isWord("for"))
        fail("expected `for` and the type the trait impl is for");
    } else {
      i.target = type();
      if (isWord("for"))
        i.trait = bound(false, std::move(i.target));
    }
    if (i.trait) {
      take();
      i.target = type();
      if (i.target->kind != Type::Kind::path || i.target->constant)
        failAt(i.target->pos, "a trait impl is for a class, with a pattern of its template arguments");
    }
    if (isWord("where")) {
      take();
      do {
        std::vector<std::string> clause;
        while (!isPunct(",") && !isPunct("{") && !isPunct(";")) {
          if (atEnd())
            fail(i.trait ? "a `where` clause ends at ';'" : "a `where` clause ends at '{'");
          const Token t = take();
          clause.push_back(t.kind == Token::Kind::string ? "\"" + t.text + "\"" : t.text);
        }
        if (clause.empty())
          fail("an empty `where` clause");
        i.where.push_back(std::move(clause));
      } while (accept(","));
    }
    if (i.trait)
      expect(";");
    else
      i.members = members();
    return i;
  }

  Kind kind() {
    Kind k;
    k.pos = take().pos;
    k.name = ident("a kind name");
    k.generics = generics();
    k.bounds = bounds();
    // `kind owning: owner, access;`: a kind made of others, with no rules of its own.
    if (isPunct(";")) {
      if (k.bounds.empty())
        fail("a kind without rules of its own names the kinds it is made of");
      take();
      return k;
    }
    k.members = members();
    return k;
  }

  Set set() {
    Set s;
    s.pos = take().pos;
    s.name = ident("a set name");
    expect("=");
    expect("{");
    s.names = names("}", "a member name");
    expect(";");
    return s;
  }

  std::vector<Member> members() {
    std::vector<Member> out;
    const Pos open = peek().pos;
    expect("{");
    while (!isPunct("}")) {
      if (atEnd())
        failAt(open, "this '{' has no closing '}'");
      if (isWord("param"))
        out.push_back(paramRule());
      else if (isWord("safe") || isWord("unsafe") || isWord("fn"))
        out.push_back(fn(false));
      else
        fail("expected a function or `param`, found " + describe(peek()));
    }
    expect("}");
    return out;
  }

  // `param (element) carries;`, `param (position, count) borrows nothing;`
  ParamRule paramRule() {
    ParamRule r;
    r.pos = take().pos;
    if (!isPunct("("))
      fail("a parameter rule selects parameters by predicates in parentheses: `param (element) carries;`");
    r.selector = selector();
    while (!isPunct(";")) {
      if (!isIdent())
        fail("expected ';' after a parameter rule, found " + describe(peek()));
      r.effects.push_back(modifier());
    }
    if (r.effects.empty())
      failAt(r.pos, "a parameter rule says what the parameters do: `carries`, `borrows nothing`, ...");
    expect(";");
    return r;
  }

  // --- selectors, functions ---

  Selector selector() {
    Selector s;
    s.pos = peek().pos;
    if (accept("{")) {
      s.kind = Selector::Kind::names;
      s.names = names("}", "a member name");
      if (s.names.empty())
        failAt(s.pos, "an empty set of names selects nothing");
      return s;
    }
    if (accept("(")) {
      s.kind = Selector::Kind::predicates;
      while (!isPunct(")")) {
        Predicate p;
        p.pos = peek().pos;
        p.name = ident("a predicate");
        if (accept("(")) {
          p.hasArgs = true;
          p.args = names(")", "a predicate argument");
        }
        s.predicates.push_back(std::move(p));
        if (!accept(","))
          break;
      }
      expect(")");
      if (s.predicates.empty())
        failAt(s.pos, "an empty predicate list selects nothing");
      return s;
    }
    s.kind = Selector::Kind::name;
    s.names.push_back(name("a function name"));
    return s;
  }

  Fn fn(bool topLevel) {
    Fn f;
    f.pos = peek().pos;
    if (isWord("safe")) {
      take();
      f.safety = Fn::Safety::safe;
    } else if (isWord("unsafe")) {
      take();
      f.safety = Fn::Safety::unsafe;
      expect("(");
      f.reason = string("the reason the function is unsafe to call");
      if (llvm::StringRef(f.reason).trim().empty())
        fail("an unsafe function needs a reason");
      expect(")");
    }
    expectWord("fn");
    if (topLevel && f.safety == Fn::Safety::unstated)
      failAt(f.pos, "a function in an extern block is declared `safe fn` or `unsafe(\"why\") fn`, as in Rust 2024");
    f.selector = selector();
    f.generics = generics();
    if (isPunct("("))
      f.params = params();
    // Without a parameter list a rule states only its result: `fn (returns(ref)) -> borrows self;`.
    if (accept("->"))
      result(f);
    while (!isPunct(";")) {
      if (!isIdent())
        fail("expected ';' after a function, found " + describe(peek()));
      f.modifiers.push_back(modifier());
    }
    expect(";");
    return f;
  }

  std::vector<Param> params() {
    std::vector<Param> out;
    expect("(");
    while (!isPunct(")")) {
      out.push_back(param(out.empty()));
      if (!accept(","))
        break;
    }
    expect(")");
    return out;
  }

  Param param(bool first) {
    Param p;
    p.pos = peek().pos;
    if (accept("..")) {
      p.kind = Param::Kind::rest;
      return p;
    }
    // `&self`, `&'a self`, `&mut self`, `&'a mut self`, `self`
    if (isPunct("&")) {
      size_t ahead = 1;
      std::string lifetime;
      if (peek(ahead).kind == Token::Kind::lifetime)
        lifetime = peek(ahead++).text;
      const bool mut = isWord("mut", ahead);
      if (mut)
        ++ahead;
      if (isWord("self", ahead)) {
        if (!first)
          fail("`self` is the first parameter");
        at_ += ahead + 1;
        p.kind = mut ? Param::Kind::selfMutRef : Param::Kind::selfRef;
        p.lifetime = lifetime;
        return p;
      }
    }
    if (isWord("self")) {
      if (!first)
        fail("`self` is the first parameter");
      take();
      p.kind = Param::Kind::self;
      return p;
    }
    p.kind = Param::Kind::named;
    p.name = ident("a parameter name");
    expect(":");
    p.type = type();
    return p;
  }

  void result(Fn &f) {
    if (isWord("borrows")) {
      take();
      Borrows b;
      if (accept("*")) {
        expectWord("self");
        b.kind = Borrows::Kind::selfsBorrows;
      } else if (isWord("self")) {
        take();
        b.kind = Borrows::Kind::self;
      } else {
        b.kind = Borrows::Kind::param;
        b.param = ident("`self`, `*self` or a parameter name");
      }
      f.borrows = b;
      return;
    }
    f.result = type();
  }

  Modifier modifier() {
    Modifier m;
    m.pos = peek().pos;
    m.name = ident("a modifier");
    if (m.name == "builds") {
      m.type = type();
      if (!m.type->call)
        failAt(m.type->pos, "`builds T(args)` names the arguments the element is built from");
      return m;
    }
    // `borrows nothing`: two words
    if (m.name == "borrows") {
      m.name += " " + ident("`nothing` after `borrows`");
      return m;
    }
    if (accept("(")) {
      m.hasArgs = true;
      m.args = names(")", "a modifier argument");
    }
    return m;
  }

  // --- types ---

  TypePtr type() {
    auto t = std::make_unique<Type>();
    t->pos = peek().pos;
    if (accept("&")) {
      t->kind = Type::Kind::ref;
      if (peek().kind == Token::Kind::lifetime)
        t->lifetime = take().text;
      if (isWord("mut")) {
        take();
        t->mut = true;
      }
      t->inner = type();
      return t;
    }
    if (accept("*")) {
      t->kind = Type::Kind::ptr;
      if (isWord("mut"))
        t->mut = true;
      else if (!isWord("const"))
        fail("a raw pointer is `*const T` or `*mut T`");
      take();
      t->inner = type();
      return t;
    }
    if (accept("[")) {
      t->kind = Type::Kind::slice;
      t->inner = type();
      expect(";");
      if (peek().kind == Token::Kind::number || isIdent())
        t->count = take().text;
      else
        fail("expected the element count: a parameter name or a number");
      expect("]");
      return t;
    }
    if (accept("..")) {
      t->kind = Type::Kind::rest;
      return t;
    }
    if (isWord("_")) {
      take();
      t->kind = Type::Kind::infer;
      return t;
    }
    t->kind = Type::Kind::path;
    if (isWord("const")) { // `const T` in a type pattern
      take();
      t->constant = true;
    }
    t->path = path("a type");
    if (accept("<")) {
      while (!isPunct(">")) {
        TypeArg a;
        if (peek().kind == Token::Kind::lifetime) {
          a.lifetime = take().text;
        } else if (isIdent() && isPunct("=", 1)) {
          a.key = take().text;
          take();
          a.type = type();
        } else {
          a.type = type();
        }
        t->args.push_back(std::move(a));
        if (!accept(","))
          break;
      }
      expect(">");
    }
    if (accept("("))
      t->call = names(")", "an argument name");
    return t;
  }

  std::vector<Token> tokens_;
  size_t at_ = 0;
};

// ---------------------------------------------------------------------------------------------------------------
// Printer

class Printer {
public:
  explicit Printer(llvm::raw_ostream &os) : os_(os) {}

  void file(const File &f) {
    for (const TopItem &item : f.items) {
      if (const auto *u = std::get_if<Use>(&item)) {
        os_ << "use " << quote(u->path) << ";\n";
      } else if (const auto *b = std::get_if<Block>(&item)) {
        os_ << "unsafe extern " << quote(b->abi);
        if (!b->ns.empty())
          os_ << " namespace " << b->ns;
        if (!b->header.empty())
          os_ << " in " << quote(b->header);
        os_ << " {\n";
        for (const Item &i : b->items)
          this->item(i, 1);
        os_ << "}\n";
      } else if (const auto *k = std::get_if<Kind>(&item)) {
        kind(*k, 0);
      } else if (const auto *s = std::get_if<Set>(&item)) {
        set(*s, 0);
      }
    }
  }

private:
  static std::string quote(llvm::StringRef s) {
    std::string out = "\"";
    for (char c : s) {
      if (c == '"' || c == '\\')
        out += '\\';
      out += c;
    }
    return out + "\"";
  }

  void indent(int depth) {
    for (int i = 0; i < depth; ++i)
      os_ << "  ";
  }

  void name(const Name &n) { os_ << (n.quoted ? quote(n.text) : n.text); }

  void names(const std::vector<Name> &ns) {
    for (size_t i = 0; i < ns.size(); ++i) {
      if (i)
        os_ << ", ";
      name(ns[i]);
    }
  }

  void generics(const std::vector<std::string> &g) {
    if (g.empty())
      return;
    os_ << "<" << llvm::join(g, ", ") << ">";
  }

  void type(const Type &t) {
    switch (t.kind) {
    case Type::Kind::ref:
      os_ << "&";
      if (!t.lifetime.empty())
        os_ << "'" << t.lifetime << " ";
      if (t.mut)
        os_ << "mut ";
      type(*t.inner);
      return;
    case Type::Kind::ptr:
      os_ << (t.mut ? "*mut " : "*const ");
      type(*t.inner);
      return;
    case Type::Kind::slice:
      os_ << "[";
      type(*t.inner);
      os_ << "; " << t.count << "]";
      return;
    case Type::Kind::infer:
      os_ << "_";
      return;
    case Type::Kind::rest:
      os_ << "..";
      return;
    case Type::Kind::path:
      break;
    }
    if (t.constant)
      os_ << "const ";
    os_ << t.path;
    if (!t.args.empty()) {
      os_ << "<";
      for (size_t i = 0; i < t.args.size(); ++i) {
        if (i)
          os_ << ", ";
        const TypeArg &a = t.args[i];
        if (!a.lifetime.empty()) {
          os_ << "'" << a.lifetime;
          continue;
        }
        if (!a.key.empty())
          os_ << a.key << " = ";
        type(*a.type);
      }
      os_ << ">";
    }
    if (t.call) {
      os_ << "(";
      names(*t.call);
      os_ << ")";
    }
  }

  void bounds(const std::vector<Bound> &bs) {
    if (bs.empty())
      return;
    os_ << ": ";
    for (size_t i = 0; i < bs.size(); ++i) {
      if (i)
        os_ << ", ";
      bound(bs[i]);
    }
  }

  void bound(const Bound &b) {
    if (b.negated)
      os_ << "!";
    type(*b.type);
    if (!b.reason.empty())
      os_ << "(" << quote(b.reason) << ")";
  }

  void selector(const Selector &s) {
    switch (s.kind) {
    case Selector::Kind::name:
      name(s.names.front());
      return;
    case Selector::Kind::names:
      os_ << "{ ";
      names(s.names);
      os_ << " }";
      return;
    case Selector::Kind::predicates:
      os_ << "(";
      for (size_t i = 0; i < s.predicates.size(); ++i) {
        if (i)
          os_ << ", ";
        const Predicate &p = s.predicates[i];
        os_ << p.name;
        if (p.hasArgs) {
          os_ << "(";
          names(p.args);
          os_ << ")";
        }
      }
      os_ << ")";
      return;
    }
  }

  void modifier(const Modifier &m) {
    os_ << " " << m.name;
    if (m.type) {
      os_ << " ";
      type(*m.type);
      return;
    }
    if (m.hasArgs) {
      os_ << "(";
      names(m.args);
      os_ << ")";
    }
  }

  void fn(const Fn &f, int depth) {
    indent(depth);
    if (f.safety == Fn::Safety::safe)
      os_ << "safe ";
    else if (f.safety == Fn::Safety::unsafe)
      os_ << "unsafe(" << quote(f.reason) << ") ";
    os_ << "fn ";
    selector(f.selector);
    generics(f.generics);
    if (f.params) {
      os_ << "(";
      for (size_t i = 0; i < f.params->size(); ++i) {
        if (i)
          os_ << ", ";
        const Param &p = (*f.params)[i];
        switch (p.kind) {
        case Param::Kind::self:
          os_ << "self";
          break;
        case Param::Kind::selfRef:
        case Param::Kind::selfMutRef:
          os_ << "&";
          if (!p.lifetime.empty())
            os_ << "'" << p.lifetime << " ";
          os_ << (p.kind == Param::Kind::selfMutRef ? "mut self" : "self");
          break;
        case Param::Kind::rest:
          os_ << "..";
          break;
        case Param::Kind::named:
          os_ << p.name << ": ";
          type(*p.type);
          break;
        }
      }
      os_ << ")";
    }
    {
      if (f.borrows) {
        os_ << " -> borrows ";
        switch (f.borrows->kind) {
        case Borrows::Kind::self:
          os_ << "self";
          break;
        case Borrows::Kind::selfsBorrows:
          os_ << "*self";
          break;
        case Borrows::Kind::param:
          os_ << f.borrows->param;
          break;
        }
      } else if (f.result) {
        os_ << " -> ";
        type(*f.result);
      }
    }
    for (const Modifier &m : f.modifiers)
      modifier(m);
    os_ << ";\n";
  }

  void members(const std::vector<Member> &ms, int depth) {
    os_ << " {\n";
    for (const Member &m : ms) {
      if (const auto *f = std::get_if<Fn>(&m)) {
        fn(*f, depth + 1);
      } else if (const auto *r = std::get_if<ParamRule>(&m)) {
        indent(depth + 1);
        os_ << "param ";
        selector(r->selector);
        for (const Modifier &e : r->effects)
          modifier(e);
        os_ << ";\n";
      }
    }
    indent(depth);
    os_ << "}\n";
  }

  void kind(const Kind &k, int depth) {
    indent(depth);
    os_ << "kind " << k.name;
    generics(k.generics);
    bounds(k.bounds);
    if (k.members.empty() && !k.bounds.empty())
      os_ << ";\n";
    else
      members(k.members, depth);
  }

  void set(const Set &s, int depth) {
    indent(depth);
    os_ << "set " << s.name << " = {";
    if (!s.names.empty()) {
      os_ << " ";
      names(s.names);
      os_ << " ";
    }
    os_ << "};\n";
  }

  void item(const Item &i, int depth) {
    if (const auto *k = std::get_if<Class>(&i)) {
      indent(depth);
      os_ << (k->cType ? "type " : "class ");
      name(k->name);
      if (k->pattern.empty()) {
        generics(k->generics);
      } else {
        os_ << "<";
        for (size_t g = 0; g < k->generics.size(); ++g) {
          if (g)
            os_ << ", ";
          if (k->pattern[g])
            type(*k->pattern[g]);
          else
            os_ << k->generics[g];
        }
        os_ << ">";
      }
      bounds(k->bounds);
      if (k->members)
        members(*k->members, depth);
      else
        os_ << ";\n";
    } else if (const auto *im = std::get_if<Impl>(&i)) {
      indent(depth);
      os_ << "impl";
      generics(im->generics);
      os_ << " ";
      if (im->trait) {
        bound(*im->trait);
        os_ << " for ";
      }
      type(*im->target);
      for (size_t c = 0; c < im->where.size(); ++c) {
        os_ << (c ? ", " : " where ");
        for (size_t w = 0; w < im->where[c].size(); ++w)
          os_ << (w && im->where[c][w] != ":" ? " " : "") << im->where[c][w];
      }
      if (im->trait)
        os_ << ";\n";
      else
        members(im->members, depth);
    } else if (const auto *f = std::get_if<Fn>(&i)) {
      fn(*f, depth);
    } else if (const auto *k = std::get_if<Kind>(&i)) {
      kind(*k, depth);
    } else if (const auto *s = std::get_if<Set>(&i)) {
      set(*s, depth);
    }
  }

  llvm::raw_ostream &os_;
};

} // namespace

std::variant<File, Error> parse(llvm::StringRef text) {
  auto lexed = Lexer(text).run();
  if (auto *e = std::get_if<Error>(&lexed))
    return *e;
  try {
    return Parser(std::move(std::get<std::vector<Token>>(lexed))).file();
  } catch (const Failure &f) {
    return f.error;
  }
}

void print(const File &file, llvm::raw_ostream &os) { Printer(os).file(file); }

} // namespace reloco::tidy::facts
