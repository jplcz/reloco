// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// The draft for the declarations of handles.h this source uses.
// dump: --header handles\.h$
#include <handles.h>

int use(net::registry &r, const unsigned char *bytes, std::size_t n) {
  conn *c = conn_open("example", 80);
  unsigned char buf[16] = {};
  int got = conn_send(c, bytes, n) + conn_recv(c, buf, sizeof buf) + conn_poll(c).code;
  got += conn_log(c, "%d", got) + (conn_error(c) != nullptr);
  conn_close(c);
  net::session s("example");
  r.add(s);
  return got + s.send("hi") + static_cast<int>(r.count() + r.count("example")) + s.open();
}
