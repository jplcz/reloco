// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Which entry of resolve.rfacts applies to each use of the library (RELOCO_TIDY_TRACE_FACTS).
#include "lib/tinyxml.h"

unsigned use(tiny::document &d, tiny::small_vector<int, 4> &v, tiny::node_iterator it, z_stream *z) {
  tiny::document local;
  const tiny::element *r = d.root();
  d.make("a").set_name("b");
  d.clear();
  char buf[4] = {};
  const unsigned char bytes[2] = {1, 2};
  unsigned n = static_cast<unsigned>(d.find("abc", 3) + d.find('a') + tiny::copy("abc", buf, 3));
  n += static_cast<unsigned>(v[0] + *v.begin() + static_cast<int>(v.size()));
  (*it).first_child();
  n += crc32(0, bytes, 2) + static_cast<unsigned>(deflateInit(z, 1));
  return n + (r != nullptr) + (zlibVersion() != nullptr);
}
