// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file state_machine.hpp
 * @brief State machines from a table that the compiler checks: states within states, guards, and actions when a state
 * is entered or left.
 *
 * @code
 * enum class S { off, on, heating, resting };
 * enum class E { power, hot, cold, tick };
 *
 * struct oven {                                  // yours: what the actions work on
 *   void light() noexcept;
 *   void dark() noexcept;
 *   void count() noexcept;
 *   bool door_shut() const noexcept;
 * };
 *
 * struct oven_chart : reloco::state_chart<oven, S, E> {
 *   static constexpr auto states = list(
 *       state(S::off),
 *       state(S::on).enter(&oven::light).leave(&oven::dark).starts_in(S::heating),
 *       state(S::heating).within(S::on),
 *       state(S::resting).within(S::on));
 *   static constexpr auto rules = list(
 *       on(S::off, E::power).when(&oven::door_shut).go(S::on),
 *       on(S::on, E::power).go(S::off),          // also when heating or resting
 *       on(S::on, E::tick).run(&oven::count),    // stays where it is
 *       on(S::heating, E::hot).go(S::resting),
 *       on(S::resting, E::cold).go(S::heating));
 * };
 *
 * oven o;
 * reloco::state_machine<oven_chart> machine(o);  // starts in the first state of the list, and enters it
 * machine.handle(E::power);                      // false if no rule took the event
 * @endcode
 *
 * - An event goes to the state that the machine is in, then to the one around it, and so on. The first rule for the
 *   event whose guard, if any, says yes is taken; a state's rules are looked at in the order of the list.
 * - `go` leaves states from the innermost out, up to the one that has both the rule's state and the target within it;
 *   then comes the action of the rule; then the states down to the target are entered, and on to where they start. So
 *   a rule that goes to its own state leaves and enters it. A rule without `go` leaves nothing.
 * - Events may carry data: name its type as the fourth argument of `state_chart`, and have the functions take a
 *   `const` reference to it, or not, as each likes. `handle(event, data)` passes it on.
 * - One event is finished before the next: an action must not call `handle`. Have it note what is to come, in a
 *   `ring_buffer` for example, and handle that afterwards.
 *
 * It does not compile if a state is missing from the list, there twice, or within itself; if a state with others in it
 * does not say where it starts, or says something that is not directly in it; or if a rule can never be reached, as
 * another one for the same event comes first and has no guard. The machine is a reference and a number, and nothing is
 * allocated.
 */

#include "array.hpp"
#include "detail/assert.hpp"
#include "lifetime.hpp"

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace reloco {

/** @brief The data of events that have none. */
struct no_event_data {};

/** @brief What a chart derives from, to have the words for its two lists. See the file comment. */
template <typename Context, typename State, typename Event, typename Data = no_event_data> struct state_chart {
  using context_type = Context;
  using state_type = State;
  using event_type = Event;
  using data_type = Data;

  /** @brief A member function that takes the data of the event, or none, or nothing at all. */
  class action {
  public:
    constexpr action() noexcept = default;
    constexpr action(void (Context::*f)() noexcept) noexcept : plain_(f) {}
    constexpr action(void (Context::*f)(const Data &) noexcept) noexcept : with_data_(f) {}

    void operator()(Context &context, const Data &data) const noexcept {
      if (plain_ != nullptr) {
        (context.*plain_)();
      } else if (with_data_ != nullptr) {
        (context.*with_data_)(data);
      }
    }

  private:
    void (Context::*plain_)() noexcept {nullptr};
    void (Context::*with_data_)(const Data &) noexcept {nullptr};
  };
  class guard {
  public:
    constexpr guard() noexcept = default;
    constexpr guard(bool (Context::*f)() const noexcept) noexcept : plain_(f) {}
    constexpr guard(bool (Context::*f)(const Data &) const noexcept) noexcept : with_data_(f) {}

    [[nodiscard]] constexpr bool is_set() const noexcept { return plain_ != nullptr || with_data_ != nullptr; }
    [[nodiscard]] bool operator()(const Context &context, const Data &data) const noexcept {
      return plain_ != nullptr ? (context.*plain_)() : with_data_ == nullptr || (context.*with_data_)(data);
    }

  private:
    bool (Context::*plain_)() const noexcept {nullptr};
    bool (Context::*with_data_)(const Data &) const noexcept {nullptr};
  };

  struct state_entry {
    State id;
    State parent;
    State first;
    bool has_parent;
    bool has_first;
    action entered;
    action left;

    /** @brief Is in @p s. */
    [[nodiscard]] constexpr state_entry within(State s) const noexcept {
      state_entry out = *this;
      out.parent = s;
      out.has_parent = true;
      return out;
    }
    /** @brief Whoever enters this goes on to @p s, which is directly in it. */
    [[nodiscard]] constexpr state_entry starts_in(State s) const noexcept {
      state_entry out = *this;
      out.first = s;
      out.has_first = true;
      return out;
    }
    [[nodiscard]] constexpr state_entry enter(action f) const noexcept {
      state_entry out = *this;
      out.entered = f;
      return out;
    }
    [[nodiscard]] constexpr state_entry leave(action f) const noexcept {
      state_entry out = *this;
      out.left = f;
      return out;
    }
  };

  struct rule_entry {
    State from;
    Event event;
    State to;
    bool moves;
    guard condition;
    action does;

    /** @brief Counts only if @p f says yes. */
    [[nodiscard]] constexpr rule_entry when(guard f) const noexcept {
      rule_entry out = *this;
      out.condition = f;
      return out;
    }
    [[nodiscard]] constexpr rule_entry run(action f) const noexcept {
      rule_entry out = *this;
      out.does = f;
      return out;
    }
    [[nodiscard]] constexpr rule_entry go(State s) const noexcept {
      rule_entry out = *this;
      out.to = s;
      out.moves = true;
      return out;
    }
  };

  [[nodiscard]] static constexpr state_entry state(State id) noexcept { return {id, id, id, false, false, {}, {}}; }
  [[nodiscard]] static constexpr rule_entry on(State from, Event event) noexcept {
    return {from, event, from, false, {}, {}};
  }
  template <typename First, typename... Rest>
  [[nodiscard]] static constexpr array<First, 1 + sizeof...(Rest)> list(First first, Rest... rest) noexcept {
    static_assert((std::is_same_v<First, Rest> && ...), "state_chart: a list has only states or only rules");
    return {first, rest...};
  }
};

namespace detail {

/** @brief The chart as numbers, which are places in the list of states, and what is wrong with it. */
template <typename Chart> struct chart_facts {
  using state_type = typename Chart::state_type;
  static constexpr std::size_t count = Chart::states.size();
  static constexpr std::size_t none = count;

  [[nodiscard]] static constexpr std::size_t index_of(state_type s) noexcept {
    for (std::size_t i = 0; i < count; ++i) {
      if (Chart::states[i].id == s) {
        return i;
      }
    }
    return none;
  }
  [[nodiscard]] static constexpr std::size_t parent_of(std::size_t i) noexcept {
    return Chart::states[i].has_parent ? index_of(Chart::states[i].parent) : none;
  }

  [[nodiscard]] static constexpr bool once() noexcept {
    for (std::size_t i = 0; i < count; ++i) {
      if (index_of(Chart::states[i].id) != i) {
        return false;
      }
    }
    return true;
  }
  [[nodiscard]] static constexpr bool known() noexcept {
    for (const auto &s : Chart::states) {
      if (index_of(s.parent) == none || index_of(s.first) == none) {
        return false;
      }
    }
    for (const auto &r : Chart::rules) {
      if (index_of(r.from) == none || index_of(r.to) == none) {
        return false;
      }
    }
    return true;
  }
  [[nodiscard]] static constexpr bool ends() noexcept {
    for (std::size_t i = 0; i < count; ++i) {
      std::size_t at = i;
      for (std::size_t steps = 0; at != none; ++steps) {
        if (steps == count) {
          return false;
        }
        at = parent_of(at);
      }
    }
    return true;
  }
  [[nodiscard]] static constexpr bool starts() noexcept {
    for (std::size_t i = 0; i < count; ++i) {
      bool has_child = false;
      for (std::size_t j = 0; j < count; ++j) {
        has_child = has_child || (parent_of(j) == i);
      }
      if (Chart::states[i].has_first != has_child) {
        return false;
      }
      if (has_child && parent_of(index_of(Chart::states[i].first)) != i) {
        return false;
      }
    }
    return true;
  }
  [[nodiscard]] static constexpr bool reachable() noexcept {
    for (std::size_t i = 0; i < Chart::rules.size(); ++i) {
      for (std::size_t j = 0; j < i; ++j) {
        if (Chart::rules[j].from == Chart::rules[i].from && Chart::rules[j].event == Chart::rules[i].event &&
            !Chart::rules[j].condition.is_set()) {
          return false;
        }
      }
    }
    return true;
  }

  [[nodiscard]] static constexpr array<std::size_t, count> parents() noexcept {
    array<std::size_t, count> out{};
    for (std::size_t i = 0; i < count; ++i) {
      out[i] = parent_of(i);
    }
    return out;
  }
};

} // namespace detail

/** @brief A machine that follows @p Chart, and works on an object that it does not own. See the file comment. */
template <typename Chart> class RELOCO_POINTER state_machine {
  using facts = detail::chart_facts<Chart>;
  static_assert(facts::once(), "state_machine: a state is in the list twice");
  static_assert(facts::known(), "state_machine: a state that is used is not in the list");
  static_assert(facts::ends(), "state_machine: a state is within itself");
  static_assert(facts::starts(), "state_machine: a state that has others in it needs starts_in one that is directly in "
                                 "it, and no other state may have it");
  static_assert(facts::reachable(),
                "state_machine: a rule is never used, as one before it for the same state and event "
                "has no guard");

public:
  using context_type = typename Chart::context_type;
  using state_type = typename Chart::state_type;
  using event_type = typename Chart::event_type;
  using data_type = typename Chart::data_type;

  /** @brief Enters the first state of the list, and the ones that it starts in. */
  explicit state_machine(context_type &context RELOCO_LIFETIMEBOUND, const data_type &data = data_type{}) noexcept
      : context_(context) {
    enter(facts::none, 0, data);
  }
  state_machine(const state_machine &) = delete; // two would work on one object
  state_machine &operator=(const state_machine &) = delete;

  /** @brief The innermost state that it is in. */
  [[nodiscard]] state_type state() const noexcept { return Chart::states[at_].id; }

  /** @brief Whether it is in @p s, or in one that is within it. */
  [[nodiscard]] bool is_in(state_type s) const noexcept {
    for (std::size_t i = at_; i != facts::none; i = parents[i]) {
      if (Chart::states[i].id == s) {
        return true;
      }
    }
    return false;
  }

  /** @brief Follows the first rule that takes @p event; whether there was one. */
  bool handle(event_type event, const data_type &data = data_type{}) noexcept {
    RELOCO_ASSERT(!busy_, "state_machine: an action must not handle another event");
    for (std::size_t i = at_; i != facts::none; i = parents[i]) {
      for (const auto &rule : Chart::rules) {
        if (rule.event == event && rule.from == Chart::states[i].id && rule.condition(context_, data)) {
          follow(rule, i, data);
          return true;
        }
      }
    }
    return false;
  }

private:
  static constexpr array<std::size_t, facts::count> parents = facts::parents();

  template <typename Rule> void follow(const Rule &rule, std::size_t from, const data_type &data) noexcept {
    busy_ = true;
    if (!rule.moves) {
      rule.does(context_, data);
      busy_ = false;
      return;
    }
    const std::size_t to = facts::index_of(rule.to);
    std::size_t around = parents[from];
    while (around != facts::none && !is_around(around, to)) {
      around = parents[around];
    }
    while (at_ != around) {
      Chart::states[at_].left(context_, data);
      at_ = parents[at_];
    }
    rule.does(context_, data);
    enter(around, to, data);
    busy_ = false;
  }
  /** @brief Whether @p inner is within @p outer, and not the same. */
  [[nodiscard]] static bool is_around(std::size_t outer, std::size_t inner) noexcept {
    for (std::size_t i = parents[inner]; i != facts::none; i = parents[i]) {
      if (i == outer) {
        return true;
      }
    }
    return false;
  }
  /** @brief From @p around, or from outside, down to @p to and on to where that starts. */
  void enter(std::size_t around, std::size_t to, const data_type &data) noexcept {
    at_ = around;
    while (at_ != to) {
      std::size_t next = to; // the one on the way that is directly in at_: found from below, so nothing is stored
      while (parents[next] != at_) {
        next = parents[next];
      }
      at_ = next;
      Chart::states[at_].entered(context_, data);
    }
    while (Chart::states[at_].has_first) {
      at_ = facts::index_of(Chart::states[at_].first);
      Chart::states[at_].entered(context_, data);
    }
  }

  context_type &context_;
  std::size_t at_{facts::none};
  bool busy_{false};
};

} // namespace reloco
