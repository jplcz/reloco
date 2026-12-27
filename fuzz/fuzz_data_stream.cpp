// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

// cbor.hpp, msgpack.hpp and json_stream.hpp: the streaming pull readers on untrusted input, and the writers on what
// they read.
//
// Input: [mode] [skip mask] payload.
//   mode bit 0: 0 reads the payload as JSON text, 1 as CBOR.
//   mode bits 1..3: the JSON writer's indent (0 = compact).
//   mode bit 4: MessagePack instead of either.
// Every event is checked for bounds (decoded strings are never longer than the input; depth stays within
// `data_max_depth`). Each string is decoded with `decode_string`. When the whole document reads, its events are
// written back with the matching writer, and reading that output must give the same events. A second pass calls
// `skip()` after each container start whose bit is set in the skip mask, and checks that it leaves the container.

#include "fuzz_common.hpp"

#include <reloco/cbor.hpp>
#include <reloco/json_stream.hpp>
#include <reloco/msgpack.hpp>

#include <string>

namespace {

using reloco::data_event;
using reloco::data_kind;
using reloco::error;
using reloco_fuzz::input;

/** @brief One event with its string decoded, so events from different encodings of the same data compare equal. */
struct token {
  data_kind kind = data_kind::end;
  bool boolean = false;
  bool sized = false;
  std::uint64_t value = 0;
  std::string text;

  friend bool operator==(const token &a, const token &b) {
    return a.kind == b.kind && a.boolean == b.boolean && a.sized == b.sized && a.value == b.value && a.text == b.text;
  }
};

template <typename Reader> std::string decode(const data_event &e, std::size_t input_size);

template <> std::string decode<reloco::json_reader>(const data_event &e, std::size_t input_size) {
  RELOCO_FUZZ_CHECK(e.value <= input_size);
  std::string out(static_cast<std::size_t>(e.value), '\0');
  const auto n = reloco::json_reader::decode_string(e, reloco::span<char>(out.data(), out.size()));
  RELOCO_FUZZ_CHECK(n.has_value() && *n == out.size());
  if (!out.empty()) {
    // One byte too few must fail cleanly.
    std::string short_out(out.size() - 1, '\0');
    const auto m = reloco::json_reader::decode_string(e, reloco::span<char>(short_out.data(), short_out.size()));
    RELOCO_FUZZ_CHECK(!m.has_value());
  }
  return out;
}

template <typename Reader> std::string decode_bytes(const data_event &e, std::size_t input_size) {
  RELOCO_FUZZ_CHECK(e.value <= input_size);
  std::vector<std::byte> out(static_cast<std::size_t>(e.value));
  const auto n = Reader::decode_string(e, reloco::span<std::byte>(out.data(), out.size()));
  RELOCO_FUZZ_CHECK(n.has_value() && *n == out.size());
  if (!out.empty()) {
    std::vector<std::byte> short_out(out.size() - 1);
    const auto m = Reader::decode_string(e, reloco::span<std::byte>(short_out.data(), short_out.size()));
    RELOCO_FUZZ_CHECK(!m.has_value());
  }
  std::string s;
  for (const std::byte b : out) {
    s += static_cast<char>(b);
  }
  return s;
}
template <> std::string decode<reloco::cbor_reader>(const data_event &e, std::size_t input_size) {
  return decode_bytes<reloco::cbor_reader>(e, input_size);
}
template <> std::string decode<reloco::msgpack_reader>(const data_event &e, std::size_t input_size) {
  return decode_bytes<reloco::msgpack_reader>(e, input_size);
}

/** @brief Reads all events; false if the reader reported an error (the tokens then hold what came before). */
template <typename Reader> bool read_all(Reader &r, std::size_t input_size, std::vector<token> &out) {
  for (;;) {
    const auto e = r.next();
    RELOCO_FUZZ_CHECK(r.consumed() <= input_size);
    RELOCO_FUZZ_CHECK(r.depth() <= reloco::data_max_depth);
    if (!e) {
      // out_of_range: a CBOR integer below INT64_MIN.
      RELOCO_FUZZ_CHECK(e.error() == error::bad_message || e.error() == error::capacity_exceeded ||
                        e.error() == error::unsupported_operation || e.error() == error::out_of_range);
      // A reader error is final.
      const auto again = r.next();
      RELOCO_FUZZ_CHECK(!again.has_value());
      return false;
    }
    token t;
    t.kind = e->kind;
    t.boolean = e->boolean;
    t.sized = e->sized;
    t.value = e->value;
    if (e->kind == data_kind::text || e->kind == data_kind::bytes) {
      t.text = decode<Reader>(*e, input_size);
      t.value = 0;
    } else if (e->kind == data_kind::number_text) {
      t.text.assign(e->text().data(), e->text().size());
    }
    out.push_back(t);
    if (e->kind == data_kind::end) {
      return true;
    }
  }
}

/** @brief Writes @p tokens with @p w (a `json_writer` or `cbor_writer`). */
template <typename Writer> void write_all(Writer &w, const std::vector<token> &tokens) {
  for (const token &t : tokens) {
    const reloco::string_view text(t.text.data(), t.text.size());
    switch (t.kind) {
    case data_kind::end:
      break;
    case data_kind::null:
      w.null();
      break;
    case data_kind::undefined:
      if constexpr (std::is_same_v<Writer, reloco::cbor_writer>) {
        w.undefined();
      }
      break;
    case data_kind::boolean:
      w.boolean(t.boolean);
      break;
    case data_kind::integer:
      w.integer(static_cast<std::int64_t>(t.value));
      break;
    case data_kind::unsigned_integer:
      w.unsigned_integer(t.value);
      break;
    case data_kind::float_bits:
      w.float_bits(t.value);
      break;
    case data_kind::number_text:
      if constexpr (std::is_same_v<Writer, reloco::json_writer>) {
        w.number_text(text);
      }
      break;
    case data_kind::text:
      w.string(text);
      break;
    case data_kind::bytes:

      w.bytes(reloco::span<const std::byte>(reinterpret_cast<const std::byte *>(t.text.data()), t.text.size()));

      break;
    case data_kind::begin_array:
      if constexpr (std::is_same_v<Writer, reloco::cbor_writer>) {
        if (t.sized) {
          w.begin_array(static_cast<std::size_t>(t.value));
          break;
        }
      }
      w.begin_array();
      break;
    case data_kind::end_array:
      w.end_array();
      break;
    case data_kind::begin_object:
      if constexpr (std::is_same_v<Writer, reloco::cbor_writer>) {
        if (t.sized) {
          w.begin_object(static_cast<std::size_t>(t.value));
          break;
        }
      }
      w.begin_object();
      break;
    case data_kind::end_object:
      w.end_object();
      break;
    case data_kind::tag:
      if constexpr (std::is_same_v<Writer, reloco::cbor_writer>) {
        w.tag(t.value);
      }
      break;
    case data_kind::simple:
      w.simple(static_cast<std::uint8_t>(t.value));
      break;
    }
  }
}

void json_round_trip(const std::vector<token> &tokens, int indent) {
  reloco::string text;
  reloco::string_sink sink(text);
  reloco::json_writer w(sink, indent);
  write_all(w, tokens);
  RELOCO_FUZZ_CHECK(w.finish().has_value());

  const reloco::string_view written = text.view();
  reloco::json_reader again(written);
  std::vector<token> back;
  RELOCO_FUZZ_CHECK(read_all(again, written.size(), back));
  RELOCO_FUZZ_CHECK(back == tokens);
}

void cbor_round_trip(const std::vector<token> &tokens, std::size_t input_size) {
  // Re-encoding never grows a CBOR item by more than its head sizes, which the input already paid for, except
  // that chunked strings become one definite string: twice the input is ample.
  std::vector<std::byte> storage(2 * input_size + 16);
  reloco::buffer_sink sink(reloco::span<std::byte>(storage.data(), storage.size()));
  reloco::cbor_writer w(sink);
  write_all(w, tokens);
  RELOCO_FUZZ_CHECK(w.finish().has_value());

  const reloco::span<const std::byte> written = sink.written();
  reloco::cbor_reader again(written);
  std::vector<token> back;
  RELOCO_FUZZ_CHECK(read_all(again, written.size(), back));
  RELOCO_FUZZ_CHECK(again.consumed() == written.size());
  RELOCO_FUZZ_CHECK(back == tokens);
}

void write_msgpack(reloco::msgpack_writer &w, const std::vector<token> &tokens) {
  for (std::size_t i = 0; i < tokens.size(); ++i) {
    const token &t = tokens[i];
    const reloco::string_view text(t.text.data(), t.text.size());
    switch (t.kind) {
    case data_kind::null:
      w.null();
      break;
    case data_kind::boolean:
      w.boolean(t.boolean);
      break;
    case data_kind::integer:
      w.integer(static_cast<std::int64_t>(t.value));
      break;
    case data_kind::unsigned_integer:
      w.unsigned_integer(t.value);
      break;
    case data_kind::float_bits:
      w.float_bits(t.value);
      break;
    case data_kind::text:
      w.string(text);
      break;
    case data_kind::bytes:
      w.bytes(text.as_bytes());
      break;
    case data_kind::tag: { // an extension: its bytes come next
      ++i;
      RELOCO_FUZZ_CHECK(i < tokens.size() && tokens[i].kind == data_kind::bytes);
      const reloco::string_view data(tokens[i].text.data(), tokens[i].text.size());
      w.extension(static_cast<std::int8_t>(static_cast<std::int64_t>(t.value)), data.as_bytes());
      break;
    }
    case data_kind::begin_array:
      RELOCO_FUZZ_CHECK(t.sized);
      w.begin_array(static_cast<std::size_t>(t.value));
      break;
    case data_kind::end_array:
      w.end_array();
      break;
    case data_kind::begin_object:
      RELOCO_FUZZ_CHECK(t.sized);
      w.begin_object(static_cast<std::size_t>(t.value));
      break;
    case data_kind::end_object:
      w.end_object();
      break;
    case data_kind::end:
      break;
    default:
      RELOCO_FUZZ_CHECK(false); // MessagePack has nothing else
    }
  }
}

void msgpack_round_trip(const std::vector<token> &tokens, std::size_t input_size) {
  std::vector<std::byte> storage(input_size); // the writer takes the shortest forms
  reloco::buffer_sink sink(reloco::span<std::byte>(storage.data(), storage.size()));
  reloco::msgpack_writer w(sink);
  write_msgpack(w, tokens);
  RELOCO_FUZZ_CHECK_OK(w.finish());

  const reloco::span<const std::byte> written = sink.written();
  reloco::msgpack_reader again(written);
  std::vector<token> back;
  RELOCO_FUZZ_CHECK(read_all(again, written.size(), back));
  RELOCO_FUZZ_CHECK(again.consumed() == written.size());
  RELOCO_FUZZ_CHECK(back == tokens);
}

/** @brief Reads again, skipping the containers the mask selects. */
template <typename Reader> void skip_pass(Reader &r, std::uint8_t mask) {
  unsigned starts = 0;
  for (;;) {
    const auto e = r.next();
    if (!e || e->kind == data_kind::end) {
      return;
    }
    if (e->kind == data_kind::begin_array || e->kind == data_kind::begin_object) {
      if (((static_cast<unsigned>(mask) >> (starts++ % 8U)) & 1U) != 0) {
        const std::size_t depth = r.depth();
        RELOCO_FUZZ_CHECK(depth > 0);
        if (!r.skip()) {
          return;
        }
        RELOCO_FUZZ_CHECK(r.depth() == depth - 1);
      }
    }
  }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  input in(data, size);
  const std::uint8_t mode = in.take_byte();
  const std::uint8_t skip_mask = in.take_byte();
  const bool cbor = (mode & 1U) != 0;
  const int indent = static_cast<int>((mode >> 1U) & 7U);

  std::vector<token> tokens;
  if ((mode & 16U) != 0) {
    reloco::msgpack_reader r(in.bytes());
    if (read_all(r, in.size(), tokens)) {
      msgpack_round_trip(tokens, r.consumed());
    }
    reloco::msgpack_reader again(in.bytes());
    skip_pass(again, skip_mask);
  } else if (cbor) {
    reloco::cbor_reader r(in.bytes());
    if (read_all(r, in.size(), tokens)) {
      cbor_round_trip(tokens, in.size());
    }
    reloco::cbor_reader again(in.bytes());
    skip_pass(again, skip_mask);
  } else {
    reloco::json_reader r(in.text());
    if (read_all(r, in.size(), tokens)) {
      // Nothing but whitespace may follow the value, and the reader reads it.
      RELOCO_FUZZ_CHECK(r.consumed() == in.size());
      json_round_trip(tokens, indent == 0 ? -1 : indent);
    }
    reloco::json_reader again(in.text());
    skip_pass(again, skip_mask);
  }
  return 0;
}
