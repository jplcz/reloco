// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// tar.hpp, cpio.hpp and zip.hpp: any bytes as an archive, and archives of any files.
//
// Checked: reading ends, and what it gives lies in the archive; what is written is read back the same.

#include "fuzz_common.hpp"

#include <reloco/cpio.hpp>
#include <reloco/tar.hpp>
#include <reloco/zip.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

using reloco::error;
using reloco::span;
using reloco::string_view;
using bytes = std::vector<std::byte>;

namespace {

unsigned touch(span<const std::byte> data) {
  unsigned sum = 0;
  for (const std::byte b : data) {
    sum += std::to_integer<unsigned>(b);
  }
  return sum;
}
unsigned touch(string_view text) { return touch(text.as_bytes()) + (reloco::is_safe_archive_name(text) ? 1U : 0U); }

void read_tar(span<const std::byte> archive, std::size_t room_size) {
  std::vector<char> room(room_size);
  const span<char> to(room.data(), room.size());
  (void)reloco::read_tar_header(archive, to);
  reloco::tar_reader r(archive, to);
  volatile unsigned sink = 0;
  for (std::size_t n = 0;; ++n) {
    RELOCO_FUZZ_CHECK(n <= archive.size() / reloco::tar_block_size);
    const auto e = r.next();
    if (!e || !*e) {
      return;
    }
    RELOCO_FUZZ_CHECK((*e)->data.size() == (*e)->size);
    sink = sink + touch((*e)->name) + touch((*e)->link) + touch((*e)->data);
  }
}
void read_cpio(span<const std::byte> archive) {
  reloco::cpio_reader r(archive);
  volatile unsigned sink = 0;
  for (std::size_t n = 0;; ++n) {
    RELOCO_FUZZ_CHECK(n <= archive.size() / 110);
    const auto e = r.next();
    if (!e || !*e) {
      return;
    }
    sink = sink + touch((*e)->name) + touch((*e)->data);
  }
}
void read_zip(span<const std::byte> archive) {
  static const auto work = std::make_unique<reloco::inflate_workspace>();
  const auto zip = reloco::zip_reader::open(archive);
  if (!zip) {
    return;
  }
  volatile unsigned sink = 0;
  std::size_t n = 0;
  auto entries = zip->entries();
  while (const auto e = entries.next()) {
    ++n;
    RELOCO_FUZZ_CHECK(zip->find(e->name).has_value());
    (void)e->modified();
    if (const auto raw = zip->contents(*e)) {
      sink = sink + touch(*raw);
    }
    bytes out(static_cast<std::size_t>(e->size < 5000 ? e->size : 5000));
    if (const auto got = zip->extract(*e, reloco_fuzz::out_span(out), *work)) {
      RELOCO_FUZZ_CHECK(*got == e->size);
    }
  }
  RELOCO_FUZZ_CHECK(n == zip->size());
}

struct keeper {
  bytes out{};
  reloco::result<void> operator()(span<const std::byte> piece) noexcept {
    out.insert(out.end(), piece.begin(), piece.end());
    return {};
  }
};
struct file {
  std::string name;
  bytes data;
};

void round_trip(reloco_fuzz::input in, unsigned format) {
  std::vector<file> files;
  while (in.size() != 0 && files.size() < 6) {
    file f;
    for (std::size_t n = in.take_byte() + (in.take_byte() % 8 == 0 ? 200U : 0U); n != 0; --n) {
      f.name += static_cast<char>(in.take_byte() % 64 + 47); // with slashes
    }
    f.data.resize(in.take_u16() % 700);
    for (std::byte &b : f.data) {
      b = std::byte{in.take_byte()};
    }
    files.push_back(std::move(f));
  }
  keeper keep;
  reloco::tar_writer tar(keep);
  reloco::cpio_writer cpio(keep);
  std::vector<reloco::zip_slot> slots(6);
  reloco::zip_writer zip(keep, span<reloco::zip_slot>(slots.data(), slots.size()));
  static const auto work = std::make_unique<reloco::basic_deflate_workspace<9>>();
  bytes scratch(700);
  for (const file &f : files) {
    const string_view name(f.name.data(), f.name.size());
    const span<const std::byte> data(f.data.data(), f.data.size());
    const auto ok = format == 0   ? tar.add({name}, data)
                    : format == 1 ? cpio.add({name}, data)
                                  : zip.add(name, data, reloco_fuzz::out_span(scratch), *work);
    RELOCO_FUZZ_CHECK(ok.has_value() == !(f.name.empty() || (format == 0 && f.name.back() == '/')));
    if (!ok) {
      return;
    }
  }
  RELOCO_FUZZ_CHECK_OK(format == 0 ? tar.finish() : format == 1 ? cpio.finish() : zip.finish());
  const span<const std::byte> archive(keep.out.data(), keep.out.size());
  const auto same = [](const file &f, string_view name, span<const std::byte> data) {
    return name == string_view(f.name.data(), f.name.size()) && data.size() == f.data.size() &&
           reloco_fuzz::same(data.data(), f.data.data(), data.size());
  };
  std::vector<char> room(256);
  reloco::tar_reader t(archive, span<char>(room.data(), room.size()));
  reloco::cpio_reader c(archive);
  const auto z = reloco::zip_reader::open(archive);
  RELOCO_FUZZ_CHECK(format != 2 || (z && z->size() == files.size()));
  static const auto unwork = std::make_unique<reloco::inflate_workspace>();
  auto entries = z ? z->entries() : reloco::zip_entries({});
  for (const file &f : files) {
    if (format == 0) {
      const auto e = t.next();
      RELOCO_FUZZ_CHECK(e && *e && same(f, (*e)->name, (*e)->data));
    } else if (format == 1) {
      const auto e = c.next();
      RELOCO_FUZZ_CHECK(e && *e && same(f, (*e)->name, (*e)->data));
    } else {
      const auto e = entries.next();
      RELOCO_FUZZ_CHECK(e.has_value());
      bytes out(f.data.size());
      RELOCO_FUZZ_CHECK_OK(z->extract(*e, reloco_fuzz::out_span(out), *unwork));
      RELOCO_FUZZ_CHECK(same(f, e->name, span<const std::byte>(out.data(), out.size())));
    }
  }
  RELOCO_FUZZ_CHECK(format != 0 || !t.next().value());
  RELOCO_FUZZ_CHECK(format != 1 || !c.next().value());
}

/** Makes the sum of each header right, which nothing found by chance is. */
void read_tar_repaired(span<const std::byte> archive, std::size_t room) {
  bytes b(archive.begin(), archive.end());
  b.resize((b.size() + 511) / 512 * 512);
  for (std::size_t at = 0; at < b.size(); at += 512) {
    const span<std::byte> h(b.data() + at, 512);
    reloco::detail::tar::put_number(h.subspan(148, 7), reloco::detail::tar::checksum(h));
  }
  read_tar(span<const std::byte>(b.data(), b.size()), room);
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size);
  const unsigned what = in.take_byte() % 7;
  switch (what) {
  case 0:
    read_tar(in.bytes(), 200);
    break;
  case 1: {
    const std::size_t room = in.take_byte();
    read_tar_repaired(in.bytes(), room);
    break;
  }
  case 2:
    read_cpio(in.bytes());
    break;
  case 3:
    read_zip(in.bytes());
    break;
  default:
    round_trip(in, what - 4);
  }
  return 0;
}
