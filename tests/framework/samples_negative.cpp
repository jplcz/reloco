// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file samples_negative.cpp
 * @brief Tests with reloco/test_negative.hpp that fail on purpose, each in another way. See samples.cpp.
 */

#include <reloco/array.hpp>
#include <reloco/fault_injection.hpp>
#include <reloco/string_view.hpp>
#include <reloco/test_files.hpp>
#include <reloco/test_negative.hpp>
#include <reloco/vector.hpp>

#include <cstdint>
#include <cstdlib>

namespace {

using reloco::error;
using reloco::result;
using reloco::string_view;
using reloco::test::at;
using reloco::test::rejected;

constexpr reloco::array<rejected, 5> rows{{
    {"right", error::bad_message, at(1, 2)},
    {"accepted", error::bad_message},
    {"another\terror", error::timed_out},
    {"another place", error::bad_message, at(2, 1)},
    {"place does not matter", error::bad_message},
}};
constexpr reloco::array<rejected, 1> without_place{{{"no place", error::bad_message, at(1, 2)}}};

constexpr string_view text = "abcd";
constexpr string_view no_text = "";

result<void> refuses(bool yes) noexcept {
  return yes ? result<void>(reloco::unexpected(error::bad_message)) : result<void>();
}

/** Mistakes of this file. */
struct seen {};
struct not_seen {};
struct not_reached {};
int twice(int n) noexcept {
  if (RELOCO_PLANTED(seen)) {
    return n;
  }
  if (n > 100 && RELOCO_PLANTED(not_reached)) {
    return 0;
  }
  return RELOCO_PLANTED(not_seen) ? n * n : n * 2;
}

/** The folder that check_samples.cmake lets `--update` change, or one that is not there. */
string_view folder_to_update() noexcept {
  RELOCO_UNSAFE("the environment does not change while the tests run") {
    const char *const folder = std::getenv("RELOCO_SAMPLES_FOLDER");
    return folder != nullptr ? string_view(folder) : string_view("no_such_folder");
  }
}

} // namespace

RELOCO_TEST_REJECTS(rejects, all_kinds, rows) { return {refuses(row.text != "accepted"), at(1, 2)}; }

RELOCO_TEST_REJECTS(rejects, without_a_place, without_place) { return refuses(true); }

RELOCO_TEST_DAMAGED(damaged, the_good_one_is_refused, text, cut) { return refuses(true); }

RELOCO_TEST_DAMAGED(damaged, one_is_accepted, text, cut | must_notice) {
  return refuses(input.size() != 4 && input.size() != 2);
}

RELOCO_TEST_DAMAGED(damaged, a_bit_is_not_noticed, text, flip_bits | must_notice) {
  return refuses(input != text && input != "abcD");
}

RELOCO_TEST_DAMAGED(damaged, a_check_fails, text, edges) {
  RELOCO_CHECK(!input.ends_with("\xFF\x7F"));
  return refuses(false);
}

RELOCO_TEST_DAMAGED(damaged, parts_are_swapped, text, swap_parts) {
  RELOCO_CHECK_NE(input, "cdab");
  return refuses(false);
}

RELOCO_TEST_DAMAGED(damaged, nothing_to_damage, no_text, all) { return refuses(false); }

RELOCO_TEST_FILES(files, have_other_answers, "wrong_answers") {
  answer.number(static_cast<std::uint64_t>(input.size()));
  answer.text(" bytes");
}

RELOCO_TEST_FILES(update, writes_the_answers, folder_to_update()) { answer.text(input); }

RELOCO_TEST_MUST_FAIL(update, leaves_what_has_to_fail, "expected.txt == the answers") {
  const auto other = [](string_view, const reloco::test::output &answer) noexcept { answer.text("another"); };
  reloco::test::detail::check_folder(t, {__FILE__, __LINE__, {}}, folder_to_update(), other);
}

RELOCO_TEST_FILES(files, without_a_folder, "no_such_folder") { answer.text("never"); }

RELOCO_TEST_MUST_FAIL(must_fail, but_passes, "anything") { RELOCO_CHECK(true); }

RELOCO_TEST_MUST_FAIL(must_fail, says_something_else, "1 == 3") { RELOCO_CHECK_EQ(1, 2); }

RELOCO_TEST_MUST_FAIL(must_fail, is_skipped, "anything") { t.skip("not here"); }

RELOCO_TEST_NOTICES(notices, one_not, seen, not_seen) { RELOCO_CHECK_EQ(twice(2), 4); }

RELOCO_TEST_NOTICES(notices, one_is_not_reached, seen, not_reached) { RELOCO_CHECK_EQ(twice(2), 4); }

RELOCO_TEST_NOTICES(notices, fails_anyway, seen) { RELOCO_CHECK_EQ(twice(2), 5); }

RELOCO_TEST_DAMAGED(crash, of_a_damaged_one, text, cut) {
  const reloco::vector<int> none(t.allocator());
  RELOCO_CHECK(input.size() != 3 || none[0] == 0);
  return refuses(false);
}
