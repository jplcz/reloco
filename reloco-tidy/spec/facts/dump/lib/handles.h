// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// A stand-in for a C library with handles, and a C++ wrapper around it: what `reloco-facts dump` drafts from.
#pragma once

#include <cstddef>
#include <mutex>

extern "C" {
typedef struct conn conn;
typedef struct {
  int code;
} conn_status;

conn *conn_open(const char *host, int port);
void conn_close(conn *c);
int conn_send(conn *c, const void *data, std::size_t size);
int conn_recv(conn *c, unsigned char *buf, std::size_t buf_len);
const char *conn_error(const conn *c);
conn_status conn_poll(conn *c);
int conn_log(conn *c, const char *format, ...);
}

namespace net {
class session {
public:
  explicit session(const char *host);
  int send(const char *text);
  bool open() const;
  int last_error() const;

private:
  conn *c_;
};

class registry {
public:
  void add(session &s);
  std::size_t count() const;
  std::size_t count(const char *host) const;

private:
  mutable std::mutex m_;
};

namespace detail {
int unused_helper(int x);
}
} // namespace net
