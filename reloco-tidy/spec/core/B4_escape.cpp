// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule B4: a function may not let a borrow of its own locals or by-value parameters leave it: through its result,
// a parameter it writes through, the object it is a member of, or a global.
//
// Rust:      "returns a reference to data owned by the current function", "borrowed data escapes outside of
//            function", "`x` does not live long enough" for a store into a longer-lived place.
// Prevents:  use after return.
// Derived:   what the escaping value borrows (A1, A2, B6, B7); the locals and by-value parameters die when the
//            function returns, and what outlives it is used after that.
//
// The report is where the escaping borrow is taken.

#include "rules.hpp"
#include "toy.hpp"

#include <string>
#include <string_view>

using rules::sink;

// case: bad return_ref_to_local run
namespace b4_ref {
const toy::str &name() {
  toy::str s(40);
  return s; // expect: reloco-borrow
}
} // namespace b4_ref
void bad_return_ref_to_local() { sink(b4_ref::name()[0]); }

// case: good return_ref_to_parameter run
namespace b4_ref_ok {
const toy::str &pick(const toy::str &a) { return a; }
} // namespace b4_ref_ok
void good_return_ref_to_parameter() {
  const toy::str s(40);
  sink(b4_ref_ok::pick(s)[0]);
}

// case: bad view_of_by_value_parameter run
namespace b4_param {
toy::span<int> view(toy::vec<int> v) {
  return toy::span<int>(v); // expect: reloco-borrow
}
} // namespace b4_param
void bad_view_of_by_value_parameter() {
  toy::vec<int> v;
  v.push(1);
  const toy::span<int> s = b4_param::view(std::move(v)); // the argument dies at the end of this statement
  sink(s[0]);
}

// case: bad returned_closure_captures_local run
namespace b4_closure {
toy::fn<long()> reader() {
  toy::str s(40);
  return [&s]() { return static_cast<long>(s[0]); }; // expect: reloco-borrow
}
} // namespace b4_closure
void bad_returned_closure_captures_local() { sink(b4_closure::reader()()); }

// case: good returned_closure_owns_its_value run
namespace b4_closure_ok {
toy::fn<long()> reader() {
  return []() {
    const toy::str s(40);
    return static_cast<long>(s[0]);
  };
}
} // namespace b4_closure_ok
void good_returned_closure_owns_its_value() { sink(b4_closure_ok::reader()()); }

// case: bad buffer_from_local_heap run
namespace b4_heap {
toy::box<toy::buf<int>> numbers() {
  toy::heap h;
  auto b = toy::box<toy::buf<int>>::make(h, 8); // expect: reloco-borrow
  return b;
}
} // namespace b4_heap
void bad_buffer_from_local_heap() {
  auto b = b4_heap::numbers();
  sink((*b)[0]);
}

// case: good buffer_from_callers_heap run
namespace b4_heap_ok {
toy::box<toy::buf<int>> numbers(toy::heap &h) { return toy::box<toy::buf<int>>::make(h, 8); }
} // namespace b4_heap_ok
void good_buffer_from_callers_heap() {
  toy::heap h;
  auto b = b4_heap_ok::numbers(h);
  sink((*b)[0]);
}

// case: bad out_parameter_escapes_local run
namespace b4_out {
void get(const toy::str *&out) {
  const toy::str s(40);
  out = &s; // expect: reloco-borrow
}
} // namespace b4_out
void bad_out_parameter_escapes_local() {
  const toy::str *p = nullptr;
  b4_out::get(p);
  RULES_UNSAFE("assumes the pointer is still valid: the borrow check shows it is not") { sink((*p)[0]); }
}

// case: good out_parameter_from_parameter run
namespace b4_out_ok {
void get(const toy::str &from, const toy::str *&out) { out = &from; }
} // namespace b4_out_ok
void good_out_parameter_from_parameter() {
  const toy::str s(40);
  const toy::str *p = nullptr;
  b4_out_ok::get(s, p);
  RULES_UNSAFE("p points to s, which is alive") { sink((*p)[0]); }
}

// case: bad local_filled_through_an_argument_escapes run
// A call that stores a borrow into a local through an argument (`bind(h, v)`, an out-parameter) gives the local that
// borrow, as `h.s = toy::span<int>(v)` would.
namespace b4_fill {
struct holder {
  toy::span<int> s;
};
inline void bind(holder &h, toy::vec<int> &v) { h.s = toy::span<int>(v); }
inline holder make() {
  toy::vec<int> v;
  v.push(1);
  holder h;
  bind(h, v); // expect: reloco-borrow
  return h;
}
} // namespace b4_fill
void bad_local_filled_through_an_argument_escapes() { sink(b4_fill::make().s[0]); }

// case: bad stored_in_member run
namespace b4_member {
struct registry {
  const toy::str *last = nullptr;
  void note() {
    const toy::str local(40);
    last = &local; // expect: reloco-borrow
  }
};
} // namespace b4_member
void bad_stored_in_member() {
  b4_member::registry r;
  r.note();
  RULES_UNSAFE("assumes the pointer is still valid: the borrow check shows it is not") { sink((*r.last)[0]); }
}

// case: bad stored_in_global run
namespace b4_global {
RULES_UNSAFE("only this file's cases use it, on one thread") const toy::str *last = nullptr;
void note() {
  const toy::str local(40);
  RULES_UNSAFE("one thread uses the global") {
    last = &local; // expect: reloco-borrow
  }
}
} // namespace b4_global
void bad_stored_in_global() {
  b4_global::note();
  RULES_UNSAFE("assumes the pointer is still valid: the borrow check shows it is not") { sink((*b4_global::last)[0]); }
}

// case: good unbound_view_escapes
// Rust's lifetime transmute: an unsafe function marked RELOCO_UNBOUND_RESULT returns a view that borrows nothing, and
// the unsafe block that calls it vouches for what the view refers to (a C contract longer than any borrow; here only
// the analysis is shown, the view is never read).
namespace b4 {
template <typename View>
RULES_UNSAFE("callers ensure what view refers to outlives every use of the result")
RULES_UNBOUND_RESULT View unbound(View view) noexcept {
  return view;
}
class named_guard {
public:
  [[nodiscard]] std::string_view view() const [[clang::lifetimebound]] { return name_; }

private:
  std::string name_ = "kept";
};
} // namespace b4
std::string_view good_unbound_view_escapes() {
  const b4::named_guard guard;
  RULES_UNSAFE("for the analysis only: callers never read the view") { return b4::unbound(guard.view()); }
}

// case: bad view_escapes_without_unbound
// The same view without the transmute borrows the guard, which dies on return.
std::string_view bad_view_escapes_without_unbound() {
  const b4::named_guard guard;
  return guard.view(); // expect: reloco-borrow
}
