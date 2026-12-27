// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "test_cell.hpp"

#include <gtest/gtest.h>

#include <reloco/state_machine.hpp>

#include <string>

namespace state_machine_tests {

enum class S { off, on, heating, resting, deep, broken };
enum class E { power, hot, cold, tick, restart, dive, smash, nothing };

/** Writes down what happens to it. */
struct oven {
  std::string log;
  bool door{true};
  int limit{10};

  void light() noexcept { log += "+on "; }
  void dark() noexcept { log += "-on "; }
  void heat() noexcept { log += "+heating "; }
  void stop_heat() noexcept { log += "-heating "; }
  void rest() noexcept { log += "+resting "; }
  void wake() noexcept { log += "-resting "; }
  void sink() noexcept { log += "+deep "; }
  void rise() noexcept { log += "-deep "; }
  void count(const int &n) noexcept { log += "tick" + std::to_string(n) + " "; }
  void crunch() noexcept { log += "crunch "; }
  [[nodiscard]] bool shut() const noexcept { return door; }
  [[nodiscard]] bool small(const int &n) const noexcept { return n < limit; }

  std::string take() {
    std::string out;
    out.swap(log);
    return out;
  }
};

struct oven_chart : reloco::state_chart<oven, S, E, int> {
  static constexpr auto states =
      list(state(S::off), state(S::on).enter(&oven::light).leave(&oven::dark).starts_in(S::heating),
           state(S::heating).within(S::on).enter(&oven::heat).leave(&oven::stop_heat),
           state(S::resting).within(S::on).enter(&oven::rest).leave(&oven::wake).starts_in(S::deep),
           state(S::deep).within(S::resting).enter(&oven::sink).leave(&oven::rise), state(S::broken));
  static constexpr auto rules =
      list(on(S::off, E::power).when(&oven::shut).go(S::on), on(S::on, E::power).go(S::off),
           on(S::on, E::tick).when(&oven::small).run(&oven::count), on(S::on, E::restart).go(S::on),
           on(S::on, E::smash).run(&oven::crunch).go(S::broken), on(S::heating, E::hot).go(S::resting),
           on(S::resting, E::cold).go(S::heating), on(S::heating, E::dive).go(S::deep),
           on(S::deep, E::tick).when(&oven::small).run(&oven::crunch), on(S::on, E::dive).go(S::resting));
};
using machine = reloco::state_machine<oven_chart>;
static_assert(!std::is_copy_constructible_v<machine>);

TEST(StateMachine, EntersAndLeavesInOrder) {
  const test_cell<oven> o{};
  machine m(*o);
  EXPECT_EQ(m.state(), S::off);
  EXPECT_TRUE(m.handle(E::power));
  EXPECT_EQ(m.state(), S::heating);
  EXPECT_TRUE(m.is_in(S::on));
  EXPECT_FALSE(m.is_in(S::off));
  EXPECT_TRUE(m.handle(E::hot)); // within the same state: that one stays
  EXPECT_EQ(m.state(), S::deep);
  EXPECT_TRUE(m.is_in(S::resting));
  EXPECT_TRUE(m.handle(E::restart)); // to itself: out and in again
  EXPECT_EQ(m.state(), S::heating);
  EXPECT_TRUE(m.handle(E::smash));
  EXPECT_EQ(m.state(), S::broken);
  EXPECT_FALSE(m.handle(E::power));
  EXPECT_EQ(o->take(), "+on +heating -heating +resting +deep -deep -resting -on +on +heating -heating -on crunch ");
}

TEST(StateMachine, GuardsAndData) {
  const test_cell<oven> o{};
  o->door = false;
  machine m(*o);
  EXPECT_FALSE(m.handle(E::power));
  EXPECT_EQ(m.state(), S::off);
  o->door = true;
  EXPECT_TRUE(m.handle(E::power));
  (void)o->take();
  EXPECT_TRUE(m.handle(E::tick, 3));
  EXPECT_FALSE(m.handle(E::tick, 10));
  EXPECT_FALSE(m.handle(E::nothing));
  EXPECT_TRUE(m.handle(E::hot));
  EXPECT_TRUE(m.handle(E::tick, 4)); // the inner state comes first
  EXPECT_EQ(o->take(), "tick3 -heating +resting +deep crunch ");
}

TEST(StateMachine, GoesDeepAtOnce) {
  const test_cell<oven> o{};
  machine m(*o);
  EXPECT_TRUE(m.handle(E::power));
  (void)o->take();
  EXPECT_TRUE(m.handle(E::dive)); // to the innermost one, through the one around it
  EXPECT_EQ(m.state(), S::deep);
  EXPECT_EQ(o->take(), "-heating +resting +deep ");
  EXPECT_TRUE(m.handle(E::dive)); // the rule of the outer state, to one that it is already in
  EXPECT_EQ(o->take(), "-deep -resting -on +on +resting +deep ");
}

// ---- what does not compile ----

struct nothing {};
using plain = reloco::state_chart<nothing, S, E>;
struct twice : plain {
  static constexpr auto states = list(state(S::off), state(S::off));
  static constexpr auto rules = list(on(S::off, E::hot));
};
struct unknown : plain {
  static constexpr auto states = list(state(S::off));
  static constexpr auto rules = list(on(S::off, E::hot).go(S::on));
};
struct circle : plain {
  static constexpr auto states = list(state(S::off).within(S::on), state(S::on).within(S::off));
  static constexpr auto rules = list(on(S::off, E::hot));
};
struct no_start : plain {
  static constexpr auto states = list(state(S::on), state(S::heating).within(S::on));
  static constexpr auto rules = list(on(S::on, E::hot));
};
struct wrong_start : plain {
  static constexpr auto states = list(state(S::on).starts_in(S::off), state(S::heating).within(S::on), state(S::off));
  static constexpr auto rules = list(on(S::on, E::hot));
};
struct hidden : plain {
  static constexpr auto states = list(state(S::on));
  static constexpr auto rules = list(on(S::on, E::hot), on(S::on, E::cold), on(S::on, E::hot));
};
static_assert(!reloco::detail::chart_facts<twice>::once());
static_assert(!reloco::detail::chart_facts<unknown>::known());
static_assert(!reloco::detail::chart_facts<circle>::ends());
static_assert(!reloco::detail::chart_facts<no_start>::starts());
static_assert(!reloco::detail::chart_facts<wrong_start>::starts());
static_assert(!reloco::detail::chart_facts<hidden>::reachable());

} // namespace state_machine_tests
