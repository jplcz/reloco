// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "SendSync.h"
#include "StaticString.h"

#include "clang/AST/RecursiveASTVisitor.h"

#include "clang/AST/Attr.h"
#include "clang/AST/DeclTemplate.h"
#include "clang/AST/ExprCXX.h"

#include "llvm/ADT/StringSwitch.h"

using namespace clang;

namespace reloco::tidy {
namespace {

constexpr int maxDepth = 12;

const char *traitName(SendSync::Trait k) { return k == SendSync::send ? "Send" : "Sync"; }

bool inStd(const Decl *d) {
  for (const DeclContext *dc = d->getDeclContext(); dc; dc = dc->getParent())
    if (dc->isStdNamespace())
      return true;
  return false;
}

bool inReloco(const Decl *d) {
  const auto *ns = llvm::dyn_cast<NamespaceDecl>(d->getDeclContext()->getRedeclContext());
  return ns && ns->getName() == "reloco" && ns->getDeclContext()->getRedeclContext()->isTranslationUnit();
}

bool annotated(const Decl *d, llvm::StringRef what) {
  for (const Decl *r : d->redecls())
    for (const auto *a : r->specific_attrs<AnnotateAttr>())
      if (a->getAnnotation() == what)
        return true;
  return false;
}

std::string typeName(QualType t) {
  PrintingPolicy pp(LangOptions{});
  pp.SuppressTagKeyword = true;
  return t.getAsString(pp);
}

void typeArgs(const CXXRecordDecl *rd, llvm::SmallVectorImpl<QualType> &out) {
  const auto *spec = llvm::dyn_cast<ClassTemplateSpecializationDecl>(rd);
  if (!spec)
    return;
  for (const TemplateArgument &a : spec->getTemplateArgs().asArray()) {
    if (a.getKind() == TemplateArgument::Type)
      out.push_back(a.getAsType());
    else if (a.getKind() == TemplateArgument::Pack)
      for (const TemplateArgument &p : a.pack_elements())
        if (p.getKind() == TemplateArgument::Type)
          out.push_back(p.getAsType());
  }
}

// Synchronization primitives: they change through shared access, atomically or under their own lock.
bool stdPrimitive(llvm::StringRef name) {
  return llvm::StringSwitch<bool>(name)
      .Cases({"atomic", "atomic_flag", "atomic_ref", "mutex", "recursive_mutex", "timed_mutex"}, true)
      .Cases({"recursive_timed_mutex", "shared_mutex", "shared_timed_mutex", "condition_variable"}, true)
      .Cases({"condition_variable_any", "once_flag", "latch", "barrier", "counting_semaphore"}, true)
      .Cases({"thread", "jthread", "stop_source", "stop_token", "__atomic_base", "__atomic_float"}, true)
      .Default(false);
}

// The C library's synchronization objects (POSIX threads, C11 threads), which no header can declare Send or Sync:
// they are built to be shared between threads and changed through shared access.
bool cPrimitive(const RecordDecl *rd) {
  const auto *td = rd->getTypedefNameForAnonDecl();
  const IdentifierInfo *id = td ? td->getIdentifier() : rd->getIdentifier();
  if (!id || !rd->getDeclContext()->getRedeclContext()->isTranslationUnit())
    return false;
  return llvm::StringSwitch<bool>(id->getName())
      .Cases({"pthread_mutex_t", "pthread_cond_t", "pthread_rwlock_t", "pthread_spinlock_t", "pthread_barrier_t"}, true)
      .Cases({"pthread_once_t", "sem_t", "mtx_t", "cnd_t", "once_flag", "__pthread_mutex_s", "__pthread_cond_s"}, true)
      .Cases({"__pthread_rwlock_arch_t", "__pthread_internal_list", "__pthread_internal_slist"}, true)
      .Default(false);
}

// A C typedef of a primitive, as written for a member: `pthread_mutex_t handle_`.
bool cPrimitiveType(QualType t) {
  for (QualType cur = t; !cur.isNull();) {
    if (const auto *tt = cur->getAs<TypedefType>()) {
      const TypedefNameDecl *d = tt->getDecl();
      if (d->getDeclContext()->getRedeclContext()->isTranslationUnit() && d->getIdentifier() &&
          llvm::StringSwitch<bool>(d->getName())
              .Cases({"pthread_mutex_t", "pthread_cond_t", "pthread_rwlock_t", "pthread_spinlock_t"}, true)
              .Cases({"pthread_barrier_t", "pthread_once_t", "sem_t", "mtx_t", "cnd_t"}, true)
              .Default(false))
        return true;
      cur = d->getUnderlyingType();
      continue;
    }
    break;
  }
  const RecordDecl *rd = t->getAsRecordDecl();
  return rd && cPrimitive(rd);
}

bool polymorphicPointee(QualType p) {
  const CXXRecordDecl *rd = p->getAsCXXRecordDecl();
  return rd && rd->hasDefinition() && rd->getDefinition()->isPolymorphic() &&
         !rd->getDefinition()->hasAttr<FinalAttr>();
}

} // namespace

bool SendSync::holds(Trait k, QualType t, std::string *why) { return derive(k, t, why, 0); }

bool SendSync::derive(Trait k, QualType t, std::string *why, int depth) {
  if (t.isNull())
    return true;
  if (cPrimitiveType(t))
    return true;
  t = t.getCanonicalType();
  if (depth > maxDepth)
    return true; // a recursive type: what its other parts are (Rust's auto traits are coinductive)
  if (t->isReferenceType()) {
    // `T &` is Rust's &mut T, `const T &` its &T.
    const QualType pointee = t->getPointeeType();
    const bool shared = pointee.isConstQualified() || k == sync;
    if (derive(shared ? sync : send, pointee, nullptr, depth + 1))
      return true;
    if (why) {
      std::string inner;
      derive(shared ? sync : send, pointee, &inner, depth + 1);
      *why = "'" + typeName(pointee) + "' is not " + traitName(shared ? sync : send) +
             (shared ? ", and a reference shares it" : "") + (inner.empty() ? "" : ": " + inner);
    }
    return false;
  }
  if (t->isFunctionPointerType() || t->isMemberPointerType() || t->isNullPtrType())
    return true;
  if (t->isPointerType()) {
    if (why)
      *why = "a raw pointer ('" + typeName(t) + "') is neither Send nor Sync";
    return false;
  }
  if (t->isScalarType())
    return true; // numbers and enums
  if (const auto *at = llvm::dyn_cast<ArrayType>(t.getTypePtr()))
    return derive(k, at->getElementType(), why, depth + 1);
  const CXXRecordDecl *rd = t->getAsCXXRecordDecl();
  if (!rd)
    return true;
  const auto key = std::make_pair(t.getTypePtr(), static_cast<int>(k));
  if (auto it = memo_.find(key); it != memo_.end() && (it->second || !why))
    return it->second;
  memo_[key] = true; // coinductive: a recursive type is what its other parts are
  const bool r = record(k, rd, t, why, depth);
  memo_[key] = r;
  return r;
}

bool SendSync::record(Trait k, const CXXRecordDecl *rd, QualType t, std::string *why, int depth) {
  if (k == send && annotated(rd, "reloco_not_send")) {
    if (why)
      *why = "'" + typeName(t) + "' is declared not Send (RELOCO_NOT_SEND)";
    return false;
  }
  if (auto d = declared(k, rd, t, why, depth))
    return *d;
  if (annotated(rd, k == send ? "reloco_send" : "reloco_sync")) {
    // Declared on the class (an unsafe impl, rule C16): it holds when its type arguments have the trait.
    llvm::SmallVector<QualType, 4> args;
    typeArgs(rd, args);
    for (QualType a : args)
      if (!derive(k, a, why, depth + 1))
        return false;
    return true;
  }
  if (inStd(rd))
    if (auto s = stdClass(k, rd, why, depth))
      return *s;
  if (rd->isLambda())
    return closure(k, rd, why, depth);
  const CXXRecordDecl *def = rd->getDefinition();
  if (!def) {
    if (why)
      *why = "'" + typeName(t) + "' is incomplete: what it holds is unknown";
    return false;
  }
  for (const CXXBaseSpecifier &b : def->bases())
    if (!derive(k, b.getType(), why, depth + 1)) {
      if (why)
        *why = "its base '" + typeName(b.getType()) + "': " + *why;
      return false;
    }
  for (const FieldDecl *f : def->fields())
    if (!field(k, f, why, depth))
      return false;
  return true;
}

bool SendSync::field(Trait k, const FieldDecl *f, std::string *why, int depth) {
  const QualType ft = f->getType().getCanonicalType();
  const std::string name = f->getName().empty() ? std::string("an unnamed member") : "'" + f->getNameAsString() + "'";
  // A static string (RELOCO_STATIC_STR) is Rust's &'static str: read-only for the whole program, Send and Sync.
  if (ft->isPointerType() && ft->getPointeeType().isConstQualified() && isStaticString(f->getType()))
    return true;
  if (ft->isPointerType() && !ft->isFunctionPointerType()) {
    const QualType pointee = ft->getPointeeType();
    if (!facts_.ownedField(f) || Facts::sharedOwner(llvm::dyn_cast<CXXRecordDecl>(f->getParent()))) {
      if (why)
        *why = "member " + name + " is a raw pointer it does not own ('" + typeName(ft) + "')";
      return false;
    }
    if (polymorphicPointee(pointee)) {
      if (why)
        *why = "member " + name + " owns a polymorphic '" + typeName(pointee) +
               "', whose dynamic type (and what it holds) is unknown";
      return false;
    }
    // An owned pointer is its pointee (Rust's Unique<T>).
    if (!derive(k, pointee, why, depth + 1)) {
      if (why)
        *why = "member " + name + " owns a '" + typeName(pointee) + "': " + *why;
      return false;
    }
    return true;
  }
  if (k == sync && f->isMutable() && !interior(ft)) {
    if (why)
      *why = "member " + name + " is mutable: it changes through shared (const) access without synchronization";
    return false;
  }
  if (!derive(k, ft, why, depth + 1)) {
    if (why)
      *why = "member " + name + ": " + *why;
    return false;
  }
  return true;
}

namespace {
// The body uses `v` through a non-const member function or operator: Rust's `&mut self`, whatever the member
// itself changes (a handle may change only what it points to).
bool callsMutating(const Stmt *body, const ValueDecl *v) {
  struct V : RecursiveASTVisitor<V> {
    const ValueDecl *v;
    bool found = false;
    bool is(const Expr *e) const {
      const auto *d = e ? llvm::dyn_cast<DeclRefExpr>(e->IgnoreParenImpCasts()) : nullptr;
      return d && d->getDecl() == v;
    }
    bool VisitCXXMemberCallExpr(CXXMemberCallExpr *c) {
      const CXXMethodDecl *md = c->getMethodDecl();
      found |= md && !md->isStatic() && !md->isConst() && is(c->getImplicitObjectArgument());
      return !found;
    }
    bool VisitCXXOperatorCallExpr(CXXOperatorCallExpr *c) {
      const auto *md = llvm::dyn_cast_or_null<CXXMethodDecl>(c->getDirectCallee());
      found |= md && !md->isStatic() && !md->isConst() && c->getNumArgs() > 0 && is(c->getArg(0));
      return !found;
    }
  } vis;
  vis.v = v;
  vis.TraverseStmt(const_cast<Stmt *>(body));
  return vis.found;
}
} // namespace

bool SendSync::closure(Trait k, const CXXRecordDecl *rd, std::string *why, int depth) {
  llvm::DenseMap<const ValueDecl *, FieldDecl *> fields;
  FieldDecl *thisField = nullptr;
  rd->getCaptureFields(fields, thisField);
  const CXXMethodDecl *call = rd->getLambdaCallOperator();
  const Stmt *body = call ? call->getBody() : nullptr;
  for (auto [var, fd] : fields) {
    const QualType ft = fd->getType().getCanonicalType();
    const std::string name = "'" + var->getNameAsString() + "'";
    // A copy of a parameter that requires the trait in its own function: its callers were checked (Rust: the
    // caller's bound `T: Send` covers the closure that captures the T).
    if (const auto *p = llvm::dyn_cast<ParmVarDecl>(var); p && !ft->isReferenceType())
      if (const auto *owner = llvm::dyn_cast<FunctionDecl>(p->getDeclContext());
          owner && Facts::paramRequires(owner, p->getFunctionScopeIndex(),
                                        k == send ? Facts::Requires::send : Facts::Requires::sync))
        continue;
    if (ft->isReferenceType()) {
      // By reference: Rust's closures borrow mutably what their body writes, and shared otherwise.
      QualType referent = ft->getPointeeType();
      const bool writes =
          !referent.isConstQualified() && body && (facts_.bodyWrites(body, var) || callsMutating(body, var));
      const Trait need = (k == send && writes) ? send : sync;
      if (!derive(need, referent, why, depth + 1)) {
        if (why)
          *why = "it captures " + name + " by reference, and '" + typeName(referent.getUnqualifiedType()) +
                 "' is not " + traitName(need) + (need == sync ? " (the reference shares it)" : "") +
                 (why->empty() ? "" : ": " + *why);
        return false;
      }
      continue;
    }
    if (!derive(k, ft, why, depth + 1)) {
      if (why)
        *why = "it captures " + name + " by copy: " + *why;
      return false;
    }
  }
  if (thisField) {
    const QualType self = thisField->getType()->getPointeeType();
    if (!derive(send, self, why, depth + 1) || !derive(sync, self, why, depth + 1)) {
      if (why)
        *why = "it captures 'this': " + *why;
      return false;
    }
  }
  return true;
}

std::optional<bool> SendSync::stdClass(Trait k, const CXXRecordDecl *rd, std::string *why, int depth) {
  if (!rd->getIdentifier())
    return std::nullopt;
  const llvm::StringRef name = rd->getName();
  if (stdPrimitive(name))
    return true;
  llvm::SmallVector<QualType, 4> args;
  typeArgs(rd, args);
  auto all = [&](Trait need) {
    for (QualType a : args)
      if (!derive(need, a, why, depth + 1))
        return false;
    return true;
  };
  if (name == "lock_guard" || name == "unique_lock" || name == "scoped_lock" || name == "shared_lock") {
    // Rust's MutexGuard: it must be released on the thread that locked.
    if (k == send && why)
      *why = "a lock guard must release its lock on the thread that took it";
    return k == sync;
  }
  switch (Facts::stdKind(rd)) {
  case Facts::StdKind::none:
    return std::nullopt;
  case Facts::StdKind::erased:
    if (why)
      *why = "'" + typeName(rd->getASTContext().getCanonicalTagType(rd)) + "' erases the type of what it holds";
    return false;
  case Facts::StdKind::shared:
    // Arc<T>: shared between the clones' threads, T must be both.
    return args.empty() || (derive(send, args[0], why, depth + 1) && derive(sync, args[0], why, depth + 1));
  case Facts::StdKind::view: {
    // A view is a reference to its elements: &T, or &mut T for span<T> and reference_wrapper<T>.
    for (QualType a : args) {
      const bool mut = (name == "span" || name == "reference_wrapper") && !a.isConstQualified();
      if (!derive(k == send && !mut ? sync : k, a, why, depth + 1))
        return false;
    }
    return true;
  }
  case Facts::StdKind::owner:
    if (name == "unique_ptr" && !args.empty() && polymorphicPointee(args[0])) {
      if (why)
        *why = "it owns a polymorphic '" + typeName(args[0]) + "', whose dynamic type is unknown";
      return false;
    }
    return all(k);
  }
  return std::nullopt;
}

bool SendSync::selfSynchronizing(QualType t) {
  if (cPrimitiveType(t))
    return true;
  t = t.getCanonicalType();
  while (const auto *at = llvm::dyn_cast<ArrayType>(t.getTypePtr()))
    t = at->getElementType().getCanonicalType();
  const CXXRecordDecl *rd = t->getAsCXXRecordDecl();
  if (!rd || !rd->getIdentifier())
    return false;
  if (!inStd(rd))
    return cPrimitive(rd);
  // A thread's join() and detach() are not synchronized: two callers race.
  return stdPrimitive(rd->getName()) && rd->getName() != "thread" && rd->getName() != "jthread";
}

bool SendSync::interior(QualType t, int depth) {
  if (cPrimitiveType(t))
    return true;
  t = t.getCanonicalType();
  if (depth > maxDepth)
    return true;
  if (const auto *at = llvm::dyn_cast<ArrayType>(t.getTypePtr()))
    return interior(at->getElementType(), depth + 1);
  const CXXRecordDecl *rd = t->getAsCXXRecordDecl();
  if (!rd)
    return false; // a plain value changes without synchronization
  if (auto it = interior_.find(t.getTypePtr()); it != interior_.end())
    return it->second;
  interior_[t.getTypePtr()] = true;
  bool r = false;
  if (inStd(rd) && rd->getIdentifier() && stdPrimitive(rd->getName()))
    r = true;
  else if (annotated(rd, "reloco_sync"))
    r = true;
  else if (auto d = declared(sync, rd, t, nullptr, depth); d && *d)
    r = true; // declared Sync: its own changes through shared access are synchronized
  else if (inStd(rd) || rd->isLambda() || !rd->hasDefinition())
    r = false;
  else {
    r = true;
    const CXXRecordDecl *def = rd->getDefinition();
    for (const CXXBaseSpecifier &b : def->bases())
      r = r && interior(b.getType(), depth + 1);
    for (const FieldDecl *f : def->fields())
      r = r && interior(f->getType(), depth + 1);
  }
  interior_[t.getTypePtr()] = r;
  return r;
}

const ClassTemplateDecl *SendSync::traitTemplate(Trait k, const ASTContext &ctx) {
  if (ctx_ != &ctx) {
    ctx_ = &ctx;
    traits_[0] = traits_[1] = nullptr;
    for (const Decl *d : ctx.getTranslationUnitDecl()->decls()) {
      const auto *ns = llvm::dyn_cast<NamespaceDecl>(d);
      if (!ns || ns->getName() != "reloco")
        continue;
      for (const Decl *m : ns->decls())
        if (const auto *ct = llvm::dyn_cast<ClassTemplateDecl>(m)) {
          if (ct->getName() == "is_send" && ct->isThisDeclarationADefinition())
            traits_[send] = ct;
          else if (ct->getName() == "is_sync" && ct->isThisDeclarationADefinition())
            traits_[sync] = ct;
        }
    }
  }
  return traits_[k];
}

std::optional<bool> SendSync::declared(Trait k, const CXXRecordDecl *rd, QualType t, std::string *why, int depth) {
  const ClassTemplateDecl *ct = traitTemplate(k, rd->getASTContext());
  if (!ct)
    return std::nullopt;
  const QualType canon = t.getCanonicalType().getUnqualifiedType();
  auto evaluate = [&](const CXXRecordDecl *spec, const Bindings &bind) -> std::optional<bool> {
    bool any = false;
    bool value = true;
    for (const CXXBaseSpecifier &b : spec->bases()) {
      auto v = base(b.getType(), bind, why, depth);
      if (!v)
        return std::nullopt;
      any = true;
      value = value && *v;
    }
    if (!any)
      return std::nullopt;
    if (!value && why && why->empty())
      *why = "'" + typeName(canon) + "' is declared not " + traitName(k);
    return value;
  };
  // An explicit specialization for exactly this type.
  for (const ClassTemplateSpecializationDecl *spec : ct->specializations())
    if (spec->getSpecializationKind() == TSK_ExplicitSpecialization && spec->getTemplateArgs().size() == 1 &&
        spec->getTemplateArgs()[0].getKind() == TemplateArgument::Type &&
        spec->getTemplateArgs()[0].getAsType().getCanonicalType() == canon)
      return evaluate(spec, {});
  // A partial specialization for the class template it is an instance of: `is_send<cell<T>>`.
  const auto *inst = llvm::dyn_cast<ClassTemplateSpecializationDecl>(rd);
  if (!inst)
    return std::nullopt;
  const ClassTemplateDecl *of = inst->getSpecializedTemplate();
  llvm::SmallVector<ClassTemplatePartialSpecializationDecl *, 4> partials;
  const_cast<ClassTemplateDecl *>(ct)->getPartialSpecializations(partials);
  for (const ClassTemplatePartialSpecializationDecl *ps : partials) {
    const auto &pargs = ps->getTemplateArgs();
    if (pargs.size() != 1 || pargs[0].getKind() != TemplateArgument::Type)
      continue;
    const auto *tst = pargs[0].getAsType()->getAs<TemplateSpecializationType>();
    if (!tst)
      continue;
    const TemplateDecl *td = tst->getTemplateName().getAsTemplateDecl();
    if (!td || td->getCanonicalDecl() != of->getCanonicalDecl())
      continue;
    // Deduce as the compiler does: every written argument must match, nested ones too
    // (`io_completion<basic_reactor<P, multi_threaded>>` does not match a single-threaded reactor's).
    Bindings bind;
    if (deduce(pargs[0].getAsType(), canon, bind))
      return evaluate(ps, bind);
  }
  return std::nullopt;
}

bool SendSync::deduce(QualType written, QualType actual, Bindings &bind) {
  actual = actual.getCanonicalType();
  if (!written->isDependentType())
    return written.getCanonicalType().getUnqualifiedType() == actual.getUnqualifiedType();
  const QualType wc = written.getCanonicalType();
  if (const auto *parm = wc->getAs<TemplateTypeParmType>()) {
    const Type *key = QualType(parm, 0).getCanonicalType().getTypePtr();
    if (auto it = bind.find(key); it != bind.end())
      return it->second.getCanonicalType() == actual;
    bind[key] = actual;
    return true;
  }
  const auto *tst = written->getAs<TemplateSpecializationType>();
  const auto *inst = llvm::dyn_cast_or_null<ClassTemplateSpecializationDecl>(actual->getAsCXXRecordDecl());
  if (!tst || !inst)
    return false; // a form this deduction does not follow: no match, so nothing is promised
  const TemplateDecl *td = tst->getTemplateName().getAsTemplateDecl();
  if (!td || td->getCanonicalDecl() != inst->getSpecializedTemplate()->getCanonicalDecl())
    return false;
  const auto written_args = tst->template_arguments();
  const auto actual_args = inst->getTemplateArgs().asArray();
  if (written_args.size() > actual_args.size())
    return false;
  for (unsigned i = 0; i < written_args.size(); ++i) {
    const TemplateArgument &w = written_args[i];
    const TemplateArgument &x = actual_args[i];
    if (w.getKind() == TemplateArgument::Type) {
      if (x.getKind() != TemplateArgument::Type || !deduce(w.getAsType(), x.getAsType(), bind))
        return false;
    } else if (w.isDependent()) {
      continue; // a non-type parameter: any value
    } else if (!w.structurallyEquals(x)) {
      return false;
    }
  }
  return true;
}

std::optional<QualType> SendSync::subst(QualType t, const Bindings &bind) {
  if (!t->isDependentType())
    return t;
  // As written first: an alias that only strips qualifiers, and a class template's specialization.
  if (const auto *tst = t->getAs<TemplateSpecializationType>()) {
    const TemplateDecl *td = tst->getTemplateName().getAsTemplateDecl();
    const auto args = tst->template_arguments();
    if (td && td->getIdentifier() && inStd(td) && args.size() == 1 && args[0].getKind() == TemplateArgument::Type) {
      const llvm::StringRef n = td->getName();
      if (n == "remove_cv_t" || n == "remove_const_t" || n == "remove_volatile_t" || n == "remove_cvref_t" ||
          n == "remove_reference_t" || n == "decay_t") {
        auto a = subst(args[0].getAsType(), bind);
        if (!a)
          return std::nullopt;
        QualType r = *a;
        if (n != "remove_cv_t")
          r = r.getNonReferenceType();
        return r.getCanonicalType().getUnqualifiedType();
      }
    }
    if (const auto *ct = llvm::dyn_cast_or_null<ClassTemplateDecl>(td); ct && !tst->isTypeAlias()) {
      llvm::SmallVector<QualType, 4> actual;
      for (const TemplateArgument &a : args) {
        if (a.getKind() != TemplateArgument::Type)
          return std::nullopt;
        auto v = subst(a.getAsType(), bind);
        if (!v)
          return std::nullopt;
        actual.push_back(v->getCanonicalType());
      }
      // Only a specialization the compiler made: what this file instantiates.
      for (const ClassTemplateSpecializationDecl *spec : ct->specializations()) {
        const auto sargs = spec->getTemplateArgs().asArray();
        if (sargs.size() < actual.size())
          continue;
        bool same = true;
        for (unsigned i = 0; same && i < actual.size(); ++i)
          same = sargs[i].getKind() == TemplateArgument::Type && sargs[i].getAsType().getCanonicalType() == actual[i];
        if (same)
          return ctx_->getCanonicalTagType(spec);
      }
      return std::nullopt;
    }
  }
  const QualType c = t.getCanonicalType();
  if (const auto *parm = c->getAs<TemplateTypeParmType>()) {
    auto it = bind.find(QualType(parm, 0).getCanonicalType().getTypePtr());
    if (it == bind.end())
      return std::nullopt;
    return it->second;
  }
  return std::nullopt;
}

std::optional<bool> SendSync::base(QualType b, const Bindings &bind, std::string *why, int depth) {
  if (depth > maxDepth)
    return std::nullopt;
  // Walk the sugar as written: `is_send<T>`, `std::bool_constant<...>`, `std::true_type`.
  for (QualType cur = b; !cur.isNull();) {
    if (const auto *tst = llvm::dyn_cast<TemplateSpecializationType>(cur.getTypePtr())) {
      const TemplateDecl *td = tst->getTemplateName().getAsTemplateDecl();
      const auto args = tst->template_arguments();
      if (td && td->getIdentifier()) {
        const llvm::StringRef n = td->getName();
        if ((n == "is_send" || n == "is_sync") && inReloco(td) && args.size() == 1 &&
            args[0].getKind() == TemplateArgument::Type) {
          auto a = subst(args[0].getAsType(), bind);
          if (!a)
            return std::nullopt;
          return derive(n == "is_send" ? send : sync, *a, why, depth + 1);
        }
        if (inStd(td) && (n == "conjunction" || n == "disjunction")) {
          const bool conj = n == "conjunction";
          for (const TemplateArgument &a : args) {
            if (a.getKind() != TemplateArgument::Type)
              return std::nullopt;
            auto v = base(a.getAsType(), bind, why, depth + 1);
            if (!v)
              return std::nullopt;
            if (*v != conj)
              return !conj;
          }
          return conj;
        }
        if (inStd(td) && n == "negation" && args.size() == 1 && args[0].getKind() == TemplateArgument::Type) {
          auto v = base(args[0].getAsType(), bind, nullptr, depth + 1);
          if (!v)
            return std::nullopt;
          return !*v;
        }
        const TemplateArgument *value = nullptr;
        if (inStd(td) && n == "bool_constant" && args.size() == 1)
          value = &args[0];
        else if (inStd(td) && n == "integral_constant" && args.size() == 2)
          value = &args[1];
        if (value) {
          if (value->getKind() == TemplateArgument::Integral)
            return value->getAsIntegral().getBoolValue();
          if (value->getKind() == TemplateArgument::Expression)
            return expr(value->getAsExpr(), bind, why, depth + 1);
          return std::nullopt;
        }
      }
    }
    const QualType next = cur.getSingleStepDesugaredType(*ctx_);
    if (next == cur)
      break;
    cur = next;
  }
  // `std::true_type` and the like, as a plain class.
  if (const auto *spec = llvm::dyn_cast_or_null<ClassTemplateSpecializationDecl>(b->getAsCXXRecordDecl()))
    if (spec->getIdentifier() && spec->getName() == "integral_constant" && spec->getTemplateArgs().size() == 2 &&
        spec->getTemplateArgs()[1].getKind() == TemplateArgument::Integral)
      return spec->getTemplateArgs()[1].getAsIntegral().getBoolValue();
  // A concrete helper trait deriving one such class (`counter_is_atomic<W> : std::bool_constant<...>`).
  if (const auto *rd = b->getAsCXXRecordDecl();
      rd && !b->isDependentType() && rd->hasDefinition() && rd->getDefinition()->getNumBases() == 1)
    return base(rd->getDefinition()->bases_begin()->getType(), {}, why, depth + 1);
  return std::nullopt;
}

std::optional<bool> SendSync::expr(const Expr *e, const Bindings &bind, std::string *why, int depth) {
  e = e->IgnoreParenImpCasts();
  if (const auto *b = llvm::dyn_cast<CXXBoolLiteralExpr>(e))
    return b->getValue();
  if (!e->isValueDependent()) {
    bool v = false;
    if (e->EvaluateAsBooleanCondition(v, *ctx_))
      return v;
    return std::nullopt;
  }
  if (const auto *bo = llvm::dyn_cast<BinaryOperator>(e)) {
    if (bo->getOpcode() != BO_LAnd && bo->getOpcode() != BO_LOr)
      return std::nullopt;
    auto l = expr(bo->getLHS(), bind, why, depth);
    if (!l)
      return std::nullopt;
    if (bo->getOpcode() == BO_LAnd && !*l)
      return false;
    if (bo->getOpcode() == BO_LOr && *l)
      return true;
    return expr(bo->getRHS(), bind, why, depth);
  }
  if (const auto *uo = llvm::dyn_cast<UnaryOperator>(e); uo && uo->getOpcode() == UO_LNot) {
    auto v = expr(uo->getSubExpr(), bind, nullptr, depth);
    if (!v)
      return std::nullopt;
    return !*v;
  }
  // `is_send_v<T>`, `is_sync_v<T>`.
  llvm::StringRef name;
  llvm::ArrayRef<TemplateArgumentLoc> targs;
  if (const auto *dre = llvm::dyn_cast<DeclRefExpr>(e)) {
    if (dre->getDecl()->getIdentifier())
      name = dre->getDecl()->getName();
    targs = dre->template_arguments();
  } else if (const auto *ule = llvm::dyn_cast<UnresolvedLookupExpr>(e)) {
    if (ule->getName().isIdentifier())
      name = ule->getName().getAsIdentifierInfo()->getName();
    targs = ule->template_arguments();
  } else if (const auto *ds = llvm::dyn_cast<DependentScopeDeclRefExpr>(e)) {
    // `is_send<T>::value`
    if (const NestedNameSpecifier q = ds->getQualifier(); q.getKind() == NestedNameSpecifier::Kind::Type) {
      const QualType qt(q.getAsType(), 0);
      if (auto v = base(qt, bind, why, depth + 1))
        return v;
      // A helper trait (`detail::counter_is_atomic<T>::value`), which states nothing about Send or Sync itself: the
      // compiler's value, once the file instantiates it.
      if (auto concrete = subst(qt, bind);
          concrete && ds->getDeclName().isIdentifier() && ds->getDeclName().getAsIdentifierInfo()->getName() == "value")
        if (const auto *rd = (*concrete)->getAsCXXRecordDecl(); rd && rd->hasDefinition())
          for (const Decl *d : rd->getDefinition()->lookup(ds->getDeclName()))
            if (const auto *vd = llvm::dyn_cast<VarDecl>(d))
              if (const Expr *init = vd->getAnyInitializer(); init && !init->isValueDependent()) {
                bool v = false;
                if (init->EvaluateAsBooleanCondition(v, *ctx_))
                  return v;
              }
      // Inherited `value` (a trait deriving std::bool_constant).
      if (auto concrete = subst(qt, bind))
        return base(*concrete, {}, why, depth + 1);
    }
    return std::nullopt;
  }
  if ((name == "is_send_v" || name == "is_sync_v") && targs.size() == 1 &&
      targs[0].getArgument().getKind() == TemplateArgument::Type) {
    auto a = subst(targs[0].getArgument().getAsType(), bind);
    if (!a)
      return std::nullopt;
    return derive(name == "is_send_v" ? send : sync, *a, why, depth + 1);
  }
  return std::nullopt;
}

} // namespace reloco::tidy
