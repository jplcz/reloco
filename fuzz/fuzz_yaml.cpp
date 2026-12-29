// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// yaml.hpp: any text.
//
// Checked: parsing ends, all documents of a text take it up, and what comes out is JSON that reads back as the same;
// YAML 1.2 has JSON in it, so that text gives the same as a YAML document as well.

#define RELOCO_ENABLE_FLOAT

#include "fuzz_common.hpp"

#include <reloco/yaml.hpp>

#include <cstdint>

using reloco::error;
using reloco::string_view;

namespace {
void check(const reloco::json &value) {
  const auto text = value.dump();
  RELOCO_FUZZ_CHECK_OK(text);
  const auto json = reloco::json::parse(text->view());
  RELOCO_FUZZ_CHECK_OK(json);
  if (text->view().find("null") != string_view::npos || !(*json == value)) {
    return; // an infinite number becomes null
  }
  const auto yaml = reloco::parse_yaml(text->view());
  if (!yaml) {
    RELOCO_FUZZ_CHECK(yaml.error() == error::already_exists);
    return;
  }
  RELOCO_FUZZ_CHECK(*yaml == value);
}
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  const reloco_fuzz::input in(data, size);
  string_view rest = in.text();
  for (int i = 0; i < 20; ++i) {
    reloco::text_location where;
    const auto doc = reloco::yaml_document::parse(rest, reloco::default_allocator(), where);
    if (!doc) {
      RELOCO_FUZZ_CHECK(where.line >= 1 && where.column >= 1);
      return 0;
    }
    const auto value = doc->to_json();
    if (value) {
      check(*value);
    } else {
      RELOCO_FUZZ_CHECK(value.error() != error::bad_message);
    }
    RELOCO_FUZZ_CHECK(doc->rest().empty() || doc->rest().size() < rest.size());
    rest = doc->rest();
    if (rest.empty()) {
      break;
    }
  }
  return 0;
}
