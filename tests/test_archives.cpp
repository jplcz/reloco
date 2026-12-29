// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// tar.hpp, cpio.hpp, zip.hpp and archive_name.hpp.

#include <gtest/gtest.h>

#include <reloco/base64.hpp>
#include <reloco/cpio.hpp>
#include <reloco/tar.hpp>
#include <reloco/zip.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace {

using reloco::error;
using reloco::span;
using reloco::string_view;
using reloco::tar_type;
using bytes = std::vector<std::byte>;

span<const std::byte> all(const bytes &b RELOCO_LIFETIMEBOUND) { return span<const std::byte>(b); }
string_view view(const std::string &s RELOCO_LIFETIMEBOUND) { return {s.data(), s.size()}; }
std::string str(string_view s) {
  std::string out;
  for (const char c : s) {
    out += c;
  }
  return out;
}
std::string str(span<const std::byte> b) { return str(string_view::from_bytes(b)); }

/** A sink that keeps everything. */
struct keeper {
  bytes out{};
  reloco::result<void> operator()(span<const std::byte> piece) noexcept {
    for (const std::byte b : piece) {
      out.push_back(b);
    }
    return {};
  }
};

TEST(ArchiveName, Safe) {
  for (const char *good : {"a", "a/b", "a/./b", "a..b/..c", "dir/", ".hidden", "\xC5\xBC"}) {
    EXPECT_TRUE(reloco::is_safe_archive_name(good)) << good;
  }
  for (const char *bad : {"", "/", "/etc/passwd", "..", "../a", "a/../../b", "a/..", "a\\..\\b", "C:x", "a\nb"}) {
    EXPECT_FALSE(reloco::is_safe_archive_name(bad)) << bad;
  }
}

std::string listing(span<const std::byte> archive, span<char> room) {
  std::string out;
  reloco::tar_reader r(archive, room);
  for (;;) {
    const auto e = r.next();
    if (!e) {
      return out + "error " + str(reloco::error_name(e.error()));
    }
    if (!*e) {
      return out;
    }
    const reloco::tar_entry &t = **e;
    out += str(t.name) + "|" + std::to_string(static_cast<int>(t.type)) + "|" + std::to_string(t.mode) + "|" +
           str(t.link) + "|" + std::to_string(t.modified) + "|" + std::to_string(t.user) + "|" + str(t.data) + "\n";
  }
}
std::string listing(const bytes &archive) {
  std::vector<char> room(256);
  return listing(all(archive), span<char>(room));
}

TEST(Tar, WritesAndReads) {
  keeper keep;
  reloco::tar_writer w(keep);
  const std::string text = "hello";
  const std::string dir(120, 'd');
  const std::string splits = dir + "/" + std::string(99, 'f');
  const std::string longer(300, 'n');
  const std::string target(101, 't');
  ASSERT_TRUE(w.add({"bin/", tar_type::directory, 0755}));
  reloco::tar_entry e{"bin/tool"};
  e.mode = 04755;
  e.modified = 1767225600;
  e.user = 3000000; // more than 7 octal digits
  ASSERT_TRUE(w.add(e, view(text).as_bytes()));
  ASSERT_TRUE(w.add({view(splits)}, view(std::string(512, 'x')).as_bytes()));
  ASSERT_TRUE(w.add({view(longer), tar_type::symbolic_link, 0777, view(target)}));
  e = {"pieces"};
  e.size = 5;
  ASSERT_TRUE(w.begin(e));
  ASSERT_TRUE(w.write(view(text).as_bytes().first(2)));
  ASSERT_TRUE(w.write(view(text).as_bytes().subspan(2)));
  ASSERT_TRUE(w.finish());
  const bytes &out = keep.out;
  EXPECT_EQ(out.size() % 512, 0U);
  EXPECT_EQ(listing(out), "bin/|5|493||0|0|\nbin/tool|0|2541||1767225600|3000000|hello\n" + splits + "|0|420||0|0|" +
                              std::string(512, 'x') + "\n" + longer + "|2|511|" + target +
                              "|0|0|\npieces|0|420||0|0|hello\n");
}

TEST(Tar, WhatCannotBeWritten) {
  const auto how = [](const reloco::tar_entry &e, std::size_t data) {
    keeper keep;
    reloco::tar_writer w(keep);
    const bytes d(data);
    const auto ok = w.add(e, all(d));
    const auto end = w.finish();
    EXPECT_EQ(ok.has_value(), end.has_value()); // it stays
    return ok ? error{} : ok.error();
  };
  EXPECT_EQ(how({"x"}, 0), error{});
  EXPECT_EQ(how({""}, 0), error::invalid_argument);
  EXPECT_EQ(how({"x/"}, 1), error::invalid_argument);
  EXPECT_EQ(how({string_view("a\0b", 3)}, 0), error::invalid_argument);
  EXPECT_EQ(how({"x", tar_type::directory}, 1), error::invalid_argument);
  EXPECT_EQ(how({"x", tar_type::other}, 0), error::invalid_argument);

  reloco::array<std::byte, 1000> small{};
  reloco::buffer_sink sink(small.as_span());
  reloco::tar_writer w(sink);
  reloco::tar_entry e{"x"};
  e.size = 3;
  ASSERT_TRUE(w.begin(e));
  EXPECT_EQ(w.finish().error(), error::invalid_state);
  reloco::buffer_sink again(small.as_span());
  reloco::tar_writer v(again);
  ASSERT_TRUE(v.add({"x"}));
  EXPECT_EQ(v.finish().error(), error::capacity_exceeded);
}

TEST(Tar, Damaged) {
  keeper keep;
  reloco::tar_writer w(keep);
  ASSERT_TRUE(w.add({"a"}, view(std::string(600, 'y')).as_bytes()));
  ASSERT_TRUE(w.finish());
  const bytes &good = keep.out;
  for (std::size_t i = 0; i < 512; ++i) {
    bytes bad = good;
    bad.at(i) ^= std::byte{1};
    EXPECT_EQ(listing(bad), "error bad_message") << i;
  }
  for (const std::size_t n : {1U, 511U, 512U, 1111U}) {
    std::vector<char> room(1);
    EXPECT_EQ(listing(all(good).first(n), span<char>(room)), "error bad_message") << n;
  }
  std::vector<char> none;
  EXPECT_EQ(listing(all(good).first(1112), span<char>(none)), listing(good)); // no padding and no end
  EXPECT_EQ(listing({}), "");

  keeper other;
  reloco::tar_writer v(other);
  const std::string name = std::string(60, 'a') + "/" + std::string(60, 'b');
  ASSERT_TRUE(v.add({view(name)}));
  const bytes &split = other.out;
  std::vector<char> room(120);
  EXPECT_EQ(listing(all(split), span<char>(room)), "error capacity_exceeded");
  room.resize(121);
  EXPECT_EQ(listing(all(split), span<char>(room)), name + "|0|420||0|0|\n");
  const auto header = reloco::read_tar_header(all(split), span<char>(room));
  ASSERT_TRUE(header && *header);
  EXPECT_EQ(str((*header)->name), name);
  EXPECT_FALSE(reloco::read_tar_header(all(bytes(512)), span<char>(room)).value());
}

TEST(Cpio, WritesAndReads) {
  keeper keep;
  for (int i = 0; i < 2; ++i) { // two archives in a row, as in an initramfs
    reloco::cpio_writer w(keep);
    ASSERT_TRUE(w.add({"dev/console", reloco::cpio_mode::character_device | 0600U, 9, 1, 0, 0, 0, 5, 1}));
    ASSERT_TRUE(w.add({"init", reloco::cpio_mode::file | 0755U}, view("#!/bin/sh").as_bytes()));
    ASSERT_TRUE(w.finish());
    keep.out.resize((keep.out.size() + 511) / 512 * 512);
  }
  const bytes &out = keep.out;
  std::string seen;
  reloco::cpio_reader r(all(out));
  for (;;) {
    const auto e = r.next();
    ASSERT_TRUE(e);
    if (!*e) {
      break;
    }
    seen += str((*e)->name) + "|" + std::to_string((*e)->mode) + "|" + std::to_string((*e)->inode) + "|" +
            std::to_string((*e)->device_major) + "|" + str((*e)->data) + "\n";
  }
  const std::string once = "dev/console|8576|9|5|\ninit|33261|2|0|#!/bin/sh\n";
  EXPECT_EQ(seen, once + once);

  keeper other;
  reloco::cpio_writer w(other);
  EXPECT_EQ(w.add({""}).error(), error::invalid_argument);
  EXPECT_EQ(w.add({"TRAILER!!!"}).error(), error::invalid_argument);
  for (std::size_t n = 1; n < 120; ++n) { // the first entry has 124 bytes
    EXPECT_EQ(reloco::cpio_reader(all(out).first(n)).next().error(), error::bad_message) << n;
  }
  bytes bad = out;
  bad.at(20) = std::byte{'g'};
  EXPECT_FALSE(reloco::cpio_reader(all(bad)).next());
}

bytes zip_of(const std::string &text) {
  keeper keep;
  std::vector<reloco::zip_slot> slots(3);
  reloco::zip_writer w(keep, span<reloco::zip_slot>(slots));
  EXPECT_TRUE(w.add("d/", {}, {040755, reloco::nullopt}));
  EXPECT_TRUE(w.add("stored", view(text).as_bytes(),
                    {0100600, reloco::civil_time::from_unix(1798550056).value_or(reloco::civil_time())}));
  bytes scratch(text.size());
  const auto work = std::make_unique<reloco::basic_deflate_workspace<10>>();
  RELOCO_UNSAFE("make_unique gives a workspace or throws") {
    EXPECT_TRUE(w.add("\xC5\xBC", view(text).as_bytes(), span<std::byte>(scratch), *work));
  }
  EXPECT_EQ(w.add("one more", {}).error(), error::capacity_exceeded);
  EXPECT_TRUE(w.finish());
  return keep.out;
}

TEST(Zip, WritesAndReads) {
  const std::string text(3000, 'z');
  bytes archive = zip_of(text);
  EXPECT_LT(archive.size(), 3500U);
  reloco::inflate_workspace work;
  for (int i = 0; i < 2; ++i) {
    const auto zip = reloco::zip_reader::open(all(archive));
    ASSERT_TRUE(zip);
    EXPECT_EQ(zip->size(), 3U);
    const auto d = zip->find("d/");
    ASSERT_TRUE(d);
    EXPECT_TRUE(d->is_directory());
    EXPECT_EQ(d->mode, 040755U);
    const auto s = zip->find("stored");
    ASSERT_TRUE(s);
    EXPECT_EQ(s->modified().value().unix_seconds(), 1798550056);
    EXPECT_FALSE(zip->find("nothing"));
    for (const char *name : {"stored", "\xC5\xBC"}) {
      const auto e = zip->find(name);
      ASSERT_TRUE(e);
      bytes out(3001);
      const auto n = zip->extract(*e, span<std::byte>(out), work);
      ASSERT_TRUE(n);
      EXPECT_EQ(str(all(out).first(*n)), text);
      EXPECT_EQ(zip->extract(*e, span<std::byte>(out).first(2999), work).error(), error::capacity_exceeded);
    }
    bytes longer(777, std::byte{'P'}); // something in front
    for (const std::byte b : archive) {
      longer.push_back(b);
    }
    archive = longer;
  }
}

TEST(Zip, Damaged) {
  const std::string text = "some text, some text, some text";
  const bytes good = zip_of(text);
  reloco::inflate_workspace work;
  for (std::size_t i = 0; i < good.size(); ++i) {
    bytes bad = good;
    bad.at(i) ^= std::byte{0x41};
    const auto zip = reloco::zip_reader::open(all(bad));
    if (!zip) {
      continue;
    }
    reloco::zip_entries entries = zip->entries();
    while (const auto e = entries.next()) {
      bytes out(100);
      const auto n = zip->extract(*e, span<std::byte>(out), work);
      EXPECT_TRUE(!n || *n == 0 || str(all(out).first(*n)) == text) << i; // CRC-32
    }
  }
  for (std::size_t n = 0; n < good.size(); ++n) {
    EXPECT_EQ(reloco::zip_reader::open(all(good).first(n)).error(), error::bad_message) << n;
  }
}

} // namespace
