// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

// byte_cursor.hpp: a byte_reader driven through a random sequence of operations over untrusted bytes.
//
// Input: [operation count N] N operation bytes, payload. Each operation byte picks a read (low 4 bits) and an
// argument (high 4 bits). Checked: the position never passes the end, a failed read leaves the position where it
// was, a successful one moves it by exactly what it read, and LEB128 values written back with byte_writer read
// back the same in no more bytes.

#include "fuzz_common.hpp"

#include <reloco/byte_cursor.hpp>

namespace {

using reloco::byte_reader;
using reloco::byte_writer;
using reloco::error;
using reloco_fuzz::input;

/** @brief Checks a read's outcome: on success the position moved by @p width, on failure it did not move. */
template <typename R> void moved(const R &r, const byte_reader &cur, std::size_t before, std::size_t width) {
  RELOCO_FUZZ_CHECK(cur.position() <= cur.size());
  if (r) {
    RELOCO_FUZZ_CHECK(cur.position() == before + width);
  } else {
    RELOCO_FUZZ_CHECK(cur.position() == before);
  }
}

void check_uleb(std::uint64_t value, std::size_t read_width) {
  reloco::array<std::byte, 10> storage{};
  byte_writer w(storage.as_span());
  RELOCO_FUZZ_CHECK(w.try_write_uleb128(value).has_value());
  RELOCO_FUZZ_CHECK(w.written().size() <= read_width);
  byte_reader again(w.written());
  const auto v = again.try_read_uleb128();
  RELOCO_FUZZ_CHECK(v.has_value() && *v == value && again.at_end());
}

void check_sleb(std::int64_t value, std::size_t read_width) {
  reloco::array<std::byte, 10> storage{};
  byte_writer w(storage.as_span());
  RELOCO_FUZZ_CHECK(w.try_write_sleb128(value).has_value());
  RELOCO_FUZZ_CHECK(w.written().size() <= read_width);
  byte_reader again(w.written());
  const auto v = again.try_read_sleb128();
  RELOCO_FUZZ_CHECK(v.has_value() && *v == value && again.at_end());
}

void run(byte_reader &cur, const std::vector<std::uint8_t> &ops) {
  for (const std::uint8_t op : ops) {
    const std::size_t arg = op >> 4U;
    const std::size_t before = cur.position();
    switch (op & 0x0FU) {
    case 0: {
      const auto r = cur.try_read_u8();
      moved(r, cur, before, 1);
      break;
    }
    case 1: {
      const auto r = cur.try_read_le<std::uint16_t>();
      moved(r, cur, before, 2);
      break;
    }
    case 2: {
      const auto r = cur.try_read_be<std::uint32_t>();
      moved(r, cur, before, 4);
      break;
    }
    case 3: {
      const auto r = cur.try_read_le<std::int64_t>();
      moved(r, cur, before, 8);
      break;
    }
    case 4: {
      const auto r = cur.try_skip(arg);
      moved(r, cur, before, arg);
      break;
    }
    case 5: {
      const std::size_t target = arg * 3;
      const auto r = cur.try_seek(target);
      RELOCO_FUZZ_CHECK(r.has_value() == (target <= cur.size()));
      RELOCO_FUZZ_CHECK(cur.position() == (r ? target : before));
      break;
    }
    case 6: {
      const std::size_t alignment = std::size_t{1} << (arg % 5);
      const auto r = cur.try_align(alignment);
      if (r) {
        RELOCO_FUZZ_CHECK(cur.position() % alignment == 0 && cur.position() - before < alignment);
      } else {
        RELOCO_FUZZ_CHECK(cur.position() == before);
      }
      break;
    }
    case 7: {
      const auto r = cur.try_read_bytes(arg);
      moved(r, cur, before, arg);
      RELOCO_FUZZ_CHECK(!r || r->size() == arg);
      break;
    }
    case 8: {
      const auto r = cur.try_peek_bytes(arg);
      RELOCO_FUZZ_CHECK(cur.position() == before);
      RELOCO_FUZZ_CHECK(r.has_value() == (arg <= cur.remaining()));
      break;
    }
    case 9: {
      const auto r = cur.try_read_until(static_cast<std::byte>(arg));
      if (r) {
        RELOCO_FUZZ_CHECK(cur.position() == before + r->size() + 1);
        for (const std::byte b : *r) {
          RELOCO_FUZZ_CHECK(b != static_cast<std::byte>(arg));
        }
      } else {
        RELOCO_FUZZ_CHECK(r.error() == error::not_found && cur.position() == before);
      }
      break;
    }
    case 10: {
      const auto r = cur.try_read_uleb128();
      RELOCO_FUZZ_CHECK(cur.position() <= cur.size());
      if (r) {
        check_uleb(*r, cur.position() - before);
      } else {
        RELOCO_FUZZ_CHECK(cur.position() == before);
      }
      break;
    }
    case 11: {
      const auto r = cur.try_read_sleb128();
      RELOCO_FUZZ_CHECK(cur.position() <= cur.size());
      if (r) {
        check_sleb(*r, cur.position() - before);
      } else {
        RELOCO_FUZZ_CHECK(cur.position() == before);
      }
      break;
    }
    case 12: {
      // A sub-reader over the next bytes: reading it to the end never reaches past them.
      auto sub = cur.try_split(arg);
      moved(sub, cur, before, arg);
      if (sub) {
        RELOCO_FUZZ_CHECK(sub->size() == arg);
        while (sub->try_read_u8()) {
        }
        RELOCO_FUZZ_CHECK(sub->at_end());
      }
      break;
    }
    case 13: {
      std::vector<std::byte> out(arg);
      const auto r = cur.try_read_into(reloco::span<std::byte>(out.data(), out.size()));
      moved(r, cur, before, arg);
      break;
    }
    default: {
      const auto r = cur.try_peek<std::uint32_t, reloco::byte_order::little>();
      RELOCO_FUZZ_CHECK(cur.position() == before);
      RELOCO_FUZZ_CHECK(r.has_value() == (cur.remaining() >= 4));
      break;
    }
    }
    RELOCO_FUZZ_CHECK(cur.remaining() == cur.size() - cur.position());
    RELOCO_FUZZ_CHECK(cur.at_end() == (cur.remaining() == 0));
  }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  input in(data, size);
  const std::size_t count = in.take_byte();
  std::vector<std::uint8_t> ops;
  for (std::size_t i = 0; i < count && in.size() > 0; ++i) {
    ops.push_back(in.take_byte());
  }
  byte_reader cur(in.bytes());
  run(cur, ops);
  return 0;
}
