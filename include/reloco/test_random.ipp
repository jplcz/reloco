// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file test_random.ipp
 * @brief The bodies of test_random.hpp. Included by test_random.hpp only, see RELOCO_SHARED_PROVIDE_DEFINITIONS in
 * detail/compat.hpp.
 */

#include "inline_string.hpp"

namespace reloco::test::detail {

RELOCO_API void tell_step(const context &t, std::uint64_t number, string_view names, std::size_t n) noexcept {
  const auto line = [&](const output &out) noexcept {
    out.text("step ");
    out.number(number);
    out.text(": ");
    // `&my_list::push` is `push`. A longer name than this is cut.
    inline_string<128> name;
    auto append = [&name](string_view s) noexcept {
      (void)name.try_append(s.substr(0, name.max_size() - name.size()));
    };
    write_part(output(append), names, n);
    string_view rest = name.view();
    for (auto colon = rest.find("::"); colon != string_view::npos; colon = rest.find("::")) {
      rest = rest.substr(colon + 2);
    }
    out.text(rest);
  };
  t.tell(line);
}

} // namespace reloco::test::detail
