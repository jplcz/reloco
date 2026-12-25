// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// upgrade.rfacts was reviewed against an older handles.h: `update` keeps what still fits, comments out what does
// not, and adds what the sources use that no entry describes.
#include <handles.h>

int use(net::registry &r, const unsigned char *bytes, std::size_t n) {
  conn *c = conn_open("example", 80);
  unsigned char buf[16] = {};
  int got = conn_send(c, bytes, n) + conn_recv(c, buf, sizeof buf) + conn_poll(c).code;
  conn_close(c);
  net::session s("example");
  r.add(s);
  return got + s.send("hi") + static_cast<int>(r.count() + r.count("example")) + s.open();
}
