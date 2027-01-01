// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// json_schema.hpp: a schema and a document from the input, with a zero byte between them. Both ways to ask have the
// same answer, and where something is wrong there is something in the document.

#include "fuzz_common.hpp"

#include <reloco/json_pointer.hpp>
#include <reloco/json_schema.hpp>

#include <cstddef>
#include <cstdint>
#include <string>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  const std::string all(data, data + size);
  const std::size_t middle = all.find('\0');
  if (middle == std::string::npos) {
    return 0;
  }
  const reloco::string_view text(all.data(), all.size());
  const auto schema = reloco::json::parse(text.substr(0, middle));
  const auto document = reloco::json::parse(text.substr(middle + 1));
  if (!schema || !document) {
    return 0;
  }
  const auto s = reloco::json_schema::compile(*schema);
  if (!s) {
    return 0;
  }
  reloco::json_schema_limits limits;
  limits.max_steps = 100000;
  const auto good = s->accepts(*document, reloco::default_allocator(), limits);
  const auto verdict = s->check(*document, reloco::default_allocator(), limits);
  RELOCO_FUZZ_CHECK(good.has_value() == verdict.has_value() && (!good || *good == verdict->valid));
  if (!good) {
    return 0;
  }
  if (!verdict->valid) {
    // A property whose name is wrong is named, too; of two with the same name, only the last one is found.
    RELOCO_FUZZ_CHECK(reloco::json_at(*document, verdict->instance.view()));
    RELOCO_FUZZ_CHECK(!verdict->schema.view().empty());
  }
  return 0;
}
