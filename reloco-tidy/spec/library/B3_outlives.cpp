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
#include <reloco/optional.hpp>
#include <reloco/span.hpp>
#include <reloco/stack_allocator.hpp>
#include <reloco/string_view.hpp>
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
    p = &s; // expect: reloco-borrow @dies
  }
  RULES_UNSAFE("assumes p is still valid: the borrow check shows it is not") { sink(p->at(0)); } // expect: reloco-borrow @dies
}

// case: bad view_of_temporary run
void bad_view_of_temporary() {
  reloco::span<const char> sp;
  {
    RULES_UNSAFE("a string of 40 characters") { sp = reloco::span<const char>(std::string(40, 'x').data(), 40); } // expect: reloco-borrow @dies
  }
  sink(sp[0]); // expect: reloco-borrow @dies
}

// case: bad intrusive_node_dies_linked run
void bad_intrusive_node_dies_linked() {
  b3::node_list list;
  {
    b3::list_node linked(1);
    RULES_UNSAFE("the C list keeps linked; the borrow check holds it to the list's scope") { list.push_front(linked); } // expect: reloco-borrow @dies
  }
  RULES_UNSAFE("assumes the front node is still alive: the borrow check shows it is not") { sink(list.front()->value); } // expect: reloco-borrow @dies
}

// case: good intrusive_node_outlives_list run
void good_intrusive_node_outlives_list() {
  b3::list_node linked(1);
  b3::node_list list;
  RULES_UNSAFE("linked outlives the list, declared after it") {
    list.push_front(linked);
    sink(list.front()->value);
  }
}

// case: bad intrusive_node_freed_linked run
void bad_intrusive_node_freed_linked() {
  b3::node_list list;
  auto made = reloco::unique_ptr<b3::list_node>::try_create(1);
  reloco::unique_ptr<b3::list_node> p = std::move(*made);
  RULES_UNSAFE("the C list keeps the node p owns; the borrow check holds p to the list's use") { list.push_front(*p); }
  p.reset(); // expect: reloco-borrow @dies
  RULES_UNSAFE("assumes the front node is still alive: the borrow check shows it is not") { sink(list.front()->value); } // expect: reloco-borrow @dies
}

// case: bad arena_dies_before_container run
void bad_arena_dies_before_container() {
  std::optional<reloco::vector<int>> keep;
  {
    reloco::arena_allocator arena{reloco::arena_allocator_context(1024)};
    RULES_UNSAFE("the arena and every container built from it stay on this thread, and the borrow check holds them to its scope") { keep.emplace(arena.ref()); } // expect: reloco-borrow @dies
    for (int i = 0; i < 8; ++i)
      (void)keep.value().try_push_back(i);
  }
  sink(keep.value()[0]); // expect: reloco-borrow @dies
}

// case: bad arena_released_under_container run
void bad_arena_released_under_container() {
  reloco::arena_allocator arena{reloco::arena_allocator_context(1024)};
  reloco::allocator_ref a;
  RULES_UNSAFE("the arena and every container built from it stay on this thread, and the borrow check holds them to its scope") { a = arena.ref(); }
  reloco::vector<int> v(a);
  for (int i = 0; i < 8; ++i)
    (void)v.try_push_back(i);
  RULES_UNSAFE("frees every block: the borrow check shows v still uses them") { arena.context()->release(); } // expect: reloco-borrow
  sink(v[0]);
}

// case: good arena_released_after_container run
void good_arena_released_after_container() {
  reloco::arena_allocator arena{reloco::arena_allocator_context(1024)};
  {
    reloco::allocator_ref a;
    RULES_UNSAFE("the arena and every container built from it stay on this thread, and the borrow check holds them to its scope") { a = arena.ref(); }
    reloco::vector<int> v(a);
    for (int i = 0; i < 8; ++i)
      (void)v.try_push_back(i);
    sink(v[0]);
  }
  RULES_UNSAFE("frees every block; v, the only user, is gone") { arena.context()->release(); }
}

// case: bad stack_buffer_dies_under_container run
void bad_stack_buffer_dies_under_container() {
  std::optional<reloco::stack_allocator> alloc;
  std::optional<reloco::vector<int>> keep;
  {
    RULES_UNSAFE("raw storage the allocator hands out; the borrow check holds its users to this scope")
    alignas(16) unsigned char buffer[256] = {};
    RULES_UNSAFE("the allocator and the container built from it stay on this thread") {
      alloc.emplace(reloco::stack_allocator_context(buffer, sizeof(buffer))); // expect: reloco-borrow @dies
      keep.emplace(alloc.value().ref()); // the container allocates from the allocator, which hands out `buffer`
    }
    for (int i = 0; i < 8; ++i)
      (void)keep.value().try_push_back(i);
  }
  sink(keep.value()[0]); // expect: reloco-borrow @dies
}

// case: good loose_ref_definition
namespace b3_fr {
// A function_ref that, like llvm::function_ref, accepts temporaries: it is safe only as a parameter.
template <typename Sig> class loose_ref;
template <typename R> class RELOCO_POINTER loose_ref<R()> {
public:
  template <typename F>
  loose_ref(F &&f RELOCO_LIFETIMEBOUND) noexcept // NOLINT(reloco-implicit-conversion)
      : obj_(static_cast<void *>(&f)), call_([](void *o) -> R {
          RULES_UNSAFE("o is the callable this loose_ref was built from, alive while it is used") {
            return (*static_cast<std::remove_reference_t<F> *>(o))();
          }
        }) {}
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
  b3_fr::loose_ref<long()> g = [&s]() { return static_cast<long>(s.at(1)); }; // expect: reloco-borrow @dies
  sink(g()); // expect: reloco-borrow @dies
}

// case: bad loose_ref_stored_in_member run
namespace b3_fr_member {
struct RELOCO_POINTER task {
  b3_fr::loose_ref<long()> work;
};
} // namespace b3_fr_member
void bad_loose_ref_stored_in_member() {
  const std::string s(40, 'x');
  b3_fr_member::task t{[&s]() { return static_cast<long>(s.at(2)); }}; // expect: reloco-borrow @dies
  sink(t.work()); // expect: reloco-borrow @dies
}

// case: good loose_ref_as_parameter run
void good_loose_ref_as_parameter() {
  const std::string s(40, 'x');
  sink(b3_fr::call([&s]() { return static_cast<long>(s.at(0)); })); // the temporary lives through the call
}

// case: good library_function_ref_to_named_closure run
void good_library_function_ref_to_named_closure() {
  const std::string s(40, 'x');
  auto read = [&s]() { return static_cast<long>(s.at(0)); };
  reloco::function_ref<long()> f(read);
  sink(f());
}

// case: bad closure_assigned_into_optional_function_ref_outlives_it run
// `keep = read` builds the function_ref inside the optional from the closure: it borrows the closure itself, as
// Rust's `keep = Some(&read)`.
void bad_closure_assigned_into_optional_function_ref_outlives_it() {
  const std::string s(40, 'x');
  reloco::optional<reloco::function_ref<long()>> keep;
  {
    auto read = [&s]() { return static_cast<long>(s.at(0)); };
    keep = read; // expect: reloco-borrow @dies
  }
  sink((*keep)()); // expect: reloco-borrow @dies
}

// case: good closure_assigned_into_optional_function_ref_used_while_alive run
void good_closure_assigned_into_optional_function_ref_used_while_alive() {
  const std::string s(40, 'x');
  auto read = [&s]() { return static_cast<long>(s.at(0)); };
  reloco::optional<reloco::function_ref<long()>> keep;
  keep = read;
  sink((*keep)());
}

// case: bad handle_naming_its_view_owner_outlives_it run
namespace b3_handle {
struct model;
// A handle that names the model it came from, as an item model's index does.
class RELOCO_POINTER handle {
public:
  handle() noexcept = default;
  [[nodiscard]] int value() const noexcept;

private:
  friend struct model;
  explicit handle(const model &m RELOCO_LIFETIMEBOUND) noexcept : m_(&m) {}
  const model *m_ = nullptr;
};
// The model borrows an allocator, so it is itself a borrowing type ([[gsl::Pointer]]): a handle built from `this`
// still refers to the model, not only to what the model borrows.
struct RELOCO_POINTER model {
  reloco::allocator_ref alloc;
  int id = 7;
  explicit model(reloco::allocator_ref a RELOCO_LIFETIMEBOUND) noexcept : alloc(a) {}
  [[nodiscard]] handle make() const noexcept RELOCO_LIFETIMEBOUND { return handle(*this); }
};
inline int handle::value() const noexcept {
  RULES_UNSAFE("m_ points at the model the handle came from; the borrow check keeps it alive") { return m_->id; }
}
} // namespace b3_handle
void bad_handle_naming_its_view_owner_outlives_it() {
  b3_handle::handle keep;
  {
    const b3_handle::model m(reloco::default_allocator());
    keep = m.make(); // expect: reloco-borrow @dies
  }
  sink(keep.value()); // expect: reloco-borrow @dies
}
