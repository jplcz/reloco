// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// A stand-in for a header-only library: its bodies are visible, so what they do with their parameters, objects
// and results can be derived and compared with the entries that describe them.
#pragma once

#include <cstddef>
#include <functional>
#include <optional>

namespace ink {

struct buffer {
  char data[16];
};

// Keeps the buffer it is given: a reference member, rebound by rebind.
class cursor {
public:
  explicit cursor(const buffer &b) : b_(b) {}
  const buffer &source() const { return b_; }
  std::size_t size() const { return sizeof b_.data; }

private:
  const buffer &b_;
};

class counter {
public:
  int bump() { return ++n_; }
  int value() const { return n_; }
  void fill(int &out) const { out = n_; }

private:
  int n_ = 0;
};

inline const int &larger(const int &a, const int &b) { return a < b ? b : a; }
inline const int &first(const int &a, const int &b) {
  (void)b;
  return a;
}
inline int sum(const int &a, const int &b) { return a + b; }

// Keeps what it is given in a static: only a value that lives for the whole program fits.
inline std::optional<std::reference_wrapper<const int>> last_seen;
inline void remember(const int &v) { last_seen = std::cref(v); }
// Keeps its address, as a raw pointer: a borrow that must not dangle, so the same.
inline const int *last_address = nullptr;
inline void note_address(const int &v) { last_address = &v; }

// Out-parameters: written whole, never read.
inline void get_size(int &out) { out = 4; }
inline void get_count(int *out) { *out = 2; }
// May be null: tested before anything else, then only dereferenced.
inline void maybe_count(int *out) {
  if (out)
    *out = 2;
}
inline int value_or(const int *p, int fallback) { return p != nullptr ? *p : fallback; }
// Not tested: a raw pointer the caller vouches for.
inline int deref(const int *p) { return *p; }
// Reads before it writes: not an out-parameter.
inline void add_one(int *io) { *io = *io + 1; }

// Released by its body, whatever its name: the call takes the pointer.
struct node {
  int v;
};
inline void retire(node *n) { delete n; }
inline void free_node(node *n) { delete n; }
// Released only after a test: still the call's to take.
inline void drop_if(node *n) {
  if (n)
    delete n;
}

class table {
public:
  const int *raw_n() const { return &n_; }
  int *mut_n() { return &this->n_; }
  const int &pick(const int &fallback, bool own) const { return own ? n_ : fallback; }
  const int &other(const int &fallback) const { return fallback; }

private:
  int n_ = 0;
};

} // namespace ink
