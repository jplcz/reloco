// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule B8: destroying an object uses what its destructor reaches. An object whose destructor returns memory to an
// allocator, unlinks itself from a list, or calls a stored callback uses that allocator, list or callback's
// captures when it is destroyed, so it must be destroyed before them.
//
// Rust:      drop check: a value whose Drop may touch borrowed data must not outlive it.
// Prevents:  a destructor freeing into, or unlinking from, an object destroyed earlier in the same scope.
// Derived:   from the destructor bodies (whether they reach the borrowed object); trivial destructors and those that
//            only free their own memory use nothing.

#include "rules.hpp"

#include <reloco/malloc_allocator.hpp>
#include <reloco/vector.hpp>

#include <optional>
#include <string>
#include <string_view>

using rules::sink;

// case: bad container_destroyed_after_its_allocator run
void bad_container_destroyed_after_its_allocator() {
  std::optional<reloco::vector<int>> keep;
  reloco::malloc_allocator<> heap{reloco::default_allocator(), 64 * 1024};
  RULES_UNSAFE("the allocator and the container built from it stay on this thread") { keep.emplace(heap.ref()); } // expect: reloco-borrow
  for (int i = 0; i < 8; ++i)
    (void)keep.value().try_push_back(i);
  sink(keep.value()[0]);
} // `heap` is destroyed first; then `keep`'s vector returns its memory to it

// case: good container_destroyed_before_its_allocator run
void good_container_destroyed_before_its_allocator() {
  reloco::malloc_allocator<> heap{reloco::default_allocator(), 64 * 1024};
  std::optional<reloco::vector<int>> keep;
  RULES_UNSAFE("the allocator and the container built from it stay on this thread") { keep.emplace(heap.ref()); }
  for (int i = 0; i < 8; ++i)
    (void)keep.value().try_push_back(i);
  sink(keep.value()[0]);
}

// case: good view_destroyed_after_target run
void good_view_destroyed_after_target() {
  std::string_view v;
  const std::string s(40, 'x');
  v = s;
  sink(v.at(0));
} // `s` dies before `v`, but a view's destructor touches nothing
