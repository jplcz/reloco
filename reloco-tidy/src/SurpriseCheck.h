// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// reloco-surprise (rules P1 to P10): code that compiles, and does something else than it says. Each report names what
// happens, and what to write instead:
//
//  * moves that copy (`std::move` of something const), and a moved-from optional that a destructor takes for a full
//  one;
//  * objects and results dropped at once: a guard without a name, the future of std::async, what std::remove returns;
//  * conversions nobody asked for: `s = 65`, `string{50, '*'}`, `if (o)` with an optional<bool>, a literal as a bool,
//    a sum in the type of its start value, a slice of a derived object;
//  * copies that look like references: `const pair<K, V> &` over a map, `auto` of a vector<bool>'s element;
//  * a std::thread that nobody joins, which ends the program;
//  * the default allocator, where another one was given;
//  * SIZE_MAX, npos or -1 for "there is none", taken for a number, and shifts and differences out of range.
//
// Option reloco-surprise.Strict (off): also `map[key]` that is only read, an optional ordered against a value, and
// tables of names whose hash everyone can compute.
#pragma once

#include "Ranges.h"
#include "Unsafe.h"

#include "clang-tidy/ClangTidyCheck.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"

#include <memory>
#include <optional>

namespace reloco::tidy {

class SurpriseCheck : public clang::tidy::ClangTidyCheck {
public:
  SurpriseCheck(llvm::StringRef name, clang::tidy::ClangTidyContext *context)
      : ClangTidyCheck(name, context), strict_(Options.get("Strict", false)) {}
  void storeOptions(clang::tidy::ClangTidyOptions::OptionMap &options) override {
    Options.store(options, "Strict", strict_);
  }
  void registerMatchers(clang::ast_matchers::MatchFinder *finder) override;
  void check(const clang::ast_matchers::MatchFinder::MatchResult &result) override;
  bool isLanguageVersionSupported(const clang::LangOptions &lo) const override { return lo.CPlusPlus; }

private:
  void dropped(const clang::Expr *whole, clang::ASTContext &ctx);
  void call(const clang::CallExpr *c, clang::ASTContext &ctx);
  void construct(const clang::CXXConstructExpr *c);
  void variable(const clang::VarDecl *v);
  void destructor(const clang::CXXDestructorDecl *d);
  void overMap(const clang::CXXForRangeStmt *loop);
  bool once(clang::SourceLocation at);

  // SurpriseNumbers.cpp
  void number(const clang::ImplicitCastExpr *cast, clang::ASTContext &ctx);
  void compare(const clang::BinaryOperator *b, clang::ASTContext &ctx);
  void product(const clang::BinaryOperator *b, clang::ASTContext &ctx);
  void signedSum(const clang::BinaryOperator *b, clang::ASTContext &ctx);
  void oneAnswer(const clang::BinaryOperator *b, clang::ASTContext &ctx);
  void steppedOver(const clang::Stmt *loop, clang::ASTContext &ctx);
  void askedLate(const clang::BinaryOperator *both, clang::ASTContext &ctx);
  void signedCharacter(const clang::CastExpr *cast, clang::ASTContext &ctx);
  Changes &changes(clang::ASTContext &ctx);

  // SurpriseCalls.cpp
  void errorNumber(const clang::Expr *whole, clang::ASTContext &ctx);
  void errorAsLength(const clang::CastExpr *cast, clang::ASTContext &ctx);
  void lastByte(const clang::ArraySubscriptExpr *a, clang::ASTContext &ctx);
  void cFunction(const clang::CallExpr *c, clang::ASTContext &ctx);
  void askedByName(const clang::IfStmt *s, clang::ASTContext &ctx);

  // SurpriseLogic.cpp
  void condition(const clang::BinaryOperator *b, clang::ASTContext &ctx);
  void askedWithOr(const clang::CastExpr *cast, clang::ASTContext &ctx);
  void arithmetic(const clang::BinaryOperator *b, clang::ASTContext &ctx);
  void negated(const clang::CastExpr *cast, clang::ASTContext &ctx);
  void smallCounter(const clang::Stmt *loop, clang::ASTContext &ctx);
  void chain(const clang::IfStmt *s, clang::ASTContext &ctx);
  void atomics(const clang::CallExpr *c, clang::ASTContext &ctx);
  void twice(const clang::VarDecl *v, clang::ASTContext &ctx);
  void onlyReserved(const clang::CXXOperatorCallExpr *c, clang::ASTContext &ctx);
  void owner(const clang::CXXConstructExpr *c, clang::ASTContext &ctx);
  void order(const clang::FunctionDecl *fn);
  void standardCall(const clang::CallExpr *c, clang::ASTContext &ctx);

  // SurpriseAllocator.cpp
  void otherAllocator(const clang::FunctionDecl *fn);

  // SurpriseMarkers.cpp
  // A value that stands for "there is none", and the function it comes from or the variable that has it.
  struct Marker {
    ValueRange::Int value = 0;
    const clang::FunctionDecl *from = nullptr;
    const clang::VarDecl *variable = nullptr;
  };
  std::optional<Marker> marker(const clang::Expr *e, const clang::Expr *use, clang::ASTContext &ctx, unsigned depth);
  std::optional<Marker> returnedMarker(const clang::FunctionDecl *fd, clang::ASTContext &ctx, unsigned depth);
  bool takenUnasked(const clang::ParmVarDecl *p, const clang::FunctionDecl *def, clang::ASTContext &ctx);
  void unasked(const clang::Expr *e, clang::ASTContext &ctx);
  void impossible(const clang::BinaryOperator *b, clang::ASTContext &ctx);

  // SurpriseLengths.cpp
  void lengths(const clang::Expr *e, clang::ASTContext &ctx);
  void wrapped(const clang::Expr *length, bool index, clang::ASTContext &ctx);
  void searchedFor(const clang::Expr *index, clang::ASTContext &ctx);
  void unsetMember(const clang::Expr *index, clang::ASTContext &ctx);
  void shiftedBy(const clang::BinaryOperator *b, clang::ASTContext &ctx);

  // SurpriseOutcomes.cpp
  void outcomes(const clang::FunctionDecl *fn, clang::ASTContext &ctx);
  void staleLength(const clang::VarDecl *length, const clang::ValueDecl *text, const clang::Stmt *body,
                   llvm::ArrayRef<const clang::CallExpr *> calls, clang::ASTContext &ctx);
  void notedTooEarly(const clang::CallExpr *allocation, const clang::Stmt *body,
                     llvm::ArrayRef<const clang::IfStmt *> ifs, clang::ASTContext &ctx);
  void stepOfNone(const clang::BinaryOperator *step, clang::ASTContext &ctx);

  // SurpriseHabits.cpp
  void addedUp(const clang::BinaryOperator *b);
  void padding(const clang::CallExpr *c, clang::ASTContext &ctx);
  void habit(const clang::CallExpr *c, clang::ASTContext &ctx);
  void operatorNames(const clang::CXXOperatorCallExpr *c);
  void forwarding(const clang::CallExpr *c, clang::ASTContext &ctx);
  void caught(const clang::CXXCatchStmt *s);
  void overrides(const clang::CXXMethodDecl *m);
  void predictable(const clang::DeclaratorDecl *d);
  void bitField(const clang::FieldDecl *f);
  void sizeOf(const clang::UnaryExprOrTypeTraitExpr *e);
  void lateQuestion(const clang::IfStmt *s, clang::ASTContext &ctx);

  std::unique_ptr<Changes> changes_;
  std::shared_ptr<UnsafeRegions> regions_ = std::make_shared<UnsafeRegions>();

  llvm::DenseMap<const clang::FunctionDecl *, std::optional<Marker>> markers_;
  llvm::DenseMap<const clang::ParmVarDecl *, bool> taken_;

  bool strict_;
  llvm::DenseSet<unsigned> reported_;
};

} // namespace reloco::tidy
