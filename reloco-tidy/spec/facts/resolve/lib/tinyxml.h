// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// A stand-in for a third-party library the facts tests describe: never modified to suit reloco-tidy.
#pragma once

#include <cstddef>

extern "C" {
struct z_stream_s {
  int avail_in;
};
typedef struct z_stream_s z_stream;
unsigned crc32(unsigned crc, const unsigned char *buf, unsigned len);
const char *zlibVersion(void);
int deflateInit(z_stream *strm, int level);
}

namespace tiny {
inline namespace v2 {

class element {
public:
  const element *first_child() const;
  element *first_child();
  const char *name() const;
  void set_name(const char *name);
};

class document {
public:
  document();
  ~document();
  const element *root() const;
  element &make(const char *name);
  void clear();
  std::size_t find(const char *s, std::size_t n) const;
  std::size_t find(char c) const;
};

template <class T, std::size_t N> class small_vector {
public:
  T &operator[](std::size_t i);
  T *begin();
  T *end();
  std::size_t size() const;
};

struct iterator_base {};
class node_iterator : public iterator_base {
public:
  using iterator_category = int;
  element &operator*() const;
};

std::size_t copy(const char *from, char *to, std::size_t n);

} // namespace v2
} // namespace tiny
