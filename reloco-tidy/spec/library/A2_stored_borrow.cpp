// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule A2: a constructor or member function that stores a borrow carried by a parameter into the object makes the
// object borrow the argument: the argument must outlive the object (or the next store that replaces it).
//
// Rust:      struct Parser<'a> { input: &'a str } — storing a borrow gives the type a lifetime; fn set(&mut self,
//            cb: impl FnMut() + 'a) ties the callback's captures to the object.
// Prevents:  the object reaching through a pointer, view, allocator handle or callback whose target died.
// Derived:   from the body: a member initialiser or assignment of the parameter (or of a view, closure or container
//            built from it) into a member, or passing it to a member's constructor or method that stores it.
//            Holds for every class, not only those already marked RELOCO_POINTER. Elements of a container template
//            (`push_back(T)`) are not parameters here: the container carries what its elements borrow (rule B6).
// Hint:      RELOCO_LIFETIME_CAPTURE_BY_THIS (or RELOCO_LIFETIMEBOUND on a constructor) must be written on such a
//            parameter.

// checks: reloco-borrow,reloco-send-sync,reloco-static-string,reloco-uninit,reloco-unsafe,reloco-annotation

#include "rules.hpp"

#include <memory_resource>
#include <vector>

#include <reloco/any.hpp>
#include <reloco/arena_allocator.hpp>
#include <reloco/array.hpp>
#include <reloco/cell.hpp>
#include <reloco/coroutine.hpp>
#include <reloco/flat_map.hpp>
#include <reloco/function.hpp>
#include <reloco/guarded_mutex.hpp>
#include <reloco/inplace_function.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/malloc_allocator.hpp>
#include <reloco/optional.hpp>
#include <reloco/optional_ref.hpp>
#include <reloco/string_view.hpp>
#include <reloco/value_ptr.hpp>
#include <reloco/vector.hpp>

#include <memory>
#include <optional>
#include <string>
#include <string_view>

using rules::sink;

// case: bad pointer_member_without_hint run
namespace a2_ptr {
struct RELOCO_POINTER cursor {
  const std::string *text_;
  explicit cursor(const std::string &t) : text_(&t) {} // expect: reloco-annotation
  char first() const {
    RULES_UNSAFE("text_ points to the string the cursor borrows, which its hints make the caller keep alive") {
      return text_->at(0);
    }
  }
};
} // namespace a2_ptr
void bad_pointer_member_without_hint() {
  const a2_ptr::cursor c(std::string(40, 'x')); // expect: reloco-borrow @dies
  sink(c.first()); // expect: reloco-borrow @dies
}

// case: good pointer_member_with_hint run
namespace a2_ptr_ok {
struct RELOCO_POINTER cursor {
  const std::string *text_;
  explicit cursor(const std::string &t RELOCO_LIFETIMEBOUND) : text_(&t) {}
  char first() const {
    RULES_UNSAFE("text_ points to the string the cursor borrows, which its hints make the caller keep alive") {
      return text_->at(0);
    }
  }
};
} // namespace a2_ptr_ok
void good_pointer_member_with_hint() {
  const std::string text(40, 'x');
  const a2_ptr_ok::cursor c(text);
  sink(c.first());
}

// case: bad setter_without_hint run
namespace a2_setter {
struct RELOCO_POINTER cursor {
  const std::string *text_ = nullptr;
  void attach(const std::string &t) { text_ = &t; } // expect: reloco-annotation
  char first() const {
    RULES_UNSAFE("text_ points to the string the cursor borrows, which its hints make the caller keep alive") {
      return text_->at(0);
    }
  }
};
} // namespace a2_setter
void bad_setter_without_hint() {
  a2_setter::cursor c;
  {
    const std::string text(40, 'x');
    c.attach(text); // expect: reloco-borrow @dies
  }
  sink(c.first()); // expect: reloco-borrow @dies
}

// case: bad allocator_handle_in_owner run
namespace a2_alloc {
// Not a pointer class: it owns its numbers, but they live in memory `a` hands out.
struct numbers {
  reloco::vector<int> v_;
  explicit numbers(reloco::allocator_ref a) noexcept : v_(a) {} // expect: reloco-annotation
  void fill() noexcept {
    for (int i = 0; i < 8; ++i)
      (void)v_.try_push_back(i);
  }
};
} // namespace a2_alloc
void bad_allocator_handle_in_owner() {
  std::optional<a2_alloc::numbers> keep;
  {
    reloco::arena_allocator arena{reloco::arena_allocator_context(1024)};
    reloco::allocator_ref a;
    RELOCO_UNSAFE("the arena and everything built from it stay on this thread") { a = arena.ref(); } // expect: reloco-borrow @dies
    keep.emplace(a); // expect: reloco-borrow @dies
    keep.value().fill();
  }
  sink(keep.value().v_[0]); // expect: reloco-borrow @dies
}

// case: good allocator_handle_in_owner_hinted run
namespace a2_alloc_ok {
struct numbers {
  reloco::vector<int> v_;
  explicit numbers(reloco::allocator_ref a RELOCO_LIFETIMEBOUND) noexcept : v_(a) {}
  void fill() noexcept {
    for (int i = 0; i < 8; ++i)
      (void)v_.try_push_back(i);
  }
};
} // namespace a2_alloc_ok
void good_allocator_handle_in_owner_hinted() {
  reloco::arena_allocator arena{reloco::arena_allocator_context(1024)};
  reloco::allocator_ref a;
  RELOCO_UNSAFE("the arena and everything built from it stay on this thread") { a = arena.ref(); }
  a2_alloc_ok::numbers n(a);
  n.fill();
  sink(n.v_[0]);
}

// case: bad callback_registry_without_hint run
namespace a2_cb {
struct button {
  reloco::inplace_function<long()> on_click_;
  void set_on_click(reloco::inplace_function<long()> f) noexcept { // expect: reloco-annotation
    on_click_ = std::move(f);
  }
  long click() noexcept { return on_click_(); }
};
} // namespace a2_cb
void bad_callback_registry_without_hint() {
  a2_cb::button b;
  {
    const std::string label(40, 'x');
    b.set_on_click([&label]() noexcept { return static_cast<long>(label.at(0)); }); // expect: reloco-borrow @dies
  }
  sink(b.click()); // expect: reloco-borrow @dies
}

// case: good callback_registry_hinted run
namespace a2_cb_ok {
struct button {
  reloco::inplace_function<long()> on_click_;
  void set_on_click(reloco::inplace_function<long()> f RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    on_click_ = std::move(f);
  }
  long click() noexcept { return on_click_(); }
};
} // namespace a2_cb_ok
void good_callback_registry_hinted() {
  const std::string label(40, 'x');
  a2_cb_ok::button b;
  b.set_on_click([&label]() noexcept { return static_cast<long>(label.at(0)); });
  sink(b.click());
}

// case: good callback_without_captures
namespace a2_cb_plain {
struct button {
  reloco::inplace_function<long()> on_click_;
  void set_on_click(reloco::inplace_function<long()> f RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    on_click_ = std::move(f);
  }
};
} // namespace a2_cb_plain
void good_callback_without_captures() {
  a2_cb_plain::button b;
  {
    const long n = 7;
    b.set_on_click([n]() noexcept { return n; }); // a copy: nothing is borrowed
  }
}

// case: good copies_the_argument run
namespace a2_copy {
struct label {
  std::string text_;
  explicit label(const std::string &t) : text_(t) {} // a copy borrows nothing: no hint needed
};
} // namespace a2_copy
void good_copies_the_argument() {
  const a2_copy::label l(std::string(40, 'x'));
  sink(l.text_.at(0));
}

// case: good uses_without_storing run
namespace a2_use {
struct counter {
  long total_ = 0;
  void add(const std::string &t) noexcept { total_ += static_cast<long>(t.size()); }
};
} // namespace a2_use
void good_uses_without_storing() {
  a2_use::counter c;
  c.add(std::string(40, 'x'));
  sink(c.total_);
}

// case: bad forwarded_to_member_store run
namespace a2_fwd {
struct RELOCO_POINTER cursor {
  const std::string *text_ = nullptr;
  void attach(const std::string &t RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept { text_ = &t; }
  char first() const {
    RULES_UNSAFE("text_ points to the string the cursor borrows, which its hints make the caller keep alive") {
      return text_->at(0);
    }
  }
};
struct RELOCO_POINTER reader {
  cursor c_;
  // The member's own method stores the argument, so this method stores it too.
  void open(const std::string &t) noexcept { c_.attach(t); } // expect: reloco-annotation
  char first() const { return c_.first(); }
};
} // namespace a2_fwd
void bad_forwarded_to_member_store() {
  a2_fwd::reader r;
  r.open(std::string(40, 'x')); // expect: reloco-borrow @dies
  sink(r.first()); // expect: reloco-borrow @dies
}

// What a member stores through a guard of a mutex the object holds is stored in the object (this rule): the hint is
// required and justified, as Rust's `self.slot.lock().put(x)` needs `x` to outlive the object's lifetime parameter.
namespace a2_guard {
struct item {
  long v = 0;
};
struct box {
  reloco::optional<const item &> slot{}; // shared: two registrations may name one item
  void put(const item &x RELOCO_LIFETIME_CAPTURE_BY_THIS) & noexcept { slot = x; }
};
class registry {
public:
  void add(const item &x RELOCO_LIFETIME_CAPTURE_BY_THIS) & noexcept { b_.lock()->put(x); }
  void add_held(const item &x RELOCO_LIFETIME_CAPTURE_BY_THIS) & noexcept {
    auto g = b_.lock();
    g->put(x);
  }

private:
  reloco::guarded_mutex<box> b_;
};
} // namespace a2_guard

// case: good store_through_guard
void good_store_through_guard() {
  a2_guard::item a;
  a2_guard::registry r;
  r.add(a);
  r.add_held(a);
}

// case: bad store_through_guard_unmarked
namespace a2_guard {
class unmarked {
public:
  void add(const item &x) & noexcept { b_.lock()->put(x); } // expect: reloco-annotation

private:
  reloco::guarded_mutex<box> b_;
};
} // namespace a2_guard

// A store through a cell's guard the object lends (`RefCell::borrow_mut`) is a store into the object too, through a
// guard held or a temporary one, assigned to (`*cell.borrow_mut() = x`) or through its arrow (`->slot = x`), as Rust's
// `*self.slot.borrow_mut() = Some(x)` needs `x` to outlive the object's lifetime parameter.
// case: good store_through_cell_guard
namespace a2_cell {
struct item {
  long v = 0;
};
struct box {
  reloco::optional<const item &> slot{};
};
class registry {
public:
  void set(const item &x RELOCO_LIFETIME_CAPTURE_BY_THIS) const noexcept { *slot_.borrow_mut() = x; }
  void set_held(const item &x RELOCO_LIFETIME_CAPTURE_BY_THIS) const noexcept {
    const auto g = slot_.borrow_mut();
    *g = x;
  }
  void set_field(const item &x RELOCO_LIFETIME_CAPTURE_BY_THIS) const noexcept { box_.borrow_mut()->slot = x; }
  // `RefCell::replace(&self, v)` keeps v: its body stores through a guard it takes from its own `this`.
  void set_replacing(const item &x RELOCO_LIFETIME_CAPTURE_BY_THIS) const noexcept { (void)slot_.replace(x); }

private:
  reloco::ref_cell<reloco::optional<const item &>> slot_{};
  reloco::ref_cell<box> box_{};
};
} // namespace a2_cell

void good_store_through_cell_guard() {
  a2_cell::item a;
  const a2_cell::registry r;
  r.set(a);
  r.set_held(a);
  r.set_field(a);
  r.set_replacing(a);
}

// case: bad store_through_cell_guard_unmarked
namespace a2_cell {
class unmarked {
public:
  void set(const item &x) const noexcept { *slot_.borrow_mut() = x; }           // expect: reloco-annotation
  void set_field(const item &x) const noexcept { box_.borrow_mut()->slot = x; } // expect: reloco-annotation
  void set_replacing(const item &x) const noexcept { (void)slot_.replace(x); }  // expect: reloco-annotation

private:
  reloco::ref_cell<reloco::optional<const item &>> slot_{};
  reloco::ref_cell<box> box_{};
};
} // namespace a2_cell

// case: bad store_through_cell_guard_outlives
void bad_store_through_cell_guard_outlives() {
  const a2_cell::registry r;
  a2_cell::item kept;
  {
    a2_cell::item a;
    r.set(a); // expect: reloco-borrow @dies
  }
  r.set_held(kept); // the registry is used after a died
}

// case: bad store_through_cell_replace_outlives
void bad_store_through_cell_replace_outlives() {
  const a2_cell::registry r;
  a2_cell::item kept;
  {
    a2_cell::item a;
    r.set_replacing(a); // expect: reloco-borrow
  }
  r.set_held(kept); // the registry is used after a died
}

// Stored into what another parameter refers to: `lifetime_capture_by(holder)` on the stored parameter, as Rust's
// `fn attach<'a>(owner: &'a Owner, holder: &mut Holder<'a>)`. The mark is derived and checked like
// `lifetime_capture_by(this)`, and the caller's holder borrows the argument from the call on.
namespace a2_param {
struct owner {
  long id = 0;
};
struct holder {
  reloco::optional<owner &> parent{};
  void set(owner &o RELOCO_LIFETIME_CAPTURE_BY_THIS) & noexcept { parent = o; }
};
void attach(owner &o RELOCO_LIFETIME_CAPTURE_BY(h), holder &h) noexcept { h.set(o); }
long parent_id(const holder &h) noexcept { return h.parent ? h.parent->id : -1; }
} // namespace a2_param

// case: good stored_into_another_parameter
void good_stored_into_another_parameter() {
  a2_param::owner o;
  a2_param::holder h;
  a2_param::attach(o, h);
  sink(a2_param::parent_id(h));
}

// case: bad stored_into_another_parameter_unmarked
namespace a2_param {
void attach_unmarked(owner &o, holder &h) noexcept { h.set(o); } // expect: reloco-annotation
} // namespace a2_param

// case: bad marked_but_never_stored_into_parameter
namespace a2_param {
void attach_nothing(owner &o RELOCO_LIFETIME_CAPTURE_BY(h), holder &h) noexcept { // expect: reloco-annotation
  sink(o.id + (h.parent ? 1 : 0));
}
} // namespace a2_param

// case: bad holder_outlives_owner_stored_by_parameter
void bad_holder_outlives_owner_stored_by_parameter() {
  a2_param::holder h;
  {
    a2_param::owner o;
    a2_param::attach(o, h); // expect: reloco-borrow
  }
  sink(a2_param::parent_id(h));
}

// case: bad holder_outlives_owner_stored_through_guard
void bad_holder_outlives_owner_stored_through_guard() {
  reloco::guarded_mutex<a2_param::holder> g;
  {
    a2_param::owner o;
    g.lock()->set(o); // expect: reloco-borrow
  }
  sink(a2_param::parent_id(*g.lock()));
}

// Through a function pointer (a vtable's entry): its declarator's parameters carry the capture, as a Rust
// `fn(&O, &mut H<'a>)` pointer type carries its lifetimes. A wrapper forwarding to it is justified by it, and a call
// through it makes the holder borrow the owner.
namespace a2_param {
inline void attach_entry(owner &o RELOCO_LIFETIME_CAPTURE_BY(h), holder &h) noexcept { h.set(o); }
struct attach_table {
  void (*attach)(owner &o RELOCO_LIFETIME_CAPTURE_BY(h), holder &h) noexcept = attach_entry;
};
void attach_through(const attach_table &t, owner &o RELOCO_LIFETIME_CAPTURE_BY(h), holder &h) noexcept {
  t.attach(o, h);
}
} // namespace a2_param

// case: good stored_through_a_function_pointer run
void good_stored_through_a_function_pointer() {
  const a2_param::attach_table t;
  a2_param::owner o;
  a2_param::holder h;
  a2_param::attach_through(t, o, h);
  sink(a2_param::parent_id(h));
}

// case: bad stored_through_a_function_pointer_unmarked
namespace a2_param {
void attach_through_unmarked(const attach_table &t, owner &o, holder &h) noexcept { // expect: reloco-annotation
  t.attach(o, h);
}
} // namespace a2_param

// case: bad holder_outlives_owner_stored_through_a_function_pointer
void bad_holder_outlives_owner_stored_through_a_function_pointer() {
  const a2_param::attach_table t;
  a2_param::holder h;
  {
    a2_param::owner o;
    t.attach(o, h); // expect: reloco-borrow
  }
  sink(a2_param::parent_id(h));
}

// case: good value_ptr_link_does_not_lock
// A value_ptr is Rust's `*const T` (dereferencing it is unsafe): storing one keeps no borrow that conflicts, so the
// function that links them can still write the object it points to. (Its callers still hold the borrow the
// capture_by hint declares, which keeps the link from dangling.)
namespace a2 {
struct slot_t;
struct signal_t {
  int emitted = 0;
};
struct slot_t {
  reloco::value_ptr<signal_t> signal{};
};
inline void connect(signal_t &sig RELOCO_LIFETIME_CAPTURE_BY(s), slot_t &s) {
  s.signal = &sig;
  sig.emitted += 1;
}
} // namespace a2
void good_value_ptr_link_does_not_lock() {
  a2::signal_t sig;
  a2::slot_t s;
  a2::connect(sig, s);
  sink(static_cast<bool>(s.signal));
}

// case: good object_lent_to_a_parameter
// A member function that stores the object (or one of its members) into what a parameter refers to lends the
// object to it: Rust's `fn lend_to(&'a mut self, holder: &mut Registry<'a>)`. Marked lifetime_capture_by(holder)
// after the parameter list; the object then outlives the holder.
namespace a2_lend {
struct item_t {
  int v = 0;
};
struct registry_t {
  reloco::value_ptr<item_t> last{};
  void add(item_t &i RELOCO_LIFETIME_CAPTURE_BY_THIS) { last = &i; }
  ~registry_t() {
    RELOCO_UNSAFE("last was stored by add, whose argument outlives the registry") {
      if (last)
        last->v = 0;
    }
  }
};
struct item_set {
  item_t a;
  void lend_to(registry_t &r) RELOCO_LIFETIME_CAPTURE_BY(r) { r.add(a); }
};
} // namespace a2_lend
void good_object_lent_to_a_parameter() {
  a2_lend::item_set s;
  a2_lend::registry_t r;
  s.lend_to(r);
}

// case: bad object_lent_without_the_mark
// The body lends the object; the declaration must say so.
namespace a2_lend {
struct unmarked_set {
  item_t a;
  void lend_to(registry_t &r) { r.add(a); } // expect: reloco-annotation
};
} // namespace a2_lend
void bad_object_lent_without_the_mark() {
  a2_lend::unmarked_set s;
  a2_lend::registry_t r;
  s.lend_to(r);
}

// case: bad object_lent_dies_first
// The holder still uses the object when it is destroyed.
void bad_object_lent_dies_first() {
  a2_lend::registry_t r;
  a2_lend::item_set s;
  s.lend_to(r); // expect: reloco-borrow @dies
}

// case: bad object_written_while_lent
void bad_object_written_while_lent() {
  a2_lend::item_set s;
  a2_lend::registry_t r;
  s.lend_to(r);
  s.a.v = 3; // expect: reloco-borrow
  sink(static_cast<bool>(r.last));
}

// case: good forwarded_arguments_need_no_capture_mark
// A forwarding pack (`emplace(Args &&...args)`) is stored, or not, by the type an instantiation builds from it, as
// Rust's `fn emplace<A>(a: A) where T: From<A>`: the lifetime is in the type, no capture_by(this) is asked for.
namespace a2_fwd {
struct RELOCO_POINTER view_t {
  const int *p = nullptr;
  explicit view_t(const int &x RELOCO_LIFETIMEBOUND) : p(&x) {}
};
template <typename T> struct slot_t {
  reloco::optional<T> value;
  template <typename... Args> void emplace(Args &&...args) { value.emplace(std::forward<Args>(args)...); }
};
} // namespace a2_fwd
void good_forwarded_arguments_need_no_capture_mark() {
  const int x = 1;
  a2_fwd::slot_t<a2_fwd::view_t> s;
  s.emplace(x);
  sink(static_cast<bool>(s.value));
}

// case: good stored_through_the_object_passed_as_an_argument
// `reg.link(ev, *this)` stores ev into the object through the callee's capture_by(w): the object keeps ev, so its
// capture_by(this) is justified.
namespace a2_arg {
struct event_t;
struct waiter_t;
struct registry_t {
  void link(const event_t &ev RELOCO_LIFETIME_CAPTURE_BY(w), waiter_t &w) const;
};
struct event_t {
  int set = 0;
};
struct waiter_t {
  reloco::value_ptr<const event_t> event{};
  reloco::value_ptr<const registry_t> reg{};
  void wait(const event_t &ev RELOCO_LIFETIME_CAPTURE_BY_THIS) {
    RELOCO_UNSAFE("reg is bound to a registry that outlives the waiter") { reg->link(ev, *this); }
  }
};
inline void registry_t::link(const event_t &ev, waiter_t &w) const { w.event = &ev; }
} // namespace a2_arg
void good_stored_through_the_object_passed_as_an_argument() {
  const a2_arg::registry_t r;
  const a2_arg::event_t ev;
  a2_arg::waiter_t w;
  w.reg = &r;
  w.wait(ev);
}

// case: good trait_method_keeps_only_what_it_declares run
namespace a2_trait {
struct table {
  int n = 0;
};
// A trait: its pure virtuals' signatures are what callers through it rely on, as a Rust trait's are.
struct sink_t {
  sink_t() = default;
  sink_t(const sink_t &) = delete;
  sink_t &operator=(const sink_t &) = delete;
  virtual ~sink_t() = default;
  virtual void show(const table &t) noexcept = 0;
};
struct counter final : sink_t {
  int seen = 0;
  void show(const table &t) noexcept override { seen += t.n; }
};
struct host {
  sink_t &out;
  table links; // declared after out, which is only lent it per call
  explicit host(sink_t &o RELOCO_LIFETIMEBOUND) noexcept : out(o) {}
  void frame() noexcept {
    out.show(links);
    ++links.n;
  }
};
} // namespace a2_trait
void good_trait_method_keeps_only_what_it_declares() {
  a2_trait::counter c;
  {
    a2_trait::host h(c);
    h.frame();
    h.frame();
  }
  sink(c.seen);
}

// case: bad override_keeps_more_than_its_trait run
namespace a2_trait {
struct keeper final : sink_t {
  reloco::optional<const table &> last{};
  void show(const table &t) noexcept override { last = t; } // expect: reloco-annotation
};
} // namespace a2_trait
void bad_override_keeps_more_than_its_trait() {
  a2_trait::keeper k;
  {
    a2_trait::table t;
    a2_trait::sink_t &s = k;
    s.show(t); // through the trait, which lets it keep nothing
  }
  sink(k.last->n);
}

// case: bad wrapper_hands_its_parameter_to_an_any run
namespace a2_any {
// What v views reaches an any: the parameter must say it lives as long as the program (Rust's `T: 'static`).
inline reloco::any boxed(std::string_view v) noexcept { // expect: reloco-annotation
  return reloco::any::try_create(v).value();
}
} // namespace a2_any
void bad_wrapper_hands_its_parameter_to_an_any() {
  reloco::any a;
  {
    const std::string s(40, 'x');
    a = a2_any::boxed(s);
  }
  sink(static_cast<long>(a.get<std::string_view>().at(0)));
}

// case: good element_inserted_into_a_container_is_kept run
// An argument of the container's own element type goes into it (Rust's `fn insert(&mut self, k: K, v: V)` ties v's
// lifetimes to the map's), however the container's body places it: the capture is what the type says.
namespace a2_elem {
class RELOCO_OWNER names {
public:
  void put(int k, std::string_view v RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept { (void)by_key_.try_insert(k, v); }
  void first(std::string_view v RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept { (void)list_.try_insert_at(0, v); }
  [[nodiscard]] std::size_t size() const noexcept { return by_key_.size() + list_.size(); }

private:
  reloco::flat_map<int, std::string_view> by_key_;
  reloco::vector<std::string_view> list_;
};
} // namespace a2_elem
void good_element_inserted_into_a_container_is_kept() {
  const std::string text(40, 'x');
  a2_elem::names n;
  n.put(1, text);
  n.first(text);
  sink(static_cast<long>(n.size()));
}

// case: good parameter_of_an_instantiation_argument_s_type run
// A parameter that is written without the class's template parameter is not its element, even where an instantiation's
// argument is the same type (Rust: `fn read(&mut self, out: &mut [u8])` in `impl<B> Ring<B>` with `B = &mut [u8]`).
namespace a2_same_type {
template <typename Buffer> class RELOCO_POINTER ring {
public:
  explicit ring(Buffer b RELOCO_LIFETIMEBOUND) noexcept : bytes_(b) {}
  void read(reloco::span<unsigned char> out) noexcept {
    out[0] = bytes_[at_];
    ++at_;
  }

private:
  Buffer bytes_;
  std::size_t at_ = 0;
};
} // namespace a2_same_type
void good_parameter_of_an_instantiation_argument_s_type() {
  reloco::array<unsigned char, 2> memory{1, 2};
  a2_same_type::ring<reloco::span<unsigned char>> r{memory.as_span()};
  long sum = 0;
  for (int i = 0; i < 2; ++i) {
    reloco::array<unsigned char, 1> out{};
    r.read(out.as_span());
    sum += out[0];
  }
  sink(sum);
}

// case: good store_through_an_element_handle run
// A store through the handle an accessor gives (`if (auto x = v.try_at(0)) *x = s`) lands in the object, as Rust's
// `if let Some(x) = self.v.get_mut(0) { *x = s }` does.
namespace a2_handle {
class RELOCO_OWNER slots {
public:
  slots() noexcept { (void)list_.try_push_back(std::string_view()); }
  void set_first(std::string_view v RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    if (auto x = list_.try_at(0))
      *x = v;
  }
  [[nodiscard]] std::size_t size() const noexcept { return list_.size(); }

private:
  reloco::vector<std::string_view> list_;
};
} // namespace a2_handle
void good_store_through_an_element_handle() {
  const std::string text(40, 'x');
  a2_handle::slots s;
  s.set_first(text);
  sink(static_cast<long>(s.size()));
}

// case: good object_lent_onward_through_a_call run
// A call on the object that lends it to what a parameter refers to (`lend(k)`) lends it from here too, as Rust's
// `self.lend(k)` with `fn lend(&'a self, k: &mut Keeper<'a>)`.
namespace a2_lend {
class item;
class RELOCO_POINTER keeper {
public:
  void keep(const item &i RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept { held_ = i; }
  [[nodiscard]] bool holds() const noexcept { return held_.has_value(); }

private:
  reloco::optional<const item &> held_;
};
class item {
public:
  void lend(keeper &k) const noexcept RELOCO_LIFETIME_CAPTURE_BY(k) { k.keep(*this); }
  void lend_twice(keeper &k) const noexcept RELOCO_LIFETIME_CAPTURE_BY(k) { lend(k); }
};
} // namespace a2_lend
void good_object_lent_onward_through_a_call() {
  const a2_lend::item i;
  a2_lend::keeper k;
  i.lend_twice(k);
  sink(k.holds() ? 1 : 0);
}

// case: good copies_into_plain_elements_are_not_kept run
// An element type that carries no borrow (`char`, a length) keeps nothing of what it was computed from: Rust's
// `fn push(&mut self, v: T)` ties no lifetime for such a `T`.
namespace a2_plain {
class RELOCO_OWNER text_log {
public:
  void add(std::string_view v) noexcept {
    (void)lengths_.try_push_back(v.size());
    for (const char c : v)
      (void)chars_.try_push_back(c);
  }
  [[nodiscard]] std::size_t size() const noexcept { return lengths_.size() + chars_.size(); }

private:
  reloco::vector<std::size_t> lengths_;
  reloco::vector<char> chars_;
};
} // namespace a2_plain
void good_copies_into_plain_elements_are_not_kept() {
  a2_plain::text_log log;
  {
    const std::string text(40, 'x');
    log.add(text);
  }
  sink(static_cast<long>(log.size()));
}

// case: bad map_lookup_result_needs_the_mark
// A member handing out a map's lookup (`m_.try_at(k)`) returns a reference into the object, as Rust's
// `fn get(&mut self, k: K) -> Option<&mut V> { self.m.get_mut(&k) }` ties the result to `self`. The map finds the
// entry through an iterator into its storage (`*it`), and narrows a reference local to the value (`p.second`).
namespace a2_lookup {
class RELOCO_OWNER table {
public:
  table() noexcept { (void)m_.try_insert(1, 2); }
  reloco::result<int &> get(int k) noexcept { return m_.try_at(k); } // expect: reloco-annotation

private:
  reloco::flat_map<int, int> m_;
};
} // namespace a2_lookup
void bad_map_lookup_result_needs_the_mark() {
  a2_lookup::table t;
  if (auto v = t.get(1))
    sink(*v);
}

// case: bad stored_through_a_shared_holders_cell
// `fn name<'a>(h: &Holder<'a>, t: &'a str) { h.text.set(t) }`: a `Cell` stores through `&Holder`, so the holder
// keeps the text; a string that dies first leaves it dangling (E0597).
namespace a2_cell {
struct holder {
  reloco::cell<reloco::string_view> text_{};
};
inline void name(const holder &h, reloco::string_view t RELOCO_LIFETIME_CAPTURE_BY(h)) noexcept { h.text_.set(t); }
} // namespace a2_cell
void bad_stored_through_a_shared_holders_cell() {
  const a2_cell::holder h;
  {
    const std::string s = "abc";
    a2_cell::name(h, s); // expect: reloco-borrow
  }
  sink(static_cast<int>(h.text_.get().size()));
}

// case: bad store_through_a_shared_holder_unmarked
// The same store, unmarked: callers cannot see that the holder keeps the text.
namespace a2_cell {
inline void rename(const holder &h, reloco::string_view t) noexcept { h.text_.set(t); } // expect: reloco-annotation
} // namespace a2_cell
void bad_store_through_a_shared_holder_unmarked() {
  const a2_cell::holder h;
  a2_cell::rename(h, "abc");
  sink(static_cast<int>(h.text_.get().size()));
}

// case: good handler_kept_by_a_shared_self_through_a_helper run
// `fn show(&self, app: &App, done: F) where F: 'self { app.open(self, done) }` with `open(d: &'d Dialog, done: F)`
// keeping `done` in `d`'s cell: the dialog keeps the handler, so show's mark on it is true.
namespace a2_dialog {
struct dialog {
  reloco::cell<reloco::string_view> title_{};
};
struct app {
  void open(const dialog &d, reloco::string_view title RELOCO_LIFETIME_CAPTURE_BY(d)) const noexcept {
    d.title_.set(title);
  }
};
struct message_box : dialog {
  void show(const app &a, reloco::string_view title RELOCO_LIFETIME_CAPTURE_BY_THIS) const noexcept {
    a.open(*this, title);
  }
};
} // namespace a2_dialog
void good_handler_kept_by_a_shared_self_through_a_helper() {
  const a2_dialog::app a;
  const a2_dialog::message_box box;
  box.show(a, "hello");
  sink(static_cast<int>(box.title_.get().size()));
}

// case: bad coroutine_member_stores_argument_unmarked
// An async method keeps its argument in the object past the task: its signature says so, as an `async fn` on a
// `Holder<'a>` takes `s: &'a str`. What the task itself borrows the coroutine type says (coro_lifetimebound).
namespace a2_coro {
struct holder {
  reloco::optional<const std::string &> name;
  reloco::local_task<void> attach(const std::string &s) noexcept { // expect: reloco-annotation
    name = s;
    co_return;
  }
};
} // namespace a2_coro

// case: bad pmr_container_outlives_its_resource
// A pmr container borrows the memory resource its allocator names (std.rfacts: `alloc = A`): returning it outlives
// the local resource.
std::pmr::vector<int> bad_pmr_container_outlives_its_resource() {
  std::pmr::monotonic_buffer_resource r;
  std::pmr::vector<int> v(&r); // expect: reloco-borrow
  v.push_back(1);
  return v;
}

// case: good pmr_container_used_with_its_resource
void good_pmr_container_used_with_its_resource() {
  std::pmr::monotonic_buffer_resource r;
  std::pmr::vector<int> v(&r);
  v.push_back(1);
  sink(static_cast<long>(v.size()));
}

// Stored through a range-for element or a local reference into a member (`for (auto &e : eps_) e.fn = f`): the
// element is a place of the member, as Rust's `for e in &mut self.eps { e.fn = Some(f) }` needs `f` to outlive the
// object's lifetime parameter.
namespace a2_table {
struct item {
  long v = 0;
};
struct entry {
  int key = 0;
  reloco::optional<const item &> at{};
};
class RELOCO_POINTER table {
public:
  bool bind(int k, const item &x RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    for (auto &e : es_)
      if (!e.at) {
        e = entry{k, x};
        return true;
      }
    return false;
  }
  void bind_field(const item &x RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    for (auto &e : es_) {
      e.at = x;
      return;
    }
  }
  void bind_first(const item &x RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    entry &e = es_[0];
    e.at = x;
  }
  void bind_at_begin(const item &x RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    auto it = es_.begin();
    it->at = x;
  }
  [[nodiscard]] long sum() const noexcept {
    long s = 0;
    for (const auto &e : es_)
      if (e.at)
        s += e.at->v;
    return s;
  }

private:
  reloco::array<entry, 2> es_{};
};
} // namespace a2_table

// case: good bind_through_range_for_element run
void good_bind_through_range_for_element() {
  const a2_table::item a{1}, b{2};
  a2_table::table t;
  (void)t.bind(1, a);
  t.bind_field(b);
  t.bind_first(a);
  t.bind_at_begin(b);
  sink(t.sum());
}

// case: bad bind_through_range_for_element_unmarked
namespace a2_table_unmarked {
class RELOCO_POINTER table {
public:
  void bind(const a2_table::item &x) noexcept { // expect: reloco-annotation
    for (auto &e : es_) {
      e.at = x;
      return;
    }
  }
  void bind_first(const a2_table::item &x) noexcept { // expect: reloco-annotation
    a2_table::entry &e = es_[0];
    e.at = x;
  }
  void bind_at_begin(const a2_table::item &x) noexcept { // expect: reloco-annotation
    auto it = es_.begin();
    it->at = x;
  }

private:
  reloco::array<a2_table::entry, 2> es_{};
};
} // namespace a2_table_unmarked

// case: bad bind_through_range_for_element_outlives
void bad_bind_through_range_for_element_outlives() {
  a2_table::table t;
  {
    const a2_table::item a{1};
    t.bind_field(a); // expect: reloco-borrow
  }
  sink(t.sum());
}
