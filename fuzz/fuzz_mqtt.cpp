// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// mqtt.hpp: a server that sends anything.
//
// Input: [size of the pieces] [size of a topic; its highest bit: MQTT 5] topic, stream.
// Checked: however the stream is cut, the events and the final error are the same; every answer is a packet; what is
// published reads as a message; `topic_matches` is what a recursive model says.

#include "fuzz_common.hpp"

#include <reloco/mqtt.hpp>

#include <algorithm>
#include <string>
#include <vector>

namespace {

namespace mqtt = reloco::mqtt;
using reloco::error;
using reloco::span;
using reloco::string_view;
using session = mqtt::session<4, 4>;
using bytes = std::vector<std::byte>;
span<std::byte> room(bytes &v) { return {v.data(), v.size()}; }

/** Everything that is said about one stream, by both sides. */
struct story {
  bytes said{};
  error end{};
  bool operator==(const story &o) const { return said == o.said && end == o.end; }
  void add(std::size_t v) {
    for (int i = 0; i < 4; ++i) {
      said.push_back(static_cast<std::byte>(v >> (8 * i)));
    }
  }
  void add(span<const std::byte> v) {
    add(v.size());
    said.insert(said.end(), v.begin(), v.end());
  }
};

void begin(session &s, story &t, bool five) {
  bytes out(300);
  mqtt::connect_options o;
  o.version = five ? mqtt::version::v5 : mqtt::version::v3_1_1;
  RELOCO_FUZZ_CHECK_OK(s.connect(room(out), o));
  (void)t;
}

story listen(span<const std::byte> stream, std::size_t piece, bool five) {
  session s;
  story t;
  begin(s, t, five);
  bytes in;
  bytes out(300);
  mqtt::publish_options exact;
  exact.qos = mqtt::quality::exactly_once;
  exact.alias = true;
  std::size_t at = 0;
  for (;;) {
    const auto got = s.receive({in.data(), in.size()});
    if (!got) {
      t.end = got.error();
      return t;
    }
    if (got->consumed == 0) {
      RELOCO_FUZZ_CHECK(!got->event.has_value());
      if (at == stream.size()) {
        return t;
      }
      const auto more = stream.subspan(at, std::min(piece, stream.size() - at));
      in.insert(in.end(), more.begin(), more.end());
      at += more.size();
      continue;
    }
    RELOCO_FUZZ_CHECK(got->consumed <= in.size());
    if (got->event.has_value()) {
      const mqtt::event &e = *got->event;
      t.add(static_cast<std::size_t>(e.kind) << 16U | e.id);
      t.add(e.topic.as_bytes());
      t.add(e.data);
      t.add(static_cast<std::size_t>(e.reason) << 1U | (e.refused ? 1U : 0U));
      t.add(e.content_type.as_bytes());
      t.add(e.correlation);
      mqtt::for_each_user_property(e, [&t](const mqtt::user_property &u) noexcept { t.add(u.name.as_bytes()); });
      const auto n = s.answer(room(out), e);
      RELOCO_FUZZ_CHECK(n && (*n == 0 || *n == 4));
      t.add(span<const std::byte>(out.data(), *n));
      if (e.kind == mqtt::event_kind::connected || e.kind == mqtt::event_kind::message) {
        if (const auto p = s.publish(room(out), e.kind == mqtt::event_kind::message ? "t" : "u", {},
                                     exact)) { // so that there is something to acknowledge
          t.add(p->id);
        }
        if (const auto p = s.subscribe(room(out), "t")) {
          t.add(p->id);
        }
      }
    }
    RELOCO_FUZZ_CHECK(s.room() <= 4);
    in.erase(in.begin(), in.begin() + static_cast<std::ptrdiff_t>(got->consumed));
  }
}

std::vector<std::string> levels(string_view s) {
  std::vector<std::string> out(1);
  for (const char c : s) {
    if (c == '/') {
      out.emplace_back();
    } else {
      out.back() += c;
    }
  }
  return out;
}
bool model_matches(const std::vector<std::string> &f, const std::vector<std::string> &t) {
  if ((f[0] == "+" || f[0] == "#") && !t[0].empty() && t[0][0] == '$') {
    return false;
  }
  for (std::size_t i = 0; i < f.size(); ++i) {
    if (f[i] == "#") {
      return true;
    }
    if (i == t.size() || (f[i] != "+" && f[i] != t[i])) {
      return false;
    }
  }
  return f.size() == t.size();
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  if (size > 4096) {
    return 0;
  }
  reloco_fuzz::input in(data, size);
  const std::size_t piece = std::size_t{in.take_byte()} + 1U;
  const std::size_t second = in.take_byte();
  const bool five = second >= 0x80;
  const std::size_t topic_size = second & 0x7FU;
  const string_view text = in.text();
  const string_view topic = text.substr(0, std::min(topic_size, text.size()));
  const string_view rest = text.substr(topic.size());
  const story whole = listen(rest.as_bytes(), size + 1, five);
  RELOCO_FUZZ_CHECK(whole == listen(rest.as_bytes(), piece, five));

  session s;
  bytes out(300);
  RELOCO_FUZZ_CHECK_OK(s.connect(room(out), {}));
  const reloco::array<std::byte, 4> welcome{std::byte{0x20}, std::byte{2}, std::byte{0}, std::byte{0}};
  RELOCO_FUZZ_CHECK_OK(s.receive(welcome.as_span()));
  bytes wire(topic.size() + 200);
  const auto payload = rest.as_bytes().first(std::min<std::size_t>(rest.size(), 150));
  const auto n = s.publish(room(wire), topic, payload);
  if (n) {
    const auto back = s.receive(span<const std::byte>(wire.data(), n->size));
    RELOCO_FUZZ_CHECK(back && back->consumed == n->size && back->event.has_value());
    RELOCO_FUZZ_CHECK(back->event->topic == topic && back->event->data.size() == payload.size());
    // The rest of the input, up to a zero, as a filter.
    const string_view filter = rest.substr(0, rest.find('\0'));
    bytes ask(filter.size() + 20);
    if (s.subscribe(room(ask), filter)) {
      RELOCO_FUZZ_CHECK(mqtt::topic_matches(filter, topic) == model_matches(levels(filter), levels(topic)));
    }
  } else {
    RELOCO_FUZZ_CHECK(n.error() == error::invalid_argument);
  }
  return 0;
}
