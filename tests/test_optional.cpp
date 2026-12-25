// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include "reloco/error.hpp"
#include "reloco/expected.hpp"
#include "reloco/optional.hpp"
#include <cstddef>
#include <gtest/gtest.h>
#include <memory>
#include <new>
#include <string>

using namespace reloco;

// --- Helper class to track non-trivial lifecycles ---
struct LifetimeTracker {
  static int instances_alive;
  static int destructions;

  int value;

  explicit LifetimeTracker(int v) : value(v) {
    RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
      ++instances_alive;
    }
  }
  LifetimeTracker(const LifetimeTracker &o) : value(o.value) {
    RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
      ++instances_alive;
    }
  }
  LifetimeTracker(LifetimeTracker &&o) noexcept : value(o.value) {
    RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
      ++instances_alive;
      o.value = -1;
    }
  }

  LifetimeTracker &operator=(const LifetimeTracker &o) {
    value = o.value;
    return *this;
  }

  LifetimeTracker &operator=(LifetimeTracker &&o) noexcept {
    value = o.value;
    o.value = -1;
    return *this;
  }

  ~LifetimeTracker() {
    RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
      --instances_alive;
      ++destructions;
    }
  }

  static void reset_counts() {
    RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
      instances_alive = 0;
      destructions = 0;
    }
  }
};

int LifetimeTracker::instances_alive = 0;
int LifetimeTracker::destructions = 0;

class OptionalTest : public ::testing::Test {
protected:
  void SetUp() override { LifetimeTracker::reset_counts(); }
};

// --- Tests ---

TEST(OptionalAliasingTest, ArgumentsOutsideTheValueAreFine) {
  optional<std::string> o(std::string(40, 'x'));
  const std::string other(10, 'y');
  o.emplace(other);
  EXPECT_EQ(o.value(), other);
  const optional<std::string> old = o.replace(std::string(3, 'z'));
  EXPECT_EQ(old.value(), other);
  EXPECT_EQ(o.value(), "zzz");
  optional<std::string> empty;
  empty.emplace(o.value()); // another optional's value
  EXPECT_EQ(empty.value(), "zzz");
}

TEST_F(OptionalTest, EmptyState) {
  optional<int> empty1;
  optional<int> empty2(nullopt);

  EXPECT_FALSE(empty1.has_value());
  EXPECT_FALSE(static_cast<bool>(empty2));

  // Fallible access
  auto res = empty1.try_value();
  ASSERT_FALSE(res.has_value());
  EXPECT_EQ(res.error(), error::not_found);

  EXPECT_EQ(empty1.value_or(42), 42);
}

TEST_F(OptionalTest, ValueStateAndAccessTiers) {
  optional<int> opt(42);
  EXPECT_TRUE(opt.has_value());

  // Checked tier
  EXPECT_EQ(opt.value(), 42);
  EXPECT_EQ(*opt, 42);

  // Fallible tier
  auto res = opt.try_value();
  ASSERT_TRUE(res.has_value());
  EXPECT_EQ(res.value(), 42);

  // Unsafe tier
  RELOCO_UNSAFE("opt holds a value (assigned above), which unsafe_value requires") {
    EXPECT_EQ(opt.unsafe_value(), 42);
    EXPECT_EQ(*opt.unsafe_ptr(), 42);
  }
}

TEST_F(OptionalTest, OkOrIntegration) {
  optional<int> empty;
  optional<int> full(99);

  auto res1 = empty.ok_or(error::invalid_argument);
  ASSERT_FALSE(res1.has_value());
  EXPECT_EQ(res1.error(), error::invalid_argument);

  auto res2 = full.ok_or(error::invalid_argument);
  ASSERT_TRUE(res2.has_value());
  EXPECT_EQ(res2.value(), 99);
}

TEST_F(OptionalTest, OkConvertsSuccessToPresentOptional) {
  expected<int, error> ok(42);
  optional<int> opt = Ok(ok);
  ASSERT_TRUE(opt.has_value());
  EXPECT_EQ(*opt, 42);
}

TEST_F(OptionalTest, OkConvertsFailureToEmptyOptional) {
  expected<int, error> err{reloco::unexpected{error::invalid_argument}};
  optional<int> opt = Ok(err);
  EXPECT_FALSE(opt.has_value());
}

TEST_F(OptionalTest, ErrConvertsFailureToPresentOptional) {
  expected<int, error> err{reloco::unexpected{error::invalid_argument}};
  optional<error> opt = Err(err);
  ASSERT_TRUE(opt.has_value());
  EXPECT_EQ(*opt, error::invalid_argument);
}

TEST_F(OptionalTest, ErrConvertsSuccessToEmptyOptional) {
  expected<int, error> ok(42);
  optional<error> opt = Err(ok);
  EXPECT_FALSE(opt.has_value());
}

TEST_F(OptionalTest, InPlaceConstruction) {
  struct MultiArg {
    int a;
    float b;
    MultiArg(int a_arg, float b_arg) : a(a_arg), b(b_arg) {}
  };

  optional<MultiArg> opt(std::in_place, 10, 3.14f);
  EXPECT_TRUE(opt.has_value());
  EXPECT_EQ(opt->a, 10);
  EXPECT_FLOAT_EQ(opt->b, 3.14f);
}

TEST_F(OptionalTest, LifecycleTracking) {
  RELOCO_UNSAFE("Inspects the moved-from object on purpose: reloco defines its state after a move (empty, null), which "
                "safe code never reads.") {
    {
      optional<LifetimeTracker> opt1;
      EXPECT_EQ(LifetimeTracker::instances_alive, 0);

      opt1.emplace(42);
      EXPECT_EQ(LifetimeTracker::instances_alive, 1);

      optional<LifetimeTracker> opt2 = opt1; // Copy
      EXPECT_EQ(LifetimeTracker::instances_alive, 2);

      opt2.reset();
      EXPECT_EQ(LifetimeTracker::instances_alive, 1);
      EXPECT_EQ(LifetimeTracker::destructions, 1);

      opt2 = std::move(opt1); // Move assign full to empty
      // Rust `Option`-style move semantics: opt1 is left empty (not an
      // engaged optional wrapping a moved-from value), so opt1's
      // LifetimeTracker is destroyed as part of the move.
      EXPECT_EQ(LifetimeTracker::instances_alive, 1);
      EXPECT_EQ(LifetimeTracker::destructions, 2);
      EXPECT_EQ(opt2->value, 42);
    }

    // Both out of scope
    EXPECT_EQ(LifetimeTracker::instances_alive, 0);
  }
}

TEST_F(OptionalTest, Swap) {
  optional<int> empty;
  optional<int> full(10);

  empty.swap(full);
  EXPECT_TRUE(empty.has_value());
  EXPECT_EQ(*empty, 10);
  EXPECT_FALSE(full.has_value());

  optional<int> full2(20);
  empty.swap(full2);
  EXPECT_EQ(*empty, 20);
  EXPECT_EQ(*full2, 10);
}

TEST_F(OptionalTest, Comparisons) {
  optional<int> empty;
  optional<int> opt1(10);
  optional<int> opt2(10);
  optional<int> opt3(20);

  // Against nullopt
  EXPECT_TRUE(empty == nullopt);
  EXPECT_FALSE(opt1 == nullopt);
  EXPECT_TRUE(opt1 != nullopt);

  // Against values
  EXPECT_TRUE(opt1 == 10);
  EXPECT_FALSE(opt1 == 20);
  EXPECT_TRUE(empty != 10);

  // Against optionals
  EXPECT_TRUE(opt1 == opt2);
  EXPECT_FALSE(opt1 == opt3);
  EXPECT_FALSE(opt1 == empty);
}

TEST_F(OptionalTest, TypestateAsKnownEscapeHatch) {
  optional<int> opt(77);

  // Test mutable escape hatch
  int &val_mut = opt.value();
  EXPECT_EQ(val_mut, 77);
  val_mut = 88;
  EXPECT_EQ(*opt, 88);

  // Test const escape hatch
  const optional<int> &c_opt = opt;
  EXPECT_EQ(c_opt.value(), 88);
}

TEST_F(OptionalTest, Take) {
  optional<int> full(42);
  optional<int> taken = full.take();
  EXPECT_TRUE(taken.has_value());
  EXPECT_EQ(*taken, 42);
  EXPECT_FALSE(full.has_value());

  optional<int> empty;
  optional<int> taken_empty = empty.take();
  EXPECT_FALSE(taken_empty.has_value());
}

TEST_F(OptionalTest, Replace) {
  optional<int> full(1);
  optional<int> old = full.replace(2);
  EXPECT_TRUE(old.has_value());
  EXPECT_EQ(*old, 1);
  EXPECT_TRUE(full.has_value());
  EXPECT_EQ(*full, 2);

  optional<int> empty;
  optional<int> old_empty = empty.replace(9);
  EXPECT_FALSE(old_empty.has_value());
  EXPECT_TRUE(empty.has_value());
  EXPECT_EQ(*empty, 9);
}

TEST_F(OptionalTest, GetOrInsert) {
  optional<int> empty;
  int &ref = empty.get_or_insert(5);
  EXPECT_EQ(ref, 5);
  EXPECT_TRUE(empty.has_value());

  optional<int> full(10);
  int &ref2 = full.get_or_insert(20);
  EXPECT_EQ(ref2, 10);
  EXPECT_EQ(*full, 10);
}

TEST_F(OptionalTest, GetOrInsertWith) {
  optional<int> empty;
  int calls = 0;
  int &ref = empty.get_or_insert_with([&calls]() {
    ++calls;
    return 7;
  });
  EXPECT_EQ(ref, 7);
  EXPECT_EQ(calls, 1);

  optional<int> full(3);
  int &ref2 = full.get_or_insert_with([&calls]() {
    ++calls;
    return 99;
  });
  EXPECT_EQ(ref2, 3);
  EXPECT_EQ(calls, 1); // factory must not be invoked when already present
}

TEST_F(OptionalTest, Then) {
  optional<int> yes = then(true, []() { return 42; });
  ASSERT_TRUE(yes.has_value());
  EXPECT_EQ(*yes, 42);

  bool invoked = false;
  optional<int> no = then(false, [&invoked]() {
    invoked = true;
    return 42;
  });
  EXPECT_FALSE(no.has_value());
  EXPECT_FALSE(invoked); // f must not be invoked when condition is false
}

TEST_F(OptionalTest, ThenSome) {
  optional<int> yes = then_some(true, 5);
  ASSERT_TRUE(yes.has_value());
  EXPECT_EQ(*yes, 5);

  optional<int> no = then_some(false, 5);
  EXPECT_FALSE(no.has_value());
}

TEST_F(OptionalTest, IsSomeIsNone) {
  optional<int> full(1);
  optional<int> empty;

  EXPECT_TRUE(full.is_some());
  EXPECT_FALSE(full.is_none());
  EXPECT_FALSE(empty.is_some());
  EXPECT_TRUE(empty.is_none());
}

TEST_F(OptionalTest, IsSomeAnd) {
  optional<int> full(4);
  optional<int> empty;

  EXPECT_TRUE(full.is_some_and([](int v) { return v == 4; }));
  EXPECT_FALSE(full.is_some_and([](int v) { return v == 5; }));

  bool invoked = false;
  EXPECT_FALSE(empty.is_some_and([&invoked](int) {
    invoked = true;
    return true;
  }));
  EXPECT_FALSE(invoked);
}

TEST_F(OptionalTest, UnwrapAndExpect) {
  optional<int> full(7);
  EXPECT_EQ(full.unwrap(), 7);
  EXPECT_EQ(std::as_const(full).unwrap(), 7);

  optional<int> full2(9);
  EXPECT_EQ(full2.expect("must be present"), 9);
  EXPECT_EQ(std::as_const(full2).expect("must be present"), 9);
}

TEST_F(OptionalTest, UnwrapOr) {
  optional<int> full(3);
  optional<int> empty;

  EXPECT_EQ(full.unwrap_or(10), 3);
  EXPECT_EQ(empty.unwrap_or(10), 10);
  EXPECT_EQ(optional<int>(3).unwrap_or(10), 3);
  EXPECT_EQ(optional<int>(nullopt).unwrap_or(10), 10);
}

TEST_F(OptionalTest, UnwrapOrDefault) {
  optional<int> full(5);
  optional<int> empty;

  EXPECT_EQ(full.unwrap_or_default(), 5);
  EXPECT_EQ(empty.unwrap_or_default(), 0);
  EXPECT_EQ(std::move(full).unwrap_or_default(), 5);
}

TEST_F(OptionalTest, UnwrapOrElse) {
  optional<int> full(6);
  optional<int> empty;

  EXPECT_EQ(full.unwrap_or_else([] { return 100; }), 6);
  EXPECT_EQ(empty.unwrap_or_else([] { return 100; }), 100);
}

TEST_F(OptionalTest, MapOr) {
  optional<int> full(2);
  optional<int> empty;

  EXPECT_EQ(full.map_or(-1, [](int v) { return v * 10; }), 20);
  EXPECT_EQ(empty.map_or(-1, [](int v) { return v * 10; }), -1);
}

TEST_F(OptionalTest, MapOrElse) {
  optional<int> full(2);
  optional<int> empty;

  EXPECT_EQ(full.map_or_else([] { return -1; }, [](int v) { return v * 10; }), 20);
  EXPECT_EQ(empty.map_or_else([] { return -1; }, [](int v) { return v * 10; }), -1);
}

TEST_F(OptionalTest, Zip) {
  optional<int> a(1);
  optional<std::string> b("x");
  optional<int> empty_a;

  auto zipped = a.zip(b);
  ASSERT_TRUE(zipped.has_value());
  EXPECT_EQ(zipped->first, 1);
  EXPECT_EQ(zipped->second, "x");

  EXPECT_FALSE(empty_a.zip(b).has_value());
}

TEST_F(OptionalTest, LogicalXor) {
  optional<int> a(1);
  optional<int> b(2);
  optional<int> empty;

  EXPECT_FALSE(a.logical_xor(b).has_value());
  ASSERT_TRUE(a.logical_xor(empty).has_value());
  EXPECT_EQ(*a.logical_xor(empty), 1);
  ASSERT_TRUE(empty.logical_xor(b).has_value());
  EXPECT_EQ(*empty.logical_xor(b), 2);
  EXPECT_FALSE(empty.logical_xor(optional<int>(nullopt)).has_value());
}

TEST_F(OptionalTest, Flatten) {
  optional<optional<int>> nested_full(optional<int>(5));
  optional<optional<int>> nested_empty_inner{optional<int>(nullopt)};
  optional<optional<int>> nested_empty_outer(nullopt);

  ASSERT_TRUE(flatten(nested_full).has_value());
  EXPECT_EQ(*flatten(nested_full), 5);
  EXPECT_FALSE(flatten(nested_empty_inner).has_value());
  EXPECT_FALSE(flatten(nested_empty_outer).has_value());
}

TEST_F(OptionalTest, Insert) {
  optional<int> opt;
  EXPECT_EQ(opt.insert(3), 3);
  ASSERT_TRUE(opt.has_value());
  EXPECT_EQ(*opt, 3);

  EXPECT_EQ(opt.insert(9), 9);
  EXPECT_EQ(*opt, 9);
}

// Ensure the traits propagate cleanly at compile time
static_assert(is_trivially_relocatable<optional<int>>::value, "optional<int> should be trivially relocatable");

// std::string is NOT trivially relocatable in some standard libraries,
// but if reloco::string is, optional<reloco::string> will be too.
struct TrivialRelocMock {};
template <>
struct RELOCO_UNSAFE("it has no members: copying its bytes moves it") reloco::is_trivially_relocatable<TrivialRelocMock>
    : std::true_type {};

static_assert(is_trivially_relocatable<optional<TrivialRelocMock>>::value,
              "optional<T> must propagate relocatability trait");

namespace {
struct pinned_value {
  int v = 0;
  pinned_value() = default;
  pinned_value(const pinned_value &) = delete;
  pinned_value &operator=(const pinned_value &) = delete;
};
} // namespace

static_assert(!std::is_copy_constructible_v<optional<pinned_value>>);
static_assert(!std::is_move_constructible_v<optional<pinned_value>>);
static_assert(!std::is_copy_assignable_v<optional<pinned_value>>);
static_assert(!std::is_move_assignable_v<optional<pinned_value>>);
static_assert(std::is_copy_constructible_v<optional<int>>);
static_assert(std::is_move_constructible_v<optional<std::unique_ptr<int>>>);
static_assert(!std::is_copy_constructible_v<optional<std::unique_ptr<int>>>);

namespace {
template <typename O, typename = void> struct detail_deref_ok : std::false_type {};
template <typename O>
struct detail_deref_ok<O, std::void_t<decltype(std::declval<O &>().as_deref().has_value())>> : std::true_type {};
template <typename O, typename = void> struct detail_deref_rvalue_ok : std::false_type {};
template <typename O>
struct detail_deref_rvalue_ok<O, std::void_t<decltype(std::declval<O>().as_deref().has_value())>> : std::true_type {};
} // namespace

TEST(OptionalDerefTest, BorrowsThePointee) {
  RELOCO_UNSAFE("test code: values are checked present before they are dereferenced") {
    auto owner = std::make_unique<int>(5);
    optional<std::unique_ptr<int>> held(std::move(owner));
    auto ro = held.as_deref();
    ASSERT_TRUE(ro.has_value());
    EXPECT_EQ(*ro, 5);
    auto rw = held.as_deref_mut();
    ASSERT_TRUE(rw.has_value());
    *rw = 9;
    EXPECT_EQ(**held, 9);

    optional<std::unique_ptr<int>> empty;
    EXPECT_FALSE(empty.as_deref().has_value());
    optional<std::unique_ptr<int>> null_inside{std::unique_ptr<int>()};
    EXPECT_FALSE(null_inside.as_deref().has_value());

    // A raw pointer proves nothing about its target: no as_deref, as Rust's Option<*const T> has none.
    static_assert(!detail_deref_ok<optional<int *>>::value);
    static_assert(detail_deref_ok<optional<std::unique_ptr<int>>>::value);
    static_assert(!detail_deref_rvalue_ok<optional<std::unique_ptr<int>>>::value);
  }
}

// A trivially copyable T makes optional<T> trivially copyable and usable in constant expressions, as Rust's
// Option<T: Copy> is Copy: a move copies, and the source keeps its value.
static_assert(std::is_trivially_copyable_v<optional<int>>);
static_assert(std::is_trivially_copyable_v<optional<const char *>>);
static_assert(!std::is_trivially_copyable_v<optional<std::string>>);
static_assert(optional<int>(7).has_value());
static_assert(!optional<int>().has_value());
static_assert(*optional<int>(7) == 7);

TEST(OptionalTrivialTest, MoveOfACopyTypeCopies) {
  optional<int> source(3);
  const optional<int> moved = std::move(source);
  EXPECT_EQ(*moved, 3);
  EXPECT_EQ(*source, 3); // as Rust: let b = a; leaves an Option<i32> a usable
  source = nullopt;
  EXPECT_FALSE(source.has_value());
  source.emplace(5);
  EXPECT_EQ(*source, 5);
}

TEST(OptionalAsRefTest, BorrowsTheHeldValue) {
  optional<std::string> held(std::string("text"));
  const optional_ref<const std::string> ro = held.as_ref();
  ASSERT_TRUE(ro.has_value());
  EXPECT_EQ(*ro, "text");

  optional_ref<std::string> rw = held.as_mut();
  ASSERT_TRUE(rw);
  rw->append("!");
  EXPECT_EQ(*held, "text!");

  const optional<std::string> empty;
  EXPECT_FALSE(empty.as_ref().has_value());
}

TEST(OptionalRustTest, GetOrInsertDefaultAndUnzip) {
  reloco::optional<int> empty;
  EXPECT_EQ(empty.get_or_insert_default(), 0);
  EXPECT_TRUE(empty.has_value());
  auto [a, b] = reloco::unzip(reloco::optional<std::pair<int, std::string>>(std::pair<int, std::string>(1, "x")));
  ASSERT_TRUE(a && b);
  EXPECT_EQ(*a, 1);
  EXPECT_EQ(*b, "x");
  auto [c, d] = reloco::unzip(reloco::optional<std::pair<int, int>>());
  EXPECT_FALSE(c || d);
  int value = 7;
  EXPECT_EQ(*reloco::optional<int &>(value).copied(), 7);
}

TEST(OptionalRustTest, DestructorGivesTheStorageBack) {
  // Under ASan an empty optional's storage is poisoned. Bytes the optional is gone from belong to someone else again,
  // e.g. to the next object in a coroutine frame.
  using opt = reloco::optional<std::string>;
  const auto storage = std::make_unique<std::byte[]>(sizeof(opt));
  for (const bool engaged : {false, true}) {
    RELOCO_UNSAFE("test code: the storage is large enough and aligned for the optional, which is destroyed once before "
                  "the bytes are written") {
      auto *const o = new (storage.get()) opt();
      if (engaged) {
        *o = std::string("a value");
      }
      o->~opt();
      for (std::size_t i = 0; i < sizeof(opt); ++i) {
        storage[i] = std::byte{1};
      }
      EXPECT_EQ(storage[0], std::byte{1});
    }
  }
}
