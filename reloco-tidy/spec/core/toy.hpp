// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Minimal types for the synthetic spec. They carry no annotations on purpose: what the analyzer knows about them
// it must derive from these bodies, as it will for any user code.
//
// They are the owner layer: the only code that allocates and releases raw memory, so all of it is unsafe code
// (sound because each type releases exactly what it allocated, once). Spec cases use them and stay safe.
#pragma once

#include <cstddef>
#include <new>
#include <utility>

#pragma region reloco_unsafe_begin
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
  // A position in the vector: dereferenced and advanced, never offset by hand (a slice iterator).
  class iter {
  public:
    explicit iter(T *p) : p_(p) {}
    T &operator*() const { return *p_; }
    iter &operator++() {
      ++p_;
      return *this;
    }
    bool operator==(const iter &o) const { return p_ == o.p_; }
    bool operator!=(const iter &o) const { return p_ != o.p_; }

  private:
    T *p_;
  };
  T &operator[](std::size_t i) { return data_[i]; }
  const T &operator[](std::size_t i) const { return data_[i]; }
  T *data() { return data_; }
  const T *data() const { return data_; }
  iter begin() { return iter(data_); }
  iter end() { return iter(data_ + size_); }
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
  explicit span(vec<T> &v) : p_(v.data()), n_(v.size()) {}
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

// A source of raw memory, as an allocator: what it hands out goes back to it.
class heap {
public:
  void *allocate(std::size_t n) {
    ++live_;
    return ::operator new(n);
  }
  void deallocate(void *p) {
    --live_;
    ::operator delete(p);
  }
  std::size_t live() const { return live_; }

private:
  std::size_t live_ = 0;
};

// Trivial elements in memory from a `heap`: the buffer owns the memory and refers to the heap it returns it to.
// It frees through a member and an accessor, the way std::basic_string does.
template <typename T> class buf {
public:
  buf(heap &h, std::size_t n) : h_(&h), p_(static_cast<T *>(h.allocate(n * sizeof(T)))), n_(n) {
    for (std::size_t i = 0; i < n; ++i)
      p_[i] = T();
  }
  buf(const buf &) = delete;
  buf &operator=(const buf &) = delete;
  ~buf() { dispose(); }
  T &operator[](std::size_t i) { return data()[i]; }
  std::size_t size() const { return n_; }

private:
  T *data() const { return p_; }
  void dispose() {
    if (p_)
      h_->deallocate(data());
  }

  heap *h_;
  T *p_;
  std::size_t n_;
};

// Deletes what it is given.
template <typename T> struct deleter {
  void operator()(T *p) const { delete p; }
};

// The single owner of a heap object, released through a deleter kept with the pointer in one member, the way
// std::unique_ptr does.
template <typename T, typename D = deleter<T>> class unique {
public:
  unique() = default;
  explicit unique(T *p) { m_.p = p; }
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
      m_.d(std::move(p));
  }
  T *get() const { return m_.p; }
  T &operator*() const { return *m_.p; }

private:
  struct impl {
    T *p = nullptr;
    D d;
  };
  T *&ptr() { return m_.p; }
  impl m_;

public:
  template <typename... A> static unique make(A &&...a) { return unique(new T(std::forward<A>(a)...)); }
};

// A memory source behind an interface: which implementation releases the memory is not known where it is used.
class pool {
public:
  virtual ~pool() = default;
  virtual void *allocate(std::size_t n) = 0;
  virtual void deallocate(void *p) = 0;
};
class new_pool final : public pool {
public:
  void *allocate(std::size_t n) override { return ::operator new(n); }
  void deallocate(void *p) override { ::operator delete(p); }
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
      pool_->deallocate(data_);
  }
  void push(T v) {
    if (size_ == cap_) {
      const std::size_t cap = cap_ == 0 ? 1 : cap_ * 2;
      T *grown = static_cast<T *>(pool_->allocate(cap * sizeof(T)));
      for (std::size_t i = 0; i < size_; ++i)
        grown[i] = data_[i];
      if (data_)
        pool_->deallocate(data_);
      data_ = grown;
      cap_ = cap;
    }
    data_[size_++] = v;
  }
  T &operator[](std::size_t i) { return data_[i]; }
  std::size_t size() const { return size_; }

private:
  pool *pool_;
  T *data_ = nullptr;
  std::size_t size_ = 0;
  std::size_t cap_ = 0;
};

} // namespace toy
#pragma endregion reloco_unsafe_end
