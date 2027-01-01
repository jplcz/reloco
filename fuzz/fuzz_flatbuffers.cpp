// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// flatbuffers.hpp.
//
// Input: [what: 0 a message from a stranger, 1 to write one], then the message, or how large the buffer is and what to
// write. Checked: nothing outside the message is read, what is found is within it, and what was written is read back.

#include "fuzz_common.hpp"

#include <reloco/flatbuffers.hpp>

#include <algorithm>
#include <vector>

namespace {
using reloco::flatbuffer_reference;
using reloco::flatbuffer_table;
using reloco::span;

void within(span<const std::byte> message, span<const std::byte> part) {
  RELOCO_FUZZ_CHECK(part.empty() ||
                    (part.data() >= message.data() && part.data() + part.size() <= message.data() + message.size()));
}

void walk(span<const std::byte> message, const flatbuffer_table &t, unsigned depth) {
  for (std::uint16_t f = 0; f < 6; ++f) {
    const bool has = t.has(f);
    RELOCO_FUZZ_CHECK(has || t.number<std::uint32_t>(f, 7).value_or(0) == 7);
    (void)t.number<std::uint64_t>(f);
    if (const auto r = t.record(f, 12)) {
      within(message, r->bytes());
    }
    if (const auto s = t.text(f)) {
      within(message, s->as_bytes());
    }
    if (const auto n = t.numbers<std::uint16_t>(f)) {
      within(message, n->bytes());
    }
    if (const auto r = t.records(f, 12); r && !r->empty()) {
      within(message, (*r)[r->size() - 1U].bytes());
    }
    if (const auto s = t.texts(f)) {
      for (std::uint32_t i = 0; i < std::min(s->size(), 4U); ++i) {
        if (const auto one = s->at(i)) {
          within(message, one->as_bytes());
        }
      }
    }
    if (depth == 0) {
      continue;
    }
    if (const auto one = t.table(f)) {
      walk(message, *one, depth - 1U);
    }
    if (const auto all = t.tables(f)) {
      for (std::uint32_t i = 0; i < std::min(all->size(), 3U); ++i) {
        if (const auto one = all->at(i)) {
          walk(message, *one, depth - 1U);
        }
      }
      (void)all->find(0, reloco::string_view("key"));
      (void)all->find(0, 5);
    }
  }
}

/** @brief Tables in a list, each with a text, numbers and a record, as the input says. */
void write(reloco_fuzz::input &in) {
  std::vector<std::byte> buffer(in.take_u16() % 2048U);
  reloco::flatbuffer_writer w{span<std::byte>(buffer)};
  const std::size_t count = in.take_byte() % 9U;
  const span<const std::byte> rest = in.bytes();
  const auto part = [rest](std::size_t i) {
    return rest.subspan(std::min(rest.size(), i * 7U),
                        std::min<std::size_t>(rest.size() - std::min(rest.size(), i * 7U), i * 3U));
  };
  const auto at = [rest](std::size_t i) {
    return i < rest.size() ? std::to_integer<std::uint8_t>(rest[i]) : std::uint8_t{0};
  };
  std::vector<flatbuffer_reference> tables;
  for (std::size_t i = 0; i < count; ++i) {
    const auto bytes = w.bytes(part(i), std::size_t{1} << at(i) % 4U);
    w.begin();
    if ((at(i) & 4U) != 0) {
      w.add(0, bytes);
    }
    w.add(1, std::uint64_t{at(i + 1U)});
    w.add(2, at(i), std::uint8_t{9});
    if ((at(i) & 8U) != 0 && rest.size() >= 12) {
      w.add_record(3, rest.first(12), 4);
    }
    tables.push_back(w.end());
  }
  const auto list = w.references(span<const flatbuffer_reference>(tables));
  w.begin();
  w.add(5, list);
  const auto message = w.finish(w.end(), "FUZZ", count % 2U != 0);
  if (!message) {
    return;
  }
  const auto root =
      count % 2U != 0 ? flatbuffer_table::open_sized(*message, "FUZZ") : flatbuffer_table::open(*message, "FUZZ");
  RELOCO_FUZZ_CHECK(root.has_value());
  const auto read = root->tables(5);
  RELOCO_FUZZ_CHECK(read.has_value() && read->size() == count);
  for (std::uint32_t i = 0; i < count; ++i) {
    const auto t = read->at(i);
    RELOCO_FUZZ_CHECK(t.has_value() && t->number<std::uint64_t>(1) == at(i + 1U) &&
                      t->number<std::uint8_t>(2, 9) == at(i));
    const auto bytes = t->numbers<std::uint8_t>(0);
    RELOCO_FUZZ_CHECK(bytes.has_value() && t->has(0) == ((at(i) & 4U) != 0));
    if (t->has(0)) {
      const auto want = part(i);
      RELOCO_FUZZ_CHECK(std::equal(want.begin(), want.end(), bytes->bytes().begin(), bytes->bytes().end()));
    }
    RELOCO_FUZZ_CHECK(t->record(3, 12).has_value() == ((at(i) & 8U) != 0 && rest.size() >= 12));
  }
}
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size);
  if (in.take_byte() % 2U != 0) {
    write(in);
    return 0;
  }
  const span<const std::byte> message = in.bytes();
  if (const auto t = flatbuffer_table::open(message)) {
    walk(message, *t, 3);
  }
  if (const auto t = flatbuffer_table::open_sized(message)) {
    walk(message, *t, 1);
  }
  return 0;
}
