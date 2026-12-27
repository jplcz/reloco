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
#include <reloco/cell.hpp>
#include <reloco/intrusive_c_list.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/optional.hpp>
#include <reloco/pin_list.hpp>
#include <reloco/unique_ptr.hpp>
#include <reloco/value_ptr.hpp>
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

// case: good pin_link_destructor_defined_elsewhere
namespace e1_pin_declared {
// As a shared library's users see it: the file that defines the destructor is where its body is checked.
class RELOCO_PIN_LINK link {
public:
  link() = default;
  link(const link &) = delete;
  link &operator=(const link &) = delete;
  ~link();
  link *next_ = nullptr;
};
} // namespace e1_pin_declared
void good_pin_link_destructor_defined_elsewhere(const e1_pin_declared::link &a) { sink(a.next_ == nullptr); }

// case: good raw_back_link_store_after_redeclaration run
namespace e1_link {
// A raw link type declared again after its definition, as a header that only names it does: the analyzer must still
// find its unsafe dereference, whichever declaration of the template it is handed.
template <typename T> class RELOCO_POINTER link_ptr {
public:
  link_ptr() noexcept = default;
  link_ptr(T *p RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept : p_(p) {}
  RULES_UNSAFE("callers ensure the pointee is still alive") T &operator*() const noexcept {
    RULES_UNSAFE("callers ensure the pointee is still alive") { return *p_; }
  }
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

// case: good shared_registry_links_a_pinned_waiter run
// tokio's `Notify`: a waiter registers through `&self` and unlinks itself in `Drop`. The registry's own head
// pointer to it keeps no borrow (the waiter is a pinned link), so the waiter, which borrows the registry, may be
// declared after it.
namespace e1_reg {
class waiter;
class registry {
public:
  void add(waiter &w) const noexcept;
  void remove(const waiter &w) const noexcept;
  [[nodiscard]] bool empty() const noexcept {
    RULES_UNSAFE("a read of the head, which only add and remove change") { return head_ == nullptr; }
  }

private:
  RULES_UNSAFE("the list head: changed only by add and remove; a pinned waiter unlinks itself as it goes")
  mutable waiter *head_ = nullptr;
};
class RELOCO_PIN_LINK RELOCO_POINTER waiter {
public:
  explicit waiter(const registry &r RELOCO_LIFETIMEBOUND) noexcept : reg_(&r) { r.add(*this); }
  waiter(const waiter &) = delete;
  waiter &operator=(const waiter &) = delete;
  ~waiter() {
    RULES_UNSAFE("reg_ is the registry this waiter borrows (lifetimebound), so it is alive") { reg_->remove(*this); }
  }

private:
  friend class registry;
  const registry *reg_;
  waiter *next_ = nullptr;
};
inline void registry::add(waiter &w) const noexcept {
  RULES_UNSAFE("w is a pinned link: it does not move and unlinks itself before it goes") {
    w.next_ = head_;
    head_ = &w;
  }
}
inline void registry::remove(const waiter &w) const noexcept {
  RULES_UNSAFE("every pointer on the list is a live waiter: each unlinks itself before it goes") {
    for (waiter **at = &head_; *at != nullptr; at = &(*at)->next_) {
      if (*at == &w) {
        *at = w.next_;
        return;
      }
    }
  }
}
} // namespace e1_reg
void good_shared_registry_links_a_pinned_waiter() {
  const e1_reg::registry r;
  {
    const e1_reg::waiter w(r);
    sink(r.empty() ? 0 : 1);
  }
  sink(r.empty() ? 1 : 0);
}

// case: bad shared_registry_keeps_an_unpinned_entry
// The same registry for a type that is no pinned link: storing its address keeps it, and `&self` does not hide
// the store (Rust's `Cell<Option<&'a T>>::set`), so callers must be told.
namespace e1_reg {
struct entry {
  entry *next = nullptr;
};
class table {
public:
  void add(entry &e) const noexcept { // expect: reloco-annotation
    RULES_UNSAFE("the head: changed only here") { head_ = &e; }
  }

private:
  RULES_UNSAFE("the head: changed only by add") mutable entry *head_ = nullptr;
};
} // namespace e1_reg
void bad_shared_registry_keeps_an_unpinned_entry() {
  const e1_reg::table t;
  e1_reg::entry e;
  t.add(e);
  sink(e.next == nullptr);
}

// case: good container_signature_links_a_pinned_waiter run
// A container whose signature keeps its element (`fn add(&self, w: &'a W)`), given a pinned link: the link removes
// itself as it goes, so the container keeps no borrow of it (tokio's `LinkedList::push_front` of a pinned node).
namespace e1_reg {
template <typename T> class keeper {
public:
  void add(T &w RELOCO_LIFETIME_CAPTURE_BY_THIS) const noexcept {
    RULES_UNSAFE("T unlinks itself from this keeper before it goes") { last_ = &w; }
  }
  void forget(const T &w) const noexcept {
    RULES_UNSAFE("a comparison of addresses") {
      if (last_ == &w) {
        last_ = nullptr;
      }
    }
  }
  [[nodiscard]] bool empty() const noexcept {
    RULES_UNSAFE("a read of the link") { return last_ == nullptr; }
  }

private:
  RULES_UNSAFE("the last element added: changed only by add and forget") mutable T *last_ = nullptr;
};
class RELOCO_PIN_LINK RELOCO_POINTER kept {
public:
  explicit kept(const keeper<kept> &k RELOCO_LIFETIMEBOUND) noexcept : k_(&k) { k.add(*this); }
  kept(const kept &) = delete;
  kept &operator=(const kept &) = delete;
  ~kept() {
    RULES_UNSAFE("k_ is the keeper this element borrows (lifetimebound), so it is alive") { k_->forget(*this); }
  }

private:
  const keeper<kept> *k_;
};
} // namespace e1_reg
void good_container_signature_links_a_pinned_waiter() {
  const e1_reg::keeper<e1_reg::kept> k;
  {
    const e1_reg::kept w(k);
    sink(k.empty() ? 0 : 1);
  }
  sink(k.empty() ? 1 : 0);
}

// case: good back_link_lent_through_a_helper run
// A client lends itself to its bar through the bar's setter, which keeps it in a raw back-link; the client is a
// pinned link that clears the bar's link as it goes (Pin and Drop). The lend keeps no borrow, however many calls
// deep the store is.
namespace e1_bar {
class client;
class bar {
public:
  void set_client(const client &c) const noexcept {
    RULES_UNSAFE("a client is a pinned link: it clears this link as it goes") { client_.set(&c); }
  }
  void clear_client() const noexcept { client_.set(nullptr); }
  [[nodiscard]] bool attached() const noexcept { return static_cast<bool>(client_.get()); }

private:
  reloco::cell<reloco::value_ptr<const client>> client_{};
};
class RELOCO_PIN_LINK client {
public:
  client(const client &) = delete;
  client &operator=(const client &) = delete;
  virtual ~client() {
    RULES_UNSAFE("bar_ is null or the live bar: a bar outlives the clients attached to it (capture_by)") {
      if (const reloco::value_ptr<const bar> b = bar_.get()) {
        b->clear_client();
      }
    }
  }
  void attach(const bar &b RELOCO_LIFETIME_CAPTURE_BY_THIS) const noexcept {
    RULES_UNSAFE("the client keeps its bar, which outlives it (capture_by)") { bar_.set(&b); }
    b.set_client(*this);
  }

protected:
  client() = default;

private:
  reloco::cell<reloco::value_ptr<const bar>> bar_{};
};
class view final : public client {};
} // namespace e1_bar
void good_back_link_lent_through_a_helper() {
  const e1_bar::bar b;
  {
    const e1_bar::view v;
    v.attach(b);
    sink(b.attached() ? 1 : 0);
  }
  sink(b.attached() ? 0 : 1);
}

// case: bad object_lent_safely_through_a_helper
// The same lend kept as a safe borrow (`Option<&'a Client>` through `&self`): the holder keeps the object, so the
// lending function must say so.
namespace e1_bar {
struct holder {
  reloco::cell<reloco::optional<const view &>> held_{};
  void hold(const view &v RELOCO_LIFETIME_CAPTURE_BY_THIS) const noexcept { held_.set(v); }
};
struct lender {
  void lend_to(const holder &h) const noexcept { h.hold(v_); } // expect: reloco-annotation
  view v_;
};
} // namespace e1_bar
void bad_object_lent_safely_through_a_helper() {
  const e1_bar::holder h;
  const e1_bar::lender l;
  l.lend_to(h);
  sink(h.held_.get() ? 1 : 0);
}

// case: good pin_link_keeps_a_borrowed_callable_in_a_field run
// Only a pinned link's links keep no borrow. Its other members are ordinary: a callable it is bound to stays borrowed
// (tokio's waiter keeps its `Waker` the same way), so the binding says so.
namespace e1_call {
class RELOCO_PIN_LINK node {
public:
  node() noexcept = default;
  node(const node &) = delete;
  node &operator=(const node &) = delete;
  ~node() { next_ = nullptr; }
  void bind(const int &v RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept { value_ = v; }
  [[nodiscard]] int get() const noexcept { return value_ ? *value_ : 0; }

private:
  node *next_ = nullptr;
  reloco::optional<const int &> value_{};
};
} // namespace e1_call
void good_pin_link_keeps_a_borrowed_callable_in_a_field() {
  const int v = 3;
  e1_call::node n;
  n.bind(v);
  sink(n.get());
}

// case: bad pin_link_keeps_an_unannotated_borrow_in_a_field
namespace e1_call {
class RELOCO_PIN_LINK bare_node {
public:
  bare_node() noexcept = default;
  bare_node(const bare_node &) = delete;
  bare_node &operator=(const bare_node &) = delete;
  ~bare_node() { next_ = nullptr; }
  void bind(const int &v) noexcept { value_ = v; } // expect: reloco-annotation

private:
  bare_node *next_ = nullptr;
  reloco::optional<const int &> value_{};
};
} // namespace e1_call
void bad_pin_link_keeps_an_unannotated_borrow_in_a_field() {
  const int v = 3;
  e1_call::bare_node n;
  n.bind(v);
}
