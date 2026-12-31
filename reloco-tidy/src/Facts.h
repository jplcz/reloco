// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Facts derived from code: what a type can hold, what a function does to its object and parameters, and what its
// result refers to. Nothing here reads an annotation; each answer comes from fields and bodies. Where a body is not
// available the answer is the conservative one (the function may do anything a signature allows).
#pragma once

#include "clang/AST/Decl.h"
#include "clang/AST/DeclCXX.h"
#include "clang/AST/Expr.h"
#include "clang/AST/ExprCXX.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"

#include <optional>

namespace reloco::tidy {

// Where a borrow may come from: a parameter, a field of `this`, or (anyThis) anything of `this`.
struct Origin {
  const clang::ParmVarDecl *param = nullptr;
  // In a closure's body: a variable the closure captured by reference, which names the variable's own place there.
  const clang::ValueDecl *captured = nullptr;
  const clang::FieldDecl *field = nullptr;
  bool anyThis = false;
  // Only `this` itself, the object's address (not its members, nor a copy of `*this`).
  bool thisValue = false;
  // False: only what refers to the origin itself; a copy of it (a class passed or built by value) carries the
  // origin's borrows but does not borrow the origin.
  bool throughCopies = true;
  // False: a result of code the analyzer cannot see (an indirect call, no definition) does not flow from its
  // arguments; the enclosing function's declaration says instead.
  bool opaqueFlows = true;
  // A store into a raw pointer (or value_ptr) does not count: it keeps only a borrow that must not dangle, as Rust's
  // `*mut T` (an intrusive back-link set by `menu.add(item)`).
  bool skipRawStores = false;
  // Only pointer members declared owned point into the origin: a view's (RELOCO_POINTER) other pointers are what it
  // borrows, whatever a translation unit's code does with them.
  bool declaredOwnersOnly = false;
};

class Facts {
public:
  // A written lifetimebound or lifetime_capture_by(this) adds its borrow to what the body shows, as a Rust signature
  // binds callers whatever the body does: a hint can only make the analysis stricter. The annotation check turns it
  // off, to tell a hint the code does not need from one it does.
  bool honorHints = true;

  // What an indirect call returns is taken to borrow its arguments, as nothing says otherwise. Off, only what a body or
  // a declaration shows counts: the annotation check asks for a hint on proof, not on that assumption (a rule given as
  // a function pointer, whose type cannot say that its result borrows the text and not the stream).
  bool indirectFlows = true;

  // A function whose facts entry the analysis sets aside, to derive what its body does (BodyFacts.h): what the
  // entry states is what is checked against the result, so it cannot be an input. Other functions keep theirs.
  const clang::FunctionDecl *setAside = nullptr;
  bool asideFrom(const clang::FunctionDecl *fd) const {
    return setAside && fd && fd->getCanonicalDecl() == setAside->getCanonicalDecl();
  }

  // A value of the type may refer to memory it does not own: a reference, a pointer the type does not release,
  // or a class with such a member (closures included). An owned pointer carries what its target carries.
  bool carrier(clang::QualType t);
  // A base every constructor builds over the object's own storage: a self-borrow, not a carried one.
  bool baseBuiltFromItself(const clang::CXXRecordDecl *rd, const clang::CXXBaseSpecifier &b);

  // Destroying a value of the type may use the borrows it carries (Rust's drop check): a user-written destructor,
  // or a member function it calls, reads a member that carries borrows or hands the object to code the analyzer
  // cannot see; or a member, base or element it destroys uses its own. Destroying a reference, a pointer or a
  // view uses nothing, and a container's destruction uses only what its elements' does (Rust's may_dangle).
  bool dropUses(clang::QualType t);

  // The member is released by its class: some member function passes its value (directly, through accessors or
  // locals) to something that frees it. A borrow of what it points to is then a borrow of the object.
  bool ownedField(const clang::FieldDecl *fd);

  // The member may be released by its class: proven (ownedField), or its value reaches code the analyzer cannot
  // see. What it points to may then be the object's own memory.
  bool mayOwnField(const clang::FieldDecl *fd);

  // The function frees what parameter `i` points to: `delete`, the global deallocation functions, or a call that
  // passes it on to a function that does (deleters, allocators).
  bool releasesParam(const clang::FunctionDecl *fd, unsigned i);

  // The member function changes the object's own state: assigns, increments or frees a member, calls a mutating
  // member, or passes a member on by non-const reference. Writes through pointer members change the pointee, not
  // the object. Without a body: true for a non-const member.
  bool writesObject(const clang::CXXMethodDecl *md);

  // The member function writes through what the object borrows mutably: a non-const reference member, a mutable
  // handle member or a standard writer it holds (Rust: `&mut self` reaching a `&mut T` field). A call to it writes
  // what the object borrows, which makes that borrow exclusive (rule B1). Without a body: true for a non-const
  // member of a class holding such a member. A standard writer's non-const members do.
  bool writesThroughBorrows(const clang::CXXMethodDecl *md);

  // The function may change the argument bound to parameter `i` (a non-const reference parameter it writes through).
  bool writesParam(const clang::FunctionDecl *fd, unsigned i);

  // How a member function's result relates to its object.
  // A set: the result may borrow the object itself, carry what the object borrows, or both.
  enum class ResultFrom { nothing = 0, object = 1, objectsBorrows = 2, both = 3 };
  ResultFrom memberResult(const clang::CXXMethodDecl *md);

  // `operator*`/`operator->` of an owner (a `Box`): what it hands out is a part of the object, as Rust's built-in
  // `Box` deref. Not a pointer class (`value_ref`), nor a class with public fields (a plain aggregate).
  bool ownerDeref(const clang::CXXMethodDecl *md);

  // A borrow carried by parameter `i` may reach the result (a reference, pointer or carrier); for a constructor,
  // the object being built. Without a body: whenever both can carry one.
  // itself: the argument itself (what a reference parameter refers to, what a pointer points to) reaches it, not
  // only what the argument carries (a splice moves another list's borrows; it does not borrow the list).
  bool paramFlows(const clang::FunctionDecl *fd, unsigned i, bool itself = false);

  // std::optional or reloco::optional, if @p t is one; and the one whose value or whole self the operand @p e of a
  // move names.
  static const clang::CXXRecordDecl *optionalClass(clang::QualType t);
  static const clang::CXXRecordDecl *optionalMoved(const clang::Expr *e);

  // With honorHints: whether @p fd's body hands on what its calls declare to borrow from parameter `i`, or from the
  // object, whatever @p fd itself declares. A call into unsafe code may show nothing in its body, and its signature
  // is what counts then.
  bool bodyFlows(const clang::FunctionDecl *fd, unsigned i);
  bool bodyFlowsFromObject(const clang::CXXMethodDecl *md);

  // Rust's nested lifetimes (`fn f<'t, 's>(ops: &'t [Op<'s>]) -> Error<'s>`): how deep below the argument the
  // borrows the result carries sit. 0: the argument itself (a reference parameter's referent); 1: what the argument
  // carries (the table a span refers to); 2 or more: only what those carry (an element's own borrows, copied out of
  // the table). noLevel when nothing of the argument reaches the result. A level that cannot be told is the
  // shallowest the parameter allows, so a deeper one is only ever derived from code that shows it.
  static constexpr int noLevel = 1 << 20;
  int paramLevel(const clang::FunctionDecl *fd, unsigned i);
  // The result carries only what the argument's referents carry, not the argument's own borrow (level 2 or more).
  bool paramFlowsInner(const clang::FunctionDecl *fd, unsigned i) {
    const int l = paramLevel(fd, i);
    return l >= 2 && l != noLevel;
  }
  // The same for a member function's object: its result carries only what the object's borrows refer to carry.
  bool memberResultInner(const clang::CXXMethodDecl *md);
  // The same for a variable a closure captured by reference, seen from the closure's call operator: 0 when its
  // result refers to the variable itself, 1 when it carries what the variable carries (Rust: `|| ts.here()` returns
  // an error borrowing the source, not `ts`), deeper for less, noLevel when nothing of it reaches the result.
  // `var` null: the enclosing object, through a `[this]` capture.
  int captureLevel(const clang::CXXMethodDecl *callOperator, const clang::ValueDecl *var);
  // The call operator @p fd calls its parameter @p i with, when the parameter is used only so (`std::forward<F>(f)(x)`,
  // Rust's `F: FnOnce(&T) -> U` called and not kept): what the result takes from it is what that call returns.
  const clang::CXXMethodDecl *onlyCalled(const clang::FunctionDecl *fd, unsigned i);
  // A closure `arg` that callee `fd` only calls as its parameter `i` (`Ref::map(g, |r| ...)`): whether the call's
  // result carries what flows from `o`, which is what the closure's own result takes from its captures. None when it
  // cannot tell (not a closure, or not one the callee only calls).
  std::optional<bool> closureCallFlows(const clang::FunctionDecl *fd, unsigned i, const clang::Expr *arg,
                                       const Origin &o, int depth);
  // What a closure's call operator returns, from its captures: where its result comes from, and whether only what
  // its borrows carry (memberResultInner). nullopt for any other function.
  std::optional<std::pair<ResultFrom, bool>> closureResult(const clang::CXXMethodDecl *md, const clang::Stmt *body);

  // Rust's lifetime parameters of a struct: which part of a value holds which borrows. A slot is a leaf member
  // (a reference, pointer, view or other carrier with no carrier members of its own to look into) of the value's
  // class or of its bases and members; it is global, so a slot survives copies of the value into other objects.
  struct Slot {
    enum Kind { reset, keep, field } kind = reset; // reset: no slot known; keep: the argument's own slots
    llvm::SmallVector<const clang::FieldDecl *, 2> members; // field: every member that keeps it
  };
  // Where the result of a call (the object, for a constructor) keeps what argument `i` carries.
  Slot paramSlot(const clang::FunctionDecl *fd, unsigned i);
  // The slots of its object whose borrows a member function's result carries: what its body shows, or the fields that
  // its RELOCO_LT_RETURN names (Rust: `fn run(&mut self) -> Made<'m>` of a `Cutter<'p, 'm>`). Empty: any of them.
  llvm::SmallVector<const clang::FieldDecl *, 2> resultSlots(const clang::CXXMethodDecl *md);
  // The slots of the fields that carry a lifetime the function's RELOCO_LT_RETURN names.
  llvm::SmallVector<const clang::FieldDecl *, 2> namedSlots(const clang::CXXMethodDecl *md);
  // A field whose borrow reaches the result, as the body shows, though RELOCO_LT_RETURN names others only.
  const clang::FieldDecl *unnamedInResult(const clang::CXXMethodDecl *md);
  // Code of the class stores what slot `a` borrows in slot `b`, or the other way round, perhaps through a third: they
  // are one lifetime (Rust would refuse the store for a struct that tells them apart).
  bool slotsMix(const clang::CXXRecordDecl *rd, const clang::FieldDecl *a, const clang::FieldDecl *b);
  // The slots that member `f` holds: itself, or those its class splits into.
  llvm::SmallVector<const clang::FieldDecl *, 4> slotsIn(const clang::FieldDecl *f);
  // The member is one of the class's slots.
  bool slotOf(const clang::CXXRecordDecl *rd, const clang::FieldDecl *f);
  // The slot lies in member `f`: it is `f`, or one of the slots `f`'s own class splits into.
  bool slotWithin(const clang::FieldDecl *f, const clang::FieldDecl *slot);
  // Member `f` holds slots of `rd`: it is one, or its class's slots are.
  bool holdsSlotsOf(const clang::CXXRecordDecl *rd, const clang::FieldDecl *f);

  // The member function stores a borrow carried by parameter `i` into its object (rule A2).
  // safeOnly: what it keeps as a safe borrow, not in raw pointers (a back-link lent under Pin and Drop).
  bool storesParam(const clang::FunctionDecl *fd, unsigned i, bool itself = false, bool safeOnly = false);
  // What parameter i carries reaches a parameter that requires 'static (RELOCO_REQUIRE_STATIC) in fd's body:
  // fd's own parameter must say so, as Rust's `fn wrap<T: 'static>(v: T)` does.
  bool paramReachesStatic(const clang::FunctionDecl *fd, unsigned i);
  // A raw pointer, or a class wrapping one whose dereference is unsafe (`value_ptr`, Rust's `*const T`).
  static bool rawPointerType(clang::QualType t);
  // Parameter i's borrow is stored into what parameter j (a reference or pointer) refers to:
  // `lifetime_capture_by(j)`, Rust's `fn attach(owner: &'a O, holder: &mut H<'a>)`.
  // What calls store into local `vd` through an argument that refers to it (`init(&local.ctx, page)`).
  void localStores(const clang::VarDecl *vd, llvm::SmallVectorImpl<const clang::Expr *> &out);
  static bool elementArgument(const clang::CXXMethodDecl *md, unsigned i);
  bool storesParamInto(const clang::FunctionDecl *fd, unsigned i, unsigned j, bool itself = false);
  // The member function stores a borrow of its object (or what the object carries) into what parameter j refers to:
  // `lifetime_capture_by(j)` after the parameter list, Rust's `fn lend_to(&'a mut self, holder: &mut H<'a>)`.
  bool storesThisInto(const clang::FunctionDecl *fd, unsigned j, bool itself = false);
  // The function builds a value from parameter `j` in the storage pointer parameter `k` points to (placement new, as
  // a construct_at helper does): the storage's owner keeps what the value carries.
  bool constructsThrough(const clang::FunctionDecl *fd, unsigned j, unsigned k, bool itself);

  // The value of `e` may carry a borrow that comes from `o`.
  bool flowsFrom(const clang::Expr *e, const Origin &o);
  // A view built from the origin itself (`std::reference_wrapper<T>(x)`): what it hands out refers to the origin.
  bool viewOfItself(const clang::Expr *obj, const Origin &o, int depth);

  // What a lambda's body does to a by-reference capture when it is called.
  bool lambdaWritesCapture(const clang::LambdaExpr *le, const clang::ValueDecl *captured);
  // A part of a variable (the fields that lead to it; none: all of it) that a lambda captures by reference.
  struct CapturedPart {
    llvm::SmallVector<const clang::FieldDecl *, 2> path;
    bool writes = false;
  };
  // What a lambda borrows of a variable it captures by reference: the parts that its body names, when it names only
  // fields (Rust 2021, RFC 2229: closures capture disjoint fields), or else the whole variable.
  llvm::SmallVector<CapturedPart, 2> capturedParts(const clang::LambdaExpr *le, const clang::ValueDecl *captured);
  // A closure class's call operator `op` writes what it captured by reference, or the object through `this`: it is
  // Rust's FnMut, which a shared (`Fn`) call may not run.
  bool closureWritesCaptures(const clang::CXXMethodDecl *op);
  // A closure capturing `this` writes the object through it.
  bool lambdaWritesThis(const clang::LambdaExpr *le) {
    return exprWritesObject(le->getBody(), le->getCallOperator()->getASTContext());
  }
  // The body writes the variable (or what it refers to): assigns, increments, calls a mutating member, passes it on
  // by non-const reference.
  bool bodyWrites(const clang::Stmt *body, const clang::ValueDecl *v) { return writesVia(body, v, 0); }

  // The clang hints a declaration carries (on any redeclaration). Where no body is visible they are the function's
  // signature, as an extern declaration's is in Rust; elsewhere reloco-annotation checks them against the body.
  static bool paramBound(const clang::FunctionDecl *fd, unsigned i);
  static bool paramCapturedByThis(const clang::FunctionDecl *fd, unsigned i);
  static bool paramCapturedByParam(const clang::FunctionDecl *fd, unsigned i, unsigned j);
  // The parameters a call through a function pointer declares (`result<void> (*setup)(src_t &src, fn h
  // [[clang::lifetime_capture_by(src)]])`, a vtable's entry): its signature, as a Rust `fn(..)` pointer type carries
  // its lifetimes. Empty when the callee is no declared pointer.
  static llvm::SmallVector<const clang::ParmVarDecl *, 8> indirectParams(const clang::CallExpr *c);
  // Parameter @p i of such a declarator is marked lifetime_capture_by(parameter @p j).
  static bool declaratorCapturedByParam(llvm::ArrayRef<const clang::ParmVarDecl *> ps, unsigned i, unsigned j);
  static bool thisCapturedByParam(const clang::FunctionDecl *fd, unsigned j); // capture_by(j) after the parameters
  static bool thisBound(const clang::FunctionDecl *fd); // [[clang::lifetimebound]] after the parameter list
  static bool hinted(const clang::FunctionDecl *fd);    // any of the three
  // Rust's named lifetimes, for a signature clang's hints cannot state: RELOCO_LT_RETURN(a) on a function says its
  // result borrows only what carries `a`: a parameter tagged RELOCO_LT(a), what the object borrows through a field
  // tagged RELOCO_LT(a), the object itself when the function is tagged RELOCO_LT_THIS(a).
  static llvm::SmallVector<llvm::StringRef, 2> returnLifetimes(const clang::FunctionDecl *fd);
  // The names one declaration carries, for a prefix such as "reloco_lt:".
  static llvm::SmallVector<llvm::StringRef, 2> lifetimes(const clang::Decl *d, llvm::StringRef prefix);
  static bool thisLifetime(const clang::FunctionDecl *fd, llvm::StringRef name);
  static bool paramLifetime(const clang::FunctionDecl *fd, unsigned i, llvm::StringRef name);
  static bool fieldLifetime(const clang::CXXRecordDecl *rd, llvm::StringRef name, int depth = 0);
  // What the names say a member's result borrows; nullopt when it states none.
  static std::optional<ResultFrom> namedMemberResult(const clang::CXXMethodDecl *md);
  static bool namedParamFlows(const clang::FunctionDecl *fd, unsigned i);
  // RELOCO_LT_INNER(a) on parameter `i`, with `a` among the result's names: the result carries only what the
  // argument's referents carry (level 2), the name's only claim.
  static bool namedParamInner(const clang::FunctionDecl *fd, unsigned i);
  // A RELOCO_LT name on parameter `i` that the result names: the result borrows the argument itself.
  static bool namedParamOuter(const clang::FunctionDecl *fd, unsigned i);
  // RELOCO_UNBOUND_RESULT on a declaration of `fd`, or of the template it was instantiated from.
  static bool markedUnbound(const clang::FunctionDecl *fd);
  // An unsafe function marked RELOCO_UNBOUND_RESULT (Rust's lifetime transmute): its result borrows nothing. The mark
  // on a safe function is refused (reloco-annotation) and means nothing.
  static bool unboundResult(const clang::FunctionDecl *fd);
  // The level RELOCO_LT_INNER names: what the parameter's referents carry, one level below them. A reference
  // parameter's referent is the argument itself (level 0), so its borrows are level 1 (Rust's
  // `v: &'v View<'m>` -> `&'m str`); a view taken by value refers to its elements (level 1), whose own borrows are
  // level 2 (`ops: &'t [Op<'s>]` -> `E<'s>`).
  static int innerLevel(const clang::FunctionDecl *fd, unsigned i);
  // RELOCO_FREES(i...) ([[clang::annotate("reloco_frees", i...)]]): whether it names parameter i; nullopt
  // when the declaration states nothing.
  static std::optional<bool> declaredFrees(const clang::FunctionDecl *fd, unsigned i);
  // What a thread boundary requires of the argument bound to parameter `i` (Rust's spawn<F: Send + 'static>):
  // RELOCO_REQUIRE_SEND, RELOCO_REQUIRE_SYNC (its referent) and RELOCO_REQUIRE_STATIC (it borrows nothing that
  // dies before the program ends) on the parameter. std::thread's and std::jthread's constructors and std::async
  // require Send and 'static of every argument.
  enum class Requires { send, sync, staticLifetime };
  static bool paramRequires(const clang::FunctionDecl *fd, unsigned i, Requires what);
  // The same for 'static, and for code reloco-tidy does not check (a system header: a third-party library), whose
  // declarations cannot carry the attribute, also what its visible body does (paramReachesStatic). Checked code is
  // held to its declaration instead (reloco-annotation asks for the attribute), as Rust holds callers to a signature.
  bool requiresStatic(const clang::FunctionDecl *fd, unsigned i);
  // `body` passes a value flowing from `o` to code the analyzer cannot see (an indirect call, no definition).
  bool reachesOpaque(const clang::Stmt *body, const Origin &o);

  // Declared a shared owner (RELOCO_SHARED_OWNER, [[clang::annotate("reloco_shared_owner")]]): its pointer members
  // carry no lifetime of their own, as Rc's NonNull does. Built from another shared owner it is a co-owner, not a
  // borrow; reloco-annotation checks that its copies retain and its destructor releases.
  static bool sharedOwner(const clang::CXXRecordDecl *rd);
  // A member that gives the object a fresh value whatever it held, as an assignment does (Rust: `x = None`,
  // `x = Vec::new()`): declared [[clang::reinitializes]] (RELOCO_REINITIALIZES), or, in the standard library, which
  // cannot be marked, a known container's `clear`/`assign` and a smart pointer's or optional's `reset`.
  static bool reinitializes(const clang::CXXMethodDecl *md);
  // Declared RELOCO_PHANTOM_BORROW, as Rust's PhantomData<&'a T>: it holds nothing, yet carries a borrow of what
  // its constructor's reference parameters name.
  static bool phantomBorrow(const clang::CXXRecordDecl *rd);
  // Declared RELOCO_PIN_LINK: an immovable link that unlinks itself as it goes (Pin and Drop); stores into its
  // pointer members keep no borrow.
  static bool pinLink(const clang::CXXRecordDecl *rd);
  // A pinned link (the class or one of its bases RELOCO_PIN_LINK), or a raw pointer or reference to one: linked
  // anywhere, it keeps no borrow, as the node removes itself from wherever it is linked (tokio's intrusive nodes
  // under Pin and Drop).
  static bool pinLinked(clang::QualType t);

  // The standard library's classes, as StdModel.cpp states them. A view borrows shared (&'a T); a writer borrows
  // what it is built from and writes through it (&'a mut T: an inserter, a stream iterator, a stream over a buffer).
  enum class StdKind { none, owner, erased, shared, view, writer };
  static StdKind stdKind(const clang::CXXRecordDecl *rd);

  // A view (a standard one or a `[[gsl::Pointer]]` class) whose copies are copies of its borrow (Rust's `&T`, which
  // is Copy): a trivial destructor. A guard is not one: it ends its borrow as it is destroyed (Rust's `Ref`, which is
  // Drop), so what it hands out borrows the guard itself.
  static bool copiesBorrow(const clang::CXXRecordDecl *rd);
  // A `[[gsl::Pointer]]` class with a destructor: a guard (Rust's `Ref`, `MutexGuard`), whose borrow ends with it.
  static bool guard(const clang::CXXRecordDecl *rd);
  // `operator->` that hands out the address of one of the object's own fields (`return &value_;`): what it reaches
  // is a part of the object, not something stored elsewhere that the object points to (a lock guard's `value_`).
  static bool arrowIntoItself(const clang::CXXMethodDecl *md);

private:
  // Stated facts for the standard library (StdModel.cpp); nullopt: derive from the body.
  std::optional<bool> stdCarrier(const clang::CXXRecordDecl *rd);
  std::optional<ResultFrom> stdMemberResult(const clang::CXXMethodDecl *md);
  std::optional<bool> stdWritesObject(const clang::CXXMethodDecl *md);
  std::optional<bool> stdWritesParam(const clang::FunctionDecl *fd, unsigned i);
  bool elementsBorrow(const clang::CXXRecordDecl *rd);
  std::optional<bool> stdStoresParam(const clang::FunctionDecl *fd, unsigned i, bool itself);
  // An emplace (`optional::emplace`, `vector::emplace_back`): whether the element constructor its arguments reach
  // keeps argument @p i itself (`emplace(x)` of a `view(T &x [[lifetimebound]])`).
  bool emplaceKeepsArgument(const clang::CXXMethodDecl *md, unsigned i);
  // `builds T(args)` (std.rfacts): parameter i of fd is forwarded to a constructor of `element`, which keeps the
  // argument itself (by reference, or through a conversion whose result borrows it: a string to a string_view).
  bool buildKeepsArgument(const clang::FunctionDecl *fd, const clang::CXXRecordDecl *element, unsigned i);
  std::optional<bool> stdParamFlows(const clang::FunctionDecl *fd, unsigned i, bool itself);
  static clang::QualType getRecordType(const clang::CXXRecordDecl *rd);

  bool ownedCarrier(clang::QualType t);
  std::optional<bool> stdDropUses(const clang::CXXRecordDecl *rd);
  bool bodyUsesBorrows(const clang::Stmt *s, int depth);
  bool exprWritesObject(const clang::Stmt *s, clang::ASTContext &ctx);
  // With @p part, only what is written of that part of @p root.
  bool writesVia(const clang::Stmt *body, const clang::ValueDecl *root, int depth,
                 llvm::ArrayRef<const clang::FieldDecl *> part = {});
  bool flows(const clang::Expr *e, const Origin &o, int depth);
  bool localFlows(const clang::VarDecl *vd, const Origin &o, int depth);
  // The shallowest level (see paramLevel) at which `e` relates to `o`; a place's level is its depth below the
  // origin, a value's the depth of what it refers to. noLevel when it does not.
  int levelOf(const clang::Expr *e, const Origin &o, int depth);
  int callLevel(const clang::FunctionDecl *fd, unsigned i, const clang::Expr *arg, const Origin &o, int depth);
  // into: null for the object (`*this`), else a reference or pointer parameter whose referent is the place.
  // statics: instead, a variable with static storage (a global, a static member or local), and what it leads to.
  bool storesInto(const clang::Stmt *body, const Origin &o, int depth, const clang::ParmVarDecl *into = nullptr,
                  bool statics = false);
  bool codeStoresInto(const clang::FunctionDecl *def, const Origin &o, const clang::ParmVarDecl *into = nullptr);
  bool releases(const clang::Stmt *body, const Origin &o);
  // The function overwrites `field` of the argument bound to `param`: what it read from there was taken.
  bool takenFrom(const clang::ParmVarDecl *param, const clang::FieldDecl *field);
  void ownedFields(const clang::CXXRecordDecl *rd);
  bool leafSlot(const clang::FieldDecl *f);
  void leafSlots(const clang::CXXRecordDecl *rd, llvm::SmallVectorImpl<const clang::FieldDecl *> &out, int depth);
  std::optional<Slot> slotIn(const clang::Expr *e, const clang::ParmVarDecl *p, int depth);
  // The slots of `this` the value of `e` carries borrows from; false when they cannot be told.
  bool slotsOf(const clang::Expr *e, llvm::SmallPtrSetImpl<const clang::FieldDecl *> &out, int depth);

  // A cache of answers about functions and types, which call each other. An answer computed below the top that
  // leaned on a cutoff (maxDepth) or on a placeholder (a recursion still in progress) is an approximation: it is
  // handed to the caller that asked, and kept only until that top-level question is answered, so what a function's
  // facts are does not depend on which caller asked first, and each question is worked out once per top-level one
  // (not once per path to it, which grows exponentially with the depth).
  template <class K, class V> struct Memo {
    llvm::DenseMap<K, V> done;
    llvm::DenseMap<K, V> open;
    llvm::DenseMap<K, std::pair<V, unsigned>> approx; // with the top-level question it belongs to
    void forget(const K &k) {
      done.erase(k);
      approx.erase(k);
    }
  };
  // The remembered answer, the placeholder of a recursion in progress or an approximation of this top-level question
  // (both approximations), or null.
  template <class K, class V> std::optional<V> recall(Memo<K, V> &m, const K &k) {
    if (auto it = m.done.find(k); it != m.done.end())
      return it->second;
    if (auto it = m.open.find(k); it != m.open.end()) {
      ++approx_;
      return it->second;
    }
    if (auto it = m.approx.find(k); it != m.approx.end() && it->second.second == top_) {
      ++approx_;
      return it->second.first;
    }
    return std::nullopt;
  }
  template <class K, class V> unsigned enter(Memo<K, V> &m, const K &k, V placeholder) {
    m.open[k] = placeholder;
    ++nest_;
    return approx_;
  }
  template <class K, class V> V settle(Memo<K, V> &m, const K &k, V v, unsigned before) {
    --nest_;
    m.open.erase(k);
    if (nest_ == 0 || approx_ == before) {
      m.done[k] = v;
      m.approx.erase(k);
    } else {
      m.approx[k] = {v, top_};
    }
    if (nest_ == 0)
      ++top_; // the approximations made for this question are spent
    return v;
  }
  // A cutoff: the answer is what the signature allows, not what the code does.
  // Only for a question that recall() does not know: one in progress is a recursion, however deep it comes back.
  template <class V> V cutoff(V v) {
    ++approx_;
    return v;
  }
  unsigned approx_ = 0;
  int nest_ = 0;
  unsigned top_ = 0; // the top-level question being answered

  Memo<const clang::Type *, bool> carrier_;
  llvm::DenseMap<const clang::Type *, bool> dropUses_;
  llvm::DenseMap<const clang::FieldDecl *, bool> owned_;
  llvm::DenseMap<const clang::CXXMethodDecl *, bool> throughBorrows_;
  // Members whose value reaches code the analyzer cannot see (no body, a virtual call): they may be released.
  llvm::DenseMap<const clang::FieldDecl *, bool> maybeReleased_;
  // Classes whose members call member functions the analyzer cannot see on the object itself.
  llvm::DenseMap<const clang::CXXRecordDecl *, bool> opaque_;
  llvm::DenseMap<const clang::CXXRecordDecl *, bool> ownedScanned_;
  Memo<std::pair<const clang::FunctionDecl *, unsigned>, bool> releases_;
  Memo<std::pair<const clang::FunctionDecl *, unsigned>, bool> flows_;
  Memo<std::pair<const clang::FunctionDecl *, unsigned>, int> levels_;
  Memo<const clang::CXXMethodDecl *, bool> memberInner_;
  Memo<std::pair<const clang::CXXMethodDecl *, const clang::ValueDecl *>, int> captureLevels_;
  Memo<std::pair<const clang::FunctionDecl *, unsigned>, bool> stores_;
  std::map<std::pair<const clang::FunctionDecl *, unsigned>, bool> reachesStatic_;
  Memo<std::pair<const clang::FunctionDecl *, unsigned>, bool> constructs_;
  Memo<std::pair<const clang::FunctionDecl *, const clang::FieldDecl *>, bool> memberFlows_;
  Memo<const clang::CXXMethodDecl *, bool> writes_;
  llvm::DenseMap<std::pair<const clang::ParmVarDecl *, const clang::FieldDecl *>, bool> taken_;
  Memo<const clang::CXXMethodDecl *, ResultFrom> result_;
  const clang::CXXMethodDecl *judged_ = nullptr; // bodyFlowsFromObject sets this method's own hints aside
  bool returnsFrom(const clang::FunctionDecl *def, unsigned i, bool itself);
  Memo<std::pair<const clang::FunctionDecl *, unsigned>, Slot> paramSlot_;
  llvm::DenseMap<const clang::CXXMethodDecl *, std::optional<llvm::SmallPtrSet<const clang::FieldDecl *, 4>>>
      resultSlots_;
  // Of a class: a number for each group of slots that its code mixes.
  using Groups = llvm::DenseMap<const clang::FieldDecl *, const clang::FieldDecl *>;
  llvm::DenseMap<const clang::CXXRecordDecl *, Groups> mixed_;
  // Object @p obj holds what flows from the origin only in slots that a result of @p md does not carry.
  bool heldApart(const clang::CXXMethodDecl *md, const clang::Expr *obj, const Origin &o, int depth);
  void mixSlots(const clang::CXXRecordDecl *rd, Groups &groups, int depth);
  std::optional<llvm::SmallPtrSet<const clang::FieldDecl *, 4>> derivedSlots(const clang::CXXMethodDecl *md, int depth);
  int depth_ = 0;
  // The locals that one question of `flows` has come to.
  struct Locals {
    struct Known {
      const clang::VarDecl *local;
      int depth;
      bool flows;
    };
    const Origin *origin = nullptr;
    llvm::SmallVector<Known, 8> known;
  };
  Locals locals_;
};

// What a structured binding names: for `auto [a, b] = f();` a use of `a` is one of the first field of the hidden
// object, or for tuples of the hidden reference to it (`std::get<0>`). Null for anything else.
const clang::Expr *boundExpr(const clang::Expr *e);

// The expression with parentheses, implicit casts, temporaries and cleanups looked through.
const clang::Expr *strip(const clang::Expr *e);

// The member expression's chain ends at `this` (implicitly or explicitly): `m_`, `this->m_.x`.
bool rootedAtThis(const clang::Expr *e);
// A member its template declares of a template parameter's type (`T m_value;`), seen in an instantiation.
bool genericValueField(const clang::FieldDecl *f);
// `fd` is std::`name`.
bool isStd(const clang::FunctionDecl *fd, llvm::StringRef name);

} // namespace reloco::tidy
