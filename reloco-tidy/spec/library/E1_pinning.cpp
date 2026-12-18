// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule E1: an object whose address is held elsewhere (a member pointing into the object itself, a list or registry
// it is linked into) may not be moved or copied while that address is held: the copy is at another address and the
// original dies. A type that holds its own address is non-movable, or its move fixes the address up.
//
// Rust:      Pin<&mut T> for !Unpin types; self-referential types cannot be moved once pinned; safe code keeps an
//            index instead of a pointer into itself, and a move that re-points the address is unsafe code.
// Prevents:  reaching the moved-from or destroyed original through a stale self-pointer or registration.
// Derived:   members initialised from the object's own address or its other members (`cur_(buf_)`); moves and
//            copies of objects other code has borrowed (B1); the class's move and copy operations.

#include "rules.hpp"

#include <reloco/array.hpp>
#include <reloco/intrusive_c_list.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/unique_ptr.hpp>
#include <reloco/vector.hpp>

#include <utility>

using rules::sink;

// case: bad self_pointer_survives_move run
namespace e1_self {
struct RELOCO_POINTER cursor_buffer {
  reloco::array<char, 16> buf_{};
  char *cur_ = buf_.data(); // expect: reloco-borrow
  void put(char c) {
    RULES_UNSAFE("cur_ points into buf_, which has room for every put the test makes") { *cur_++ = c; }
  }
};
} // namespace e1_self
void bad_self_pointer_survives_move() {
  auto a = reloco::unique_ptr<e1_self::cursor_buffer>::try_create().value();
  a->put('x');
  e1_self::cursor_buffer b = std::move(*a); // b.cur_ still points into *a
  a.reset();
  b.put('y');
}

// case: good self_pointer_fixed_on_move run
namespace e1_fix {
struct RELOCO_POINTER cursor_buffer {
  reloco::array<char, 16> buf_{};
  char *cur_ = buf_.data();
  cursor_buffer() = default;
  cursor_buffer(const cursor_buffer &) = delete;
  cursor_buffer &operator=(const cursor_buffer &) = delete;
  cursor_buffer(cursor_buffer &&o) noexcept : buf_(o.buf_) {
    RULES_UNSAFE("o.cur_ points into o.buf_; the same offset into the copied buf_ is in bounds") {
      cur_ = buf_.data() + (o.cur_ - o.buf_.data());
    }
  }
  cursor_buffer &operator=(cursor_buffer &&) = delete;
  ~cursor_buffer() = default;
  void put(char c) {
    RULES_UNSAFE("cur_ points into buf_, which has room for every put the test makes") { *cur_++ = c; }
  }
};
} // namespace e1_fix
void good_self_pointer_fixed_on_move() {
  auto a = reloco::unique_ptr<e1_fix::cursor_buffer>::try_create().value();
  a->put('x');
  e1_fix::cursor_buffer b = std::move(*a);
  a.reset();
  b.put('y');
}

// case: bad linked_node_moved_by_container run
namespace e1_list {
struct RELOCO_POINTER node {
  int value;
  struct RELOCO_POINTER link_type {
    node *next = nullptr;
    node **prev = nullptr;
  } link;
  explicit node(int v) noexcept : value(v) {}
};
using node_list = reloco::c_list<node, &node::link>;
} // namespace e1_list
void bad_linked_node_moved_by_container() {
  reloco::vector<e1_list::node> nodes;
  (void)nodes.try_emplace_back(1);
  e1_list::node_list list;
  RULES_UNSAFE("the node stays linked only while the test runs") { list.push_front(nodes[0]); }
  for (int i = 2; i < 64; ++i)
    (void)nodes.try_emplace_back(i); // expect: reloco-borrow
  RULES_UNSAFE("front() is the node linked above") { sink(list.front()->value); }
}
