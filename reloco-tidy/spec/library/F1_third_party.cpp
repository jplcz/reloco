// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule F1: a third-party library reloco-tidy does not check (a system header) is brought into the safe model by a
// facts file, without editing it. Each class's kind, each signature's receiver, parameters and result, each modifier
// and each trait the file states is what the checks hold the library's callers to, as Rust holds callers to an
// `unsafe extern` block's declarations.
//
// Rust:      `unsafe extern "C++" { safe fn ...; }` and trait impls for foreign types.
// Prevents:  dangling views and stored borrows, conflicting access through a writer, use after move, unchecked
//            access in safe code, and a thread-bound handle sent to another thread, in code calling the library.
// Stated:    F1_third_party.rfacts (docs/reloco-tidy-facts.md).

// facts: F1_third_party.rfacts

#include "rules.hpp"

#include "F1_lib.h"

#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

using rules::sink;

// --- owner<T>: carries what its elements borrow ---

// case: bad owner_keeps_a_view_of_a_dead_string run
void bad_owner_keeps_a_view_of_a_dead_string() {
  tp::buffer<std::string_view> names;
  {
    const std::string name(40, 'x');
    names.push(name); // expect: reloco-borrow
  }
  sink(names.front().at(0));
}

// case: good owner_of_values run
void good_owner_of_values() {
  tp::buffer<std::string> names;
  {
    const std::string name(40, 'x');
    names.push(name);
  }
  sink(names.front().at(0));
}

// --- receivers and results: `&self` results borrow the object, `&mut self` is exclusive ---

// case: bad element_reference_held_across_a_push run
void bad_element_reference_held_across_a_push() {
  tp::buffer<int> b;
  b.push(1);
  const int &first = b.front();
  b.push(2); // expect: reloco-borrow
  sink(first);
}

// case: good element_copied_before_a_push run
void good_element_copied_before_a_push() {
  tp::buffer<int> b;
  b.push(1);
  const int first = b.front();
  b.push(2);
  sink(first + static_cast<long>(b.size()));
}

// case: bad result_outlives_its_owner run
void bad_result_outlives_its_owner() {
  const int *p = nullptr;
  {
    tp::buffer<int> b;
    b.push(1);
    p = &b.front(); // expect: reloco-borrow
  }
  RULES_UNSAFE("reads what the borrow check shows is gone") { sink(*p); }
}

// case: good static_result_outlives_its_source run
void good_static_result_outlives_its_source() {
  const char *v = tp::version(); // `-> &'static c_char`: borrows nothing
  RULES_UNSAFE("a literal, valid for the whole program") { sink(v[0]); }
}

// --- view<'a>: borrows what it is built from ---

// case: bad view_outlives_its_string run
void bad_view_outlives_its_string() {
  tp::text_view v(std::string(40, 'y')); // expect: reloco-borrow
  sink(v.first());
}

// case: good view_within_its_string run
void good_view_within_its_string() {
  const std::string s(40, 'y');
  const tp::text_view v(s);
  sink(v.first() + static_cast<long>(v.size()));
}

// --- writer<'a>: borrows exclusively ---

// case: bad string_read_while_a_writer_holds_it
void bad_string_read_while_a_writer_holds_it() {
  std::string s;
  tp::appender a(s);
  sink(static_cast<long>(s.size())); // expect: reloco-borrow
  a.add('z');
}

// case: good writer_done_before_the_read run
void good_writer_done_before_the_read() {
  std::string s;
  {
    tp::appender a(s);
    a.add('z');
  }
  sink(static_cast<long>(s.size()));
}

// --- a stored parameter: `fn set(&mut self, v: &'a c_int)` ---

// case: bad stored_borrow_outlives_its_value run
void bad_stored_borrow_outlives_its_value() {
  tp::holder h;
  {
    const int v = 5;
    h.set(v); // expect: reloco-borrow
  }
  sink(h.get());
}

// case: good stored_borrow_within_its_value run
void good_stored_borrow_within_its_value() {
  const int v = 5;
  tp::holder h;
  h.set(v);
  sink(h.get());
}

// --- an unsafe member: only in unsafe code ---

// case: bad unchecked_access_in_safe_code
void bad_unchecked_access_in_safe_code() {
  tp::buffer<int> b;
  b.push(1);
  sink(b.unchecked(0)); // expect: reloco-unsafe
}

// case: good unchecked_access_in_unsafe_code run
void good_unchecked_access_in_unsafe_code() {
  tp::buffer<int> b;
  b.push(1);
  RULES_UNSAFE("index 0 is below the size just pushed") { sink(b.unchecked(0)); }
}

// case: bad unsafe_function_in_safe_code
void bad_unsafe_function_in_safe_code() {
  tp::reset_handles(); // expect: reloco-unsafe
}

// case: good unsafe_function_in_unsafe_code run
void good_unsafe_function_in_unsafe_code() {
  RULES_UNSAFE("no handle is held here") { tp::reset_handles(); }
}

// --- `reinitializes`: a moved-from object is usable again ---

// case: bad moved_from_owner_used
void bad_moved_from_owner_used() {
  tp::buffer<int> a;
  a.push(1);
  tp::buffer<int> b(std::move(a));
  a.push(2); // expect: reloco-borrow
  sink(static_cast<long>(b.size()));
}

// case: good moved_from_owner_cleared_first run
void good_moved_from_owner_cleared_first() {
  tp::buffer<int> a;
  a.push(1);
  tp::buffer<int> b(std::move(a));
  a.clear();
  a.push(2);
  sink(static_cast<long>(a.size() + b.size()));
}

// --- `!Send`: stays on its thread ---

// case: bad thread_bound_handle_sent
void bad_thread_bound_handle_sent() {
  const tp::local_handle h;
  std::thread t([h] { sink(h.id()); }); // expect: reloco-send-sync
  t.join();
}

// case: good thread_bound_handle_used_where_made run
void good_thread_bound_handle_used_where_made() {
  const tp::local_handle h;
  std::thread t([] { sink(1); });
  t.join();
  sink(h.id());
}

// --- shared<T>: a copy is another owner, not a borrow; it still carries what T borrows ---

// case: good shared_copy_outlives_the_original run
void good_shared_copy_outlives_the_original() {
  std::optional<tp::shared_box<int>> kept;
  {
    const tp::shared_box<int> original(5);
    kept.emplace(original);
  }
  sink(kept.value().get());
}

// case: bad shared_view_of_a_dead_string run
void bad_shared_view_of_a_dead_string() {
  std::optional<tp::shared_box<std::string_view>> kept;
  {
    const std::string s(40, 'x');
    const tp::shared_box<std::string_view> original{std::string_view(s)}; // expect: reloco-borrow
    kept.emplace(original);
  }
  sink(kept.value().get().at(0));
}

// --- erased: carries a borrow unless built from what borrows nothing ---

// case: bad erased_view_of_a_dead_string run
void bad_erased_view_of_a_dead_string() {
  std::optional<std::string> s(std::in_place, 40, 'x');
  const tp::any_value v{std::string_view(s.value())};
  s.reset(); // expect: reloco-borrow
  sink(v.as<std::string_view>().at(0));
}

// case: good erased_value run
void good_erased_value() {
  const tp::any_value v{5};
  sink(v.as<int>());
}

// --- guard<'a>: what is reached through it is borrowed from it ---

// case: bad reference_outlives_its_guard
void bad_reference_outlives_its_guard() {
  tp::guarded_int g;
  int *p = nullptr;
  {
    tp::int_guard l = g.lock();
    p = &l.value(); // expect: reloco-borrow
  }
  RULES_UNSAFE("reads past the guard: the borrow check shows it") { sink(*p); }
}

// case: good reference_within_its_guard run
void good_reference_within_its_guard() {
  tp::guarded_int g;
  tp::int_guard l = g.lock();
  int &v = l.value();
  v = 3;
  sink(v);
}

// case: bad object_used_while_its_guard_lives
void bad_object_used_while_its_guard_lives() {
  tp::guarded_int g;
  tp::int_guard l = g.lock();
  tp::int_guard m = g.lock(); // expect: reloco-borrow
  sink(l.value() + m.value());
}

// --- `-> borrows a`: the result is that argument ---

// case: bad result_outlives_the_argument_it_borrows run
void bad_result_outlives_the_argument_it_borrows() {
  const int b = 2;
  const int *p = nullptr;
  {
    const int a = 1;
    p = &tp::first_of(a, b); // expect: reloco-borrow
  }
  RULES_UNSAFE("reads what the borrow check shows is gone") { sink(*p); }
}

// case: good result_outlives_the_other_argument run
void good_result_outlives_the_other_argument() {
  const int a = 1;
  const int *p = nullptr;
  {
    const int b = 2;
    p = &tp::first_of(a, b);
  }
  RULES_UNSAFE("a outlives this use") { sink(*p); }
}

// --- `-> Option<&T>` from `&self`: borrows the object ---

// case: bad found_element_outlives_its_table run
void bad_found_element_outlives_its_table() {
  const int *p = nullptr;
  {
    tp::int_table t;
    t.put(4);
    p = t.find(4); // expect: reloco-borrow
  }
  RULES_UNSAFE("reads what the borrow check shows is gone") { sink(p ? *p : 0); }
}

// case: good found_element_within_its_table run
void good_found_element_within_its_table() {
  tp::int_table t;
  t.put(4);
  const int *p = t.find(4);
  RULES_UNSAFE("the table lives") { sink(p ? *p : 0); }
}

// --- sync_primitive: shared across threads through `&` ---

// case: good sync_primitive_shared_with_a_thread run
void good_sync_primitive_shared_with_a_thread() {
  static const tp::event_count events;
  std::thread t([] { events.bump(); });
  t.join();
  sink(events.get());
}

// case: bad plain_class_shared_with_a_thread
void bad_plain_class_shared_with_a_thread() {
  static tp::int_table table;
  std::thread t([] { table.put(1); }); // expect: reloco-unsafe
  t.join();
}

// --- a refined std entry: the project's file states what applies ---

// case: bad refined_std_member_in_safe_code
void bad_refined_std_member_in_safe_code() {
  const std::string s(4, 'x');
  const char *p = s.c_str(); // expect: reloco-unsafe
  (void)p;
}

// case: good refined_std_member_in_unsafe_code run
void good_refined_std_member_in_unsafe_code() {
  const std::string s(4, 'x');
  const char *p = nullptr;
  RULES_UNSAFE("only compared to null here, never read") { p = s.c_str(); }
  sink(p != nullptr ? static_cast<long>(s.size()) : 0);
}
