// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// toml.hpp on untrusted text, with allocation failures injected.
//
// Input: [allocation budget, 2 bytes LE] text. The budget is how many allocations succeed before every later one fails;
// 0xFFFF means no limit.
//
// Checked:
// - Only the documented errors, at a place inside the text.
// - The events are well formed: containers balance, keys and values alternate, no table has a key twice, and nesting
//   stays within data_max_depth.
// - Written back as TOML (inline tables, every string escaped) and read again, the document has the same events.
// - `to_json` gives the same document as reading it into a `json` member, and fails only for floats or memory.
// - `write_toml` writes that document, and what it wrote is read as one of the same size, which it writes the same.
// - Everything allocated is freed.

#include "fuzz_alloc.hpp"

#include <reloco/toml.hpp>

#include <set>
#include <string>
#include <vector>

namespace {

using reloco::data_kind;
using reloco::error;
using reloco::string_view;
using reloco_fuzz::alloc_state;

struct event {
  data_kind kind;
  std::uint64_t value;
  std::string text;
  bool operator==(const event &o) const { return kind == o.kind && value == o.value && text == o.text; }
};

std::vector<event> events_of(const reloco::toml_document &doc) {
  std::vector<event> all;
  std::vector<std::set<std::string>> keys; // of the open containers; arrays have none
  std::vector<bool> table;
  bool value_next = false;
  auto r = doc.reader();
  for (;;) {
    const auto e = r.next();
    RELOCO_FUZZ_CHECK_OK(e);
    if (e->kind == data_kind::end) {
      break;
    }
    event out{e->kind, e->kind == data_kind::boolean ? std::uint64_t{e->boolean} : e->value, {}};
    if (e->kind == data_kind::text || e->kind == data_kind::number_text) {
      RELOCO_FUZZ_CHECK(e->value == e->raw.size());
      const string_view t = e->text();
      out.text.assign(t.begin(), t.end());
    }
    if (e->kind == data_kind::end_object || e->kind == data_kind::end_array) {
      RELOCO_FUZZ_CHECK(!table.empty() && !value_next && table.back() == (e->kind == data_kind::end_object));
      table.pop_back();
      keys.pop_back();
    } else if (!table.empty() && table.back() && !value_next) {
      RELOCO_FUZZ_CHECK(e->kind == data_kind::text);
      RELOCO_FUZZ_CHECK(keys.back().insert(out.text).second);
      value_next = true;
    } else {
      value_next = false;
      if (e->kind == data_kind::begin_object || e->kind == data_kind::begin_array) {
        table.push_back(e->kind == data_kind::begin_object);
        keys.emplace_back();
        RELOCO_FUZZ_CHECK(table.size() <= reloco::data_max_depth);
      }
    }
    all.push_back(std::move(out));
  }
  RELOCO_FUZZ_CHECK(table.empty() && !all.empty());
  return all;
}

void write_string(std::string &out, const std::string &s) {
  static const char hex[] = "0123456789abcdef";
  out += '"';
  for (const char c : s) {
    const auto u = static_cast<unsigned char>(c);
    if (u < 0x20 || u == 0x7F || c == '"' || c == '\\') {
      out += "\\x";
      out += hex[u >> 4U];
      out += hex[u & 15U];
    } else {
      out += c;
    }
  }
  out += '"';
}

std::string as_toml(const std::vector<event> &events) {
  std::string out;
  std::vector<bool> table;
  bool value_next = false;
  for (std::size_t i = 1; i + 1 < events.size(); ++i) { // without the outermost table
    const event &e = events[i];
    const char *after = table.empty() ? "\n" : ",";
    if (e.kind == data_kind::end_object || e.kind == data_kind::end_array) {
      out += table.back() ? '}' : ']';
      table.pop_back();
      out += table.empty() ? "\n" : ",";
      continue;
    }
    if ((table.empty() || table.back()) && !value_next) {
      write_string(out, e.text);
      out += '=';
      value_next = true;
      continue;
    }
    value_next = false;
    switch (e.kind) {
    case data_kind::begin_object:
    case data_kind::begin_array:
      table.push_back(e.kind == data_kind::begin_object);
      out += table.back() ? '{' : '[';
      continue;
    case data_kind::boolean:
      out += e.value != 0 ? "true" : "false";
      break;
    case data_kind::integer:
      out += std::to_string(static_cast<std::int64_t>(e.value));
      break;
    case data_kind::unsigned_integer:
      out += std::to_string(e.value);
      break;
    case data_kind::float_bits:
      out += (e.value >> 63U) != 0 ? "-" : "";
      out += (e.value << 12U) != 0 ? "nan" : "inf";
      break;
    case data_kind::number_text:
      out += e.text;
      break;
    default:
      RELOCO_FUZZ_CHECK(e.kind == data_kind::text);
      write_string(out, e.text);
    }
    out += after;
  }
  return out;
}

bool conversion_error(error e) {
  return e == error::allocation_failed || e == error::out_of_range || e == error::unsupported_operation;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size);
  const std::uint16_t limit = in.take_u16();
  const string_view text = in.text();
  const reloco::allocator<reloco_fuzz::failing_allocator_tag> alloc;
  alloc_state = {};
  alloc_state.budget = limit == 0xFFFF ? -1 : static_cast<long>(limit);
  {
    reloco::toml_location where;
    const auto doc = reloco::toml_document::parse(text, alloc.ref(), where);
    if (!doc) {
      const error e = doc.error();
      RELOCO_FUZZ_CHECK(e == error::bad_message || e == error::already_exists || e == error::out_of_range ||
                        e == error::capacity_exceeded || e == error::allocation_failed);
      RELOCO_FUZZ_CHECK(e != error::allocation_failed || limit != 0xFFFF);
      RELOCO_FUZZ_CHECK(where.line >= 1 && where.column >= 1 && where.line + where.column <= text.size() + 2);
    } else {
      const auto events = events_of(*doc);
      const auto j = doc->to_json(alloc.ref());
      if (!j) {
        RELOCO_FUZZ_CHECK(conversion_error(j.error()));
      }
      alloc_state.budget = -1;
      const std::string again = as_toml(events);
      const auto copy = reloco::toml_document::parse(string_view(again.data(), again.size()), alloc.ref());
      RELOCO_FUZZ_CHECK_OK(copy);
      RELOCO_FUZZ_CHECK(events_of(*copy) == events);
      if (j) {
        reloco::string written(alloc.ref());
        RELOCO_FUZZ_CHECK_OK(reloco::write_toml(*j, written, alloc.ref()));
        const auto back = reloco::parse_toml(written.view(), alloc.ref());
        RELOCO_FUZZ_CHECK_OK(back);
        reloco::string twice(alloc.ref());
        RELOCO_FUZZ_CHECK_OK(reloco::write_toml(*back, twice, alloc.ref()));
        RELOCO_FUZZ_CHECK(written.view() == twice.view());
        const auto before = j->to_cbor(alloc.ref());
        const auto after = back->to_cbor(alloc.ref());
        RELOCO_FUZZ_CHECK(before.has_value() && after.has_value() && before->size() == after->size());
      }
      reloco::json direct(alloc.ref());
      const auto read = reloco::read_toml(text, direct, alloc.ref());
      if (j) {
        RELOCO_FUZZ_CHECK_OK(read);
        const auto a = j->to_cbor(alloc.ref()); // compares NaN too
        const auto b = direct.to_cbor(alloc.ref());
        RELOCO_FUZZ_CHECK(a.has_value() && b.has_value() && a->size() == b->size() &&
                          reloco_fuzz::same(a->data(), b->data(), a->size()));
      } else if (!read) {
        RELOCO_FUZZ_CHECK(conversion_error(read.error()));
      }
    }
  }
  RELOCO_FUZZ_CHECK(alloc_state.outstanding == 0);
  return 0;
}
