// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// The standard library's facts, stated instead of derived. Its headers cannot carry reloco's tags and their bodies
// differ between libstdc++, libc++ and the MSVC STL (union storage, allocator layers, out-of-line code), so the
// standard classes get the answers their tags would give, the way Rust's std declares its lifetimes:
//
//  * owners (vector, string, map, optional, unique_ptr, function, ...): own their elements and carry what the
//    elements carry. A reference, pointer, iterator or view they return borrows the owner (Vec::iter, &v[i]);
//    a value they return copies an element. Non-const members other than accessors change the owner; members
//    that take elements store what those elements carry, never the argument itself.
//  * co-owners (shared_ptr, weak_ptr): a copy is another owner, not a borrow (Rc::clone). What they return
//    borrows them, as Rc's Deref does.
//  * views (string_view, span, reference_wrapper, initializer_list): borrow what they are built from; what they
//    return borrows the viewed memory, not the view (&'a str is Copy).
//
// A few free functions: std::ref and its kind borrow their argument; make_unique and its kind copy it in.
// Everything else in namespace std is derived from its body, as user code is.

#include "Facts.h"

#include "clang/AST/ASTContext.h"
#include "clang/AST/DeclTemplate.h"

#include "llvm/ADT/StringSwitch.h"

using namespace clang;

namespace reloco::tidy {

namespace {

// Inside namespace std, or one nested in it (std::pmr, libc++'s std::__1).
bool inStdContext(const DeclContext *dc) {
  for (; dc; dc = dc->getParent())
    if (dc->isStdNamespace())
      return true;
  return false;
}
bool inStd(const Decl *d) { return d && inStdContext(d->getDeclContext()); }

// Every standard class whose behaviour the rules need. libstdc++ declares shared_ptr's members in __shared_ptr
// and __shared_ptr_access; classes not listed (iterators, range adaptors, locks' internals) are derived.
Facts::StdKind kindOfName(llvm::StringRef name) {
  using K = Facts::StdKind;
  return llvm::StringSwitch<K>(name)
      // sequences and strings
      .Cases({"vector", "deque", "list", "forward_list", "array", "inplace_vector", "hive"}, K::owner)
      .Cases({"basic_string", "valarray", "basic_stringbuf", "basic_stringstream", "basic_istringstream"}, K::owner)
      .Cases({"basic_ostringstream", "basic_spanbuf"}, K::owner)
      // associative
      .Cases({"map", "multimap", "set", "multiset", "flat_map", "flat_multimap", "flat_set", "flat_multiset"}, K::owner)
      .Cases({"unordered_map", "unordered_multimap", "unordered_set", "unordered_multiset"}, K::owner)
      // adaptors
      .Cases({"queue", "stack", "priority_queue"}, K::owner)
      // single values
      .Cases({"optional", "expected", "variant", "tuple", "pair", "unique_ptr", "indirect", "polymorphic"}, K::owner)
      .Cases({"single_view", "owning_view", "future", "promise", "basic_regex"}, K::owner)
      // std::filesystem: a path and an entry own their text; a directory iterator co-owns its directory stream
      // (Rust's ReadDir), so what `*` and `->` give borrows the iterator, never the path it was opened from
      .Cases({"path", "directory_entry"}, K::owner)
      .Cases({"directory_iterator", "recursive_directory_iterator"}, K::shared)
      // type erased
      .Cases({"function", "move_only_function", "copyable_function", "any", "packaged_task"}, K::erased)
      // co-owners
      .Cases({"shared_ptr", "weak_ptr", "__shared_ptr", "__shared_ptr_access", "__weak_ptr", "shared_future"},
             K::shared)
      // views
      .Cases({"basic_string_view", "span", "mdspan", "reference_wrapper", "initializer_list", "function_ref"}, K::view)
      .Cases({"ref_view", "subrange", "sub_match", "match_results", "atomic_ref"}, K::view)
      .Cases({"lock_guard", "scoped_lock", "unique_lock", "shared_lock"}, K::view)
      .Default(K::none);
}

// Members of an owner that hand out access without changing it (their non-const overloads included). A map's
// operator[] inserts, and is not one.
bool accessor(llvm::StringRef cls, llvm::StringRef name) {
  if (name == "operator[]")
    return !cls.contains("map");
  return llvm::StringSwitch<bool>(name)
      .Cases({"begin", "end", "rbegin", "rend", "cbegin", "cend", "crbegin", "crend"}, true)
      .Cases({"data", "c_str", "at", "front", "back", "top", "str", "view", "rdbuf"}, true)
      .Cases({"find", "lower_bound", "upper_bound", "equal_range", "contains", "count"}, true)
      .Cases({"get", "operator*", "operator->", "value", "error", "get_deleter", "base", "keys", "values"}, true)
      .Default(false);
}

std::string nameOf(const NamedDecl *d) { return d->getNameAsString(); }

// The type arguments of a class template specialization (packs expanded).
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

const CXXRecordDecl *templateRecord(QualType t) {
  if (const CXXRecordDecl *rd = t->getAsCXXRecordDecl())
    return rd;
  if (const auto *ts = t->getAs<TemplateSpecializationType>())
    if (const TemplateDecl *td = ts->getTemplateName().getAsTemplateDecl())
      return llvm::dyn_cast_or_null<CXXRecordDecl>(td->getTemplatedDecl());
  return nullptr;
}

// Parameter `i` takes an element (or a value built into one), a whole container of the same family, an
// allocator, or anything a template deduces (emplace's arguments, an iterator range): what it carries may be
// stored. A position (`const_iterator pos`) or a count is not.
bool takesElement(const FunctionDecl *fd, unsigned i) {
  const FunctionDecl *pattern = fd->getTemplateInstantiationPattern();
  if (!pattern)
    pattern = fd;
  if (i >= pattern->getNumParams() || pattern->getParamDecl(i)->isParameterPack())
    return true;
  QualType t = pattern->getParamDecl(i)->getType().getNonReferenceType();
  if (t->isPointerType())
    t = t->getPointeeType(); // `const CharT *s`, `element_type *p`
  if (t->getAs<TemplateTypeParmType>() || t->getAs<PackExpansionType>())
    return true;
  if (const CXXRecordDecl *rd = templateRecord(t))
    return inStd(rd) && rd->getIdentifier() && kindOfName(rd->getName()) != Facts::StdKind::none;
  return false;
}

} // namespace

// Whether what a std container holds may borrow: false only for one with an allocator argument and no other type
// argument that carries a borrow (a `pmr::string`), whose borrow is its allocator's.
bool Facts::elementsBorrow(const CXXRecordDecl *rd) {
  const auto *cs = llvm::dyn_cast_or_null<ClassTemplateSpecializationDecl>(rd);
  if (!cs)
    return true;
  bool allocator = false;
  for (const TemplateArgument &a : cs->getTemplateArgs().asArray()) {
    if (a.getKind() != TemplateArgument::Type)
      continue;
    const CXXRecordDecl *ard = a.getAsType()->getAsCXXRecordDecl();
    if (ard && ard->getIdentifier() && ard->getName().contains("allocator")) {
      allocator = true;
      continue;
    }
    if (carrier(a.getAsType()))
      return true;
  }
  return !allocator;
}

Facts::StdKind Facts::stdKind(const CXXRecordDecl *rd) {
  if (!rd || !inStd(rd) || !rd->getIdentifier())
    return StdKind::none;
  return kindOfName(rd->getName());
}

QualType Facts::getRecordType(const CXXRecordDecl *rd) { return rd->getASTContext().getCanonicalTagType(rd); }

std::optional<bool> Facts::stdCarrier(const CXXRecordDecl *rd) {
  const StdKind kind = stdKind(rd);
  switch (kind) {
  case StdKind::none:
    return std::nullopt;
  case StdKind::view:
  case StdKind::erased:
    return true; // a view borrows; a type-erased callable may hold anything
  case StdKind::owner:
  case StdKind::shared:
    break;
  }
  llvm::SmallVector<QualType, 4> args;
  typeArgs(rd, args);
  const bool pointerOwner = kind == StdKind::shared || rd->getName() == "unique_ptr";
  for (unsigned i = 0; i < args.size(); ++i) {
    const QualType a = args[i].getCanonicalType();
    if (pointerOwner && i == 0) {
      if (ownedCarrier(rd->getASTContext().getPointerType(a)))
        return true;
      continue;
    }
    if (carrier(a))
      return true;
  }
  return false;
}

std::optional<bool> Facts::stdDropUses(const CXXRecordDecl *rd) {
  const StdKind kind = stdKind(rd);
  switch (kind) {
  case StdKind::none:
    return std::nullopt;
  case StdKind::view:
    return false; // a view's destruction touches nothing
  case StdKind::erased:
    return carrier(getRecordType(rd)); // a type-erased callable destroys what it may hold, unknown here
  case StdKind::owner:
  case StdKind::shared:
    break;
  }
  llvm::SmallVector<QualType, 4> args;
  typeArgs(rd, args);
  for (QualType a : args) {
    a = a.getCanonicalType();
    if (dropUses(a))
      return true;
    // An allocator the owner returns its memory to: using it uses what it borrows (a pmr resource).
    if (const CXXRecordDecl *ard = a->getAsCXXRecordDecl();
        ard && ard->getIdentifier() && ard->getName().contains("allocator") && carrier(a))
      return true;
  }
  return false;
}

// A standard library iterator (any std class with an `iterator_category`, other than the classes listed above):
// pointer-like, its `*`, `->` and `[]` hand out what it points into, the container it borrows, not the iterator
// itself; also when their bodies are not instantiated in the translation unit.
static bool stdIteratorAccess(const CXXMethodDecl *md) {
  const CXXRecordDecl *rd = md->getParent();
  if (!rd || !md->isOverloadedOperator() || !rd->isInStdNamespace())
    return false;
  const auto op = md->getOverloadedOperator();
  if (op != OO_Star && op != OO_Arrow && op != OO_Subscript)
    return false;
  const IdentifierInfo &id = rd->getASTContext().Idents.get("iterator_category");
  return !rd->lookup(DeclarationName(&id)).empty();
}

std::optional<Facts::ResultFrom> Facts::stdMemberResult(const CXXMethodDecl *md) {
  if (stdKind(md->getParent()) == StdKind::none && stdIteratorAccess(md))
    return carrier(md->getReturnType().getCanonicalType()) ? ResultFrom::objectsBorrows : ResultFrom::nothing;
  const StdKind kind = stdKind(md->getParent());
  if (kind == StdKind::none)
    return std::nullopt;
  const QualType ret = md->getReturnType().getCanonicalType();
  if (!carrier(ret))
    return ResultFrom::nothing;
  const std::string name = nameOf(md);
  if (kind == StdKind::view)
    return name == "operator=" ? ResultFrom::object : ResultFrom::objectsBorrows;
  if (name == "release")
    return ResultFrom::objectsBorrows; // unique_ptr hands its ownership over
  if (ret->isReferenceType() || ret->isPointerType())
    return ResultFrom::object;
  if (const CXXRecordDecl *rd = ret->getAsCXXRecordDecl()) {
    const StdKind rk = stdKind(rd);
    if (rk == StdKind::owner || rk == StdKind::shared || rk == StdKind::erased)
      return ResultFrom::objectsBorrows; // a copy: substr, lock
    llvm::SmallVector<QualType, 4> args;
    typeArgs(md->getParent(), args);
    for (QualType a : args)
      if (a.getCanonicalType().getUnqualifiedType() == ret.getUnqualifiedType())
        return ResultFrom::objectsBorrows; // an element by value: value_or, a popped element
    return ResultFrom::object;             // an iterator or a view into the owner
  }
  return ResultFrom::objectsBorrows;
}

std::optional<bool> Facts::stdWritesObject(const CXXMethodDecl *md) {
  const StdKind kind = stdKind(md->getParent());
  if (kind == StdKind::none)
    return std::nullopt;
  if (md->isStatic())
    return false;
  if (llvm::isa<CXXDestructorDecl>(md))
    return true;
  if (md->isConst())
    return false;
  const std::string name = nameOf(md);
  if (kind == StdKind::view)
    return name == "operator=" || name == "remove_prefix" || name == "remove_suffix" || name == "swap";
  return !accessor(md->getParent()->getName(), name);
}

std::optional<bool> Facts::stdWritesParam(const FunctionDecl *fd, unsigned i) {
  // Functions that hand their argument on as a pointer or reference (`std::addressof(x)` is Rust's `&raw mut x`):
  // they change nothing; a write through their result is a write where it happens.
  if (!llvm::isa<CXXMethodDecl>(fd) && inStd(fd) && fd->getIdentifier() &&
      llvm::StringSwitch<bool>(fd->getName())
          .Cases({"addressof", "ref", "cref", "as_const"}, true)
          .Default(false))
    return false;
  const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd);
  const StdKind kind = md ? stdKind(md->getParent()) : StdKind::none;
  if (kind == StdKind::none)
    return std::nullopt;
  if (kind == StdKind::view)
    return false; // a view is built from what it borrows, and never changes it
  // A forwarding reference (emplace's arguments) does what the constructor it reaches does: derived. A container
  // of the same family is spliced, swapped or merged.
  const FunctionDecl *pattern = fd->getTemplateInstantiationPattern();
  if (pattern && i < pattern->getNumParams() && !pattern->getParamDecl(i)->isParameterPack()) {
    const QualType pt = pattern->getParamDecl(i)->getType();
    if (pt->isRValueReferenceType() && pt.getNonReferenceType()->getAs<TemplateTypeParmType>())
      return std::nullopt; // forwarded: what the constructor it reaches does
  } else if (pattern) {
    return std::nullopt;
  }
  return true;
}

std::optional<bool> Facts::stdStoresParam(const FunctionDecl *fd, unsigned i, bool itself) {
  const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd);
  const StdKind kind = md ? stdKind(md->getParent()) : StdKind::none;
  if (kind == StdKind::none)
    return std::nullopt;
  const QualType pt = fd->getParamDecl(i)->getType();
  if (md->isStatic() || !carrier(pt))
    return false;
  const bool ctor = llvm::isa<CXXConstructorDecl>(md);
  if (kind == StdKind::view) {
    if (!ctor && nameOf(md) != "operator=")
      return false;
    if (!itself)
      return true;
    // Built from a container or an array it borrows; a view or pointer argument is copied.
    if (!ctor || !pt->isLValueReferenceType())
      return false;
    const CXXRecordDecl *rd = pt.getNonReferenceType()->getAsCXXRecordDecl();
    return !rd || stdKind(rd) != StdKind::view;
  }
  if (itself) // owners copy or move what they are given into memory they own, except what builds an element in place
    return emplaceKeepsArgument(md, i);
  if (!carrier(getRecordType(md->getParent())))
    return false; // elements that borrow nothing
  if (!ctor && !*stdWritesObject(md))
    return false;
  if (kind == StdKind::owner && !elementsBorrow(md->getParent())) {
    // It borrows only through its allocator (a `pmr::string`): only an allocator, or a whole container that brings
    // its own, can bring a borrow in; text or elements are copied into memory it owns.
    const CXXRecordDecl *rd = pt.getNonReferenceType()->getAsCXXRecordDecl();
    if (!rd)
      return false;
    if (rd->getIdentifier() && rd->getName().contains("allocator"))
      return true;
    const auto *ps = llvm::dyn_cast<ClassTemplateSpecializationDecl>(rd);
    const auto *os = llvm::dyn_cast<ClassTemplateSpecializationDecl>(md->getParent());
    return ps && os &&
           ps->getSpecializedTemplate()->getCanonicalDecl() == os->getSpecializedTemplate()->getCanonicalDecl();
  }
  return takesElement(fd, i);
}

bool Facts::emplaceKeepsArgument(const CXXMethodDecl *md, unsigned i) {
  if (!llvm::StringSwitch<bool>(nameOf(md)).Cases({"emplace", "emplace_back", "emplace_front"}, true).Default(false))
    return false;
  const FunctionDecl *pattern = md->getTemplateInstantiationPattern();
  if (!pattern)
    return false;
  unsigned first = 0; // where the arguments forwarded to the element's constructor begin
  while (first < pattern->getNumParams() && !pattern->getParamDecl(first)->isParameterPack())
    ++first;
  if (first == pattern->getNumParams() || i < first)
    return false;
  const auto found = md->getParent()->lookup(&md->getASTContext().Idents.get("value_type"));
  const auto *alias = found.empty() ? nullptr : llvm::dyn_cast<TypedefNameDecl>(found.front());
  const CXXRecordDecl *element = alias ? alias->getUnderlyingType()->getAsCXXRecordDecl() : nullptr;
  if (!element || !element->hasDefinition())
    return false;
  const unsigned n = md->getNumParams() - first;
  auto bare = [](QualType t) { return t.getNonReferenceType().getCanonicalType().getUnqualifiedType(); };
  // The constructors the forwarded arguments may pick: same arity, same parameter types up to references and cv.
  for (const CXXConstructorDecl *c : element->getDefinition()->ctors()) {
    if (c->getNumParams() != n || c->isDeleted())
      continue;
    bool matches = true;
    for (unsigned k = 0; k < n && matches; ++k)
      matches = bare(c->getParamDecl(k)->getType()) == bare(md->getParamDecl(first + k)->getType());
    // By value, the argument is moved or copied into the element: only what it borrows flows, which the
    // non-`itself` question covers. By reference, the constructor may keep the argument itself.
    if (matches && c->getParamDecl(i - first)->getType()->isReferenceType() && storesParam(c, i - first, true))
      return true;
  }
  return false;
}

std::optional<bool> Facts::stdParamFlows(const FunctionDecl *fd, unsigned i, bool itself) {
  if (const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd); md && stdKind(md->getParent()) != StdKind::none)
    return false; // what a member returns comes from its object (memberResult), not from its arguments
  if (!inStd(fd) || !fd->getIdentifier())
    return std::nullopt;
  const llvm::StringRef name = fd->getName();
  if ((name == "move" || name == "forward") && fd->getNumParams() == 1)
    return std::nullopt; // the casts, not the algorithm
  // Results that refer to an argument itself: wrappers, element access, and the comparisons that return one of
  // their arguments (`const int &m = std::max(a, 1)` dangles).
  if (llvm::StringSwitch<bool>(name)
          .Cases({"ref", "cref", "addressof", "as_const", "launder", "tie", "forward_as_tuple"}, true)
          .Cases({"get", "get_if", "begin", "end", "cbegin", "cend", "rbegin", "rend", "crbegin", "crend"}, true)
          .Cases({"data", "min", "max", "clamp", "minmax", "back_inserter", "front_inserter", "inserter"}, true)
          .Default(false))
    return true;
  // Algorithms that write to an output iterator return that iterator, advanced: the result is a copy of the output
  // argument, never of the input range (`it = std::copy(sv.begin(), sv.end(), it)` keeps nothing of sv). The output
  // parameter is found by the names the standard libraries give it; without one, every argument may flow, below.
  if (llvm::StringSwitch<bool>(name)
          .Cases({"copy", "copy_if", "copy_n", "copy_backward", "move", "move_backward", "transform"}, true)
          .Cases({"fill_n", "generate_n", "replace_copy", "replace_copy_if", "remove_copy", "remove_copy_if"}, true)
          .Cases({"unique_copy", "reverse_copy", "rotate_copy", "merge", "set_union", "set_intersection"}, true)
          .Cases({"set_difference", "set_symmetric_difference", "partition_copy", "inclusive_scan"}, true)
          .Cases({"exclusive_scan", "partial_sum", "adjacent_difference", "uninitialized_copy"}, true)
          .Cases({"uninitialized_move", "uninitialized_copy_n", "uninitialized_fill_n"}, true)
          .Default(false)) {
    const bool fillsFirst = name == "fill_n" || name == "generate_n" || name == "uninitialized_fill_n";
    // The parameter's name, from whichever declaration gives one (a library's forward declarations of the
    // algorithms often leave them unnamed).
    const FunctionDecl *pattern = fd->getTemplateInstantiationPattern() ? fd->getTemplateInstantiationPattern() : fd;
    auto nameOf = [&](unsigned k) -> std::string {
      for (const FunctionDecl *r : pattern->redecls())
        if (k < r->getNumParams() && r->getParamDecl(k)->getIdentifier())
          return r->getParamDecl(k)->getName().lower();
      return {};
    };
    auto output = [&](unsigned k) {
      const std::string n = nameOf(k);
      if (n.empty())
        return false;
      if (fillsFirst)
        return n.find("first") != std::string::npos || n.find("dest") != std::string::npos;
      return n.find("result") != std::string::npos || n.find("dest") != std::string::npos ||
             n.find("d_first") != std::string::npos || n.find("out") != std::string::npos;
    };
    bool any = false;
    for (unsigned k = 0; k < pattern->getNumParams(); ++k)
      any = any || output(k);
    if (any && i < pattern->getNumParams())
      return !itself && output(i);
  }
  // Results built from copies of the arguments, or iterators copied from iterator arguments.
  if (llvm::StringSwitch<bool>(name)
          .Cases({"make_unique", "make_shared", "allocate_shared", "make_optional", "make_pair", "make_tuple"}, true)
          .Cases({"make_unique_for_overwrite", "make_shared_for_overwrite", "make_any", "make_from_tuple"}, true)
          .Cases({"make_move_iterator", "make_reverse_iterator", "next", "prev", "to_address", "construct_at"}, true)
          .Cases({"as_bytes", "as_writable_bytes", "move_if_noexcept"}, true)
          .Cases({"find", "find_if", "find_if_not", "find_end", "find_first_of", "adjacent_find", "search"}, true)
          .Cases({"search_n", "lower_bound", "upper_bound", "partition_point", "equal_range", "mismatch"}, true)
          .Cases({"min_element", "max_element", "minmax_element", "is_sorted_until", "is_heap_until"}, true)
          .Cases({"remove", "remove_if", "unique", "partition", "stable_partition", "rotate", "shift_left"}, true)
          .Cases({"shift_right", "copy", "copy_if", "copy_n", "copy_backward", "move", "move_backward"}, true)
          .Cases({"transform", "fill_n", "generate_n", "replace_copy", "replace_copy_if", "remove_copy"}, true)
          .Cases({"remove_copy_if", "unique_copy", "reverse_copy", "rotate_copy", "partial_sort_copy"}, true)
          .Cases({"merge", "set_union", "set_intersection", "set_difference", "set_symmetric_difference"}, true)
          .Cases({"partition_copy", "inclusive_scan", "exclusive_scan", "partial_sum", "adjacent_difference"}, true)
          .Cases({"iota", "uninitialized_copy", "uninitialized_move", "uninitialized_fill_n"}, true)
          .Default(false))
    return !itself;
  return std::nullopt;
}

std::optional<bool> Facts::stdReleasesParam(const FunctionDecl *fd, unsigned i) {
  if (!fd->getIdentifier() && fd->getOverloadedOperator() != OO_Call)
    return std::nullopt;
  const auto *md = llvm::dyn_cast<CXXMethodDecl>(fd);
  const DeclContext *dc = md ? md->getParent()->getDeclContext() : fd->getDeclContext();
  if (!inStdContext(dc))
    return std::nullopt;
  // default_delete::operator(), and every allocator's `deallocate(p, n)` (allocator_traits takes the allocator
  // first): the first pointer parameter is freed.
  const bool deleter = md && md->getOverloadedOperator() == OO_Call && md->getParent()->getIdentifier() &&
                       md->getParent()->getName() == "default_delete";
  if (!deleter && !(fd->getIdentifier() && fd->getName() == "deallocate"))
    return std::nullopt;
  for (unsigned p = 0; p < fd->getNumParams(); ++p)
    if (fd->getParamDecl(p)->getType()->isPointerType())
      return p == i;
  return false;
}

std::optional<bool> Facts::cReleasesParam(const FunctionDecl *fd, unsigned i) {
  if (!fd->getIdentifier() || !fd->isExternC())
    return std::nullopt;
  // Each frees (or unmaps, or closes and frees) what its first parameter points to; `realloc` gives it up too, as
  // Rust's `realloc` takes the old allocation.
  const bool first = llvm::StringSwitch<bool>(fd->getName())
                         .Cases({"realloc", "reallocarray", "reallocf", "_aligned_free", "_aligned_realloc"}, true)
                         .Cases({"fclose", "pclose", "closedir", "freeaddrinfo", "freeifaddrs", "globfree"}, true)
                         .Cases({"regfree", "freelocale", "munmap", "dlclose", "iconv_close", "if_freenameindex"}, true)
                         .Cases({"aligned_free", "free_sized", "free_aligned_sized"}, true)
                         .Default(false);
  if (!first)
    return std::nullopt;
  return i == 0;
}

} // namespace reloco::tidy
