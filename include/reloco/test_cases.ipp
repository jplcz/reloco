// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file test_cases.ipp
 * @brief The bodies of test_cases.hpp. Included by test_cases.hpp only, see RELOCO_SHARED_PROVIDE_DEFINITIONS in
 * detail/compat.hpp.
 */

namespace reloco::test::detail {

RELOCO_API void describe_type(const output &out, string_view names, std::size_t n) noexcept {
  out.text("T is ");
  // The name begins behind comma number n. Those within brackets belong to a type, as in `map<int, long>`.
  std::size_t depth = 0;
  std::size_t commas = 0;
  std::size_t begin = 0;
  std::size_t end = names.size();
  for (std::size_t i = 0; i < names.size(); ++i) {
    const char c = names[i];
    if (c == '<' || c == '(' || c == '[' || c == '{') {
      ++depth;
    } else if ((c == '>' || c == ')' || c == ']' || c == '}') && depth != 0) {
      --depth;
    } else if (c == ',' && depth == 0) {
      ++commas;
      if (commas == n) {
        begin = i + 1;
      } else if (commas == n + 1) {
        end = i;
        break;
      }
    }
  }
  string_view name = names.substr(begin, end - begin);
  while (name.starts_with(" ")) {
    name = name.substr(1);
  }
  out.text(name);
}

} // namespace reloco::test::detail
