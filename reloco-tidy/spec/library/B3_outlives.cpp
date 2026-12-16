// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule B3: a borrow may not be used after the object it borrows is destroyed: at the end of its scope, at the end of
// the full expression for a temporary, or when its owner frees it.
//
// Rust:      "`x` does not live long enough", "temporary value dropped while borrowed".
// Prevents:  use after scope, use after free.
// Derived:   scopes and temporaries from the code; what each value borrows from A1, A2 and B6.

#include "rules.hpp"

#include <reloco/arena_allocator.hpp>
#include <reloco/function_ref.hpp>
#include <reloco/intrusive_c_list.hpp>
#include <reloco/span.hpp>
#include <reloco/stack_allocator.hpp>
#include <reloco/unique_ptr.hpp>
#include <reloco/vector.hpp>

#include <optional>
#include <type_traits>
#include <string>
#include <utility>

using rules::sink;

namespace b3 {
struct RELOCO_POINTER list_node { // linked: it borrows its neighbours
  int value;
  struct RELOCO_POINTER link_type {
    list_node *next = nullptr;
    list_node **prev = nullptr;
  } link;
  explicit list_node(int v) : value(v) {}
};
using node_list = reloco::c_list<list_node, &list_node::link>;
} // namespace b3

// case: bad pointer_to_inner_scope run
void bad_pointer_to_inner_scope() {
  const std::string *p = nullptr;
  {
    const std::string s(40, 'x');
    p = &s;
  }
  sink((*p)[0]); // expect: reloco-borrow-check
}

// case: bad view_of_temporary run
void bad_view_of_temporary() {
  reloco::span<const char> sp;
  {
    sp = reloco::span<const char>(std::string(40, 'x').data(), 40);
  }
  sink(sp[0]); // expect: reloco-borrow-check
}

// case: bad intrusive_node_dies_linked run
void bad_intrusive_node_dies_linked() {
  b3::node_list list;
  {
    b3::list_node linked(1);
    list.push_front(linked);
  }
  sink(list.front()->value); // expect: reloco-borrow-check
}

// case: good intrusive_node_outlives_list run
void good_intrusive_node_outlives_list() {
  b3::list_node linked(1);
  b3::node_list list;
  list.push_front(linked);
  sink(list.front()->value);
}

// case: bad intrusive_node_freed_linked run
void bad_intrusive_node_freed_linked() {
  b3::node_list list;
  auto made = reloco::unique_ptr<b3::list_node>::try_create(1);
  reloco::unique_ptr<b3::list_node> p = std::move(*made);
  list.push_front(*p);
  p.reset();
  sink(list.front()->value); // expect: reloco-borrow-check
}

// case: bad arena_dies_before_container run
void bad_arena_dies_before_container() {
  std::optional<reloco::vector<int>> keep;
  {
    reloco::arena_allocator arena{reloco::arena_allocator_context(1024)};
    keep.emplace(arena.ref()); // expect: reloco-borrow-check @dies
    for (int i = 0; i < 8; ++i)
      (void)keep->try_push_back(i);
  }
  sink((*keep)[0]); // expect: reloco-borrow-check @dies
}

// case: bad arena_released_under_container run
void bad_arena_released_under_container() {
  reloco::arena_allocator arena{reloco::arena_allocator_context(1024)};
  reloco::vector<int> v(arena.ref());
  for (int i = 0; i < 8; ++i)
    (void)v.try_push_back(i);
  arena.context()->release(); // expect: reloco-borrow-check
  sink(v[0]);
}

// case: good arena_released_after_container run
void good_arena_released_after_container() {
  reloco::arena_allocator arena{reloco::arena_allocator_context(1024)};
  {
    reloco::vector<int> v(arena.ref());
    for (int i = 0; i < 8; ++i)
      (void)v.try_push_back(i);
    sink(v[0]);
  }
  arena.context()->release();
}

// case: bad stack_buffer_dies_under_container run
void bad_stack_buffer_dies_under_container() {
  std::optional<reloco::stack_allocator> alloc;
  std::optional<reloco::vector<int>> keep;
  {
    alignas(16) unsigned char buffer[256];
    alloc.emplace(reloco::stack_allocator_context(buffer, sizeof(buffer)));
    keep.emplace(alloc->ref()); // the container allocates from the allocator, which hands out `buffer`
    for (int i = 0; i < 8; ++i)
      (void)keep->try_push_back(i);
  }
  sink((*keep)[0]); // expect: reloco-borrow-check @dies
}

// case: good loose_ref_definition
namespace b3_fr {
// A function_ref that, like llvm::function_ref, accepts temporaries: it is safe only as a parameter.
template <typename Sig> class loose_ref;
template <typename R> class RELOCO_POINTER loose_ref<R()> {
public:
  template <typename F>
  loose_ref(F &&f RELOCO_LIFETIMEBOUND) noexcept // NOLINT(reloco-implicit-conversion)
      : obj_(static_cast<void *>(&f)), call_([](void *o) -> R { return (*static_cast<std::remove_reference_t<F> *>(o))(); }) {}
  R operator()() const { return call_(obj_); }

private:
  void *obj_;
  R (*call_)(void *);
};
inline long call(loose_ref<long()> f) { return f(); }
} // namespace b3_fr

// case: bad loose_ref_to_temporary_closure run
void bad_loose_ref_to_temporary_closure() {
  const std::string s(40, 'x');
  b3_fr::loose_ref<long()> g = [&s]() { return static_cast<long>(s[1]); };
  sink(g()); // expect: reloco-borrow-check
}

// case: bad loose_ref_stored_in_member run
namespace b3_fr_member {
struct RELOCO_POINTER task {
  b3_fr::loose_ref<long()> work;
};
} // namespace b3_fr_member
void bad_loose_ref_stored_in_member() {
  const std::string s(40, 'x');
  b3_fr_member::task t{[&s]() { return static_cast<long>(s[2]); }};
  sink(t.work()); // expect: reloco-borrow-check
}

// case: good loose_ref_as_parameter run
void good_loose_ref_as_parameter() {
  const std::string s(40, 'x');
  sink(b3_fr::call([&s]() { return static_cast<long>(s[0]); })); // the temporary lives through the call
}

// case: good library_function_ref_to_named_closure run
void good_library_function_ref_to_named_closure() {
  const std::string s(40, 'x');
  auto read = [&s]() { return static_cast<long>(s[0]); };
  reloco::function_ref<long()> f(read);
  sink(f());
}
