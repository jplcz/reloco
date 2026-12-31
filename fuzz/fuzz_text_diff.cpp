// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// text_diff.hpp: a patch made of two texts makes one of the other in both directions, no more changes are made than the
// distance allows, and a patch that is anything only adds what is in it.

#include "fuzz_common.hpp"

#include <reloco/array.hpp>
#include <reloco/text_diff.hpp>

#include <cstdint>

namespace {

using reloco::string_view;

struct text_out {
  reloco::array<char, 8192> room{};
  std::size_t size{0};
  void operator()(string_view s) noexcept {
    RELOCO_FUZZ_CHECK(s.size() <= room.size() - size);
    room.as_span().subspan(size, s.size()).copy_from(reloco::span<const char>(s));
    size += s.size();
  }
  [[nodiscard]] string_view view() const noexcept RELOCO_LIFETIMEBOUND {
    return string_view(room.as_span().first(size));
  }
  void clear() noexcept { size = 0; }
};

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size);
  const std::uint8_t how = in.take_byte();
  const std::size_t cut = in.take_byte();
  const string_view all(in.bytes().as_chars());
  const string_view before = all.substr(0, cut);
  const string_view after = all.substr(before.size(), 256);
  static reloco::array<string_view, 256> room_1;
  static reloco::array<string_view, 256> room_2;
  static reloco::array<std::uint32_t, reloco::diff_memory_for(256, 256)> memory;
  static reloco::array<reloco::diff_change, 256> list;
  static text_out patch;
  static text_out made;
  patch.clear();
  made.clear();
  const auto old_lines = reloco::split_lines(before, room_1.as_span());
  const auto new_lines = reloco::split_lines(after, room_2.as_span());
  RELOCO_FUZZ_CHECK(old_lines && new_lines);
  if ((how & 0x80U) != 0) { // whatever it is as a patch
    (void)reloco::apply_unified(*old_lines, after, made,
                                (how & 1U) != 0 ? reloco::patch_direction::back : reloco::patch_direction::forward);
    RELOCO_FUZZ_CHECK(made.size <= all.size());
    return 0;
  }
  const auto changes = reloco::diff(*old_lines, *new_lines, memory.as_span(), list.as_span());
  RELOCO_FUZZ_CHECK(changes);
  std::size_t most = 0;
  for (const reloco::diff_change &c : *changes) {
    const std::size_t gone = c.old_end - c.old_begin;
    const std::size_t added = c.new_end - c.new_begin;
    most += gone > added ? gone : added;
  }
  const auto distance = reloco::edit_distance(*old_lines, *new_lines, memory.as_span());
  RELOCO_FUZZ_CHECK(distance && *distance <= most);
  reloco::write_unified(*old_lines, *new_lines, *changes, how & 7U, patch);
  RELOCO_FUZZ_CHECK(reloco::apply_unified(*old_lines, patch.view(), made));
  RELOCO_FUZZ_CHECK(made.view() == after);
  made.clear();
  RELOCO_FUZZ_CHECK(reloco::apply_unified(*new_lines, patch.view(), made, reloco::patch_direction::back));
  RELOCO_FUZZ_CHECK(made.view() == before);
  return 0;
}
