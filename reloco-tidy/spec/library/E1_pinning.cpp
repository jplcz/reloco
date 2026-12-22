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
// Declared:  RELOCO_PIN_LINK on a link that cannot move and unlinks itself as it goes (reloco::pin_list_hook):
//            storing into its links, or reading them, keeps no borrow; its shape is checked.
// Derived:   members initialised from the object's own address or its other members (`cur_(buf_)`); moves and
//            copies of objects other code has borrowed (B1); the class's move and copy operations.

// checks: reloco-borrow,reloco-send-sync,reloco-static-string,reloco-uninit,reloco-unsafe,reloco-annotation

#include "rules.hpp"

#include <reloco/array.hpp>
#include <reloco/intrusive_c_list.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/pin_list.hpp>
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

// case: good pinned_node_used_while_linked run
namespace e1_pin {
struct timer {
  reloco::pin_list_hook hook;
  int deadline = 0;
};
using timer_list = reloco::pin_list<timer, &timer::hook>;
} // namespace e1_pin
void good_pinned_node_used_while_linked() {
  e1_pin::timer_list pending;
  e1_pin::timer t;
  pending.push_back(t); // keeps no borrow: t unlinks itself as it goes
  t.deadline = 5;
  pending.for_each([](e1_pin::timer &x) noexcept { ++x.deadline; });
  sink(t.deadline);
}

// case: good pinned_node_destroyed_while_linked run
void good_pinned_node_destroyed_while_linked() {
  e1_pin::timer_list pending;
  e1_pin::timer kept;
  pending.push_back(kept);
  {
    auto gone = reloco::unique_ptr<e1_pin::timer>::try_create().value();
    pending.push_back(*gone);
  } // leaves the list as it goes
  int n = 0;
  pending.for_each([&n](e1_pin::timer &) noexcept { ++n; });
  sink(n);
}

// case: bad pin_link_that_can_move
namespace e1_pin_movable {
class RELOCO_PIN_LINK link { // expect: reloco-annotation
public:
  link() = default;
  ~link() { next_ = nullptr; }
  link *next_ = nullptr;
};
} // namespace e1_pin_movable
void bad_pin_link_that_can_move() {
  e1_pin_movable::link a;
  e1_pin_movable::link b = a;
  sink(b.next_ == nullptr);
}

// case: bad pin_link_that_never_unlinks
namespace e1_pin_stays {
class RELOCO_PIN_LINK link { // expect: reloco-annotation
public:
  link() = default;
  link(const link &) = delete;
  link &operator=(const link &) = delete;
  ~link() {}
  link *next_ = nullptr;
};
} // namespace e1_pin_stays
void bad_pin_link_that_never_unlinks() {
  e1_pin_stays::link a;
  sink(a.next_ == nullptr);
}

// case: good raw_back_link_store_after_redeclaration run
namespace e1_link {
// A raw link type declared again after its definition, as a header that only names it does: the analyzer must still
// find its unsafe dereference, whichever declaration of the template it is handed.
template <typename T> class RELOCO_POINTER link_ptr {
public:
  link_ptr() noexcept = default;
  link_ptr(T *p RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept : p_(p) {}
  RELOCO_UNSAFE("callers ensure the pointee is still alive") T &operator*() const noexcept { return *p_; }
  RELOCO_UNSAFE("callers ensure the pointee is still alive") T *operator->() const noexcept { return p_; }

private:
  T *p_ = nullptr;
};
template <typename T> class link_ptr; // the most recent declaration has no members
struct bar;
// A view and its scroll bar point at each other, each link stored in unsafe code (Pin + Drop: they unlink each
// other as either goes).
struct client {
  link_ptr<bar> bar_{};
  int moved = 0;
  void attach(bar &b) noexcept;
};
struct bar {
  link_ptr<client> client_{};
  int position = 0;
  void set_client(client &c) noexcept {
    RULES_UNSAFE("a client and its bar unlink each other when either goes") { client_ = &c; }
  }
};
inline void client::attach(bar &b) noexcept {
  RULES_UNSAFE("a client and its bar unlink each other when either goes") { bar_ = &b; }
  b.set_client(*this); // the bar is written while this holds a raw link to it: no conflict
  b.position = 1;
  ++moved;
}
} // namespace e1_link
void good_raw_back_link_store_after_redeclaration() {
  e1_link::client c;
  e1_link::bar b;
  c.attach(b);
  sink(b.position + c.moved);
}

// case: good owner_links_its_own_member_shared run
// tokio's intrusive lists: a pinned node is linked through `Pin<&Node>` over cell links, so an object holding both
// the list and the node links its own member with shared access only (no `&mut self` and `&mut self.node` at once).
namespace e1_self {
struct child {
  reloco::pin_list_hook hook;
  int n = 0;
};
struct owner {
  reloco::pin_list<child, &child::hook> children;
  child first;
  child second;
  owner() noexcept {
    children.push_back(first);
    children.push_back(second);
  }
  owner(const owner &) = delete;
  owner &operator=(const owner &) = delete;
  [[nodiscard]] int sum() const noexcept {
    int total = 0;
    children.for_each([&total](const child &c) noexcept { total += c.n; });
    return total;
  }
};
} // namespace e1_self
void good_owner_links_its_own_member_shared() {
  e1_self::owner o;
  o.first.n = 2;
  o.second.n = 3;
  sink(static_cast<long>(o.sum()));
}
