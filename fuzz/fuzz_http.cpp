// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// http.hpp: messages from an untrusted peer, arriving in pieces of any size.
//
// Input: [mode] [number of sizes, n] n sizes, then the stream. mode bit 0: responses, bit 1: to a HEAD request,
// bit 2: the stream is a chunked body without a head.
// Checked: the same messages, bodies and error however the stream is cut; a head that parses is written by head_writer,
// if at all, as one that parses to the same; the body of a message, sent in chunks, is read back.

#include "fuzz_common.hpp"

#include <reloco/array.hpp>
#include <reloco/http.hpp>

#include <algorithm>
#include <string>
#include <vector>

namespace {

namespace http = reloco::http;
using reloco::error;
using reloco::span;
using reloco::string_view;

string_view sv(const std::string &s) { return {s.data(), s.size()}; }
std::string str(string_view s) { return std::string(s.begin(), s.end()); }
std::string str(span<const std::byte> b) { return str(string_view::from_bytes(b)); }

struct head_text {
  std::string first, second;
  unsigned status = 0;
  http::version version{};
  std::vector<std::pair<std::string, std::string>> headers;
  bool operator==(const head_text &o) const {
    return first == o.first && second == o.second && status == o.status && version == o.version && headers == o.headers;
  }
};
struct outcome {
  std::vector<head_text> heads;
  std::vector<std::string> bodies;
  error e{};
  bool operator==(const outcome &o) const { return heads == o.heads && bodies == o.bodies && e == o.e; }
};

void copy_headers(head_text &to, const http::header_list &from) {
  for (const http::header &h : from.all()) {
    to.headers.emplace_back(str(h.name), str(h.value));
    RELOCO_FUZZ_CHECK(from.count(h.name) != 0 && from.find(h.name).has_value());
  }
}

/** The bytes of the stream, given out in pieces. */
struct source {
  const std::string &stream;
  const std::vector<std::uint8_t> &cuts;
  std::size_t at = 0;    // consumed
  std::size_t given = 0; // seen by the parser
  std::size_t cut = 0;
  bool more() {
    if (given == stream.size()) {
      return false;
    }
    const std::size_t n = cuts.empty() ? stream.size() : std::size_t{cuts[cut++ % cuts.size()]} + 1;
    given = std::min(stream.size(), given + n);
    return true;
  }
  span<const std::byte> bytes() const { return sv(stream).as_bytes().subspan(at, given - at); }
};

bool read_body(source &in, http::body_framing framing, outcome &out) {
  http::body_decoder d(framing);
  out.bodies.emplace_back();
  bool closed = false;
  for (;;) {
    const auto bytes = in.bytes();
    const auto part = d.next(bytes, closed);
    if (!part) {
      out.e = part.error();
      return false;
    }
    RELOCO_FUZZ_CHECK(part->consumed <= bytes.size() && part->data.size() <= part->consumed);
    out.bodies.back() += str(part->data);
    in.at += part->consumed;
    if (part->ended) {
      RELOCO_FUZZ_CHECK(d.ended());
      return true;
    }
    if (part->data.empty()) {
      RELOCO_FUZZ_CHECK(part->consumed == bytes.size() && !closed);
      closed = !in.more();
    }
  }
}

outcome run(unsigned mode, const std::string &stream, const std::vector<std::uint8_t> &cuts) {
  outcome out;
  source in{stream, cuts};
  if ((mode & 4U) != 0) {
    (void)read_body(in, {http::body_framing::kind::chunked, 0}, out);
    return out;
  }
  reloco::array<http::header, 8> storage{};
  std::size_t searched = 0;
  for (;;) {
    const auto at = http::find_head(in.bytes(), searched);
    if (!at.has_value()) {
      searched = in.bytes().size();
      if (!in.more()) {
        return out;
      }
      continue;
    }
    searched = 0;
    const auto head = in.bytes().subspan(at->begin, at->size);
    in.at += at->begin + at->size;
    head_text text;
    reloco::result<http::body_framing> framing = reloco::unexpected(error::bad_message);
    if ((mode & 1U) != 0) {
      const auto r = http::parse_response(head, storage.as_span());
      if (!r) {
        out.e = r.error();
        return out;
      }
      text = {str(r->reason), {}, r->status, r->version, {}};
      copy_headers(text, r->headers);
      framing = http::framing_of(*r, (mode & 2U) != 0 ? string_view("HEAD") : string_view("GET"));
    } else {
      const auto r = http::parse_request(head, storage.as_span());
      if (!r) {
        out.e = r.error();
        return out;
      }
      text = {str(r->method), str(r->target), 0, r->version, {}};
      copy_headers(text, r->headers);
      framing = http::framing_of(*r);
    }
    out.heads.push_back(text);
    if (!framing) {
      out.e = framing.error();
      return out;
    }
    if (!read_body(in, *framing, out)) {
      return out;
    }
  }
}

void write_again(unsigned mode, const head_text &head) {
  std::vector<std::byte> bytes(1U << 20U);
  http::head_writer w(span<std::byte>(bytes.data(), bytes.size()));
  if ((mode & 1U) != 0) {
    w.response(head.status, sv(head.first), head.version);
  } else {
    w.request(sv(head.first), sv(head.second), head.version);
  }
  for (const auto &[name, value] : head.headers) {
    w.header(sv(name), sv(value));
  }
  const auto written = w.finish();
  RELOCO_FUZZ_CHECK_OK(written);
  outcome again = run(mode, str(*written), {});
  RELOCO_FUZZ_CHECK(again.heads.size() == 1 && again.heads[0] == head);
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  if (size > 1U << 16U) {
    return 0;
  }
  reloco_fuzz::input in(data, size);
  const unsigned mode = in.take_byte();
  std::vector<std::uint8_t> cuts(in.take_byte() % 16U);
  for (auto &c : cuts) {
    c = in.take_byte();
  }
  const std::string stream = str(in.bytes());
  const outcome whole = run(mode, stream, {});
  RELOCO_FUZZ_CHECK(run(mode, stream, cuts) == whole);
  for (const head_text &h : whole.heads) {
    write_again(mode, h);
  }
  for (const std::string &body : whole.bodies) {
    std::string chunks;
    for (std::size_t at = 0, i = 0; at < body.size(); ++i) {
      const std::size_t n =
          std::min(body.size() - at, cuts.empty() ? body.size() : std::size_t{cuts[i % cuts.size()]} + 1);
      chunks += str(http::chunk_header(n).text()) + body.substr(at, n) + str(http::chunk_end);
      at += n;
    }
    chunks += str(http::last_chunk);
    const outcome back = run(4, chunks, cuts);
    RELOCO_FUZZ_CHECK(back.e == error{} && back.bodies.size() == 1 && back.bodies[0] == body);
  }
  return 0;
}
