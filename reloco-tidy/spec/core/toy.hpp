// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Minimal types for the synthetic spec. They carry no annotations on purpose: what the analyzer knows about them
// it must derive from these bodies, as it will for any user code.
#pragma once

#include <cstddef>
#include <utility>

namespace toy {

// A growable array that owns its elements; growing moves them to new storage and frees the old.
template <typename T> class vec {
public:
  vec() = default;
  vec(const vec &) = delete;
  vec &operator=(const vec &) = delete;
  vec(vec &&o) noexcept : data_(std::exchange(o.data_, nullptr)), size_(std::exchange(o.size_, 0)), cap_(std::exchange(o.cap_, 0)) {}
  vec &operator=(vec &&o) noexcept {
    std::swap(data_, o.data_);
    std::swap(size_, o.size_);
    std::swap(cap_, o.cap_);
    return *this;
  }
  ~vec() { delete[] data_; }

  void push(T v) {
    if (size_ == cap_) {
      const std::size_t cap = cap_ == 0 ? 1 : cap_ * 2;
      T *grown = new T[cap];
      for (std::size_t i = 0; i < size_; ++i)
        grown[i] = std::move(data_[i]);
      delete[] data_;
      data_ = grown;
      cap_ = cap;
    }
    data_[size_++] = std::move(v);
  }
  void clear() {
    delete[] data_;
    data_ = nullptr;
    size_ = cap_ = 0;
  }
  T &operator[](std::size_t i) { return data_[i]; }
  const T &operator[](std::size_t i) const { return data_[i]; }
  T *begin() { return data_; }
  T *end() { return data_ + size_; }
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
  span(T *p, std::size_t n) : p_(p), n_(n) {}
  explicit span(vec<T> &v) : p_(v.begin()), n_(v.size()) {}
  T &operator[](std::size_t i) const { return p_[i]; }
  std::size_t size() const { return n_; }

private:
  T *p_ = nullptr;
  std::size_t n_ = 0;
};

// A heap string.
class str {
public:
  explicit str(std::size_t n, char c = 'x') : data_(new char[n + 1]), size_(n) {
    for (std::size_t i = 0; i < n; ++i)
      data_[i] = c;
    data_[n] = '\0';
  }
  str(const str &) = delete;
  str &operator=(const str &) = delete;
  str(str &&o) noexcept : data_(std::exchange(o.data_, nullptr)), size_(std::exchange(o.size_, 0)) {}
  str &operator=(str &&o) noexcept {
    std::swap(data_, o.data_);
    std::swap(size_, o.size_);
    return *this;
  }
  ~str() { delete[] data_; }
  const char *c_str() const { return data_; }
  char operator[](std::size_t i) const { return data_[i]; }
  std::size_t size() const { return size_; }

private:
  char *data_;
  std::size_t size_;
};

// The single owner of a heap object.
template <typename T> class box {
public:
  box() = default;
  explicit box(T *p) : p_(p) {}
  box(const box &) = delete;
  box &operator=(const box &) = delete;
  box(box &&o) noexcept : p_(std::exchange(o.p_, nullptr)) {}
  box &operator=(box &&o) noexcept {
    std::swap(p_, o.p_);
    return *this;
  }
  ~box() { delete p_; }
  template <typename... A> static box make(A &&...a) { return box(new T(std::forward<A>(a)...)); }
  T *get() const { return p_; }
  T &operator*() const { return *p_; }
  T *operator->() const { return p_; }
  void reset() {
    delete p_;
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
  template <typename F> fn(F f) : p_(new holder<F>(std::move(f))) {} // NOLINT: implicit, as std::function
  fn(const fn &) = delete;
  fn &operator=(const fn &) = delete;
  fn(fn &&o) noexcept : p_(std::exchange(o.p_, nullptr)) {}
  fn &operator=(fn &&o) noexcept {
    std::swap(p_, o.p_);
    return *this;
  }
  ~fn() { delete p_; }
  R operator()() const { return p_->call(); }

private:
  base *p_ = nullptr;
};

} // namespace toy
