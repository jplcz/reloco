// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

// checks: reloco-borrow-check
#include <reloco/lifetime.hpp>
#include <reloco/value_ptr.hpp>

#include <string>
#include <string_view>
#include <vector>
#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <span>

struct buf {
  int a = 0;
  int b = 0;
  int v[4] = {};
  int &first() & noexcept RELOCO_LIFETIMEBOUND { return v[0]; }
  const int &cfirst() const & noexcept RELOCO_LIFETIMEBOUND { return v[0]; }
  void push(int x) & noexcept { a = x; }
  int size() const noexcept { return a; }
};
void take(buf &) noexcept;
void take_const(const buf &) noexcept;

int shared_then_mutate() noexcept {
  buf x;
  const int &r = x.cfirst();
  x.push(1);  // expect: reloco-borrow-check
  return r;
}
int shared_then_read_ok() noexcept {
  buf x;
  const int &r = x.cfirst();
  int s = x.size();
  take_const(x);
  return r + s;
}
int nll_borrow_ended_ok() noexcept {
  buf x;
  const int &r = x.cfirst();
  int copy = r;
  x.push(copy);  // r is no longer used: fine
  return copy;
}
int mutable_then_read() noexcept {
  buf x;
  int &m = x.first();
  int s = x.size();  // expect: reloco-borrow-check
  m = s;
  return m;
}
int two_mutable() noexcept {
  int x = 1;
  int &m = x;
  int &n = x;  // expect: reloco-borrow-check
  m = 2;
  return n;
}
int shared_then_mut_borrow() noexcept {
  buf x;
  const int &r = x.cfirst();
  take(x);  // expect: reloco-borrow-check
  return r;
}
int disjoint_fields_ok() noexcept {
  buf x;
  int &ra = x.a;
  int &rb = x.b;
  ra = 1;
  rb = 2;
  return ra + rb;
}
int same_field() noexcept {
  buf x;
  int &ra = x.a;
  x.a = 3;  // expect: reloco-borrow-check
  return ra;
}
int loop_extends_borrow() noexcept {
  buf x;
  const int &r = x.cfirst();
  int s = 0;
  for (int i = 0; i < 3; ++i) {
    s += r;
    x.push(i);  // expect: reloco-borrow-check
  }
  return s;
}
void range_for_invalidation() noexcept {
  buf x;
  buf *unused = nullptr;
  (void)unused;
  for (int &e : x.v) {
    e = 1;
    x.push(e);  // expect: reloco-borrow-check
  }
}
void range_for_const_ok() noexcept {
  buf x;
  for (int e : x.v)
    take_const(x);
}

// --- borrows of members through `this` --------------------------------------
struct holder {
  int a_ = 0;
  int b_ = 0;
  int v_[4] = {};
  int &first() & noexcept RELOCO_LIFETIMEBOUND { return v_[0]; }
  void push(int x) & noexcept { a_ = x; }
  int get() const & noexcept { return a_; }

  int member_shared_then_mutate() & noexcept {
    const int &r = a_;
    a_ = 5;  // expect: reloco-borrow-check
    return r;
  }
  int member_shared_then_method() & noexcept {
    const int &r = a_;
    push(1);  // expect: reloco-borrow-check
    return r;
  }
  int member_via_arrow() & noexcept {
    const int &r = this->a_;
    this->a_ = 2;  // expect: reloco-borrow-check
    return r;
  }
  int member_method_result() & noexcept {
    int &f = first();
    push(3);  // expect: reloco-borrow-check
    return f;
  }
  int member_nll_ok() & noexcept {
    const int &r = a_;
    int copy = r;
    a_ = copy + 1;  // r is dead: fine
    return copy;
  }
  int member_disjoint_ok() & noexcept {
    int &ra = a_;
    b_ = 1;
    return ra;
  }
  int member_read_ok() & noexcept {
    const int &r = a_;
    return r + get() + b_;
  }
  holder *self_view_ok() & noexcept {
    holder *self = this;
    a_ = 1;
    return self;
  }
};

// --- exemptions -----------------------------------------------------------
RELOCO_BORROW_EXEMPT void swap_like(buf &a, buf &b) noexcept {
  int &ra = a.a;
  int &rb = b.a;
  int t = ra;
  ra = rb;
  rb = t;
  a.push(1);
  (void)rb;
}
int exempt_by_unsafe_code() noexcept {
  buf x;
  const int &r = x.cfirst();
  RELOCO_BEGIN_UNSAFE_CODE
  x.push(1);
  RELOCO_END_UNSAFE_CODE
  return r;
}
int exempt_by_unsafe_buffer_block() noexcept {
  buf x;
  const int &r = x.cfirst();
  RELOCO_BEGIN_UNSAFE_BUFFER_USAGE
  x.push(1);
  RELOCO_END_UNSAFE_BUFFER_USAGE
  return r;
}
int exempt_by_nolint() noexcept {
  buf x;
  const int &r = x.cfirst();
  x.push(1);  // NOLINT(reloco-borrow-check): r is re-read only after the push in this fixture
  return r;
}
RELOCO_UNSAFE_BUFFER_USAGE int unsafe_tier() noexcept {
  buf x;
  const int &r = x.cfirst();
  x.push(1);
  return r;
}

// --- value copies are not borrows ------------------------------------------
struct node_holder {
  int *head = nullptr;
  void swap_head() & noexcept {
    int *old = head; // copies the pointer value, it does not borrow 'head'
    head = nullptr;
    (void)old;
  }
};

// --- a bare pointer from an unannotated method is a link, not a borrow -------
struct link_list {
  int *items_[4]{};
  int *pop_front() & noexcept { return items_[0]; }
  int *front_ref() & noexcept RELOCO_LIFETIMEBOUND { return items_[0]; }
};
void pop_then_mutate(link_list &l) noexcept {
  int *n = l.pop_front();
  l.pop_front(); // fine: 'n' points at a node the list only links to
  (void)n;
}
void lifetimebound_still_borrows(link_list &l) noexcept {
  int *n = l.front_ref();
  l.pop_front(); // expect: reloco-borrow-check
  (void)n;
}

// --- a write that is followed by leaving the borrow's scope is fine -----------
int mutate_then_return(buf &x) noexcept {
  const int &r = x.cfirst();
  if (r > 3) {
    x.push(0);
    return 0;
  }
  return r;
}
int mutate_then_continue(buf &x, int n) noexcept {
  int s = 0;
  for (int i = 0; i < n; ++i) {
    const int &r = x.cfirst(); // declared in the iteration: dies at `continue`
    if (r > 3) {
      x.push(0);
      continue;
    }
    s += r;
  }
  return s;
}
int mutate_then_continue_outer_borrow(buf &x, int n) noexcept {
  const int &r = x.cfirst(); // outlives the iterations
  int s = 0;
  for (int i = 0; i < n; ++i) {
    if (i > 3) {
      x.push(0); // expect: reloco-borrow-check
      continue;
    }
    s += r;
  }
  return s;
}
int mutate_then_bookkeeping_then_return(buf &x) noexcept {
  const int &r = x.cfirst();
  if (r > 3) {
    x.push(0);
    take_const(x); // does not read 'r'
    return 0;
  }
  return r;
}
int mutate_then_read_then_return(buf &x) noexcept {
  const int &r = x.cfirst();
  if (r > 3) {
    x.push(0); // expect: reloco-borrow-check
    take_const(x);
    return r;
  }
  return 0;
}

// --- a view built from a pointer value points at the pointee, not at the pointer's storage ----
struct RELOCO_POINTER cview {
  const char *p;
  explicit cview(const char *s RELOCO_LIFETIMEBOUND) noexcept : p(s) {}
  int len() const noexcept { return p != nullptr; }
};
struct argv_holder {
  const char *argv_[2] = {};
  void reset() & noexcept { argv_[0] = nullptr; }
  int run() & noexcept {
    const cview name(argv_[0]); // views the characters, not the argv_ slot
    reset();
    return name.len();
  }
};

// --- `p->m()` through a smart pointer borrows the pointee once: rebinding the pointer is not a mutation of it ----
struct tree_node;
struct RELOCO_POINTER node_handle {
  tree_node *n = nullptr;
  tree_node *operator->() const noexcept RELOCO_LIFETIMEBOUND { return n; } // as reloco::value_ptr
};
struct tree_node {
  node_handle first_child;
  int value = 0;
  node_handle child() const noexcept { return first_child; }
};
int depth(node_handle p) noexcept {
  int steps = 0;
  while (p.n != nullptr) {
    const node_handle c = p->child();
    p = c; // the node c was read from is untouched
    ++steps;
  }
  return steps;
}

// --- a method returning a stored reloco::value_ptr hands out a link, as one returning `T *` does ----
struct linked_view;
struct linked_group {
  int children = 0;
  void adopt(linked_view &) & noexcept { ++children; }
};
struct linked_view {
  reloco::value_ptr<linked_group> owner_{};
  int slot = 0;
  reloco::value_ptr<linked_group> owner() const noexcept { return owner_; }
  void attach_sibling(linked_view &sibling) & noexcept {
    if (const reloco::value_ptr<linked_group> o = owner()) {
      slot = 1; // this object is not what o points at
      o->adopt(sibling);
    }
  }
};

// --- a borrow captured by a member function must not outlive what it borrows ----
struct meter {
  int level = 0;
};
struct RELOCO_POINTER watcher {
  meter *m_ = nullptr;
  void watch(meter &m RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept { m_ = &m; }
  void watch_ptr(meter *m RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept { m_ = m; }
  int read() const noexcept { return m_ ? m_->level : 0; }
};
struct RELOCO_POINTER unlinking_watcher { // its destructor reaches the meter
  meter *m_ = nullptr;
  void watch(meter &m RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept { m_ = &m; }
  ~unlinking_watcher() {
    if (m_)
      m_->level = 0;
  }
};
void meter_declared_after_holder() noexcept {
  unlinking_watcher w;
  meter m;
  w.watch(m);  // expect: reloco-borrow-check
}
void meter_declared_before_holder() noexcept {
  meter m;
  unlinking_watcher w;
  w.watch(m);
}
void meter_in_inner_scope_destructor() noexcept {
  unlinking_watcher w;
  {
    meter m;
    w.watch(m);  // expect: reloco-borrow-check
  }
}
int meter_in_inner_scope_used_later() noexcept {
  watcher w;
  {
    meter m;
    w.watch_ptr(&m);
  }
  return w.read();  // expect: reloco-borrow-check
}
int meter_in_inner_scope_not_used_later() noexcept {
  watcher w;
  int v = 0;
  {
    meter m;
    w.watch(m);
    v = w.read();
  }
  return v;
}
int meter_per_iteration(int n) noexcept {
  watcher w;
  int sum = 0;
  for (int i = 0; i < n; ++i) {
    sum += w.read();  // expect: reloco-borrow-check
    meter m;
    w.watch(m);
  }
  return sum;
}

// --- a string view over `char` reads its characters: its data() gives `const char *` whatever it is templated on ----
template <typename CharT> struct RELOCO_POINTER basic_text_view {
  const CharT *p = nullptr;
  unsigned long n = 0;
  const CharT *data() const noexcept { return p; }
  unsigned long size() const noexcept { return n; }
};
struct text_field {
  char buf_[8] = {};
  unsigned long scroll_ = 0;
  basic_text_view<char> text() const noexcept RELOCO_LIFETIMEBOUND { return {&buf_[0], 8}; }
  unsigned long selection() const noexcept { return scroll_; }
  unsigned long draw() noexcept {
    const basic_text_view<char> shown = text();
    const unsigned long from = selection(); // reading this while shown reads it too
    return shown.size() + from + scroll_;
  }
  void clear() noexcept { scroll_ = 0; }
  unsigned long draw_then_clear() noexcept {
    const basic_text_view<char> shown = text();
    clear(); // expect: reloco-borrow-check
    return shown.size();
  }
};

// --- lifetime elision: an unannotated free function with one reference parameter returns a borrow of it ------------
template <typename T> T &same(T &v) noexcept { return v; }
int *first_of(buf &b) noexcept { return &b.a; }
int &pick(buf &x, buf &y, bool which) noexcept { return which ? x.a : y.a; }
int &stored(const buf &) noexcept;
const int &annotated(const buf &b RELOCO_LIFETIMEBOUND, int &other) noexcept;
void reset_buf(buf &b) noexcept;

int elided_reference() noexcept {
  buf b;
  int &r = same(b).a;
  reset_buf(b); // expect: reloco-borrow-check
  return r;
}
int elided_pointer() noexcept {
  buf b;
  int *p = first_of(b);
  reset_buf(b); // expect: reloco-borrow-check
  return *p;
}
int elision_needs_a_single_reference() noexcept {
  buf x;
  buf y;
  int &r = pick(x, y, true); // two reference parameters: no elided borrow (annotate to get one)
  reset_buf(x);
  return r;
}
int annotation_replaces_elision() noexcept {
  buf b;
  int n = 0;
  const int &r = annotated(b, n);
  n = 1; // `n` is not lifetimebound
  return r;
}
int elided_from_a_const_parameter() noexcept {
  buf b;
  int &r = stored(b); // elided: borrows b (as Rust would, even though the result is not const)
  reset_buf(b);       // expect: reloco-borrow-check
  return r;
}

// --- borrows of temporaries: a reference, pointer or view into a temporary dangles after its statement ---------------
struct cell {
  int v = 0;
  const int &get() const & RELOCO_LIFETIMEBOUND { return v; }
};
const int *value_of(const cell &c) noexcept { return &c.v; }  // elision: borrows c
template <typename T> const T &same_c(const T &x) noexcept { return x; }
struct crate {
  std::vector<int> items{1, 2};
  const std::vector<int> &get() const RELOCO_LIFETIMEBOUND { return items; }
};
crate make_crate() { return {}; }
std::vector<int> make_vec() { return {1, 2}; }
int consume(const int *) noexcept;

int temp_elided() noexcept {
  const int *p = value_of(cell{});
  return *p; // expect: reloco-borrow-check
}
int temp_through_same() noexcept {
  const cell &r = same_c(cell{});
  return r.v; // expect: reloco-borrow-check
}
int temp_c_str() {
  const char *s = std::string(40, 'x').c_str();
  return s[0]; // expect: reloco-borrow-check
}
int temp_member_call() noexcept {
  const int &r = cell{}.get();
  return r; // expect: reloco-borrow-check
}
int temp_view() {
  std::string_view sv = std::string(40, 'x');
  return sv[0]; // expect: reloco-borrow-check
}
int temp_range_for() {
  int t = 0;
  for (int v : make_crate().get()) // expect: reloco-borrow-check
    t += v;
  return t;
}
int temp_extended() noexcept {
  const cell &r = cell{};   // bound directly: lifetime-extended to r
  const int &m = cell{}.v;  // a member of a directly bound temporary: extended too
  return r.v + m;
}
int temp_same_statement() noexcept { return consume(value_of(cell{})); }
// A static member called through the object (`small.size()` on an array) does not touch the object.
struct fixed_buf {
  int data[4] = {};
  static constexpr int size() noexcept { return 4; }
};
int static_call_under_borrow() {
  fixed_buf b;
  int *p = b.data;
  const int n = b.size();
  return *p + n;
}

// A view converted from a temporary view copies it: it borrows what that view borrows.
int temp_view_converted(std::vector<int> &v) {
  const std::span<const int> w = std::span<int>(v).first(1);  // views v, not the temporary span
  return w[0];
}
int temp_view_converted_from_temporary_data() {
  const std::span<const int> w = std::span<int>(make_vec().data(), 1);
  return w[0]; // expect: reloco-borrow-check
}
int temp_range_over_value() {
  int t = 0;
  for (int v : make_vec()) // the range itself is extended
    t += v;
  return t;
}

// --- through a pointer local: `*p` and `p->field` reach the pointee -------------------------------------------------
int via_pointer_deref() noexcept {
  buf b;
  buf *p = &b;
  int &r = (*p).a;
  (*p).a = 2; // expect: reloco-borrow-check
  return r;
}
int via_pointer_arrow() noexcept {
  buf b;
  buf *p = &b;
  int &r = p->a;
  p->a = 2; // expect: reloco-borrow-check
  return r;
}
int via_pointer_disjoint() noexcept {
  buf b;
  buf *p = &b;
  int &r = p->a;
  p->b = 2; // a different field
  return r;
}

// --- lambdas: a call performs what the body does to by-reference captures; a stored lambda borrows them -------------
void use_int(int) noexcept;
void lambda_call_mutates() {
  std::vector<int> v(1, 7);
  auto grow = [&]() { v.push_back(1); };
  int &r = v[0];
  grow(); // expect: reloco-borrow-check
  use_int(r);
}
void lambda_uses_live_borrow() {
  std::vector<int> v(1, 7);
  int &r = v[0];
  auto read = [&]() { use_int(r); };
  v.push_back(2); // expect: reloco-borrow-check
  read();
}
void lambda_read_between_calls() {
  std::vector<int> v;
  auto add = [&](int x) { v.push_back(x); };
  add(1);
  use_int(static_cast<int>(v.size())); // fine: Rust would reject it, but no call is running
  add(2);
}
void lambda_by_copy() {
  std::vector<int> v(1, 7);
  auto grow = [v]() mutable { v.push_back(1); };
  int &r = v[0];
  grow(); // grows its own copy
  use_int(r);
}
void stored_lambda_outlives_capture() {
  std::function<int()> f;
  {
    int n = 1;
    f = [&n]() { return n; };
  }
  use_int(f()); // expect: reloco-borrow-check
}

// --- templates are analysed per instantiation -------------------------------------------------------------------------
template <typename T> int template_ref_then_push(T fill) {
  std::vector<T> v(1, fill);
  T &r = v[0];
  v.push_back(fill); // expect: reloco-borrow-check
  return static_cast<int>(r);
}
int instantiate_templates() { return template_ref_then_push(1) + template_ref_then_push(2L); }

// A pointer read out of an atomic is the stored value, not a pointer into the atomic.
int *atomic_pointer_value(std::atomic<int *> &a, int *v) {
  int *cur = a.load();
  while (cur < v)
    if (a.compare_exchange_weak(cur, v))
      break;
  return cur;
}

// A raw pointer parameter is a link: the result of `leftmost` does not borrow `root_`.
struct tnode {
  tnode *left = nullptr;
};
tnode *leftmost(tnode *n) noexcept {
  while (n && n->left)
    n = n->left;
  return n;
}
struct tree {
  tnode *root_ = nullptr;
  void unlink(tnode &) noexcept;
  tnode *pop() noexcept {
    tnode *node = leftmost(root_);
    unlink(*node);
    return node;
  }
};

// Through an overloaded operator->, different fields are different places; resetting the owner is not.
struct guarded {
  int guard = 0;
  int count = 0;
};
void use_ref(int &) noexcept;
struct shared_owner {
  std::unique_ptr<guarded> shared_;
  void distinct_fields() {
    int &g = shared_->guard;
    ++shared_->count;
    use_ref(g);
  }
  void reset_owner() {
    int &g = shared_->guard;
    shared_.reset(); // expect: reloco-borrow-check
    use_ref(g);
  }
};

// An iterator designates an element it does not own: moving the iterator on leaves the element alone.
struct int_iter {
  using iterator_category = std::forward_iterator_tag;
  int *p;
  int &operator*() const noexcept { return *p; }
};
int iterator_moves_on(int_iter it, int *other) {
  int &x = *it;
  it = int_iter{other};
  return x;
}

// --- wrappers of borrows: optional<reference_wrapper<T>>, a struct field holding a view ---------------------------------
struct owning_table {
  std::vector<int> items{1, 2, 3};
  std::optional<std::reference_wrapper<int>> find(int i) & RELOCO_LIFETIMEBOUND {
    return std::ref(items[static_cast<std::size_t>(i)]);
  }
  void grow() { items.push_back(4); }
};
int wrapper_lookup_then_grow(owning_table &t) {
  auto got = t.find(1);
  int &r = got->get();
  t.grow();  // expect: reloco-borrow-check
  return r;
}
int wrapper_rebound(owning_table &t) {
  auto got = t.find(1);
  int a = got->get();
  t.grow();  // fine: the old value of 'got' is replaced below, never read again
  got = t.find(2);
  return a + got->get();
}
struct link_node {
  int v = 0;
};
struct link_index {
  link_node *nodes[4] = {};
  // Not RELOCO_LIFETIMEBOUND: hands out a node the index links to, not the index's own storage.
  std::optional<std::reference_wrapper<link_node>> find(int i) { return std::ref(*nodes[i & 3]); }
  void clear() { nodes[0] = nullptr; }
};
int wrapper_link_lookup(link_index &ix) {
  auto got = ix.find(1);
  ix.clear();  // fine: the node is not storage of the index
  return got->get().v;
}
struct view_holder {
  std::string_view v_;
  std::optional<std::string_view> take() {
    std::optional<std::string_view> r(v_);  // copies the view: borrows what v_ views, not v_
    v_ = {};
    return r;
  }
};
struct span_box {
  int *p = nullptr;
  int n = 0;
};
int field_outlives_local() {
  span_box b;
  {
    int x = 1;
    b.p = &x;
  }
  b.n = 2;      // fine: does not reach the stored field
  return *b.p;  // expect: reloco-borrow-check
}

// --- RELOCO_INTERIOR_MUTABLE: calls through any reference are uses, not changes ------------------------------------------
struct RELOCO_INTERIOR_MUTABLE event_loop {
  int ticks = 0;
  void poll() noexcept { ++ticks; }
};
struct plain_loop {
  int ticks = 0;
  void poll() noexcept { ++ticks; }
};
template <typename Loop> struct RELOCO_POINTER loop_op {
  explicit loop_op(Loop &l RELOCO_LIFETIMEBOUND) noexcept : loop_(&l) {}
  int ticks() const noexcept { return loop_->ticks; }
  Loop *loop_;
};
int ops_coexist_with_poll() {
  event_loop l;
  loop_op<event_loop> a(l);
  loop_op<event_loop> b(l);
  l.poll();  // fine: the loop changes through any reference by design
  return a.ticks() + b.ticks();
}
int loop_replaced_under_op() {
  event_loop l;
  loop_op<event_loop> a(l);
  l = event_loop{};  // expect: reloco-borrow-check
  return a.ticks();
}
int plain_loop_polled_under_op() {
  plain_loop l;
  loop_op<plain_loop> a(l);
  l.poll();  // expect: reloco-borrow-check
  return a.ticks();
}

// RELOCO_EXCLUSIVE: a `&mut self` member of an interior-mutable type is still a change.
template <typename T> class RELOCO_INTERIOR_MUTABLE lazy_slot {
public:
  T &get_or_init() & noexcept RELOCO_LIFETIMEBOUND { return v_; }
  RELOCO_EXCLUSIVE T take() noexcept { return v_; }
  T into_inner() && noexcept { return v_; }

private:
  T v_{};
};
int slot_reads_coexist() noexcept {
  lazy_slot<int> s;
  int &a = s.get_or_init();
  int &b = s.get_or_init();  // fine: get_or_init takes `&self`
  return a + b;
}
int slot_taken_under_borrow() noexcept {
  lazy_slot<int> s;
  int &a = s.get_or_init();
  const int t = s.take();  // expect: reloco-borrow-check
  return a + t;
}
int slot_consumed_under_borrow() noexcept {
  lazy_slot<int> s;
  int &a = s.get_or_init();
  const int t = std::move(s).into_inner();  // expect: reloco-borrow-check
  return a + t;
}

// Moving out of an object a pointer still points into.
int moved_under_borrow() {
  std::vector<int> v{1, 2, 3};
  const int *p = v.data();
  std::vector<int> moved(std::move(v));  // expect: reloco-borrow-check
  return *p + static_cast<int>(moved.size());
}
int moved_by_assignment_under_borrow() {
  std::vector<int> v{1, 2, 3};
  const int *p = v.data();
  std::vector<int> moved = std::move(v);  // expect: reloco-borrow-check
  return *p + static_cast<int>(moved.size());
}
int rvalue_ref_is_a_mutable_borrow() {
  std::vector<int> v{1, 2, 3};
  const int *p = v.data();
  std::vector<int> &&r = std::move(v);  // expect: reloco-borrow-check
  return *p + static_cast<int>(r.size());
}

// Comparing with a position of the container touches nothing.
int reverse_walk(std::vector<int> &v) {
  int t = 0;
  for (auto it = v.rbegin(); it != v.rend(); ++it)
    *it += 1;
  for (auto it = v.begin(); it != v.end(); ++it)
    t += *it;
  return t;
}
// Handing the borrowing position to the owner's call ends the borrow there.
struct pos_list {
  std::vector<int> items;
  std::vector<int>::iterator begin() & RELOCO_LIFETIMEBOUND { return items.begin(); }
  std::vector<int>::iterator end() & RELOCO_LIFETIMEBOUND { return items.end(); }
  std::vector<int>::iterator erase(std::vector<int>::iterator it) & RELOCO_LIFETIMEBOUND { return items.erase(it); }
  void push_back(int v) & { items.push_back(v); }
};
int erase_at_position(pos_list &l) {
  auto it = l.begin();
  auto next = l.erase(it);
  return next == l.end() ? 0 : *next;
}
int push_element_under_iterator(pos_list &l) {
  auto it = l.begin();
  l.push_back(*it);  // expect: reloco-borrow-check
  return *it;
}
int erase_then_use_old_position(pos_list &l) {
  auto it = l.begin();
  auto next = l.erase(it);  // expect: reloco-borrow-check
  return *it + *next;
}
// A non-const accessor with a const twin reads; it is no change under a shared borrow.
int read_through_non_const_accessor(std::vector<int> &v) {
  const int *p = &v.front();
  const int n = v[1];
  return *p + n;
}
int grow_under_shared_borrow(std::vector<int> &v) {
  const int *p = &v.front();
  v.push_back(1);  // expect: reloco-borrow-check
  return *p;
}
// Through an accessor with a const twin, what is done with the result counts: moving out of `*owner`, or growing
// `owner->`, changes what the borrow points into.
int move_out_through_deref(std::optional<std::string> &s) {
  const char *p = s->data();
  std::string moved(std::move(*s));  // expect: reloco-borrow-check
  return p[0] + static_cast<int>(moved.size());
}
int grow_through_arrow(std::optional<std::vector<int>> &v) {
  const int *p = v->data();
  v->push_back(1);  // expect: reloco-borrow-check
  return *p;
}
// A const reference to an owner (a string, a vector) is a shared borrow: reading the owner elsewhere is fine.
int const_ref_to_owner_is_shared(std::vector<int> &v) {
  const std::vector<int> &r = v;
  const int n = static_cast<int>(v.size());
  return n + r[0];
}

// RELOCO_KEPT: a container keeps the allocator handle it was built with, so it borrows the allocator to its scope's end.
class RELOCO_POINTER RELOCO_KEPT pool_ref {
public:
  pool_ref() noexcept = default;
  explicit pool_ref(int &pool RELOCO_LIFETIMEBOUND) noexcept : pool_(&pool) {}
  int *pool_ = nullptr;
};
struct RELOCO_INTERIOR_MUTABLE pool {
  int state = 0;
  pool_ref ref() & noexcept RELOCO_LIFETIMEBOUND { return pool_ref(state); }
  RELOCO_EXCLUSIVE void release() noexcept { state = 0; }
};
struct pooled_vec {
  explicit pooled_vec(pool_ref r) noexcept : alloc(r) {}
  ~pooled_vec() { *alloc.pool_ += 1; }
  pool_ref alloc;
};
bool same_pool(pool_ref, pool_ref) noexcept;
int pool_released_under_container() {
  pool p;
  pooled_vec v(p.ref());
  p.release();  // expect: reloco-borrow-check
  return 0;
}
int pool_shared_by_handles() {
  pool p;
  pooled_vec v(p.ref());
  pooled_vec w(p.ref());                     // fine: handing out handles is `&self`
  const bool same = same_pool(v.alloc, p.ref());  // fine: a bool keeps no handle
  return same ? 1 : 0;
}
int pool_outlived_by_container() {
  std::optional<pooled_vec> keep;
  {
    pool p;
    keep.emplace(p.ref());  // expect: reloco-borrow-check
  }
  return keep ? 1 : 0;
}

// A node owned by a local smart pointer, linked into a list that outlives the owner's release.
struct linked_node {
  int v = 0;
};
struct node_chain {
  void push(linked_node &n RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept { head = &n; }
  int first() const noexcept { return head->v; }
  linked_node *head = nullptr;
};
int owned_node_freed_while_linked() {
  node_chain chain;
  auto n = std::make_unique<linked_node>();
  chain.push(*n);
  n.reset();
  return chain.first();  // expect: reloco-borrow-check
}
int owned_node_kept_while_linked() {
  node_chain chain;
  auto n = std::make_unique<linked_node>();
  chain.push(*n);
  return chain.first();
}
