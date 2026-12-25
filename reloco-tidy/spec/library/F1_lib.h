// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// A stand-in third-party library for F1_third_party.cpp: included as a system header, so reloco-tidy does not check
// it, and what its classes and functions are comes from F1_third_party.rfacts. The bodies are real, so the cases run.
#pragma once
#pragma GCC system_header

#include <atomic>
#include <cstddef>
#include <cstring>
#include <new>
#include <string>
#include <utility>

namespace tp {

// owner<T>: a growable array that owns its elements.
template <typename T> class buffer {
public:
  buffer() = default;
  buffer(const buffer &) = delete;
  buffer &operator=(const buffer &) = delete;
  buffer(buffer &&o) noexcept
      : data_(std::exchange(o.data_, nullptr)), size_(std::exchange(o.size_, 0)), cap_(std::exchange(o.cap_, 0)) {}
  ~buffer() {
    clear();
    ::operator delete(data_);
  }

  void push(T v) {
    if (size_ == cap_) {
      const std::size_t cap = cap_ ? cap_ * 2 : 1;
      T *fresh = static_cast<T *>(::operator new(cap * sizeof(T)));
      for (std::size_t i = 0; i < size_; ++i) {
        new (fresh + i) T(std::move(data_[i]));
        data_[i].~T();
      }
      ::operator delete(data_);
      data_ = fresh;
      cap_ = cap;
    }
    new (data_ + size_++) T(std::move(v));
  }
  void clear() {
    for (std::size_t i = 0; i < size_; ++i)
      data_[i].~T();
    size_ = 0;
  }
  const T &front() const { return data_[0]; }
  const T &unchecked(std::size_t i) const { return data_[i]; }
  std::size_t size() const { return size_; }

private:
  T *data_ = nullptr;
  std::size_t size_ = 0;
  std::size_t cap_ = 0;
};

// view<'a>: characters it does not own.
class text_view {
public:
  text_view(const std::string &s) : p_(s.data()), n_(s.size()) {}
  char first() const { return p_[0]; }
  std::size_t size() const { return n_; }

private:
  const char *p_;
  std::size_t n_;
};

// writer<'a>: appends to a string it borrows exclusively.
class appender {
public:
  explicit appender(std::string &s) : s_(&s) {}
  void add(char c) { s_->push_back(c); }

private:
  std::string *s_;
};

// A class that keeps what it is given: `impl<'a> holder<'a> { fn set(&mut self, v: &'a int) }`.
class holder {
public:
  void set(const int &v) { v_ = &v; }
  int get() const { return v_ ? *v_ : 0; }

private:
  const int *v_ = nullptr;
};

// The library's version string: `-> &'static str`, it borrows nothing.
inline const char *version() { return "1.0"; }

// A handle that must stay on the thread that made it.
class local_handle {
public:
  int id() const { return 7; }
};

// shared<T>: reference counted, a copy is another owner.
template <typename T> class shared_box {
public:
  explicit shared_box(T v) : c_(new cell{std::move(v), 1}) {}
  shared_box(const shared_box &o) : c_(o.c_) { ++c_->refs; }
  shared_box &operator=(const shared_box &) = delete;
  ~shared_box() {
    if (--c_->refs == 0)
      delete c_;
  }
  const T &get() const { return c_->v; }

private:
  struct cell {
    T v;
    long refs;
  };
  cell *c_;
};

// erased: holds a copy of anything, its type forgotten.
class any_value {
public:
  template <typename T> explicit any_value(T v) : p_(new holder<T>(std::move(v))) {}
  any_value(const any_value &) = delete;
  any_value &operator=(const any_value &) = delete;
  ~any_value() { delete p_; }
  template <typename T> const T &as() const { return static_cast<const holder<T> *>(p_)->v; }

private:
  struct base {
    virtual ~base() = default;
  };
  template <typename T> struct holder final : base {
    explicit holder(T x) : v(std::move(x)) {}
    T v;
  };
  base *p_;
};

// guard<'a>: a lock guard; what is reached through it is borrowed from it.
class guarded_int;
class int_guard {
public:
  explicit int_guard(guarded_int &g);
  int_guard(const int_guard &) = delete;
  int_guard &operator=(const int_guard &) = delete;
  ~int_guard();
  int &value();

private:
  guarded_int *g_;
};
class guarded_int {
public:
  int_guard lock() { return int_guard(*this); }

private:
  friend class int_guard;
  int v_ = 0;
  bool locked_ = false;
};
inline int_guard::int_guard(guarded_int &g) : g_(&g) { g_->locked_ = true; }
inline int_guard::~int_guard() { g_->locked_ = false; }
inline int &int_guard::value() { return g_->v_; }

// Forgets every handle the library gave out: those still held dangle, which only its callers can rule out.
inline int generation = 0;
inline void reset_handles() { ++generation; }

// A free function whose result is its first argument: `-> borrows a`.
inline const int &first_of(const int &a, const int &b) {
  (void)b;
  return a;
}

// A lookup that may find nothing: `-> Option<&c_int>`, borrowing the table.
class int_table {
public:
  void put(int v) {
    v_ = v;
    has_ = true;
  }
  const int *find(int v) const { return has_ && v == v_ ? &v_ : nullptr; }

private:
  int v_ = 0;
  bool has_ = false;
};

// sync_primitive: changes through shared access atomically (a stand-in: one thread uses it in the cases).
class event_count {
public:
  void bump() const { n_.fetch_add(1); }
  long get() const { return n_.load(); }

private:
  mutable std::atomic<long> n_{0};
};

} // namespace tp
