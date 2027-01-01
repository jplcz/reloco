// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// xml.hpp and xml_document.hpp: the input is a document or none, for the reader and for the tree alike, and what the
// writer writes of its pieces is read as the same pieces.

#include "fuzz_common.hpp"

#include <reloco/xml.hpp>
#include <reloco/xml_document.hpp>

#include <cstddef>
#include <cstdint>
#include <string>

namespace {

using reloco::string_view;
using reloco::xml_kind;

std::string str(string_view s) {
  std::string out;
  for (const char c : s) {
    out += c;
  }
  return out;
}
std::string str(const reloco::xml_text &t) {
  std::string out;
  t.each_piece([&out](string_view piece) {
    out += str(piece);
    return true;
  });
  RELOCO_FUZZ_CHECK(out.size() == t.size() && t == string_view(out));
  return out;
}
std::string written(const reloco::xml_name &n) {
  return n.prefix.empty() ? str(n.local) : str(n.prefix) + ":" + str(n.local);
}
std::string named(const reloco::xml_name &n) { return str(n.space) + "}" + str(n.local); }

string_view view(const std::string &s) { return s; }

/** All of a document in one text, and written again to @p w. Text that is in several pieces is one. */
bool read_all(const std::string &text, std::string &all, reloco::xml_writer *w) {
  reloco::xml_reader r(text);
  std::string open;
  for (;;) {
    const auto n = r.next();
    if (!n) {
      RELOCO_FUZZ_CHECK(!r.next() && r.offset() <= text.size() && r.line() <= text.size() + 1);
      return false;
    }
    if (n->kind != xml_kind::text && !open.empty()) {
      all += "[" + open + "]";
      open.clear();
    }
    switch (n->kind) {
    case xml_kind::end:
      return true;
    case xml_kind::start_element:
      all += "<" + named(n->name);
      if (w != nullptr) {
        const std::string name = written(n->name);
        w->begin(view(name));
      }
      for (const auto &d : r.declarations()) {
        if (w != nullptr) {
          const std::string name = d.prefix.empty() ? std::string("xmlns") : "xmlns:" + str(d.prefix);
          const std::string space = str(d.space);
          w->attribute(view(name), view(space));
        }
      }
      for (const auto &a : r.attributes()) {
        all += " " + named(a.name) + "=" + str(a.value);
        if (w != nullptr) {
          const std::string name = written(a.name);
          const std::string value = str(a.value);
          w->attribute(view(name), view(value));
        }
      }
      break;
    case xml_kind::end_element:
      all += "/" + named(n->name);
      if (w != nullptr) {
        w->end();
      }
      break;
    case xml_kind::text:
      open += str(n->text);
      if (w != nullptr) {
        const std::string value = str(n->text);
        w->text(view(value));
      }
      break;
    case xml_kind::comment:
      all += "#" + str(n->text);
      if (w != nullptr) {
        const std::string value = str(n->text);
        w->comment(view(value));
      }
      break;
    case xml_kind::instruction:
      all += "?" + str(n->name.local) + "=" + str(n->text);
      if (w != nullptr) {
        const std::string value = str(n->text);
        w->instruction(n->name.local, view(value));
      }
      break;
    }
  }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  const std::string text(data, data + size);
  reloco::string again;
  reloco::string_sink sink(again);
  reloco::xml_writer w(sink);
  std::string all;
  const bool good = read_all(text, all, &w);
  const auto tree = reloco::xml_document::try_parse(text);
  RELOCO_FUZZ_CHECK(good == tree.has_value());
  if (!good) {
    return 0;
  }
  RELOCO_FUZZ_CHECK(w.finish().has_value());
  const std::string written_again = str(again.view());
  std::string same;
  RELOCO_FUZZ_CHECK(read_all(written_again, same, nullptr) && same == all);

  std::size_t elements = 1;
  auto at = tree->root();
  for (;;) { // all of them, without a stack
    auto next = at.first_child();
    for (auto up = reloco::optional<reloco::xml_element>(at); !next && up; up = up->parent()) {
      next = up->next();
    }
    if (!next) {
      break;
    }
    at = *next;
    ++elements;
  }
  RELOCO_FUZZ_CHECK(elements == tree->size());
  return 0;
}
