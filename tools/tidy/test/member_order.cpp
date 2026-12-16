// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

// checks: reloco-member-order
#include <reloco/lifetime.hpp>

#include <optional>

struct mutex {
  int state = 0;
};
struct guard {
  explicit guard(mutex &m) noexcept : m_(&m) {}
  ~guard() { m_->state = 0; }
  mutex *m_;
};

// Guard declared before the mutex it locks: constructed first, destroyed last.
struct bad_order {
  guard g_;
  mutex mu_;
  bad_order() noexcept : g_(mu_) {} // expect: reloco-member-order
  bad_order(const bad_order &) = delete;
  bad_order &operator=(const bad_order &) = delete;
};

struct good_order {
  mutex mu_;
  guard g_;
  good_order() noexcept : g_(mu_) {}
  good_order(const good_order &) = delete;
  good_order &operator=(const good_order &) = delete;
};

// Pointer into own buffer, class still copyable: dangling after copy.
struct self_ref {
  char buf_[16] = {};
  char *cur_ = buf_; // expect: reloco-member-order
};

struct self_ref_deleted {
  char buf_[16] = {};
  char *cur_ = buf_;
  self_ref_deleted() = default;
  self_ref_deleted(const self_ref_deleted &) = delete;
  self_ref_deleted &operator=(const self_ref_deleted &) = delete;
};

struct other_ptr {
  int *p_ = nullptr;
  explicit other_ptr(int &x) noexcept : p_(&x) {}
};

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
// The heap is destroyed before the container that frees through it.
struct heap_after {
  heap_after() = default;
  heap_after(heap_after &&) = delete;
  heap_after &operator=(heap_after &&) = delete;
  std::optional<heap_vec> v_;
  heap h_;
  void init() noexcept { v_.emplace(h_.ref()); } // expect: reloco-member-order
};
struct heap_before {
  heap_before() = default;
  heap_before(heap_before &&) = delete;
  heap_before &operator=(heap_before &&) = delete;
  heap h_;
  std::optional<heap_vec> v_;
  void init() noexcept { v_.emplace(h_.ref()); }
};
// Right order, but a move leaves v_ allocating from the moved-from heap.
struct heap_movable {
  heap h_;
  heap_vec v_{h_.ref()}; // expect: reloco-member-order
};
