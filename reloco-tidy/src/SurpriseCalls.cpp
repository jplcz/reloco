// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// reloco-surprise, rule P4: what C functions return and count, also in unsafe code, where nothing else looks.

#include "SurpriseCheck.h"
#include "SurpriseTypes.h"

#include "Ranges.h"

#include "clang/AST/ExprCXX.h"
#include "clang/AST/ParentMapContext.h"
#include "clang/AST/RecursiveASTVisitor.h"

using namespace clang;

namespace reloco::tidy {
namespace {

// A call of a C function, or of its twin in std.
const CallExpr *cCall(const Expr *e, llvm::ArrayRef<llvm::StringRef> names) {
  const auto *c = llvm::dyn_cast<CallExpr>(e->IgnoreParenCasts());
  const FunctionDecl *fd = c ? c->getDirectCallee() : nullptr;
  return fd && !llvm::isa<CXXMethodDecl>(fd) && fd->getDeclName().isIdentifier() &&
                 (fd->isExternC() || fd->isInStdNamespace()) && llvm::is_contained(names, fd->getName())
             ? c
             : nullptr;
}

const VarDecl *localOf(const Expr *e) {
  const auto *d = llvm::dyn_cast<DeclRefExpr>(e->IgnoreParenCasts());
  const auto *v = d ? llvm::dyn_cast<VarDecl>(d->getDecl()) : nullptr;
  return v && v->hasLocalStorage() ? v : nullptr;
}

const FunctionDecl *functionOf(const Expr *e, ASTContext &ctx) {
  for (DynTypedNodeList p = ctx.getParents(*e); !p.empty(); p = ctx.getParents(p[0]))
    if (const auto *f = p[0].get<FunctionDecl>())
      return f;
  return nullptr;
}

// What a local is set to where it is declared, if nothing but that and conditions concern it later.
const Expr *setOnce(const Expr *e, ASTContext &ctx, Changes &changes) {
  const VarDecl *v = localOf(e);
  if (!v || !v->hasInit() || llvm::isa<ParmVarDecl>(v))
    return nullptr;
  const FunctionDecl *fn = functionOf(e, ctx);
  return fn && fn->getBody() && changes.of(fn->getBody(), v).empty() ? v->getInit() : nullptr;
}

// Give -1 for an error, and otherwise how much.
constexpr llvm::StringRef counting[] = {"read",     "pread",      "readv",    "recv",    "recvfrom", "recvmsg",
                                        "write",    "pwrite",     "writev",   "send",    "sendto",   "sendmsg",
                                        "readlink", "readlinkat", "sendfile", "getline", "splice",   "getdelim"};
constexpr llvm::StringRef filling[] = {"read", "pread", "recv", "recvfrom", "readlink", "readlinkat"};
constexpr llvm::StringRef descriptors[] = {
    "open",    "openat", "creat",   "socket", "accept", "accept4",      "dup",      "epoll_create", "epoll_create1",
    "eventfd", "kqueue", "mkstemp", "dirfd",  "fileno", "inotify_init", "shm_open", "memfd_create"};

// The value as it comes from the call, or from a local that holds it and that nobody has compared yet.
const CallExpr *unchecked(const Expr *e, llvm::ArrayRef<llvm::StringRef> names, ASTContext &ctx, Changes &changes) {
  if (const CallExpr *c = cCall(e, names))
    return c;
  const Expr *init = setOnce(e, ctx, changes);
  const CallExpr *c = init ? cCall(init, names) : nullptr;
  return c && !comparedBefore(localOf(e), e, ctx) ? c : nullptr;
}

const CallExpr *held(const Expr *e, llvm::ArrayRef<llvm::StringRef> names, ASTContext &ctx, Changes &changes) {
  if (const CallExpr *c = cCall(e, names))
    return c;
  const Expr *init = setOnce(e, ctx, changes);
  return init ? cCall(init, names) : nullptr;
}

bool sizeofOf(const Expr *e, const ValueDecl *d) {
  const auto *s = llvm::dyn_cast<UnaryExprOrTypeTraitExpr>(e->IgnoreParenCasts());
  if (!s || s->getKind() != UETT_SizeOf || s->isArgumentType())
    return false;
  const auto *r = llvm::dyn_cast<DeclRefExpr>(s->getArgumentExpr()->IgnoreParens());
  return r && r->getDecl() == d;
}

const ValueDecl *named(const Expr *e) {
  const auto *d = llvm::dyn_cast<DeclRefExpr>(e->IgnoreParenCasts());
  return d ? d->getDecl() : nullptr;
}

// The object whose `data()` this is, or the pointer itself.
const ValueDecl *bytesOf(const Expr *e) {
  e = e->IgnoreParenCasts();
  if (const auto *m = llvm::dyn_cast<CXXMemberCallExpr>(e);
      m && m->getMethodDecl() && m->getMethodDecl()->getDeclName().isIdentifier() &&
      llvm::is_contained({"data", "c_str", "unsafe_data"}, m->getMethodDecl()->getName()))
    e = m->getImplicitObjectArgument();
  return named(e);
}

// `x.size()`, `strlen(x)`: how long x is.
const ValueDecl *lengthOf(const Expr *e) {
  e = e->IgnoreParenCasts();
  if (const CallExpr *c = cCall(e, {"strlen"}); c && c->getNumArgs() == 1)
    return bytesOf(c->getArg(0));
  const auto *m = llvm::dyn_cast<CXXMemberCallExpr>(e);
  return m && m->getMethodDecl() && m->getMethodDecl()->getDeclName().isIdentifier() &&
                 llvm::is_contained({"size", "length"}, m->getMethodDecl()->getName())
             ? named(m->getImplicitObjectArgument())
             : nullptr;
}

// Whether the function asks for the length of @p d in a comparison, before @p at.
bool lengthCompared(const ValueDecl *d, const Expr *at, ASTContext &ctx) {
  struct V : RecursiveASTVisitor<V> {
    const ValueDecl *d = nullptr;
    const Expr *at = nullptr;
    bool found = false;
    bool VisitBinaryOperator(BinaryOperator *b) {
      if (b->isComparisonOp() && b->getBeginLoc() < at->getBeginLoc())
        for (const Expr *side : {b->getLHS(), b->getRHS()})
          found |= lengthOf(side) == d;
      return !found;
    }
  } v;
  const FunctionDecl *fn = functionOf(at, ctx);
  v.d = d;
  v.at = at;
  if (fn && fn->getBody())
    v.TraverseStmt(fn->getBody());
  return v.found;
}

} // namespace

// `p == nullptr` with a p from mmap, `!fd`, `pthread_mutex_lock(&m) < 0`: another number means an error.
void SurpriseCheck::errorNumber(const Expr *whole, ASTContext &ctx) {
  const Expr *value = nullptr;
  bool zero = false; // compared with 0, or asked for being true
  bool below = false;
  SourceLocation at = whole->getExprLoc();
  if (const auto *b = llvm::dyn_cast<BinaryOperator>(whole)) {
    Expr::EvalResult r;
    if (b->getRHS()->isValueDependent() || b->getLHS()->isValueDependent())
      return;
    value = b->getLHS();
    const bool null = b->getRHS()->isNullPointerConstant(ctx, Expr::NPC_ValueDependentIsNotNull) != Expr::NPCK_NotNull;
    const bool number = b->getRHS()->EvaluateAsInt(r, ctx) && r.Val.isInt();
    zero = b->isEqualityOp() && null;
    below = number && ((b->getOpcode() == BO_LT && r.Val.getInt() == 0) ||
                       (b->isEqualityOp() && r.Val.getInt().isSigned() && r.Val.getInt() == -1));
  } else if (const auto *c = llvm::dyn_cast<ImplicitCastExpr>(whole)) {
    value = c->getSubExpr();
    zero = true;
  }
  if (!value || (!zero && !below))
    return;
  if (zero && held(value, {"mmap", "mmap64", "mremap", "shmat"}, ctx, changes(ctx)) && once(at)) {
    diag(at, "%0 returns MAP_FAILED for an error, which is -1 and not null: compare it with that")
        << held(value, {"mmap", "mmap64", "mremap", "shmat"}, ctx, changes(ctx))->getDirectCallee();
  } else if (const CallExpr *c =
                 zero && value->getType()->isIntegerType() ? unchecked(value, descriptors, ctx, changes(ctx)) : nullptr;
             c && once(at)) {
    diag(at, "%0 returns -1 for an error, which is true, and 0 is a descriptor like any other: compare it with 0 by <")
        << c->getDirectCallee();
  } else if (below) {
    const auto *c = llvm::dyn_cast<CallExpr>(value->IgnoreParenCasts());
    if (const Expr *init = c ? nullptr : setOnce(value, ctx, changes(ctx)))
      c = llvm::dyn_cast<CallExpr>(init->IgnoreParenCasts());
    const FunctionDecl *fd = c ? c->getDirectCallee() : nullptr;
    if (fd && fd->isExternC() && fd->getDeclName().isIdentifier() && fd->getReturnType()->isIntegerType() &&
        (fd->getName().starts_with("pthread_") || fd->getName().starts_with("posix_")) &&
        ctx.getSourceManager().isInSystemHeader(fd->getLocation()) &&
        !llvm::is_contained({"posix_openpt"}, fd->getName()) && once(at))
      diag(at, "%0 returns the number of the error, which is above 0, and never one below: compare it with 0 by !=")
          << fd;
  }
}

// `size_t n = read(..)`, `at += read(..)`, `b[n] = 0`: -1 becomes a very large length.
void SurpriseCheck::errorAsLength(const CastExpr *cast, ASTContext &ctx) {
  const Expr *from = cast->getSubExpr();
  if (cast->isValueDependent() || !from->getType()->isSignedIntegerType() ||
      !cast->getType()->isUnsignedIntegerType() || cast->getType()->isBooleanType())
    return;
  const CallExpr *c = unchecked(from, counting, ctx, changes(ctx));
  if (const CallExpr *text = localOf(from) ? unchecked(from, {"snprintf", "vsnprintf"}, ctx, changes(ctx)) : nullptr;
      text && once(cast->getExprLoc()))
    diag(cast->getExprLoc(), "%0 returns the length that the whole text has, also if it did not fit, or -1: compare it "
                             "with the size of the buffer before it is used as a length")
        << text->getDirectCallee();
  if (c && once(cast->getExprLoc()))
    diag(cast->getExprLoc(), "%0 returns -1 for an error, and as %1 that is a very large length: compare it with 0 "
                             "before the conversion")
        << c->getDirectCallee() << cast->getType();
}

void SurpriseCheck::lastByte(const ArraySubscriptExpr *a, ASTContext &ctx) {
  if (a->isValueDependent())
    return;
  const Expr *index = a->getIdx();
  // `line[strlen(line) - 1]`
  if (const auto *b = llvm::dyn_cast<BinaryOperator>(index->IgnoreParenCasts()); b && b->getOpcode() == BO_Sub) {
    const CallExpr *len = held(b->getLHS(), {"strlen"}, ctx, changes(ctx));
    const VarDecl *v = localOf(b->getLHS());
    if (!len)
      return;
    const ValueDecl *of = bytesOf(len->getArg(0));
    if (!(v && comparedBefore(v, a, ctx)) && !(of && lengthCompared(of, a, ctx)) && once(a->getExprLoc()))
      diag(a->getExprLoc(), "an empty text has the length 0, and this is then the byte in front of it, or one far "
                            "away: ask for the length first");
    return;
  }
  const ValueDecl *array = named(a->getBase());
  if (!array || !array->getType()->isConstantArrayType())
    return;
  // `n = read(fd, b, sizeof(b)); b[n] = 0;`
  if (const CallExpr *c = unchecked(index, counting, ctx, changes(ctx))) {
    if (once(a->getExprLoc()))
      diag(a->getExprLoc(), "%0 returns -1 if it fails: compare it with 0 before it is an index")
          << c->getDirectCallee();
    return;
  }
  const CallExpr *c = held(index, filling, ctx, changes(ctx));
  if (c && llvm::any_of(c->arguments(), [&](const Expr *x) { return sizeofOf(x, array); }) &&
      !Ranges(ctx, changes(ctx), index).checkedAbove(index) && once(a->getExprLoc()))
    diag(a->getExprLoc(), "%0 may fill the whole of %1, and this is then one behind its end: leave room for one more, "
                          "with sizeof(..) - 1")
        << c->getDirectCallee() << array;
}

void SurpriseCheck::cFunction(const CallExpr *c, ASTContext &ctx) {
  const FunctionDecl *fd = c->getDirectCallee();
  if (!fd || c->isTypeDependent() || c->isValueDependent() || llvm::isa<CXXMethodDecl>(fd) ||
      !fd->getDeclName().isIdentifier() || !(fd->isExternC() || fd->isInStdNamespace()))
    return;
  const llvm::StringRef name = fd->getName();
  const SourceLocation at = c->getExprLoc();
  const auto dropped = [&] {
    const DynTypedNodeList p = ctx.getParents(*c);
    return !p.empty() && (p[0].get<CompoundStmt>() || p[0].get<AttributedStmt>());
  };
  if (llvm::is_contained({"setuid", "seteuid", "setreuid", "setresuid", "setgid", "setegid", "setregid", "setresgid",
                          "setgroups", "chroot"},
                         name)) {
    if (dropped() && once(at))
      diag(at, "%0 may fail, and the program goes on with the rights that it had: stop if it does") << fd;
  } else if (llvm::is_contained({"tmpnam", "tempnam", "mktemp", "gets"}, name)) {
    if (once(at))
      diag(at, name == "gets"
                   ? "%0 knows no length, and writes past the buffer: use fgets"
                   : "another program may create that file before this one does: use mkstemp, which opens it")
          << fd;
  } else if (llvm::is_contained({"scanf", "fscanf", "sscanf"}, name)) {
    for (const Expr *a : c->arguments())
      if (const auto *s = llvm::dyn_cast<StringLiteral>(a->IgnoreParenImpCasts()); s && s->isOrdinary()) {
        const llvm::StringRef f = s->getString();
        for (size_t i = 0; i + 1 < f.size(); ++i) {
          if (f[i] != '%')
            continue;
          ++i;
          if ((f[i] == 's' || f[i] == '[') && once(at))
            diag(at, "%%%0 reads a text of any length into the buffer: write its size, as in %%15%0") << f.substr(i, 1);
        }
        break;
      }
  } else if (name == "strncat" && c->getNumArgs() == 3) {
    if (const ValueDecl *to = named(c->getArg(0)); to && sizeofOf(c->getArg(2), to) && once(at))
      diag(at, "the last argument of %0 is how much to add, and not the size of %1: it writes past the end if there is "
               "something in %1")
          << fd << to;
  } else if (name == "strncpy" && c->getNumArgs() == 3) {
    const ValueDecl *to = named(c->getArg(0));
    if (to && to->getType()->isConstantArrayType() && sizeofOf(c->getArg(2), to) && dropped() && once(at))
      diag(at, "%0 writes no 0 at the end if the text fills %1: copy one less, and set the last byte") << fd << to;
  } else if (name == "malloc" && c->getNumArgs() == 1) {
    const Expr *size = c->getArg(0)->IgnoreParenCasts();
    if (cCall(size, {"strlen"}) && once(at))
      diag(at, "strlen does not count the 0 at the end, and a copy writes one byte past this block: add 1");
    const auto *s = llvm::dyn_cast<UnaryExprOrTypeTraitExpr>(size);
    const DynTypedNodeList p = ctx.getParents(*c);
    const auto *to = p.empty() ? nullptr : p[0].get<CastExpr>();
    if (s && s->getKind() == UETT_SizeOf && to && to->getType()->isPointerType() &&
        s->getTypeOfArgument()->isPointerType() && !to->getType()->getPointeeType()->isPointerType() &&
        !to->getType()->isVoidPointerType() && once(at))
      diag(at, "this is the size of a pointer, and not of what it points to, %0") << to->getType()->getPointeeType();
  } else if (llvm::is_contained({"memcmp", "strncmp"}, name) && c->getNumArgs() == 3) {
    const Expr *size = c->getArg(2);
    if (const auto *s = llvm::dyn_cast<UnaryExprOrTypeTraitExpr>(size->IgnoreParenCasts());
        s && name == "memcmp" && s->getKind() == UETT_SizeOf && hasPadding(s->getTypeOfArgument(), ctx) && once(at)) {
      diag(at, "%0 has padding, which differs also in objects that are equal: compare its members")
          << s->getTypeOfArgument().getUnqualifiedType();
      return;
    }
    // An empty answer is equal to every password.
    const ValueDecl *l = bytesOf(c->getArg(0)), *r = bytesOf(c->getArg(1)), *by = lengthOf(size);
    if (const VarDecl *v = by ? nullptr : localOf(size))
      if (const Expr *init = setOnce(size, ctx, changes(ctx)); init && !comparedBefore(v, c, ctx))
        by = lengthOf(init);
    if (l && r && by && l != r && (by == l || by == r) && !lengthCompared(l == by ? r : l, c, ctx) &&
        !lengthCompared(by, c, ctx) && once(at))
      diag(at, "only as many bytes are compared as %0 has, and none if it is empty: compare the lengths, too") << by;
  } else if (llvm::is_contained({"kill", "killpg"}, name) && c->getNumArgs() == 2) {
    if (unchecked(c->getArg(0), {"fork", "vfork"}, ctx, changes(ctx)) && once(at))
      diag(at, "fork returns -1 for an error, and %0 with -1 reaches every process: compare it first") << fd;
  }
}

// `if (access(name, R_OK) == 0) open(name, ..)`: between the two, the name may come to mean another file.
void SurpriseCheck::askedByName(const IfStmt *s, ASTContext &ctx) {
  if (s->getCond()->isValueDependent())
    return;
  struct Calls : RecursiveASTVisitor<Calls> {
    llvm::ArrayRef<llvm::StringRef> names;
    const ValueDecl *of = nullptr; // any name, if null
    const CallExpr *found = nullptr;
    bool TraverseLambdaExpr(LambdaExpr *) { return true; }
    bool VisitCallExpr(CallExpr *c) {
      if (cCall(c, names) && c->getNumArgs() != 0)
        if (const ValueDecl *d = named(c->getArg(0)); d && (!of || d == of))
          found = c;
      return !found;
    }
  } ask, then;
  static constexpr llvm::StringRef asks[] = {"access", "stat", "lstat"};
  static constexpr llvm::StringRef does[] = {"open",  "fopen", "unlink", "remove", "rename", "chmod",
                                             "chown", "execv", "execve", "execl",  "creat",  "truncate"};
  ask.names = asks;
  ask.TraverseStmt(const_cast<Expr *>(s->getCond()));
  if (!ask.found)
    return;
  then.names = does;
  then.of = named(ask.found->getArg(0));
  then.TraverseStmt(const_cast<Stmt *>(s->getThen()));
  if (!then.found && s->getElse())
    then.TraverseStmt(const_cast<Stmt *>(s->getElse()));
  if (then.found && once(then.found->getExprLoc()))
    diag(then.found->getExprLoc(), "since %0 was asked, %1 may have become another file: do it, and look at the error; "
                                   "or open the file, and ask with fstat")
        << ask.found->getDirectCallee() << then.of;
}

} // namespace reloco::tidy
