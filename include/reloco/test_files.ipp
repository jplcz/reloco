// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file test_files.ipp
 * @brief The bodies of test_files.hpp: reads a folder and its expected answers. Included by test_files.hpp only, see
 * RELOCO_SHARED_PROVIDE_DEFINITIONS in detail/compat.hpp.
 */

#include "c_file.hpp"
#include "optional.hpp"
#include "posix/filesystem.hpp"
#include "span.hpp"
#include "string.hpp"
#include "test_negative.hpp"
#include "text_diff.hpp"
#include "vector.hpp"

#include <cstddef>

namespace reloco::test::detail {

/** @brief What stands before the name of a file in `expected.txt`. */
inline constexpr string_view file_mark{"==== "};
inline constexpr string_view expected_name{"expected.txt"};

/** @brief The path of @p folder; a relative one begins at the folder of the source file @p source. */
inline result<string> folder_path(string_view source, string_view folder,
                                  allocator_ref memory RELOCO_LIFETIMEBOUND) noexcept {
  string path(memory);
  const bool is_absolute = folder.starts_with("/") || folder.starts_with("\\") || folder.substr(0, 2).ends_with(":");
  if (!is_absolute) {
    string_view parent;
    for (std::size_t n = 0; n < source.size(); ++n) {
      if (source[n] == '/' || source[n] == '\\') {
        parent = source.substr(0, n + 1);
      }
    }
    RELOCO_RETURN_IF_ERROR(path.try_append(parent));
  }
  RELOCO_RETURN_IF_ERROR(path.try_append_all(folder, string_view("/")));
  return path;
}

/** @brief All bytes of the file @p name in @p folder. */
inline result<vector<std::byte>> read_file(string_view folder, string_view name,
                                           allocator_ref memory RELOCO_LIFETIMEBOUND) noexcept {
  string path(memory);
  RELOCO_RETURN_IF_ERROR(path.try_append_all(folder, name));
  auto file = owned_c_file::open(path, c_file_mode::read);
  if (!file) {
    return unexpected(file.error());
  }
  vector<std::byte> bytes(memory);
  const auto size = file->borrow().read_to_end(bytes);
  if (!size) {
    return unexpected(size.error());
  }
  return bytes;
}

/** @brief The names after the marks in @p expected. */
inline result<void> names_in(string_view expected, vector<string> &names) noexcept {
  while (!expected.empty()) {
    const string_view line = ::reloco::detail::take_line(expected);
    if (line.starts_with(file_mark) && line.ends_with("\n")) {
      string name(names.get_allocator());
      RELOCO_RETURN_IF_ERROR(name.try_append(line.substr(file_mark.size(), line.size() - file_mark.size() - 1)));
      RELOCO_RETURN_IF_ERROR(names.try_push_back(std::move(name)));
    }
  }
  return {};
}

/** @brief The names of the files in the folder, sorted. Hidden ones and folders do not count. Where reloco cannot list
 * a folder, as on Windows, they are those that @p expected already has. */
inline result<void> find_files([[maybe_unused]] const string &folder, [[maybe_unused]] string_view expected,
                               vector<string> &names) noexcept {
#if RELOCO_HAS_POSIX_OS
  auto listed = posix::directory::open(folder);
  if (!listed) {
    return unexpected(listed.error());
  }
  for (;;) {
    const auto entry = listed->next();
    if (!entry) {
      return unexpected(entry.error());
    }
    if (!entry->has_value()) {
      break;
    }
    const string_view found = (*entry)->name();
    if ((*entry)->kind() == file_kind::directory || found.starts_with(".") || found == expected_name) {
      continue;
    }
    string name(names.get_allocator());
    RELOCO_RETURN_IF_ERROR(name.try_append(found));
    RELOCO_RETURN_IF_ERROR(names.try_push_back(std::move(name)));
  }
#else
  RELOCO_RETURN_IF_ERROR(names_in(expected, names));
#endif
  span<string>(names).sort_unstable_by([](const string &a, const string &b) noexcept { return a.view() < b.view(); });
  return {};
}

/** @brief Adds @p text to @p to without the `\r` before the ends of lines, which an editor, git or the input may have
 * put there. Both sides of the comparison go through this, so that `--update` writes what is equal the next time. */
inline result<void> append_lines(string &to, string_view text) noexcept {
  while (!text.empty()) {
    string_view line = ::reloco::detail::take_line(text);
    const bool ends = line.ends_with("\n");
    line = ends ? line.substr(0, line.size() - 1) : line;
    while (ends && line.ends_with("\r")) {
      line = line.substr(0, line.size() - 1);
    }
    RELOCO_RETURN_IF_ERROR(to.try_append_all(line, ends ? string_view("\n") : string_view()));
  }
  return {};
}

/** @brief Reads `expected.txt`. */
inline result<void> read_expected(string_view folder, string &to) noexcept {
  const auto bytes = read_file(folder, expected_name, to.get_allocator());
  return bytes ? append_lines(to, string_view::from_bytes(span<const std::byte>(*bytes)))
               : result<void>(unexpected(bytes.error()));
}

/** @brief What @p work gives. It is the work of the framework, so no fault point in it is a step of the test. */
template <typename Work> auto calmly(const context &t, Work &&work) noexcept {
  const auto calm = t.faults().pause();
  return work();
}

/** @brief Adds the name of a file and the answer for it to @p all. */
inline result<void> add_answer(const context &t, string_view folder, const string &name, string &all,
                               function_ref<void(string_view, const output &)> body) noexcept {
  RELOCO_RETURN_IF_ERROR(all.try_append_all(file_mark, name.view(), string_view("\n")));
  const auto bytes = calmly(t, [&]() noexcept { return read_file(folder, name.view(), all.get_allocator()); });
  if (!bytes) {
    const string_view why = error_name(bytes.error());
    return all.try_append_all(string_view("(cannot be read: "), why, string_view(")\n"));
  }
  vector<std::byte> input(all.get_allocator());
  RELOCO_RETURN_IF_ERROR(make_exact(input, *bytes));
  result<void> added;
  bool ends_a_line = true;
  auto add = [&](string_view s) noexcept {
    if (added && !s.empty()) {
      added = all.try_append(s);
      ends_a_line = s.ends_with("\n");
    }
  };
  body(string_view::from_bytes(span<const std::byte>(input)), output(add));
  return !added || ends_a_line ? added : all.try_append("\n");
}

/** @brief Writes `expected.txt`. */
inline result<void> write_expected(string_view folder, const string &text) noexcept {
  string path(text.get_allocator());
  RELOCO_RETURN_IF_ERROR(path.try_append_all(folder, expected_name));
  auto file = owned_c_file::open(path, c_file_mode::write);
  if (!file) {
    return unexpected(file.error());
  }
  RELOCO_RETURN_IF_ERROR(file->borrow().write(text.view()));
  return file->close();
}

/**
 * @brief Makes one text of all answers, with the name of its file before each, and compares it with `expected.txt`.
 *
 * As the names are part of the text, a file that is new or gone is a difference like any other, and one patch shows all
 * of them.
 */
RELOCO_API void check_folder(const context &t, place where, string_view folder,
                             function_ref<void(string_view input, const output &answer)> body) noexcept {
  const allocator_ref memory = t.calm_allocator();
  const auto is_ok = [&](string_view said, const auto &value) noexcept {
    place here = where;
    here.said = said;
    return t.ok<plain_printer>(here, value, folder);
  };
  const auto path = folder_path(where.file, folder, memory);
  if (!is_ok("the path of the folder", path)) {
    return;
  }
  string expected(memory);
  const auto read = calmly(t, [&]() noexcept { return read_expected(path->view(), expected); });
  if (!t.round().update && !is_ok("expected.txt (--update writes it)", read)) {
    return;
  }
  vector<string> names(memory);
  if (!is_ok("the list of files", calmly(t, [&]() noexcept { return find_files(*path, expected.view(), names); }))) {
    return;
  }
  if (names.empty()) {
    t.fail<plain_printer>(where, "there are no files in the folder", folder);
    return;
  }
  string as_given(memory);
  for (const string &name : names) {
    if (!is_ok("the answer", add_answer(t, path->view(), name, as_given, body))) {
      return;
    }
  }
  string all(memory);
  if (!is_ok("the answers", append_lines(all, as_given.view()))) {
    return;
  }
  if (!t.round().update) {
    where.said = "expected.txt, the answers";
    (void)t.compare<plain_printer, op::equal>(where, expected, all, folder);
  } else if (!t.failed() && (!read || all.view() != expected.view())) {
    (void)is_ok("writing expected.txt", calmly(t, [&]() noexcept { return write_expected(path->view(), all); }));
  }
}

} // namespace reloco::test::detail
