// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// A stand-in C library for F2_bounded_calls.cpp: a system header with C linkage, whose functions take raw pointers.
// F2_bounded_calls.rfacts declares them safe over bounded forms; the bodies are real, so the cases run.
#pragma once
#pragma GCC system_header

#include <stddef.h>

extern "C" {

// Reads `len` bytes.
inline unsigned sum_bytes(const unsigned char *buf, size_t len) {
  unsigned s = 0;
  for (size_t i = 0; i < len; ++i)
    s += buf[i];
  return s;
}

// Writes `n` bytes.
inline void fill_bytes(void *dst, size_t n, int v) {
  unsigned char *d = static_cast<unsigned char *>(dst);
  for (size_t i = 0; i < n; ++i)
    d[i] = static_cast<unsigned char>(v);
}

// Reads a NUL-terminated string.
inline size_t name_len(const char *s) {
  size_t n = 0;
  while (s[n] != '\0')
    ++n;
  return n;
}

// Writes one int it is given.
inline void bump(int *p) { ++*p; }

// Reads one int, if it is given one.
inline int value_or(const int *p, int fallback) { return p ? *p : fallback; }

// Writes one int, never reading it first.
inline void get_answer(int *out) { *out = 42; }

// A connection: opened (or not, for an empty name), used, closed.
struct conn {
  int sent;
};
inline conn *conn_open(const char *name) { return name[0] != '\0' ? new conn{0} : nullptr; }
inline int conn_send(conn *c, int v) { return c->sent += v; }
inline void conn_close(conn *c) { delete c; }

// The library's own static objects, lent out: a connection by name (null for an unknown one), and a default one.
inline conn *conn_shared(const char *name) {
  static conn shared{0};
  return name[0] != '\0' ? &shared : nullptr;
}
inline conn *conn_default() {
  static conn fallback{0};
  return &fallback;
}

} // extern "C"
