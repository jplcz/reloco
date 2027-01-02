// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file test_cases.cpp
 * @brief Tests with rows, types and fixtures that hold, written with reloco/test_cases.hpp. Those that fail are in
 * samples_cases.cpp.
 */

#include <reloco/array.hpp>
#include <reloco/string_view.hpp>
#include <reloco/test_cases.hpp>
#include <reloco/test_faults.hpp>
#include <reloco/unique_ptr.hpp>
#include <reloco/vector.hpp>

#include <cstdint>
#include <limits>

namespace {

using reloco::result;
using reloco::string_view;

/** A text and the number in it. */
struct number_case {
  string_view text;
  int value;
};
constexpr reloco::array<number_case, 3> numbers{{{"0", 0}, {"-7", -7}, {"2147483647", 2147483647}}};

/** As many as its number, from 1 on. */
constexpr reloco::array<std::size_t, 3> places{{1, 2, 3}};

/** Made by its constructor; cannot move. */
struct three_numbers {
  explicit three_numbers(const reloco::test::context &t RELOCO_LIFETIMEBOUND) noexcept : v(t.allocator()) {
    for (int i = 1; i <= 3; ++i) {
      RELOCO_REQUIRE_OK(v.try_push_back(i));
    }
  }
  three_numbers(const three_numbers &) = delete;
  three_numbers &operator=(const three_numbers &) = delete;
  reloco::vector<int> v;
};

/** Made by a function that may fail. */
struct made {
  static result<made> make(const reloco::test::context &t RELOCO_LIFETIMEBOUND) noexcept {
    made m{reloco::vector<int>(t.allocator())};
    RELOCO_RETURN_IF_ERROR(m.v.try_push_back(4));
    return m;
  }
  reloco::vector<int> v;
};

/** Made by a function that has a place for it. */
struct large {
  static result<reloco::unique_ptr<large>> make(const reloco::test::context &t RELOCO_LIFETIMEBOUND) noexcept {
    return reloco::unique_ptr<large>::try_allocate(t.allocator());
  }
  reloco::array<std::byte, 100000> bytes{};
};

struct plain {
  int value{5};
};

} // namespace

RELOCO_TEST_EACH(rows, are_given_in_order, places) {
  RELOCO_CHECK_EQ(row, t.round().row.value_or(9) + 1);
  RELOCO_CHECK_EQ(t.which().rows()->count, 3);
}

RELOCO_TEST_EACH(rows, have_members, numbers) {
  RELOCO_REQUIRE_VALUE(const int read, row.text.template try_parse<int>());
  RELOCO_CHECK_EQ(read, row.value);
}

RELOCO_TEST_EVERY_FAULT_EACH(rows, with_every_fault, places) {
  reloco::vector<int> v(t.allocator());
  RELOCO_FAULT_EXPECT(v.try_resize(row));
  RELOCO_CHECK_EQ(v.size(), row);
  RELOCO_FAULT_MUST_SHOW();
}

RELOCO_TEST_TYPES(types, hold_their_limits, std::int8_t, std::uint16_t, std::int64_t) {
  const T most = std::numeric_limits<T>::max();
  RELOCO_CHECK_GT(most, 0);
  constexpr reloco::array<std::size_t, 3> sizes{{1, 2, 8}};
  RELOCO_CHECK_EQ(sizeof(T), sizes[t.round().row.value_or(0)]);
}

RELOCO_TEST_EVERY_FAULT_TYPES(types, with_every_fault, int, char) {
  reloco::vector<T> v(t.allocator());
  RELOCO_FAULT_EXPECT(v.try_push_back(T{}));
  RELOCO_FAULT_MUST_SHOW();
}

RELOCO_TEST_WITH(three_numbers, fixtures, by_constructor) {
  RELOCO_CHECK_EQ(f.v, (reloco::array<int, 3>{{1, 2, 3}}));
  RELOCO_CHECK_EQ(t.memory().blocks, 1, "that of the vector, and not the fixture");
  f.v.clear();
}

RELOCO_TEST_WITH(three_numbers, fixtures, are_new_each_time) { RELOCO_CHECK_EQ(f.v.size(), 3); }

RELOCO_TEST_WITH(made, fixtures, by_function) { RELOCO_CHECK_EQ(f.v[0], 4); }

RELOCO_TEST_WITH(large, fixtures, in_a_place_of_their_own) { RELOCO_CHECK_EQ(f.bytes.size(), 100000); }

RELOCO_TEST_WITH(plain, fixtures, without_arguments) { RELOCO_CHECK_EQ(f.value, 5); }

RELOCO_TEST_EVERY_FAULT_WITH(three_numbers, fixtures, are_made_without_a_fault) {
  RELOCO_REQUIRE_EQ(f.v.size(), 3);
  RELOCO_CHECK_EQ(t.faults().steps(), 0);
  const bool grown = f.v.try_resize(100).has_value();
  RELOCO_CHECK_EQ(f.v.size(), grown ? 100 : 3);
}
