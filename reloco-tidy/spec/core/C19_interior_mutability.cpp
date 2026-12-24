// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule C19: a `mutable` field is unsafe code. It lets a value change through shared (const) access, which the
// borrow rules treat as unchanging: two holders of a const reference may then change it at once, or one may change
// it under the other's reference. A field of a synchronization primitive of the standard or C library (an atomic, a
// mutex, a condition variable, pthread_mutex_t) synchronizes its own changes, so it may be mutable. Any other state
// changed through shared access lives in a type that checks its own access (reloco's cell, ref_cell, once_cell and
// locks, whose APIs are const and need no `mutable`), in an unsafe_cell whose shared access is unsafe, or in a field
// marked RELOCO_UNSAFE("why changes through const are sound").
//
// Rust:      shared references are immutable; interior mutability goes through UnsafeCell, whose get() hands out
//            a raw pointer that only unsafe code dereferences. Cell, RefCell, Mutex and the atomics wrap it.
// Prevents:  a const member function changing state another holder reads, or another thread writes, at the same
//            time (an iterator invalidated through a const reference, a data race on a cache).
// Instead:   cell<T> for a value moved in and out, ref_cell<T> for a borrowed one, a lock shared between threads.

// checks: reloco-unsafe

#include "rules.hpp"

#include <atomic>
#include <mutex>
#include <vector>

using rules::sink;

// case: bad mutable_cache
class bad_mutable_cache {
public:
  int get() const {
    if (!ready_) {
      value_ = 42;
      ready_ = true;
    }
    return value_;
  }

private:
  mutable int value_ = 0;     // expect: reloco-unsafe
  mutable bool ready_ = false; // expect: reloco-unsafe
};

// case: bad mutable_container
// A const member function grows the vector a caller iterates through a const reference.
class bad_mutable_container {
public:
  void note(int v) const { log_.push_back(v); }
  const std::vector<int> &log() const { return log_; }

private:
  mutable std::vector<int> log_; // expect: reloco-unsafe
};

// case: bad mutable_in_template
template <typename T> class bad_mutable_in_template {
public:
  void set(T v) const { value_ = v; }

private:
  mutable T value_{}; // expect: reloco-unsafe
};
// A field of a template parameter's type is decided per instantiation: with a plain type it is an UnsafeCell.
template class bad_mutable_in_template<int>;

// case: good lock_parameter_instantiated_with_a_lock
// The same `mutable` field of a parameter type, instantiated with a lock: it changes only through the lock's own
// synchronized (const-callable) API.
template <typename Lock> class good_lock_parameter_instantiated_with_a_lock {
public:
  int read() const {
    std::lock_guard<Lock> g(lock_);
    return value_;
  }

private:
  mutable Lock lock_;
  int value_ = 0;
};
template class good_lock_parameter_instantiated_with_a_lock<std::mutex>;

// case: good synchronizing_primitives
class good_synchronizing_primitives {
public:
  int bump() const {
    std::lock_guard<std::mutex> g(m_);
    return hits_.fetch_add(1) + 1;
  }

private:
  mutable std::mutex m_;
  mutable std::atomic<int> hits_{0};
};

// case: good marked_field
class good_marked_field {
public:
  int get() const {
    RULES_UNSAFE("single-threaded: the class is not Sync, and no reference to value_ escapes get()") {
      value_ = value_ + 1;
      return value_;
    }
  }

private:
  RULES_UNSAFE("changed only in get(), which hands out a copy") mutable int value_ = 0;
};

// case: good plain_fields
class good_plain_fields {
public:
  void set(int v) { value_ = v; }
  int get() const { return value_; }

private:
  int value_ = 0;
};

void use_all() {
  bad_mutable_cache a;
  sink(a.get());
  bad_mutable_container b;
  b.note(1);
  bad_mutable_in_template<int> c;
  c.set(1);
  good_synchronizing_primitives d;
  sink(d.bump());
  good_marked_field e;
  sink(e.get());
  good_plain_fields f;
  f.set(1);
  sink(f.get());
}
