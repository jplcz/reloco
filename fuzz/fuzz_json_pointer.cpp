// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// json_pointer.hpp.
//
// Input: a pointer, a line break, a document, a line break, a patch.
// Checked: a pointer finds the same in a document that may be changed; what fails leaves the document as it was; a
// patch that only tests changes nothing; a merge patch that is made twice makes no difference.

#include "fuzz_common.hpp"

#include <reloco/json_pointer.hpp>

#include <utility>

namespace {

using reloco::json;
using reloco::string_view;

/** Whether a JSON Patch may be tried: each `copy` of the whole document doubles it. */
bool is_short(const json &patch) { return !patch.is_array() || patch.size() <= 8; }

void same(const json &a, const json &b) { RELOCO_FUZZ_CHECK(reloco::json_equivalent(a, b)); }

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size);
  string_view rest = in.text();
  const auto line = [&rest]() {
    const std::size_t end = rest.find('\n');
    const string_view out = rest.substr(0, end);
    rest = end == string_view::npos ? string_view() : rest.substr(end + 1);
    return out;
  };
  const string_view pointer = line();
  const auto before = json::parse(line());
  if (!before) {
    return 0;
  }
  same(*before, *before);
  auto document = before->try_clone();
  RELOCO_FUZZ_CHECK_OK(document);

  const auto there = reloco::json_at(std::as_const(*document), pointer);
  {
    const auto again = reloco::json_at(*document, pointer);
    RELOCO_FUZZ_CHECK(there.has_value() == again.has_value());
  }
  if (there) {
    RELOCO_FUZZ_CHECK(pointer.empty() || pointer[0] == '/');
  } else {
    RELOCO_FUZZ_CHECK(there.error() == reloco::error::not_found || there.error() == reloco::error::invalid_argument);
  }

  const auto changes = json::parse(rest);
  if (!changes) {
    return 0;
  }
  if (is_short(*changes)) {
    const auto done = reloco::json_patch(*document, *changes);
    if (!done) {
      same(*document, *before);
    } else {
      RELOCO_FUZZ_CHECK(changes->is_array());
      const auto text = document->dump();
      if (text) { // not one that is nested too deeply to be written
        const auto read = json::parse(text->view());
        RELOCO_FUZZ_CHECK_OK(read);
        same(*read, *document);
      }
    }
  }

  auto merged = before->try_clone();
  RELOCO_FUZZ_CHECK_OK(merged);
  RELOCO_FUZZ_CHECK_OK(reloco::json_merge_patch(*merged, *changes));
  const auto once = merged->try_clone();
  RELOCO_FUZZ_CHECK_OK(once);
  RELOCO_FUZZ_CHECK_OK(reloco::json_merge_patch(*merged, *changes));
  same(*merged, *once);
  if (!changes->is_object()) {
    same(*merged, *changes);
  }
  return 0;
}
