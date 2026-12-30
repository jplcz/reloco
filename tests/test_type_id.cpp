// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/error.hpp>
#include <reloco/ordering.hpp>
#include <reloco/sso_string.hpp>
#include <reloco/string.hpp>
#include <reloco/string_view.hpp>
#include <reloco/type_id.hpp>

#include <cstdint>
#include <cstring>
#include <type_traits>
#include <unordered_set>

namespace {

struct alpha {};
struct beta {};
struct unnamed_type {};

} // namespace

RELOCO_TYPE_ID_NAME(alpha, "alpha");

TEST(TypeIdTest, SameTypeCompareEqual) {
  EXPECT_EQ(reloco::type_id::of<alpha>(), reloco::type_id::of<alpha>());
  EXPECT_EQ(reloco::type_id_of<alpha>(), reloco::type_id_of<alpha>());
}

TEST(TypeIdTest, DifferentTypesCompareUnequal) { EXPECT_NE(reloco::type_id::of<alpha>(), reloco::type_id::of<beta>()); }

TEST(TypeIdTest, CvAndReferenceQualificationAreDistinctIdentities) {
  EXPECT_NE(reloco::type_id::of<alpha>(), reloco::type_id::of<const alpha>());
  EXPECT_NE(reloco::type_id::of<alpha>(), reloco::type_id::of<alpha &>());
}

TEST(TypeIdTest, DefaultConstructedIsTheNoTypeSentinel) {
  reloco::type_id id;
  EXPECT_FALSE(id);
  EXPECT_NE(id, reloco::type_id::of<alpha>());
  EXPECT_EQ(id, reloco::type_id());
}

TEST(TypeIdTest, OfProducesATruthyValidIdentity) { EXPECT_TRUE(static_cast<bool>(reloco::type_id::of<alpha>())); }

TEST(TypeIdTest, TotalOrderingIsConsistentAndIrreflexive) {
  auto a = reloco::type_id::of<alpha>();
  auto b = reloco::type_id::of<beta>();
  EXPECT_FALSE(a < a);
  EXPECT_TRUE((a < b) != (b < a) || a == b);
  EXPECT_EQ(a <= a, true);
  EXPECT_EQ(a >= a, true);
  EXPECT_EQ(a < b, !(a >= b) || a == b);
}

TEST(TypeIdTest, HashIsConsistentForEqualIdentities) {
  EXPECT_EQ(reloco::type_id::of<alpha>().hash(), reloco::type_id::of<alpha>().hash());
}

TEST(TypeIdTest, UsableAsAnUnorderedSetKeyViaStdHashSpecialization) {
  std::unordered_set<reloco::type_id> ids;
  ids.insert(reloco::type_id::of<alpha>());
  ids.insert(reloco::type_id::of<alpha>());
  ids.insert(reloco::type_id::of<beta>());
  EXPECT_EQ(ids.size(), 2u);
  EXPECT_EQ(ids.count(reloco::type_id::of<alpha>()), 1u);
  EXPECT_EQ(ids.count(reloco::type_id::of<beta>()), 1u);
}

TEST(TypeIdTest, NameIsNullptrForATypeWithNoRegisteredName) {
  EXPECT_EQ(reloco::type_id::of<unnamed_type>().name(), nullptr);
}

TEST(TypeIdTest, NameIsNullptrForTheNoTypeSentinel) { EXPECT_EQ(reloco::type_id().name(), nullptr); }

TEST(TypeIdTest, RelocoTypeIdNameRegistersACustomDebugName) {
  const char *name = reloco::type_id::of<alpha>().name();
  ASSERT_NE(name, nullptr);
  EXPECT_STREQ(name, "alpha");
}

TEST(TypeIdTest, NameDoesNotAffectEqualityOrOrdering) {
  // `alpha` (named) and `beta` (unnamed) still compare exactly like any
  // other pair of distinct types; a registered name is a pure add-on.
  EXPECT_NE(reloco::type_id::of<alpha>(), reloco::type_id::of<beta>());
  EXPECT_EQ(reloco::type_id::of<alpha>(), reloco::type_id::of<alpha>());
}

TEST(TypeIdTest, FundamentalTypesHaveRegisteredNames) {
  EXPECT_STREQ(reloco::type_id::of<bool>().name(), "bool");
  EXPECT_STREQ(reloco::type_id::of<int>().name(), "int");
  EXPECT_STREQ(reloco::type_id::of<unsigned int>().name(), "unsigned int");
  EXPECT_STREQ(reloco::type_id::of<long long>().name(), "long long");
#ifdef RELOCO_ENABLE_FLOAT
  EXPECT_STREQ(reloco::type_id::of<float>().name(), "float");
  EXPECT_STREQ(reloco::type_id::of<double>().name(), "double");
#endif
  EXPECT_STREQ(reloco::type_id::of<std::nullptr_t>().name(), "std::nullptr_t");
}

TEST(TypeIdTest, ClassicRelocoTypesHaveRegisteredNames) {
  EXPECT_STREQ(reloco::type_id::of<reloco::type_id>().name(), "reloco::type_id");
  EXPECT_STREQ(reloco::type_id::of<reloco::error>().name(), "reloco::error");
  EXPECT_STREQ(reloco::type_id::of<reloco::ordering>().name(), "reloco::ordering");
  EXPECT_STREQ(reloco::type_id::of<reloco::string>().name(), "reloco::string");
  EXPECT_STREQ(reloco::type_id::of<reloco::string_view>().name(), "reloco::string_view");
  EXPECT_STREQ(reloco::type_id::of<reloco::sso_string>().name(), "reloco::sso_string");
}

// RELOCO_TYPE_ID_BY_NAME: two distinct types registered under one name stand in
// for one type's copies in two modules that do not share type_id_tag<T>::tag
// (DLLs, -Bsymbolic, RTLD_LOCAL plugins).
namespace by_name_one {
struct same {};
} // namespace by_name_one
namespace by_name_two {
struct same {};
} // namespace by_name_two
RELOCO_TYPE_ID_NAME(by_name_one::same, "reloco_test::same");
RELOCO_TYPE_ID_NAME(by_name_two::same, "reloco_test::same");

TEST(TypeIdTest, RegisteredNameIsIdentityOnlyUnderTypeIdByName) {
  const auto one = reloco::type_id::of<by_name_one::same>();
  const auto two = reloco::type_id::of<by_name_two::same>();
#if RELOCO_TYPE_ID_BY_NAME
  EXPECT_EQ(one, two);
  EXPECT_FALSE(one != two);
  EXPECT_EQ(one.hash(), two.hash());
  EXPECT_FALSE(one < two);
  EXPECT_FALSE(two < one);
  EXPECT_TRUE(one <= two && one >= two);
#else
  EXPECT_NE(one, two);
#endif
}

TEST(TypeIdTest, DifferentNamesAndUnnamedTypesStayDistinct) {
  RELOCO_UNSAFE("test code: fixed test buffers are indexed within their bounds") {
    const auto named = reloco::type_id::of<alpha>();
    const auto other = reloco::type_id::of<by_name_one::same>();
    const auto unnamed = reloco::type_id::of<unnamed_type>();
    const auto unnamed2 = reloco::type_id::of<beta>();
    EXPECT_NE(named, other);
    EXPECT_NE(named, unnamed);
    EXPECT_NE(unnamed, unnamed2);
    EXPECT_NE(reloco::type_id(), unnamed);
    // A strict total order: exactly one of a < b, b < a for distinct identities.
    const reloco::type_id all[] = {named,
                                   other,
                                   unnamed,
                                   unnamed2,
                                   reloco::type_id(),
                                   reloco::type_id::of<const alpha>(),
                                   reloco::type_id::of<alpha &>(),
                                   reloco::type_id::of<const alpha &>(),
                                   reloco::type_id::of<alpha *>(),
                                   reloco::type_id::of<beta &>()};
    for (const auto &a : all) {
      for (const auto &b : all) {
        if (a == b)
          EXPECT_FALSE(a < b);
        else
          EXPECT_NE(a < b, b < a);
      }
    }
  }
}

// Qualified and pointer forms derive their identity from the registered base under RELOCO_TYPE_ID_BY_NAME: the
// exact qualifier chain must match, so `T &` never equals `const T &`, `T`, or `T &&`.
TEST(TypeIdTest, QualifiedFormsOfRegisteredTypes) {
  RELOCO_UNSAFE("test code: fixed test buffers are indexed within their bounds") {
    using reloco::type_id;
    using one = by_name_one::same;
    using two = by_name_two::same;
#if RELOCO_TYPE_ID_BY_NAME
    EXPECT_EQ(type_id::of<one &>(), type_id::of<two &>());
    EXPECT_EQ(type_id::of<one &>().hash(), type_id::of<two &>().hash());
    EXPECT_EQ(type_id::of<const one &>(), type_id::of<const two &>());
    EXPECT_EQ(type_id::of<one &&>(), type_id::of<two &&>());
    EXPECT_EQ(type_id::of<const volatile one>(), type_id::of<const volatile two>());
    EXPECT_EQ(type_id::of<const one *const &>(), type_id::of<const two *const &>());
    EXPECT_EQ(type_id::of<one **>(), type_id::of<two **>());
#else
    EXPECT_NE(type_id::of<one &>(), type_id::of<two &>());
#endif
    // Different chains on the same base: always distinct.
    const type_id forms[] = {type_id::of<one>(),          type_id::of<const one>(),
                             type_id::of<volatile one>(), type_id::of<const volatile one>(),
                             type_id::of<one &>(),        type_id::of<const one &>(),
                             type_id::of<one &&>(),       type_id::of<one *>(),
                             type_id::of<const one *>(),  type_id::of<one *const>(),
                             type_id::of<one **>(),       type_id::of<one *&>()};
    for (const auto &a : forms) {
      for (const auto &b : forms) {
        if (&a != &b) {
          EXPECT_NE(a, b);
          EXPECT_NE(a < b, b < a);
        }
      }
    }
    // Unregistered bases keep address identity in every form, and the debug name stays the type's own.
    EXPECT_NE(type_id::of<beta &>(), type_id::of<unnamed_type &>());
    EXPECT_EQ(nullptr, type_id::of<one &>().name());
    EXPECT_EQ(type_id::of<alpha &>(), type_id::of<alpha &>());
  }
}

#if RELOCO_TYPE_ID_BY_NAME
TEST(TypeIdTest, ByNameComparisonIsConstexpr) {
  static_assert(reloco::type_id::of<by_name_one::same>() == reloco::type_id::of<by_name_two::same>());
  static_assert(reloco::type_id::of<alpha>() != reloco::type_id::of<by_name_one::same>());
  static_assert(reloco::type_id::of<by_name_one::same &>() == reloco::type_id::of<by_name_two::same &>());
  static_assert(reloco::type_id::of<by_name_one::same &>() != reloco::type_id::of<const by_name_two::same &>());
  static_assert(std::is_trivially_copyable_v<reloco::type_id>);
}
#endif
