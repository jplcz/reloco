// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Minimal types for the synthetic spec. They carry no annotations on purpose: what the analyzer knows about them
// it must derive from these bodies, as it will for any user code.
//
// They are the owner layer: the only code that allocates, releases and reads raw memory. Each unsafe operation is
// in a small unsafe block saying why it is sound; what takes a raw pointer is an unsafe function. Indexing checks
// its bounds, as Rust's does. Spec cases use these types and stay safe.
#pragma once

#include "rules.hpp"

#include <cstddef>
#include <cstdlib>
#include <new>
#include <type_traits>
#include <utility>
#include <vector>

namespace toy {

// A growable array that owns its elements; growing moves them to new storage and frees the old.
template <typename T> class vec {
public:
  vec() = default;
  vec(const vec &) = delete;
  vec &operator=(const vec &) = delete;
  vec(vec &&o) noexcept
      : data_(std::exchange(o.data_, nullptr)), size_(std::exchange(o.size_, 0)), cap_(std::exchange(o.cap_, 0)) {}
  vec &operator=(vec &&o) noexcept {
    std::swap(data_, o.data_);
    std::swap(size_, o.size_);
    std::swap(cap_, o.cap_);
    return *this;
  }
  ~vec() {
    RULES_UNSAFE("data_ is null or the array this vector allocated") { delete[] data_; }
  }

  void push(T v) {
    if (size_ == cap_) {
      const std::size_t cap = cap_ == 0 ? 1 : cap_ * 2;
      RULES_UNSAFE("grown has cap > size_ elements; the old array is released once and replaced") {
        T *grown = new T[cap];
        for (std::size_t i = 0; i < size_; ++i)
          grown[i] = std::move(data_[i]);
        delete[] data_;
        data_ = grown;
      }
      cap_ = cap;
    }
    RULES_UNSAFE("size_ < cap_ here: the slot is in the array") { data_[size_] = std::move(v); }
    ++size_;
  }
  void clear() {
    RULES_UNSAFE("data_ is null or the array this vector allocated") { delete[] data_; }
    data_ = nullptr;
    size_ = cap_ = 0;
  }
  // A position in the vector: dereferenced and advanced, never offset by hand (a slice iterator).
  class iter {
  public:
    RULES_UNSAFE("callers pass a position in a live array, or one past its end") explicit iter(T *p) : p_(p) {}
    T &operator*() const {
      RULES_UNSAFE("an iter comes from begin or end of a vector it borrows; loops stop at end") { return *p_; }
    }
    iter &operator++() {
      RULES_UNSAFE("loops advance an iter only while it is before end") { ++p_; }
      return *this;
    }
    bool operator==(const iter &o) const { return p_ == o.p_; }
    bool operator!=(const iter &o) const { return p_ != o.p_; }

  private:
    T *p_;
  };
  T &operator[](std::size_t i) {
    if (i >= size_)
      std::abort();
    RULES_UNSAFE("i < size_, checked above") { return data_[i]; }
  }
  const T &operator[](std::size_t i) const {
    if (i >= size_)
      std::abort();
    RULES_UNSAFE("i < size_, checked above") { return data_[i]; }
  }
  T *data() { return data_; }
  const T *data() const { return data_; }
  iter begin() {
    RULES_UNSAFE("data_ is the start of the live array") { return iter(data_); }
  }
  iter end() {
    RULES_UNSAFE("data_ + size_ is one past the last element") { return iter(data_ + size_); }
  }
  std::size_t size() const { return size_; }

private:
  T *data_ = nullptr;
  std::size_t size_ = 0;
  std::size_t cap_ = 0;
};

// A view of contiguous elements it does not own.
template <typename T> class span {
public:
  span() = default;
  RULES_UNSAFE("callers pass n live elements that outlive the span") span(T *p, std::size_t n) : p_(p), n_(n) {}
  explicit span(vec<T> &v) : p_(v.data()), n_(v.size()) {}
  // A shared view (Rust's `&v[..]`) of a vector of the non-const element type.
  template <typename U = T, std::enable_if_t<std::is_const_v<U>, int> = 0>
  explicit span(const vec<std::remove_const_t<U>> &v) : p_(v.data()), n_(v.size()) {}
  T &operator[](std::size_t i) const {
    if (i >= n_)
      std::abort();
    RULES_UNSAFE("i < n_, checked above") { return p_[i]; }
  }
  std::size_t size() const { return n_; }

private:
  T *p_ = nullptr;
  std::size_t n_ = 0;
};

// A shared reference as a value (Rust's `&'a T`): copied, assigned and kept in containers. Default-built, it refers
// to nothing, and reading it aborts.
template <typename T> class ref {
public:
  ref() = default;
  ref(const T &x) : p_(&x) {}
  const T &get() const {
    if (p_ == nullptr)
      std::abort();
    RULES_UNSAFE("p_ is the address of the T this ref was built from, which it borrows") { return *p_; }
  }

private:
  const T *p_ = nullptr;
};

// A heap string.
class str {
public:
  explicit str(std::size_t n, char c = 'x') : size_(n) {
    RULES_UNSAFE("the string owns its n + 1 chars and fills each once") {
      data_ = new char[n + 1];
      for (std::size_t i = 0; i < n; ++i)
        data_[i] = c;
      data_[n] = '\0';
    }
  }
  str(const str &) = delete;
  str &operator=(const str &) = delete;
  str(str &&o) noexcept : data_(std::exchange(o.data_, nullptr)), size_(std::exchange(o.size_, 0)) {}
  str &operator=(str &&o) noexcept {
    std::swap(data_, o.data_);
    std::swap(size_, o.size_);
    return *this;
  }
  ~str() {
    RULES_UNSAFE("data_ is null or the chars this string allocated") { delete[] data_; }
  }
  const char *c_str() const { return data_; }
  char operator[](std::size_t i) const {
    if (i >= size_)
      std::abort();
    RULES_UNSAFE("i < size_, checked above") { return data_[i]; }
  }
  std::size_t size() const { return size_; }

private:
  char *data_ = nullptr;
  std::size_t size_;
};

// The single owner of a heap object.
template <typename T> class box {
public:
  box() = default;
  RULES_UNSAFE("callers pass null or an object from new that nothing else owns") explicit box(T *p) : p_(p) {}
  box(const box &) = delete;
  box &operator=(const box &) = delete;
  box(box &&o) noexcept : p_(std::exchange(o.p_, nullptr)) {}
  box &operator=(box &&o) noexcept {
    std::swap(p_, o.p_);
    return *this;
  }
  ~box() {
    RULES_UNSAFE("p_ is null or the object this box owns") { delete p_; }
  }
  template <typename... A> static box make(A &&...a) {
    RULES_UNSAFE("the new object is owned by the box alone") { return box(new T(std::forward<A>(a)...)); }
  }
  T *get() const { return p_; }
  T &operator*() const {
    if (!p_)
      std::abort();
    RULES_UNSAFE("p_ is the live object this box owns, checked non-null above") { return *p_; }
  }
  T *operator->() const { return p_; }
  [[clang::reinitializes]] void reset() {
    RULES_UNSAFE("p_ is null or the object this box owns") { delete p_; }
    p_ = nullptr;
  }

private:
  T *p_ = nullptr;
};

// An owning, type-erased callable.
template <typename Sig> class fn;
template <typename R> class fn<R()> {
  struct base {
    virtual ~base() = default;
    virtual R call() = 0;
  };
  template <typename F> struct holder final : base {
    F f;
    explicit holder(F x) : f(std::move(x)) {}
    R call() override { return f(); }
  };

public:
  fn() = default;
  template <typename F> fn(F f) { // NOLINT: implicit, as std::function
    RULES_UNSAFE("the holder is owned by the fn alone") { p_ = new holder<F>(std::move(f)); }
  }
  fn(const fn &) = delete;
  fn &operator=(const fn &) = delete;
  fn(fn &&o) noexcept : p_(std::exchange(o.p_, nullptr)) {}
  fn &operator=(fn &&o) noexcept {
    std::swap(p_, o.p_);
    return *this;
  }
  ~fn() {
    RULES_UNSAFE("p_ is null or the holder this fn owns") { delete p_; }
  }
  R operator()() const {
    if (!p_)
      std::abort();
    RULES_UNSAFE("p_ is the live holder this fn owns, checked non-null above") { return p_->call(); }
  }

private:
  base *p_ = nullptr;
};

// A source of raw memory, as an allocator: what it hands out goes back to it.
class heap {
public:
  RULES_UNSAFE("callers return the memory with deallocate, once") void *allocate(std::size_t n) {
    RULES_UNSAFE("callers return the memory with deallocate, once") {
      ++live_;
      return ::operator new(n);
    }
  }
  RULES_UNSAFE("callers pass memory from allocate, not yet returned") void deallocate(void *p) {
    RULES_UNSAFE("callers pass memory from allocate, not yet returned") {
      --live_;
      ::operator delete(p);
    }
  }
  std::size_t live() const { return live_; }

private:
  std::size_t live_ = 0;
};

// Trivial elements in memory from a `heap`: the buffer owns the memory and refers to the heap it returns it to.
// It frees through a member and an accessor, the way std::basic_string does.
template <typename T> class buf {
public:
  buf(heap &h, std::size_t n) : h_(&h), n_(n) {
    RULES_UNSAFE("the buffer owns n elements of memory from h and starts each once") {
      p_ = static_cast<T *>(h.allocate(n * sizeof(T)));
      for (std::size_t i = 0; i < n; ++i)
        p_[i] = T();
    }
  }
  buf(const buf &) = delete;
  buf &operator=(const buf &) = delete;
  ~buf() { dispose(); }
  T &operator[](std::size_t i) {
    if (i >= n_)
      std::abort();
    RULES_UNSAFE("i < n_, checked above") { return data()[i]; }
  }
  std::size_t size() const { return n_; }

private:
  T *data() const { return p_; }
  void dispose() {
    if (p_)
      RULES_UNSAFE("the memory came from h_, which outlives the buffer, and is returned once") {
        h_->deallocate(data());
      }
  }

  heap *h_;
  T *p_ = nullptr;
  std::size_t n_;
};

// Deletes what it is given.
template <typename T> struct deleter {
  RULES_UNSAFE("callers pass null or an object from new that they own") void operator()(T *p) const {
    RULES_UNSAFE("callers pass null or an object from new that they own") { delete p; }
  }
};

// The single owner of a heap object, released through a deleter kept with the pointer in one member, the way
// std::unique_ptr does.
template <typename T, typename D = deleter<T>> class unique {
public:
  unique() = default;
  RULES_UNSAFE("callers pass null or an object from new that nothing else owns") explicit unique(T *p) {
    RULES_UNSAFE("callers pass null or an object from new that nothing else owns") { m_.p = p; }
  }
  unique(const unique &) = delete;
  unique &operator=(const unique &) = delete;
  unique(unique &&o) noexcept { m_.p = std::exchange(o.m_.p, nullptr); }
  unique &operator=(unique &&o) noexcept {
    std::swap(m_.p, o.m_.p);
    return *this;
  }
  ~unique() {
    T *&p = ptr();
    if (p)
      RULES_UNSAFE("p is the object this unique owns, released once") { m_.d(std::move(p)); }
  }
  T *get() const { return m_.p; }
  T &operator*() const {
    if (!m_.p)
      std::abort();
    RULES_UNSAFE("m_.p is the live object this unique owns, checked non-null above") { return *m_.p; }
  }

private:
  struct impl {
    T *p = nullptr;
    D d;
  };
  T *&ptr() { return m_.p; }
  impl m_;

public:
  template <typename... A> static unique make(A &&...a) {
    RULES_UNSAFE("the new object is owned by the unique alone") { return unique(new T(std::forward<A>(a)...)); }
  }
};

// A memory source behind an interface: which implementation releases the memory is not known where it is used.
class pool {
public:
  virtual ~pool() = default;
  RULES_UNSAFE("callers return the memory with deallocate, once") virtual void *allocate(std::size_t n) = 0;
  RULES_UNSAFE("callers pass memory from allocate, not yet returned") virtual void deallocate(void *p) = 0;
};
class new_pool final : public pool {
public:
  RULES_UNSAFE("callers return the memory with deallocate, once") void *allocate(std::size_t n) override {
    RULES_UNSAFE("callers return the memory with deallocate, once") { return ::operator new(n); }
  }
  RULES_UNSAFE("callers pass memory from allocate, not yet returned") void deallocate(void *p) override {
    RULES_UNSAFE("callers pass memory from allocate, not yet returned") { ::operator delete(p); }
  }
};

// A growable array of trivial elements whose memory comes from a `pool`: the release goes through a virtual call,
// so no body shows the analyzer that the array owns its storage.
template <typename T> class pooled_vec {
public:
  explicit pooled_vec(pool &p) : pool_(&p) {}
  pooled_vec(const pooled_vec &) = delete;
  pooled_vec &operator=(const pooled_vec &) = delete;
  ~pooled_vec() {
    if (data_)
      RULES_UNSAFE("data_ came from pool_, which outlives the vector") { pool_->deallocate(data_); }
  }
  void push(T v) {
    if (size_ == cap_) {
      const std::size_t cap = cap_ == 0 ? 1 : cap_ * 2;
      RULES_UNSAFE("grown holds cap > size_ elements from pool_; the old memory is returned once") {
        T *grown = static_cast<T *>(pool_->allocate(cap * sizeof(T)));
        for (std::size_t i = 0; i < size_; ++i)
          grown[i] = data_[i];
        if (data_)
          pool_->deallocate(data_);
        data_ = grown;
      }
      cap_ = cap;
    }
    RULES_UNSAFE("size_ < cap_ here: the slot is in the memory") { data_[size_] = v; }
    ++size_;
  }
  T &operator[](std::size_t i) {
    if (i >= size_)
      std::abort();
    RULES_UNSAFE("i < size_, checked above") { return data_[i]; }
  }
  std::size_t size() const { return size_; }

private:
  pool *pool_;
  T *data_ = nullptr;
  std::size_t size_ = 0;
  std::size_t cap_ = 0;
};

// Threads that all finish before thread_scope returns (Rust's std::thread::scope): what they borrow need only
// outlive the scope. The toy runs each when the scope ends, as threads it joins there would have. Its one
// declaration is the bound a thread boundary states, as Rust's spawn<F: Send> does: RELOCO_REQUIRE_SEND.
class scope {
public:
  template <typename F> void spawn(F &&f [[clang::annotate("reloco_require_send")]]) const {
    tasks_.push_back(fn<void()>(std::forward<F>(f)));
  }

private:
  template <typename F> friend void thread_scope(F &&body);
  void join() const {
    for (const fn<void()> &t : tasks_)
      t();
  }
  RULES_UNSAFE("spawn() appends from the scope body, one thread; the tasks run after the body returns")
  mutable std::vector<fn<void()>> tasks_;
};

template <typename F> void thread_scope(F &&body) {
  const scope s;
  std::forward<F>(body)(s);
  s.join();
}

} // namespace toy
