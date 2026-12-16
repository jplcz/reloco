// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

// checks: reloco-lifetime-annotations
#include <reloco/lifetime.hpp>

struct buf {
  int v;
  int &get() & noexcept RELOCO_LIFETIMEBOUND { return v; }  // expect: reloco-lifetime-annotations
  int &get_ok() & noexcept RELOCO_LIFETIMEBOUND { return v; }
  buf &self() & noexcept { return *this; }
  int value() const noexcept { return v; }
};
struct RELOCO_POINTER view {
  view(int &r) noexcept : p(&r) {}  // expect: reloco-lifetime-annotations
  view(RELOCO_LIFETIMEBOUND int &r, int) noexcept : p(&r) {}
  int *p;
  int &deref() const noexcept { return *p; }  // handles hand out their pointee
};

struct fixit_shapes {
  int v = 0;
  int &a() & noexcept RELOCO_LIFETIMEBOUND { return v; }                       // expect: reloco-lifetime-annotations
  const int &b() const & noexcept(true) RELOCO_LIFETIMEBOUND { return v; }     // expect: reloco-lifetime-annotations
  int &c() & RELOCO_LIFETIMEBOUND { return v; }                                // expect: reloco-lifetime-annotations
  auto d() & noexcept -> int & { return v; }              // expect: reloco-lifetime-annotations
};

// A handle constructor only borrows a parameter that reaches an aliasing member.
struct cfg_t {
  int x = 0;
};
struct RELOCO_POINTER copies_cfg {
  explicit copies_cfg(const cfg_t &c) noexcept : cfg_(c) {} // copied into a value member: nothing is borrowed
  explicit copies_cfg(const cfg_t &c, int) noexcept { cfg_ = c; }
  cfg_t cfg_;
  const int *q = nullptr;
};
struct RELOCO_POINTER assigns_in_body {
  explicit assigns_in_body(int &r) noexcept { p = &r; } // expect: reloco-lifetime-annotations
  int *p = nullptr;
};
struct RELOCO_POINTER delegates {
  delegates(RELOCO_LIFETIMEBOUND int &r, int) noexcept : p(&r) {}
  explicit delegates(int &r) noexcept : delegates(r, 0) {} // expect: reloco-lifetime-annotations
  int *p = nullptr;
};

// RELOCO_COPIES states that the parameter is only read; a scalar read from the pointee is a copy anyway.
struct RELOCO_POINTER declared_copy {
  declared_copy(const cfg_t &c RELOCO_COPIES) noexcept;
  declared_copy(int &r RELOCO_COPIES, int) noexcept;
  declared_copy(int &r) noexcept; // expect: reloco-lifetime-annotations
};
struct RELOCO_POINTER scalar_from_pointee {
  scalar_from_pointee(int &r, const cfg_t &c) noexcept : p(&r), n(c.x) {} // expect: reloco-lifetime-annotations
  int *p = nullptr;
  int n = 0;
};

// --- a handle's member function that stores a parameter must say so, as a constructor must ----
struct gauge {
  int level = 0;
};
struct RELOCO_POINTER dial {
  gauge *target_ = nullptr;
  int last_ = 0;
  void attach(gauge &g) noexcept { target_ = &g; }  // expect: reloco-lifetime-annotations
  void attach_marked(gauge &g RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept { target_ = &g; }
  void read(const gauge &g) noexcept { last_ = g.level; } // copies a value: no borrow
  void local_only(gauge &g) noexcept {
    gauge *p = &g; // a local, not the handle
    p->level = 1;
  }
  virtual void repoint(gauge *g) noexcept { this->target_ = g; }  // expect: reloco-lifetime-annotations
  void out_of_line(gauge &g) noexcept;  // expect: reloco-lifetime-annotations
  virtual ~dial() = default;
};
void dial::out_of_line(gauge &g) noexcept { target_ = &g; }

// --- a reference to a handle is copied as a view, unless its address is taken ----
struct RELOCO_POINTER peer {
  const peer *other_ = nullptr;
  int v_ = 0;
  void copy_from(const peer &p) noexcept { v_ = p.v_; }
  void link(const peer &p) noexcept { other_ = &p; }  // expect: reloco-lifetime-annotations
};

// --- results borrowing a parameter: elision covers one reference/pointer/view parameter of a free function ---------
struct item {
  int v = 0;
  item *next = nullptr;
};
template <typename T> T &same(T &x) noexcept { return x; }        // elision: borrows x
int *field_of(item &it) noexcept { return &it.v; }                  // elision: borrows it
item *link_of(item *it) noexcept { return it->next; }               // a linked object, not a borrow
int *field_through(item *it) noexcept { return &it->v; }            // elision: borrows *it
const item &pick(const item &a RELOCO_LIFETIMEBOUND, const item &b RELOCO_LIFETIMEBOUND, bool first) noexcept {  // expect: reloco-lifetime-annotations
  return first ? a : b;  // both parameters are reported, on the line above
}
const int &first_value(const item &a RELOCO_LIFETIMEBOUND, const item &b) noexcept {  // expect: reloco-lifetime-annotations
  return a.v + b.v > 0 ? a.v : a.v;
}
const item &pick_ok(const item &a RELOCO_LIFETIMEBOUND, const item &b RELOCO_LIFETIMEBOUND, bool first) noexcept {
  return first ? a : b;
}
item *either_link(item *a, item *b) noexcept { return a->next ? a : b; }  // links, not borrows
int sum_of(const item &a, const item &b) noexcept { return a.v + b.v; }  // returns no alias
struct registry {
  item own;
  const item &own_item() const & noexcept RELOCO_LIFETIMEBOUND { return own; }
  static const item &larger(const item &a RELOCO_LIFETIMEBOUND, const item &b RELOCO_LIFETIMEBOUND) noexcept {  // expect: reloco-lifetime-annotations
    return a.v > b.v ? a : b;
  }
};
struct chooser {
  int own = 0;
  int &pick_param(int &x RELOCO_LIFETIMEBOUND) noexcept { return x; }  // expect: reloco-lifetime-annotations
};

// A wrapper of a borrow is an alias too, written in a template or not.
#include <functional>
#include <optional>
#include <type_traits>
struct wrapped_lookup {
  int v = 0;
  std::optional<std::reference_wrapper<int>> find() & noexcept RELOCO_LIFETIMEBOUND { return std::ref(v); }  // expect: reloco-lifetime-annotations
  std::optional<std::reference_wrapper<int>> find_ok() & noexcept RELOCO_LIFETIMEBOUND { return std::ref(v); }
  std::optional<int> copy() const noexcept { return v; }
};
template <typename T> struct wrapped_table {
  T v{};
  std::optional<std::reference_wrapper<T>> find() & noexcept RELOCO_LIFETIMEBOUND { return std::ref(v); }  // expect: reloco-lifetime-annotations
  template <typename U = T> std::enable_if_t<std::is_same_v<U, T>, wrapped_table &> self() & noexcept { return *this; }
};
