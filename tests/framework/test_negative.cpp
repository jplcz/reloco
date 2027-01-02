// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file test_negative.cpp
 * @brief Tests with reloco/test_negative.hpp that hold: what the TOML parser refuses and where, damaged files of two
 * formats, and the damages themselves. Those that fail are in samples_negative.cpp.
 */

#include <reloco/array.hpp>
#include <reloco/c_file.hpp>
#include <reloco/fault_injection.hpp>
#include <reloco/inflate.hpp>
#include <reloco/picture.hpp>
#include <reloco/png.hpp>
#include <reloco/posix/filesystem.hpp>
#include <reloco/string.hpp>
#include <reloco/string_view.hpp>
#include <reloco/test_faults.hpp>
#include <reloco/test_files.hpp>
#include <reloco/test_negative.hpp>
#include <reloco/toml.hpp>
#include <reloco/unique_ptr.hpp>
#include <reloco/vector.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>

namespace {

using reloco::error;
using reloco::result;
using reloco::span;
using reloco::string_view;
using reloco::test::at;
using reloco::test::rejected;
namespace damages = reloco::test::damages;
namespace made = reloco::test::detail;

constexpr reloco::array<rejected, 9> bad_toml{{
    {"a = ", error::bad_message, at(1, 5)},
    {"a = 1\nb = \n", error::bad_message, at(2, 5)},
    {"a = 1\na = 2\n", error::already_exists, at(2, 1)},
    {"a = 012\n", error::bad_message, at(1, 5)},
    {"a = \"\\q\"\n", error::bad_message, at(1, 6)},
    {"a = [1 2]\n", error::bad_message, at(1, 8)},
    {"a = 99999999999999999999\n", error::out_of_range},
    {"a = 1 # \x01\n", error::bad_message, at(1, 9)},
    {"[a", error::bad_message},
}};

/** A table with rows of its own. */
struct bad_number {
  string_view name;
  string_view text;
  error why;
};
constexpr reloco::array<bad_number, 2> bad_numbers{{
    {"empty", "", error::invalid_argument},
    {"too large", "256", error::out_of_range},
}};

constexpr string_view good_toml = "title = 'x' # note\n[a.b]\nc = [1, -2]\nd = \"\\u0041\"\n[[e]]\nf = 2023-02-28\n";

/** Two rows of two pixels with 24 bits. */
constexpr reloco::array<std::uint8_t, 79> good_png{{
    0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52,
    0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x02, 0x08, 0x02, 0x00, 0x00, 0x00, 0xFD, 0xD4, 0x9A,
    0x73, 0x00, 0x00, 0x00, 0x16, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9C, 0x63, 0x10, 0x50, 0x30, 0x70,
    0x08, 0x48, 0x60, 0x28, 0x68, 0x98, 0xB0, 0x60, 0xC3, 0x01, 0x00, 0x18, 0x1E, 0x04, 0xE1, 0xCC,
    0x7D, 0xF2, 0xB4, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82,
}};

/** What unpacking needs, which is too large for the stack. */
struct png_memory {
  reloco::inflate_workspace work;
};

constexpr reloco::array<std::uint8_t, 9> nine{{0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99}};

/** The bytes after damage number @p n. */
void damaged(const reloco::test::context &t, reloco::vector<std::byte> &out, reloco::test::damage_kinds kinds,
             std::size_t n) noexcept {
  RELOCO_REQUIRE_OK(out.try_assign(nine.as_span().as_bytes()));
  const std::size_t left = made::do_damage(out, kinds, n);
  out.truncate(left);
}

/** The mistakes that `sum` can have. */
namespace mistake {
struct forgets_the_last {};
struct counts_from_one {};
} // namespace mistake
int sum(span<const int> numbers) noexcept {
  int all = RELOCO_PLANTED(mistake::counts_from_one) ? 1 : 0;
  for (const int n : RELOCO_PLANTED(mistake::forgets_the_last) ? numbers.first(numbers.size() - 1) : numbers) {
    all += n;
  }
  return all;
}

} // namespace

RELOCO_TEST_REJECTS(toml, refuses, bad_toml) {
  reloco::toml_location where;
  const auto doc = reloco::toml_document::parse(row.text, t.allocator(), where);
  return {doc, at(where.line, where.column)};
}

/** Says whether @p input is a TOML document, or where it is none. */
void say_what_is_wrong(string_view input, reloco::allocator_ref memory, const reloco::test::output &answer) noexcept {
  reloco::toml_location where;
  const auto doc = reloco::toml_document::parse(input, memory, where);
  if (doc) {
    answer.text("accepted");
    return;
  }
  reloco::test::show<reloco::test::text_place>::write(answer, at(where.line, where.column));
  answer.text(": ");
  answer.text(reloco::error_name(doc.error()));
}

RELOCO_TEST_FILES(toml, says_where_it_is_wrong, "broken_toml") { say_what_is_wrong(input, t.allocator(), answer); }

/** That the framework reads the folder is no step of the test, so no fault can happen there. */
RELOCO_TEST_EVERY_FAULT(files, are_read_in_peace) {
  const auto body = [&t](string_view input, const reloco::test::output &answer) noexcept {
    say_what_is_wrong(input, t.calm_allocator(), answer);
  };
  reloco::test::detail::check_folder(t, {__FILE__, __LINE__, {}}, "broken_toml", body);
  RELOCO_CHECK_EQ(t.faults().steps(), 0U);
  RELOCO_CHECK_EQ(t.faults().step("the only one").has_value(), t.round().failing.count == 0);
}

RELOCO_TEST_REJECTS(numbers, refused, bad_numbers) { return row.text.template try_parse<std::uint8_t>(); }

RELOCO_TEST_DAMAGED(toml, survives, good_toml, all) {
  const auto doc = reloco::toml_document::parse(input, t.allocator());
  if (doc) {
    RELOCO_CHECK_OK(doc->to_json(t.allocator()));
  }
  return doc;
}

RELOCO_TEST_DAMAGED(png, notices_every_change, good_png, all | must_notice) { return reloco::png_reader::open(input); }

RELOCO_TEST_DAMAGED(png, is_right_if_it_is_read, good_png, flip_bits | edges) {
  const auto work = reloco::unique_ptr<png_memory>::try_allocate(t.calm_allocator());
  const auto file = reloco::png_reader::open(input);
  if (!file || !RELOCO_CHECK_OK(work)) {
    return file;
  }
  reloco::vector<std::byte> room(t.allocator());
  RELOCO_CHECK_EQ(file->width(), 2);
  RELOCO_CHECK_OK(room.try_resize(file->room(reloco::picture_format::bgra8)));
  return file;
}

RELOCO_TEST(damages, are_counted) {
  const auto count = [](std::size_t size, reloco::test::damage_kinds kinds) noexcept {
    return made::count_damages(size, kinds);
  };
  RELOCO_CHECK_EQ(count(9, damages::cut), 9);
  RELOCO_CHECK_EQ(count(9, damages::flip_bits), 72);
  RELOCO_CHECK_EQ(count(9, damages::edges), 9 * 5 + 8 * 8 + 6 * 8 + 2 * 8);
  RELOCO_CHECK_EQ(count(9, damages::swap_parts), 8 + 3 + 1);
  RELOCO_CHECK_EQ(count(9, damages::all), 9 + 72 + 173 + 12);
  RELOCO_CHECK_EQ(count(1, damages::all), 1 + 8 + 5);
  RELOCO_CHECK_EQ(count(0, damages::all), 0);
}

RELOCO_TEST(damages, are_done) {
  reloco::vector<std::byte> v(t.allocator());
  damaged(t, v, damages::cut, 0);
  RELOCO_CHECK_EQ(v.size(), 0);
  damaged(t, v, damages::cut, 8);
  RELOCO_CHECK_EQ(v.size(), 8);
  damaged(t, v, damages::flip_bits, 11);
  RELOCO_CHECK_EQ(v[1], std::byte{0x22 ^ 8});
  damaged(t, v, damages::swap_parts, 9); // the second pair of two bytes
  RELOCO_CHECK_EQ(v, (reloco::array<std::byte, 9>{{std::byte{0x11}, std::byte{0x22}, std::byte{0x55}, std::byte{0x66},
                                                   std::byte{0x33}, std::byte{0x44}, std::byte{0x77}, std::byte{0x88},
                                                   std::byte{0x99}}}));
}

RELOCO_TEST(damages, are_in_a_block_of_their_size) {
  // So AddressSanitizer sees who reads behind it.
  reloco::vector<std::byte> v(t.allocator());
  RELOCO_REQUIRE_OK(v.try_reserve(100));
  RELOCO_CHECK_OK(made::make_exact(v, nine.as_span().as_bytes()));
  RELOCO_CHECK_EQ(v.capacity(), nine.size());
  RELOCO_CHECK_EQ(v, nine.as_span().as_bytes());
}

RELOCO_TEST(damages, have_edges_in_both_orders) {
  // Each number of 2 bytes, at the first place: those of one byte come before them.
  constexpr reloco::array<std::uint16_t, 8> expected{{0, 0xFFFF, 0x7FFF, 0x8000, 0x0001, 0xFF7F, 0x0080, 0x0100}};
  std::size_t n = 9 * 5;
  for (const std::uint16_t edge : expected) {
    reloco::vector<std::byte> v(t.allocator());
    damaged(t, v, damages::edges, n);
    RELOCO_CHECK_EQ(v[0], static_cast<std::byte>(edge >> 8U), "edge", edge);
    RELOCO_CHECK_EQ(v[1], static_cast<std::byte>(edge & 0xFFU), "edge", edge);
    RELOCO_CHECK_EQ(v[2], std::byte{0x33});
    ++n;
  }
}

RELOCO_TEST_MUST_FAIL(checks, of_a_helper, "only positive ones") {
  const auto is_positive = [&t](int n) noexcept { RELOCO_CHECK_GT(n, 0, "only positive ones"); };
  is_positive(1);
  is_positive(-1);
}

RELOCO_TEST_MUST_FAIL(checks, of_lost_memory, "1 block with 4 bytes") {
  RELOCO_UNSAFE("the block stays reachable until the program ends, which is what this is about") {
    static std::atomic<void *> kept{nullptr};
    if (const auto block = t.allocator().allocate(4, 4)) {
      kept.store(block->ptr);
    }
  }
}

#if RELOCO_HAS_POSIX_OS
namespace {

/** Answers with the first line. */
void first_line(string_view input, const reloco::test::output &answer) noexcept {
  answer.text(input.substr(0, input.find('\n')));
}

/** A folder that is gone afterwards. */
class RELOCO_OWNER own_folder {
public:
  explicit own_folder(const reloco::test::context &t RELOCO_LIFETIMEBOUND) noexcept : path_(t.calm_allocator()) {
    RELOCO_UNSAFE("the environment does not change while the tests run, and mkdtemp writes only into the text") {
      const char *const place = std::getenv("TMPDIR");
      RELOCO_REQUIRE_OK(
          path_.try_append_all(string_view(place != nullptr ? place : "/tmp"), string_view("/reloco_test_XXXXXX")));
      RELOCO_REQUIRE(::mkdtemp(path_.data()) != nullptr);
    }
  }
  own_folder(const own_folder &) = delete;
  own_folder &operator=(const own_folder &) = delete;
  ~own_folder() {
    for (const string_view name : {"a", "b", ".hidden", "expected.txt"}) {
      if (const auto path = file(name)) {
        (void)reloco::posix::remove_file(*path);
      }
    }
    (void)reloco::posix::remove_directory(path_);
  }

  [[nodiscard]] string_view path() const noexcept RELOCO_LIFETIMEBOUND { return path_.view(); }
  [[nodiscard]] result<reloco::string> file(string_view name) const noexcept {
    reloco::string path(path_.get_allocator());
    RELOCO_RETURN_IF_ERROR(path.try_append_all(path_.view(), string_view("/"), name));
    return path;
  }
  void write(const reloco::test::context &t, string_view name, string_view text) const noexcept {
    const auto path = file(name);
    RELOCO_REQUIRE_OK(path);
    auto f = reloco::owned_c_file::open(*path, reloco::c_file_mode::write);
    RELOCO_REQUIRE_OK(f);
    RELOCO_CHECK_OK(f->borrow().write(text));
    RELOCO_CHECK_OK(f->close());
  }

private:
  reloco::string path_;
};

} // namespace

RELOCO_TEST_MUST_FAIL(files, see_a_new_one, "    +==== new.txt\n") {
  made::check_folder(t, {__FILE__, __LINE__, {}}, "new_and_gone", first_line);
}
RELOCO_TEST_MUST_FAIL(files, see_one_that_is_gone, "    -==== gone.txt\n") {
  made::check_folder(t, {__FILE__, __LINE__, {}}, "new_and_gone", first_line);
}

RELOCO_TEST(files, are_updated) {
  const own_folder folder(t);
  folder.write(t, "expected.txt", "");
  folder.write(t, ".hidden", "of an editor");
  const auto failures = [&](bool update) noexcept {
    const auto ignore = [](string_view) noexcept {};
    reloco::test::test_round round;
    round.update = update;
    const reloco::test::context inner(t.which(), reloco::test::output(ignore), t.calm_allocator(), round);
    made::check_folder(inner, {__FILE__, __LINE__, {}}, folder.path(), first_line);
    return inner.failures();
  };
  RELOCO_CHECK_EQ(failures(false), 1, "there are no files");
  folder.write(t, "b", "two\n");
  folder.write(t, "a", "one\nmore");
  RELOCO_CHECK_EQ(failures(false), 1, "the answers are not expected");
  RELOCO_CHECK_EQ(failures(true), 0);
  RELOCO_CHECK_EQ(failures(false), 0);
  const auto path = folder.file("expected.txt");
  RELOCO_REQUIRE_OK(path);
  const auto file = reloco::owned_c_file::open(*path, reloco::c_file_mode::read);
  RELOCO_REQUIRE_OK(file);
  reloco::vector<std::byte> bytes(t.allocator());
  RELOCO_CHECK_OK(file->borrow().read_to_end(bytes));
  RELOCO_CHECK_EQ(string_view::from_bytes(span<const std::byte>(bytes)), "==== a\none\n==== b\ntwo\n");

  folder.write(t, "expected.txt", "==== a\r\none\r\n==== b\r\ntwo\r\n");
  RELOCO_CHECK_EQ(failures(false), 0, "an editor of Windows wrote it");
  folder.write(t, "b", "three\n");
  RELOCO_CHECK_EQ(failures(false), 1);
}
#endif

RELOCO_TEST_NOTICES(sum, of_numbers, mistake::forgets_the_last, mistake::counts_from_one) {
  constexpr reloco::array<int, 3> numbers{{1, 2, 3}};
  RELOCO_CHECK_EQ(sum(numbers), 6);
}
