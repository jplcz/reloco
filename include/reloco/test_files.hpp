// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file test_files.hpp
 * @brief A test over a folder of files, whose answers are in a file beside them: for the messages of a parser.
 *
 * @code
 * RELOCO_TEST_FILES(toml, says_what_is_wrong, "broken_toml") {   // the folder beside this source file
 *   reloco::toml_location where;
 *   const auto doc = reloco::toml_document::parse(input, t.allocator(), where);
 *   answer.text(doc ? "accepted" : reloco::error_name(doc.error()));
 * }
 * @endcode
 *
 * The answers are compared with `expected.txt` of the folder, and differences are printed as a patch. `my_tests
 * --update` writes that file again, and a person looks at what has changed. See docs/testing.md.
 */

#include "detail/compat.hpp"

#if RELOCO_HAS_STDIO

#include "function_ref.hpp"
#include "lifetime.hpp"
#include "string_view.hpp"
#include "test.hpp"

namespace reloco::test::detail {

/** @brief Runs @p body for each file of @p folder, and compares its answers, or writes them with `--update`. A relative
 * folder is one beside the source file of the test. */
RELOCO_EXPORT RELOCO_API void check_folder(const context &t, place where, string_view folder,
                                           function_ref<void(string_view input, const output &answer)> body) noexcept;

} // namespace reloco::test::detail

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "test_files.ipp"
#endif

/**
 * @def RELOCO_TEST_FILES(suite, name, folder)
 * @brief A test whose body runs for each file of @p folder. It gets its content as `input`, and writes what it has to
 * say about it to `answer`, a `reloco::test::output`.
 */
#define RELOCO_TEST_FILES(suite, name, folder)                                                                         \
  static void reloco_body_##suite##_##name(const ::reloco::test::context &t, ::reloco::string_view input,              \
                                           const ::reloco::test::output &answer);                                      \
  RELOCO_TEST(suite, name) {                                                                                           \
    const auto reloco_body = [&t](::reloco::string_view input, const ::reloco::test::output &answer) noexcept {        \
      reloco_body_##suite##_##name(t, input, answer);                                                                  \
    };                                                                                                                 \
    ::reloco::test::detail::check_folder(t, {__FILE__, __LINE__, {}}, folder, reloco_body);                            \
  }                                                                                                                    \
  static void reloco_body_##suite##_##name([[maybe_unused]] const ::reloco::test::context &t,                          \
                                           [[maybe_unused]] ::reloco::string_view input,                               \
                                           [[maybe_unused]] const ::reloco::test::output &answer)

#endif
