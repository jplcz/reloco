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
#include <reloco/optional.hpp>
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

namespace b8 {
struct cursor {
  const std::string &text;
};
// Holds a mutable borrow and an optional of a borrowing value: neither has drop glue that touches a borrow (Rust:
// `struct Reader<'a> { out: &'a mut String, at: Option<Cursor<'a>> }` needs no live borrow when dropped).
struct reader {
  std::string &out;
  reloco::optional<cursor> at;
  void put(char c) { out.push_back(c); }
};
} // namespace b8

// case: good optional_of_a_view_destroyed_after_its_target run
// reloco::optional destroys its value only when the value has a destructor, and taking its storage's address to
// poison it reads nothing: the reader's borrow ends at its last use, not at its destruction.
void good_optional_of_a_view_destroyed_after_its_target() {
  std::string out;
  const std::string text = "abc";
  b8::reader r{out, {}};
  r.at.emplace(b8::cursor{text});
  r.put('x');
  out.push_back('y'); // the reader is not used again
  sink(static_cast<int>(out.size()));
}
