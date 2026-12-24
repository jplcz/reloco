// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule B6: a value that carries borrows passes them on to whatever keeps it. A container of views borrows what its
// elements view; a function wrapper borrows what its closure captures by reference; a container built from an
// allocator handle borrows the allocator; a task borrows its coroutine's reference parameters. The keeper may not
// outlive any of them, and the borrows are transitive (a vector allocating from an arena that allocates from a
// stack buffer borrows the buffer).
//
// Rust:      Vec<&'a str>, Box<dyn Fn() + 'a>, Vec<T, &'a Arena>, impl Future + 'a.
// Prevents:  a container, callback registry or executor reaching a dead object through a stored element.
// Derived:   what a value carries from how it is built (B6 is how A1/A2 see through values); what a call keeps
//            from the callee (A2) or, for a container template, from the element parameter.

#include "rules.hpp"

#include <reloco/any.hpp>
#include <reloco/arena_allocator.hpp>
#include <reloco/array.hpp>
#include <reloco/buf_io.hpp>
#include <reloco/c_fd.hpp>
#include <reloco/coroutine.hpp>
#include <reloco/executor.hpp>
#include <reloco/function.hpp>
#include <reloco/inline_vector.hpp>
#include <reloco/inplace_function.hpp>
#include <reloco/error.hpp>
#include <reloco/expected.hpp>
#include <reloco/optional_ref.hpp>
#include <reloco/span.hpp>
#include <reloco/variant.hpp>
#include <reloco/vector.hpp>

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

using rules::sink;

// case: bad vector_of_views_outlives_strings run
void bad_vector_of_views_outlives_strings() {
  std::vector<std::string_view> views;
  {
    const std::string s(40, 'x');
    views.push_back(s); // expect: reloco-borrow @dies
  }
  sink(views.at(0).at(0)); // expect: reloco-borrow @dies
}

// case: good vector_of_views_inside_scope run
void good_vector_of_views_inside_scope() {
  const std::string s(40, 'x');
  std::vector<std::string_view> views;
  views.push_back(s);
  sink(views.at(0).at(0));
}

// case: bad callbacks_outlive_captured_local run
void bad_callbacks_outlive_captured_local() {
  std::vector<std::function<long()>> callbacks;
  {
    const std::string s(40, 'x');
    callbacks.emplace_back([&s]() { return static_cast<long>(s.at(0)); }); // expect: reloco-borrow @dies
  }
  sink(callbacks.at(0)()); // expect: reloco-borrow @dies
}

// case: bad inplace_functions_outlive_captured_local run
void bad_inplace_functions_outlive_captured_local() {
  reloco::vector<reloco::inplace_function<long()>> callbacks;
  {
    const std::string s(40, 'x');
    (void)callbacks.try_push_back([&s]() noexcept { return static_cast<long>(s.at(0)); }); // expect: reloco-borrow @dies
  }
  sink(callbacks[0]()); // expect: reloco-borrow @dies
}

// case: good callbacks_capture_copies run
void good_callbacks_capture_copies() {
  std::vector<std::function<long()>> callbacks;
  {
    const std::string s(40, 'x');
    callbacks.emplace_back([s]() { return static_cast<long>(s.at(0)); });
  }
  sink(callbacks.at(0)());
}

// case: bad optional_container_outlives_arena run
void bad_optional_container_outlives_arena() {
  std::optional<reloco::vector<int>> keep;
  {
    reloco::arena_allocator arena{reloco::arena_allocator_context(1024)};
    RULES_UNSAFE("the arena and the container built from it stay on this thread") { keep.emplace(arena.ref()); } // expect: reloco-borrow @dies
    for (int i = 0; i < 8; ++i)
      (void)keep.value().try_push_back(i);
  }
  sink(keep.value()[0]); // expect: reloco-borrow @dies
}

// case: bad allocator_handle_through_helper run
namespace b6_pick {
inline reloco::allocator_ref pick(reloco::arena_allocator &a RELOCO_LIFETIMEBOUND) noexcept {
  RULES_UNSAFE("the arena and what is built from the handle stay on this thread") { return a.ref(); }
}
} // namespace b6_pick
void bad_allocator_handle_through_helper() {
  std::optional<reloco::vector<int>> keep;
  {
    reloco::arena_allocator arena{reloco::arena_allocator_context(1024)};
    keep.emplace(b6_pick::pick(arena)); // expect: reloco-borrow @dies
    for (int i = 0; i < 8; ++i)
      (void)keep.value().try_push_back(i);
  }
  sink(keep.value()[0]); // expect: reloco-borrow @dies
}

// case: bad task_outlives_referenced_local run
namespace b6_task {
inline reloco::task<void> count(int &n) {
  ++n;
  co_return;
}
} // namespace b6_task
void bad_task_outlives_referenced_local() {
  reloco::static_executor<1> ex;
  {
    int local = 0;
    // The task is lazy: it runs after `local` is gone.
    (void)ex.try_spawn(b6_task::count(local)); // expect: reloco-borrow @dies
  }
  ex.run_until_idle(); // expect: reloco-borrow @dies
}

// case: good task_runs_while_local_lives run
void good_task_runs_while_local_lives() {
  int local = 0;
  reloco::static_executor<1> ex;
  (void)ex.try_spawn(b6_task::count(local));
  ex.run_until_idle();
  sink(local);
}

// case: bad function_wrapper_member_outlives_capture run
namespace b6_holder {
struct holder { // a type-erased carrier: its borrows follow the object (A3)
  reloco::inplace_function<long()> f;
};
} // namespace b6_holder
void bad_function_wrapper_member_outlives_capture() {
  b6_holder::holder h;
  {
    const std::string s(40, 'x');
    h.f = [&s]() noexcept { return static_cast<long>(s.at(0)); }; // expect: reloco-borrow @dies
  }
  sink(h.f()); // expect: reloco-borrow @dies
}

// case: bad borrowed_descriptor_outlives_its_owner
// A borrowed descriptor carries a phantom borrow of its owner (Rust's BorrowedFd<'fd>): it holds only a number.
namespace b6_fd {
struct system {
  static reloco::result<int> open(const char *, const reloco::fd_open_options &) noexcept { return 3; }
  static reloco::result<std::size_t> read(int, reloco::span<std::byte>) noexcept { return std::size_t{0}; }
  static reloco::result<std::size_t> write(int, reloco::span<const std::byte> bytes) noexcept {
    return bytes.size();
  }
  static reloco::result<void> close(int) noexcept { return {}; }
  static constexpr int standard_output = 1;
};
using owned = reloco::basic_owned_c_fd<system>;
using borrowed = reloco::basic_c_fd<system>;
} // namespace b6_fd
void bad_borrowed_descriptor_outlives_its_owner(const reloco::string &path) {
  b6_fd::borrowed fd = b6_fd::borrowed::out();
  {
    auto file = b6_fd::owned::open(path, reloco::fd_open_options::read_only());
    if (!file)
      return;
    fd = file->borrow(); // expect: reloco-borrow
  }
  sink(fd.as_raw());
}

// case: good standard_descriptor_borrows_nothing
b6_fd::borrowed good_standard_descriptor_borrows_nothing() { return b6_fd::borrowed::out(); }

// case: bad optional_ref_outlives_its_referent
// An optional reference borrows what it refers to (Rust's Option<&'a T>): it may not outlive it.
void bad_optional_ref_outlives_its_referent() {
  reloco::optional_ref<const std::string> found;
  {
    const std::string name(40, 'x');
    found = name; // expect: reloco-borrow
  }
  if (found) {
    sink(found->size());
  }
}

// case: good optional_ref_reads_while_the_referent_lives
std::size_t good_optional_ref_reads_while_the_referent_lives() {
  const std::string name(40, 'x');
  const reloco::optional_ref<const std::string> found = name;
  return found ? found->size() : 0;
}

// case: bad returned_optional_ref_to_a_local
// (`return local;` does not compile: a returned local is an rvalue, and an optional_ref of a temporary is deleted.)
reloco::optional_ref<const int> bad_returned_optional_ref_to_a_local() {
  const int local = 3;
  const reloco::optional_ref<const int> found = local; // expect: reloco-borrow
  return found;
}

// case: bad result_ref_outlives_its_referent
// A reference result borrows what it refers to (Rust's Result<&'a T, E>): it may not outlive it.
void bad_result_ref_outlives_its_referent() {
  reloco::result<const std::string &> found = reloco::unexpected(reloco::error::not_found);
  {
    const std::string name(40, 'x');
    found = name; // expect: reloco-borrow
  }
  if (found) {
    sink(found->size());
  }
}

// case: good result_ref_reads_while_the_referent_lives
std::size_t good_result_ref_reads_while_the_referent_lives() {
  const std::string name(40, 'x');
  const reloco::result<const std::string &> found = name;
  return found ? found->size() : 0;
}

// case: bad returned_result_ref_to_a_local
reloco::result<const int &> bad_returned_result_ref_to_a_local() {
  const int local = 3;
  const reloco::result<const int &> found = local; // expect: reloco-borrow
  return found;
}

namespace b6_span {
// Rust: `fn first(v: &'a [i32]) -> Result<&'a i32, Error>`: the element borrows the data, not the span object.
reloco::result<int &> first(reloco::span<int> values RELOCO_LIFETIMEBOUND) { return values.try_front(); }
reloco::result<int &> first_through_try(reloco::span<int> values RELOCO_LIFETIMEBOUND) {
  int &found = RELOCO_TRY(first(values));
  return found;
}
} // namespace b6_span

// case: good element_of_a_by_value_span_outlives_the_span
int good_element_of_a_by_value_span_outlives_the_span() {
  reloco::array<int, 2> values{{1, 2}};
  const reloco::result<int &> found = b6_span::first(values.as_span());
  return found ? *found : 0;
}

// case: bad result_ref_through_try_outlives_its_referent
// RELOCO_TRY on a reference result passes the borrow on.
void bad_result_ref_through_try_outlives_its_referent() {
  reloco::result<int &> found = reloco::unexpected(reloco::error::not_found);
  {
    reloco::array<int, 2> values{{1, 2}};
    found = b6_span::first_through_try(values.as_span()); // expect: reloco-borrow
  }
  if (found) {
    sink(*found);
  }
}

// case: bad any_holds_a_view_of_a_local run
// As Rust's `Any: 'static`: an any keeps no borrow, so a view of a local put into one could outlive the local.
void bad_any_holds_a_view_of_a_local() {
  reloco::any a;
  {
    const std::string s(40, 'x');
    a = reloco::any::try_create(std::string_view(s)).value(); // expect: reloco-borrow @dies
  }
  sink(static_cast<long>(a.get<std::string_view>().at(0)));
}

// case: good any_holds_an_owning_value run
void good_any_holds_an_owning_value() {
  reloco::any a;
  {
    const std::string s(40, 'x');
    a = reloco::any::try_create(std::string(s)).value(); // a copy that owns its data
  }
  sink(static_cast<long>(a.get<std::string>().at(0)));
}

// case: bad variant_keeps_a_view_through_its_inherited_constructor run
// reloco::variant inherits std::variant's constructors: one built from a view keeps what the view borrows.
void bad_variant_keeps_a_view_through_its_inherited_constructor() {
  reloco::variant<int, std::string_view> v;
  {
    const std::string s(40, 'x');
    v = reloco::variant<int, std::string_view>(std::string_view(s)); // expect: reloco-borrow @dies
  }
  sink(static_cast<long>(v.get<std::string_view>().at(0)));
}

// case: good inline_vector_of_values_keeps_no_borrow run
// An inline vector points its base at its own slots: that borrows the vector itself, which it does not carry. Of
// owning values it carries nothing (Rust's `ArrayVec<i32, 4>`), so a store through a generic hint keeps nothing.
namespace b6i {
template <typename T> void note(std::string_view s [[clang::lifetime_capture_by(into)]], T &into) {
  (void)s;
  (void)into;
}
} // namespace b6i
void good_inline_vector_of_values_keeps_no_borrow() {
  reloco::inline_vector<int, 4> v;
  {
    const std::string s(40, 'x');
    b6i::note(std::string_view(s), v);
  }
  sink(static_cast<long>(v.size()));
}

// case: bad inline_vector_of_views_carries_their_borrow run
// Of views it carries what they borrow (Rust's `ArrayVec<&'a str, 4>`).
void bad_inline_vector_of_views_carries_their_borrow() {
  reloco::inline_vector<std::string_view, 4> v;
  {
    const std::string s(40, 'x');
    if (!v.try_push_back(std::string_view(s))) // expect: reloco-borrow @dies
      return;
  }
  sink(static_cast<long>(v[0].at(0)));
}

// case: bad moved_reader_outlives_its_descriptor
// A buffered reader owns its buffer and borrows its descriptor; moved, it still does (Rust: `BufReader<BorrowedFd>`).
void bad_moved_reader_outlives_its_descriptor(reloco::owned_c_fd fd) {
  auto made = reloco::buf_reader<reloco::c_fd>::try_create(fd.borrow());
  if (!made)
    return;
  reloco::buf_reader<reloco::c_fd> reader(std::move(*made));
  const reloco::owned_c_fd taken = std::move(fd); // expect: reloco-borrow
  reloco::string line;
  sink(static_cast<long>(reader.next_line(line).has_value()));
}

// case: good moved_reader_within_its_descriptor
void good_moved_reader_within_its_descriptor(reloco::owned_c_fd fd) {
  auto made = reloco::buf_reader<reloco::c_fd>::try_create(fd.borrow());
  if (!made)
    return;
  reloco::buf_reader<reloco::c_fd> reader(std::move(*made));
  reloco::string line;
  sink(static_cast<long>(reader.next_line(line).has_value()));
}
