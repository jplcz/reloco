// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// io/buffered.hpp: messages cut out of an untrusted stream that arrives in pieces of any size.
//
// Input: [format] [capacity] [number of sizes, n] n sizes, then the stream. Formats: lines, messages up to a byte, and
// length prefixes of 1 to 8 bytes in both byte orders, with or without a limit.
// Checked against a model that sees the whole stream at once: the same messages in the same order, and the same end or
// error, however the stream is cut. What `append_frame` writes is read back as the same message.

#include "fuzz_common.hpp"

#include <reloco/io/buffered.hpp>

#if RELOCO_IO_HAS_FD_OPS

#include <algorithm>
#include <string>
#include <vector>

namespace {

using reloco::error;
using reloco::span;
namespace io = reloco::io;

struct outcome {
  std::vector<std::string> messages;
  bool failed = false;
  error e{};
};

std::string text(span<const std::byte> b) { return std::string(reinterpret_cast<const char *>(b.data()), b.size()); }
std::string text(reloco::string_view s) { return std::string(s.begin(), s.end()); }

template <typename Format>
outcome run(const Format &format, std::size_t capacity, const std::string &stream,
            const std::vector<std::uint8_t> &cuts) {
  outcome out;
  auto in = io::read_buffer::try_create(capacity);
  RELOCO_FUZZ_CHECK_OK(in);
  std::size_t at = 0;
  std::size_t cut = 0;
  for (;;) {
    io::detail::fd::read_frame_step<Format> step(*in, format); // as each async_read_frame makes one
    for (;;) {
      auto r = step.check();
      if (r.has_value()) {
        if (!*r) {
          out.failed = true;
          out.e = r->error();
          return out;
        }
        if (!(*r)->has_value()) {
          return out;
        }
        out.messages.push_back(text(***r));
        break;
      }
      const span<std::byte> room = step.room();
      RELOCO_FUZZ_CHECK(!room.empty());
      const std::size_t want = cuts.empty() ? room.size() : std::size_t{cuts[cut++ % cuts.size()]} + 1;
      const std::size_t n = std::min({want, room.size(), stream.size() - at});
      std::copy_n(reinterpret_cast<const std::byte *>(stream.data()) + at, n, room.data());
      at += n;
      step.moved(n);
    }
  }
}

void check(const outcome &got, const outcome &expected) {
  RELOCO_FUZZ_CHECK(got.messages == expected.messages);
  RELOCO_FUZZ_CHECK(got.failed == expected.failed);
  RELOCO_FUZZ_CHECK(!got.failed || got.e == expected.e);
}

outcome delimited(const std::string &stream, char delimiter, std::size_t capacity, bool lines) {
  outcome out;
  for (std::size_t at = 0; at < stream.size();) {
    const std::size_t found = stream.find(delimiter, at);
    const bool ended = found != std::string::npos;
    const std::size_t size = (ended ? found : stream.size()) - at;
    if (size >= capacity) { // no room for the delimiter, nor to see that there is none
      out.failed = true;
      out.e = error::capacity_exceeded;
      return out;
    }
    std::string message = stream.substr(at, size);
    if (lines && ended && !message.empty() && message.back() == '\r') {
      message.pop_back();
    }
    out.messages.push_back(std::move(message));
    at += size + (ended ? 1 : 0);
  }
  return out;
}

outcome prefixed(const std::string &stream, unsigned bytes, bool big, std::uint64_t max, std::size_t capacity) {
  outcome out;
  for (std::size_t at = 0; at < stream.size();) {
    const std::size_t left = stream.size() - at;
    out.failed = true;
    if (left < bytes) {
      // Without the whole number nothing is known but that the buffer is full or the stream has ended.
      out.e = left >= capacity ? error::capacity_exceeded : error::out_of_bounds;
      return out;
    }
    if (capacity < bytes) {
      out.e = error::capacity_exceeded;
      return out;
    }
    std::uint64_t size = 0;
    for (unsigned i = 0; i < bytes; ++i) {
      size = size << 8U | static_cast<unsigned char>(stream[at + (big ? i : bytes - 1 - i)]);
    }
    if (size > max || size > capacity - bytes) {
      out.e = error::message_too_large;
      return out;
    }
    if (size > left - bytes) {
      out.e = error::out_of_bounds;
      return out;
    }
    out.failed = false;
    out.messages.push_back(stream.substr(at + bytes, static_cast<std::size_t>(size)));
    at += bytes + static_cast<std::size_t>(size);
  }
  return out;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size);
  const std::uint8_t mode = in.take_byte();
  const std::size_t capacity = std::size_t{in.take_byte()} + 1;
  std::vector<std::uint8_t> cuts(in.take_byte() & 15U);
  for (std::uint8_t &c : cuts) {
    c = in.take_byte();
  }
  const std::string stream = text(in.bytes());
  if ((mode & 3U) == 0) {
    check(run(io::line_format{}, capacity, stream, cuts), delimited(stream, '\n', capacity, true));
  } else if ((mode & 3U) == 1) {
    check(run(io::delimiter_format{std::byte{0}}, capacity, stream, cuts), delimited(stream, '\0', capacity, false));
  } else {
    const unsigned bytes = ((mode >> 2U) & 7U) + 1;
    const bool big = (mode & 32U) != 0;
    const std::uint64_t max = (mode & 64U) != 0 ? 20 : ~std::uint64_t{0};
    const io::length_prefix format(
        bytes, big ? io::length_prefix::byte_order::big : io::length_prefix::byte_order::little, max);
    check(run(format, capacity, stream, cuts), prefixed(stream, bytes, big, max, capacity));

    auto out = io::write_buffer::try_create(capacity);
    RELOCO_FUZZ_CHECK_OK(out);
    const auto written = out->append_frame(format, in.bytes());
    const bool fits = stream.size() <= max && (bytes > 1 || stream.size() < 256) && stream.size() + bytes <= capacity;
    RELOCO_FUZZ_CHECK(written.has_value() == fits);
    if (fits) {
      const outcome back = run(format, capacity, text(out->pending()), cuts);
      RELOCO_FUZZ_CHECK(!back.failed && back.messages.size() == 1 && back.messages[0] == stream);
    } else {
      RELOCO_FUZZ_CHECK(out->pending().empty());
    }
  }
  return 0;
}

#else

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *, std::size_t) { return 0; }

#endif
