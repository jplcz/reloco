// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file test_junit.ipp
 * @brief The bodies of test_junit.hpp. Included by test_junit.hpp only, see RELOCO_SHARED_PROVIDE_DEFINITIONS in
 * detail/compat.hpp.
 */

#include "array.hpp"
#include "c_file.hpp"
#include "text_diff.hpp"
#include "utf.hpp"
#include "xml.hpp"

#include <cstddef>

namespace reloco::test {

namespace detail {

/** @brief Adds @p text to @p out. What may not be in XML, such as a control character or a byte that is no UTF-8,
 * becomes `\x1b`. */
inline result<void> append_for_xml(string &out, string_view text) noexcept {
  constexpr string_view digits{"0123456789abcdef"};
  for (std::size_t i = 0; i < text.size();) {
    const utf_decoded d = decode_utf8(text, i);
    if (d.valid && ::reloco::detail::xml::is_char(d.code_point)) {
      RELOCO_RETURN_IF_ERROR(out.try_append(text.substr(i, d.length)));
      i += d.length;
      continue;
    }
    const auto byte = static_cast<unsigned char>(text[i]);
    const array<char, 4> shown{{'\\', 'x', digits[byte >> 4U], digits[byte & 15U]}};
    RELOCO_RETURN_IF_ERROR(out.try_append(string_view(shown.as_span())));
    ++i;
  }
  return {};
}

/** @brief Milliseconds as seconds: `1.042`. */
inline result<void> append_seconds(string &out, std::uint64_t millis) noexcept {
  result<void> added;
  auto append = [&](string_view s) noexcept {
    if (added) {
      added = out.try_append(s);
    }
  };
  const output to(append);
  const std::uint64_t rest = millis % 1000;
  to.number(millis / 1000);
  to.text(rest < 10 ? string_view(".00") : rest < 100 ? string_view(".0") : string_view("."));
  to.number(rest);
  return added;
}

/** @brief The first line behind `FAILED name`, which says what is wrong, for the list of failures of the CI system. */
inline string_view reason_in(string_view said RELOCO_LIFETIMEBOUND) noexcept {
  const auto begin = said.find("FAILED ");
  string_view rest = begin == string_view::npos ? said : said.substr(begin);
  (void)::reloco::detail::take_line(rest);
  return ::reloco::detail::take_line(rest).trim_ascii();
}

} // namespace detail

RELOCO_API result<void> junit_report::try_add(const test_report &one) noexcept {
  const allocator_ref memory = tests_.get_allocator();
  entry e{string(memory), string(memory), string(memory), one.end, one.millis};
  RELOCO_RETURN_IF_ERROR(e.suite.try_append(one.test.suite()));
  result<void> added;
  auto append = [&](string_view s) noexcept {
    if (added) {
      added = e.name.try_append(s);
    }
  };
  one.test.write_name(output(append), one.row);
  RELOCO_RETURN_IF_ERROR(added);
  RELOCO_RETURN_IF_ERROR(detail::append_for_xml(e.said, one.said));
  return tests_.try_push_back(std::move(e));
}

RELOCO_API void junit_report::add(const test_report &one) noexcept {
  if (added_) {
    added_ = try_add(one);
  }
}

RELOCO_API result<void> junit_report::write_to(string &out) const noexcept {
  RELOCO_RETURN_IF_ERROR(added_);
  std::uint64_t failed = 0;
  std::uint64_t skipped = 0;
  std::uint64_t millis = 0;
  for (const entry &e : tests_) {
    failed += e.end == outcome::failed ? 1U : 0U;
    skipped += e.end == outcome::skipped ? 1U : 0U;
    millis += e.millis;
  }
  string seconds(out.get_allocator());
  RELOCO_RETURN_IF_ERROR(detail::append_seconds(seconds, millis));
  string_sink sink(out);
  xml_writer w(sink, out.get_allocator(), 2);
  w.declaration().begin("testsuites").begin("testsuite");
  w.attribute("name", "reloco-test").attribute("tests", static_cast<std::uint64_t>(tests_.size()));
  w.attribute("failures", failed).attribute("errors", 0).attribute("skipped", skipped);
  w.attribute("time", seconds.view());
  for (const entry &e : tests_) {
    seconds.clear();
    RELOCO_RETURN_IF_ERROR(detail::append_seconds(seconds, e.millis));
    w.begin("testcase").attribute("classname", e.suite.view());
    w.attribute("name", e.name.view().substr(e.suite.size() + 1)).attribute("time", seconds.view());
    if (e.end == outcome::failed) {
      w.begin("failure").attribute("message", detail::reason_in(e.said.view())).text(e.said.view()).end();
    } else if (e.end == outcome::skipped) {
      w.begin("skipped").attribute("message", e.said.view().trim_ascii()).end();
    } else if (!e.said.empty()) {
      w.begin("system-out").text(e.said.view()).end();
    }
    w.end();
  }
  w.end().end();
  return w.finish();
}

RELOCO_API result<void> junit_report::write(string_view path) const noexcept {
  string text(tests_.get_allocator());
  RELOCO_RETURN_IF_ERROR(write_to(text));
  RELOCO_RETURN_IF_ERROR(text.try_append("\n"));
  string name(tests_.get_allocator());
  RELOCO_RETURN_IF_ERROR(name.try_append(path));
  auto file = owned_c_file::open(name, c_file_mode::write);
  if (!file) {
    return unexpected(file.error());
  }
  RELOCO_RETURN_IF_ERROR(file->borrow().write(text.view()));
  return file->close();
}

} // namespace reloco::test
