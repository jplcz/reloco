// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule D2: a class declared a shared owner (RELOCO_SHARED_OWNER) co-owns what it points to, as Rust's Rc does:
// its raw pointer carries no lifetime, and a shared owner built or assigned from another is another owner, not a
// borrow of it. What it hands out (get(), operator*) still borrows it, as Rc's Deref does.
//
// The declaration is the type author's promise, as Rc's unsafe impl is; the analyzer checks its shape: some copy
// from a shared owner retains (acts on the shared memory: a count, a retain call), and the destructor releases.
//
// Rust:      Rc::clone / Rc::downgrade return values with no lifetime tied to the original.
// Prevents:  nothing by itself; it removes the false borrow a counted copy would otherwise be.
// Declared:  [[clang::annotate("reloco_shared_owner")]] on the class, checked by reloco-annotation.

// checks: reloco-borrow,reloco-annotation

#include "rules.hpp"

using rules::sink;

#define D2_SHARED [[clang::annotate("reloco_shared_owner")]]

namespace d2 {
struct count {
  long strong = 1;
  long weak = 0;
};
struct base {
  long value = 7;
  virtual ~base() = default;
};
struct derived : base {};

template <typename T> class D2_SHARED [[gsl::Owner]] shared {
public:
  // Adopts p, as Rc::from_raw: an unsafe function.
  RULES_UNSAFE("callers pass an object from new that nothing else owns")
  explicit shared(T *p) : ptr_(p), count_(new count) {}
  shared(const shared &other) : ptr_(other.ptr_), count_(other.count_) { ++count_->strong; }
  template <typename U> shared(const shared<U> &other) : ptr_(other.ptr_), count_(other.count_) { // NOLINT
    ++count_->strong;
  }
  shared &operator=(const shared &) = delete;
  ~shared() { drop(); } // through a member function of its own, as rc's `block_->release_shared()` is direct
  void reset() {
    drop();
    ptr_ = nullptr;
    count_ = nullptr;
  }
  T *get() const [[clang::lifetimebound]] { return ptr_; }
  // A new co-owner, as Rc::clone: it shares, it does not borrow the original, so it takes no lifetimebound.
  shared share() const { return *this; }

private:
  void drop() {
    if (count_ != nullptr && --count_->strong == 0) {
      delete ptr_;
      if (count_->weak == 0)
        delete count_;
    }
  }
  T *ptr_;
  count *count_;
  template <typename U> friend class shared;
};

} // namespace d2

// case: good copy_outlives_reset_of_original run
void good_copy_outlives_reset_of_original() {
  d2::shared<d2::base> a(new d2::base);
  const d2::shared<d2::base> b = a;
  a.reset();
  sink(b.get()->value);
}

// case: good converted_copy_outlives_reset_of_original run
void good_converted_copy_outlives_reset_of_original() {
  d2::shared<d2::derived> a(new d2::derived);
  const d2::shared<d2::base> b = a; // derived to base: another owner
  a.reset();
  sink(b.get()->value);
}

// case: bad pointer_from_last_owner_outlives_reset run
void bad_pointer_from_last_owner_outlives_reset() {
  d2::shared<d2::base> a(new d2::base);
  const d2::base *raw = a.get();
  a.reset(); // expect: reloco-borrow
  sink(raw->value);
}

// case: bad copy_that_does_not_retain
namespace d2 {
// Declared, but a copy only copies the pointer: it would free twice.
class D2_SHARED [[gsl::Owner]] careless { // expect: reloco-annotation
public:
  explicit careless(long *p) : p_(p) {}
  careless(const careless &other) : p_(other.p_) {}
  careless &operator=(const careless &) = delete;
  ~careless() { delete p_; }
  long *get() const [[clang::lifetimebound]] { return p_; }

private:
  long *p_;
};
} // namespace d2

// case: good co_owner_outlives_its_source run
void good_co_owner_outlives_its_source() {
  d2::shared<d2::base> kept = [] {
    const d2::shared<d2::base> a(new d2::base);
    return a.share();
  }();
  sink(kept.get()->value);
}
