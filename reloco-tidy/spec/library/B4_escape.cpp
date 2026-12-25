// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule B4: a function may not let a borrow of its own locals (or of parameters its signature does not lend) leave
// the function: through its result, an out-parameter, a member, or a global.
//
// Rust:      "returns a reference to data owned by the current function", "borrowed data escapes outside of
//            function".
// Prevents:  use after return.
// Derived:   from the body: what the returned or stored value borrows (A1, B6), and which parameters the signature
//            lends (A1, A2).
//
// The report is where the escaping borrow is taken.

#include "rules.hpp"

#include <reloco/arena_allocator.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/vector.hpp>

#include <functional>
#include <optional>
#include <string>

using rules::sink;

// case: bad return_ref_to_local run
namespace b4_ref {
inline const std::string &name() {
  std::string s(40, 'x');
  return s; // expect: reloco-borrow
}
} // namespace b4_ref
void bad_return_ref_to_local() { sink(b4_ref::name().at(0)); }

// case: good return_ref_to_static run
namespace b4_ref_ok {
inline const std::string &name() {
  static const std::string s(40, 'x');
  return s;
}
} // namespace b4_ref_ok
void good_return_ref_to_static() { sink(b4_ref_ok::name().at(0)); }

// case: bad out_param_escapes_local run
namespace b4_out {
RULES_UNSAFE("callers pass a pointer to a live int *") inline void get_ptr(int **out) {
  RULES_UNSAFE("callers pass a pointer to a live int *") {
    int x = 1;
    *out = &x; // expect: reloco-borrow
  }
}
} // namespace b4_out
void bad_out_param_escapes_local() {
  int *p = nullptr;
  RULES_UNSAFE("p is a live int *") { b4_out::get_ptr(&p); }
  RULES_UNSAFE("assumes the pointer is still valid: the borrow check shows it is not") { sink(*p); }
}

// case: bad returned_lambda_captures_local run
namespace b4_lambda {
inline std::function<long()> make_reader() {
  std::string s(40, 'x');
  return [&s]() { return static_cast<long>(s.at(0)); }; // expect: reloco-borrow
}
} // namespace b4_lambda
void bad_returned_lambda_captures_local() { sink(b4_lambda::make_reader()()); }

// case: good returned_lambda_owns_copy run
namespace b4_lambda_ok {
inline std::function<long()> make_reader() {
  std::string s(40, 'x');
  return [s]() { return static_cast<long>(s.at(0)); };
}
} // namespace b4_lambda_ok
void good_returned_lambda_owns_copy() { sink(b4_lambda_ok::make_reader()()); }

// case: bad container_from_local_arena run
namespace b4_arena {
inline reloco::vector<int> make_numbers() noexcept {
  reloco::arena_allocator arena{reloco::arena_allocator_context(1024)};
  reloco::allocator_ref a;
  RELOCO_UNSAFE("the arena and everything built from it stay on this thread") { a = arena.ref(); } // expect: reloco-borrow
  reloco::vector<int> v(a);
  for (int i = 0; i < 8; ++i)
    (void)v.try_push_back(i);
  return v;
}
} // namespace b4_arena
void bad_container_from_local_arena() {
  auto v = b4_arena::make_numbers();
  sink(v[0]);
}

// case: good container_from_callers_allocator run
namespace b4_arena_ok {
inline reloco::vector<int> make_numbers(reloco::allocator_ref a RELOCO_LIFETIMEBOUND) noexcept {
  reloco::vector<int> v(a);
  for (int i = 0; i < 8; ++i)
    (void)v.try_push_back(i);
  return v;
}
} // namespace b4_arena_ok
void good_container_from_callers_allocator() {
  reloco::arena_allocator arena{reloco::arena_allocator_context(1024)};
  reloco::allocator_ref a;
  RELOCO_UNSAFE("the arena and everything built from it stay on this thread") { a = arena.ref(); }
  auto v = b4_arena_ok::make_numbers(a);
  sink(v[0]);
}

// case: bad container_stored_through_param run
namespace b4_fill {
inline void fill(std::optional<reloco::vector<int>> &out) noexcept {
  reloco::arena_allocator arena{reloco::arena_allocator_context(1024)};
  reloco::allocator_ref a;
  RELOCO_UNSAFE("the arena and everything built from it stay on this thread") { a = arena.ref(); } // expect: reloco-borrow
  out.emplace(a);
  for (int i = 0; i < 8; ++i)
    (void)out.value().try_push_back(i);
}
} // namespace b4_fill
void bad_container_stored_through_param() {
  std::optional<reloco::vector<int>> keep;
  b4_fill::fill(keep);
  sink(keep.value()[0]);
}

// case: bad stored_in_member run
namespace b4_member {
struct RELOCO_POINTER registry {
  const std::string *last = nullptr;
  void note() {
    const std::string local(40, 'x');
    last = &local; // expect: reloco-borrow
  }
};
} // namespace b4_member
void bad_stored_in_member() {
  b4_member::registry r;
  r.note();
  RULES_UNSAFE("assumes the pointer is still valid: the borrow check shows it is not") { sink(r.last->at(0)); }
}

// case: good reference_through_pointer_held_in_result
// A pointer held in a local `optional`/`expected` points at an object the local does not own: a reference reached
// through it escapes with what the pointer points to, not with the local holding the pointer.
namespace b4 {
struct payload {
  int v = 0;
  int &value() RELOCO_LIFETIMEBOUND { return v; }
};
struct pool {
  payload slot;
  std::optional<payload *> make() RELOCO_LIFETIMEBOUND {
    RULES_UNSAFE("the address of a member this pool owns") { return &slot; }
  }
  int &first() RELOCO_LIFETIMEBOUND {
    auto made = make();
    RULES_UNSAFE("made holds the address of slot, which this pool owns") { return (*made)->value(); }
  }
};
} // namespace b4
void good_reference_through_pointer_held_in_result() {
  b4::pool p;
  p.first() = 1;
  sink(p.slot.v);
}
