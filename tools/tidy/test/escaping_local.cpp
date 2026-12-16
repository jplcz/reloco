// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

// checks: reloco-escaping-local
#include <reloco/lifetime.hpp>
#include <functional>
#include <optional>

// A tiny view over ints, standing in for reloco::span.
struct RELOCO_POINTER view {
  const int *data = nullptr;
  view() = default;
  explicit view(const int (&a)[4]) noexcept : data(a) {}
};
struct text {
  char buf[8] = {};
  const char *c_str() const & noexcept RELOCO_LIFETIMEBOUND { return buf; }
};
struct sink {
  int *p = nullptr;
  view v;
};
int g = 0;

void bad_out_pointer(int **out) noexcept {
  int x = 0;
  *out = &x;  // expect: reloco-escaping-local
}
void bad_out_member(sink *s) noexcept {
  int x = 0;
  s->p = &x;  // expect: reloco-escaping-local
}
void bad_ref_member(sink &s) noexcept {
  int x = 0;
  s.p = &x;  // expect: reloco-escaping-local
}
void bad_ref_to_pointer(int *&out) noexcept {
  int x = 0;
  out = &x;  // expect: reloco-escaping-local
}
void bad_array_decay(int **out) noexcept {
  int a[4] = {};
  *out = a;  // expect: reloco-escaping-local
}
void bad_view(sink &s) noexcept {
  int a[4] = {};
  s.v = view(a);  // expect: reloco-escaping-local
}
void bad_lifetimebound_call(const char **out) noexcept {
  text t;
  *out = t.c_str();  // expect: reloco-escaping-local
}
void bad_by_value_param(int **out, int v) noexcept {
  *out = &v;  // expect: reloco-escaping-local
}
void bad_nested_field(sink &s) noexcept {
  struct { int field = 0; } local;
  s.p = &local.field;  // expect: reloco-escaping-local
}

void ok_global(int **out) noexcept { *out = &g; }
void ok_forwarded_pointer(int **out, int *in) noexcept { *out = in; }
void ok_pointer_param_target(int **out, int *&ref) noexcept { *out = ref; }
void ok_local_pointer_to_external(int **out, int *in) noexcept {
  int *copy = in;
  *out = copy;
}
void ok_local_pointer_assignment() noexcept {
  int x = 0;
  int *p = nullptr;
  p = &x;
  (void)p;
}
void ok_value_store(int *out) noexcept {
  int x = 5;
  *out = x;
}
void ok_static_local(int **out) noexcept {
  static int x = 0;
  *out = &x;
}
void ok_pointer_rebind(int *out) noexcept {
  int x = 0;
  out = &x;
  (void)out;
}

// --- exemptions -----------------------------------------------------------
RELOCO_BORROW_EXEMPT void exempt_function(int **out) noexcept {
  int x = 0;
  *out = &x;
}
void exempt_by_nolint(int **out) noexcept {
  int x = 0;
  *out = &x;  // NOLINT(reloco-escaping-local): the pointer is consumed before this frame ends
}
RELOCO_UNSAFE_BUFFER_USAGE void unsafe_tier(int **out) noexcept {
  int x = 0;
  *out = &x;
}

// --- lambdas capturing locals by reference must not outlive the function --------------------------------------------
std::function<int()> returns_capturing_lambda() {
  int n = 1;
  return [&n]() { return n; }; // expect: reloco-escaping-local
}
void stores_capturing_lambda(std::function<int()> &out) {
  int n = 1;
  out = [&n]() { return n; }; // expect: reloco-escaping-local
}
struct armed {
  std::function<int()> on_done_;
  void arm() {
    int n = 1;
    on_done_ = [&n]() { return n; }; // expect: reloco-escaping-local
  }
  void arm_this() {
    on_done_ = [this]() { return 1; };
  }
};
std::function<int()> returns_copying_lambda() {
  int n = 1;
  return [n]() { return n; };
}
std::function<int()> returns_lambda_over_reference(int &n) { return [&n]() { return n; }; }

template <typename T> std::function<T()> template_returns_capturing_lambda(T v) {
  T local = v;
  return [&local]() { return local; }; // expect: reloco-escaping-local
}
std::function<int()> instantiate_escape() { return template_returns_capturing_lambda(1); }

// --- allocator handles (RELOCO_KEPT): whoever receives one keeps it -------------------------------------------------
class RELOCO_POINTER RELOCO_KEPT heap_ref {
public:
  explicit heap_ref(int &h RELOCO_LIFETIMEBOUND) noexcept : h_(&h) {}
  int *h_;
};
struct heap {
  int state = 0;
  heap_ref ref() & noexcept RELOCO_LIFETIMEBOUND { return heap_ref(state); }
};
struct heap_vec {
  explicit heap_vec(heap_ref r) noexcept : alloc(r) {}
  heap_ref alloc;
};
heap_vec returns_local_heap() {
  heap h;
  heap_vec v(h.ref());
  return v; // expect: reloco-escaping-local
}
void fills_from_local_heap(std::optional<heap_vec> &out) {
  heap h;
  out.emplace(h.ref()); // expect: reloco-escaping-local
}
heap_vec from_unbound(heap &h) { return heap_vec(h.ref()); } // expect: reloco-escaping-local
heap_vec from_bound(heap &h RELOCO_LIFETIMEBOUND) { return heap_vec(h.ref()); }
heap_vec from_handle(heap_ref r) { return heap_vec(r); }
heap_vec keeps_callers_heap(heap_ref r) {
  heap_vec v(r);
  return v;
}
struct heap_owner {
  heap h_;
  heap_vec make() { return heap_vec(h_.ref()); } // expect: reloco-escaping-local
  heap_vec make_bound() & RELOCO_LIFETIMEBOUND { return heap_vec(h_.ref()); }
};
