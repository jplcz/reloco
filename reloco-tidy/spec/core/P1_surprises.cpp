// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule P1: code does what it says. C++ accepts a number of things that read like one thing and do another. None of
// them breaks memory safety by itself; each is reported where it is very likely a mistake, with what to write instead.
//
//  * A move that is none: std::move of something const copies. An optional that was moved still says that it holds a
//    value; a destructor that asks it does its work twice.
//  * Dropped at once: a guard without a name, the future of std::async (its destructor waits), what std::remove
//    returns, `v.empty();`. `unique_lock<mutex>(m);` declares a variable m.
//  * A conversion nobody asked for: a number that becomes a character, braces that make two elements instead of n, a
//    text passed as a bool, `if (o)` with an optional<bool>, a sum in the type of its start value, a base cut out of
//    a derived object.
//  * A reference that is a copy, and a copy that is a reference: `const pair<K, V> &` over a map, `auto` of a bit.
//  * A std::thread that is neither joined nor detached ends the program.
//
// Rust:      moves are the language's, `Option::take` leaves None, results are `#[must_use]`, clippy's
//            `let_underscore_lock`, no implicit conversions, no slicing, a dropped `JoinHandle` detaches.
// Prevents:  locks that lock nothing, resources released twice, silent copies, wrong numbers.
// Derived:   from the types and the functions named. Templates are checked as they are written, not for each type.
// Optional:  `reloco-surprise.Strict: true` also reports `map[key]` that is only read, which inserts the key, and an
//            optional ordered against a value, as an empty one is less than all.
// checks: reloco-surprise
#include <algorithm>
#include <cstdint>
#include <future>
#include <map>
#include <mutex>
#include <numeric>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace p1 {
void use(const std::string &);
void take(std::string);
std::mutex m;

// case: bad move_of_const
void bad_move_of_const(const std::string &s) {
  const std::string own = "a";
  take(std::move(s));   // expect: reloco-surprise
  take(std::move(own)); // expect: reloco-surprise
}
// case: good move_of_what_can_change
void good_move_of_what_can_change(std::string s, const int n) {
  take(std::move(s));
  (void)std::move(n); // a copy is all there is
}

// case: bad optional_member_moved_from_and_asked_by_the_destructor
class handle {
public:
  handle() = default;
  handle(handle &&other) noexcept : fd_(std::move(other.fd_)) {} // expect: reloco-surprise
  ~handle() {
    if (fd_)
      use("close");
  }

private:
  std::optional<int> fd_;
};
class defaulted {
public:
  defaulted() = default;
  defaulted(defaulted &&other) = default; // expect: reloco-surprise
  ~defaulted() {
    if (fd_)
      use("close");
  }

private:
  std::optional<int> fd_;
};
// case: good optional_member_taken
class taken {
public:
  taken() = default;
  taken(taken &&other) noexcept : fd_(std::exchange(other.fd_, std::nullopt)) {}
  ~taken() {
    if (fd_)
      use("close");
  }

private:
  std::optional<int> fd_;
};
class emptied {
public:
  emptied() = default;
  emptied(emptied &&other) noexcept : fd_(std::move(other.fd_)) { other.fd_.reset(); }
  ~emptied() {
    if (fd_)
      use("close");
  }

private:
  std::optional<int> fd_;
};
struct plain_data {
  std::optional<std::string> name; // no destructor asks it
};

// case: bad guard_without_a_name
void bad_guard_without_a_name() {
  std::lock_guard<std::mutex>{m};   // expect: reloco-surprise
  std::unique_lock<std::mutex>(m);  // expect: reloco-surprise
  use("not locked");
}
// case: good guard_with_a_name
void good_guard_with_a_name() {
  std::lock_guard<std::mutex> lock(m);
  use("locked");
}

// case: bad dropped_results
void bad_dropped_results(std::vector<int> &v) {
  std::async(std::launch::async, [] {});   // expect: reloco-surprise
  std::remove(v.begin(), v.end(), 3);      // expect: reloco-surprise
  v.empty();                               // expect: reloco-surprise
}
// case: good used_results
bool good_used_results(std::vector<int> &v) {
  const auto done = std::async(std::launch::async, [] {});
  v.erase(std::remove(v.begin(), v.end(), 3), v.end());
  return v.empty();
}

// case: bad number_that_becomes_a_character
std::string bad_number_that_becomes_a_character(int n) {
  std::string s;
  s = 65;                         // expect: reloco-surprise
  s += n;                         // expect: reloco-surprise
  return s + std::string{50, '*'}; // expect: reloco-surprise
}
// case: good characters
std::string good_characters(int digit) {
  std::string s;
  s = 'A';
  s += static_cast<char>(digit);
  s += '0' + 3;
  return s + std::string(50, '*') + std::string{'a', 'b'};
}

// case: bad braces_with_a_size
std::vector<std::size_t> bad_braces_with_a_size(const std::string &s) {
  return std::vector<std::size_t>{s.size(), 0}; // expect: reloco-surprise
}
// case: good braces_with_elements
std::vector<std::uint8_t> good_braces_with_elements() { return std::vector<std::uint8_t>{7, 9}; }

// case: bad text_as_bool
void set(bool on);
void bad_text_as_bool() { set("no"); } // expect: reloco-surprise

// case: bad optional_bool_asked_for_its_value
bool bad_optional_bool_asked_for_its_value(std::optional<bool> on) {
  return on ? true : false; // expect: reloco-surprise
}
// case: good optional_bool_asked_exactly
bool good_optional_bool_asked_exactly(std::optional<bool> on, std::optional<int> n) {
  if (n)
    return on.has_value();
  if (const std::optional<bool> second = on)
    return second.value();
  return on == true || on.value_or(false) || static_cast<bool>(on);
}

// case: bad sum_in_the_wrong_type
double bad_sum_in_the_wrong_type(const std::vector<double> &v, const std::vector<std::uint64_t> &w) {
  return std::accumulate(v.begin(), v.end(), 0)                              // expect: reloco-surprise
         + static_cast<double>(std::accumulate(w.begin(), w.end(), 0));      // expect: reloco-surprise
}
// case: good sum_in_the_right_type
double good_sum_in_the_right_type(const std::vector<double> &v, const std::vector<std::uint8_t> &w) {
  return std::accumulate(v.begin(), v.end(), 0.0) + std::accumulate(w.begin(), w.end(), 0);
}

// case: bad sliced
struct shape {
  virtual ~shape() = default;
  virtual int area() const { return 0; }
};
struct square : shape {
  int area() const override { return 4; }
};
int area_of(shape s) { return s.area(); }
int bad_sliced(const square &s) { return area_of(s); } // expect: reloco-surprise
// case: good passed_by_reference
struct cube : square { // its own base is copied with it
  cube() = default;
  cube(const cube &other) : square(other) {}
};
int good_passed_by_reference(const shape &s) { return s.area(); }

// case: bad copy_for_each_element_of_a_map
void bad_copy_for_each_element_of_a_map(const std::map<std::string, int> &all) {
  for (const std::pair<std::string, int> &e : all) // expect: reloco-surprise
    use(e.first);
}
// case: good reference_to_each_element_of_a_map
void good_reference_to_each_element_of_a_map(const std::map<std::string, int> &all) {
  for (const auto &e : all)
    use(e.first);
  for (const std::pair<const std::string, int> &e : all)
    use(e.first);
}

// case: bad auto_of_a_bit
bool bad_auto_of_a_bit(std::vector<bool> &bits) {
  auto first = bits.at(0); // expect: reloco-surprise
  bits.at(0) = true;
  return first;
}
// case: good bool_of_a_bit
bool good_bool_of_a_bit(std::vector<bool> &bits) {
  const bool first = bits.at(0);
  bits.at(0) = true;
  return first;
}

// case: bad thread_nobody_joins
void bad_thread_nobody_joins() {
  std::thread worker([] {}); // expect: reloco-surprise
}
// case: good thread_joined_or_handed_on
std::thread good_thread_joined_or_handed_on(std::vector<std::thread> &all) {
  std::thread one([] {});
  one.join();
  std::thread two([] {});
  all.push_back(std::move(two));
  std::thread three([] {});
  return three;
}

// case: good only_strict_reports_these
int good_only_strict_reports_these(std::map<std::string, int> &all, std::optional<int> n) {
  return n < 5 ? all["x"] : 0;
}
} // namespace p1
