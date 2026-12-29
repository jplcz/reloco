// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// nmea.hpp.
//
// Input: what comes from a serial line.
// Checked: a sentence that the receiver finds is the same after its fields were written again; positions are on the
// globe; the times of `motion` exist.

#include "fuzz_common.hpp"

#include <reloco/nmea.hpp>

#include <string>

namespace nmea = reloco::nmea;
using reloco::string_view;

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size);
  nmea::receiver<> receiver;
  for (const char c : in.text()) {
    const auto s = receiver.push(c);
    if (!s) {
      continue;
    }
    if (const auto f = nmea::fix::read(*s); f && f->position) {
      RELOCO_FUZZ_CHECK(f->position->latitude <= 900'000'000 && f->position->latitude >= -900'000'000);
      RELOCO_FUZZ_CHECK(f->position->longitude <= 1'800'000'000 && f->position->longitude >= -1'800'000'000);
    }
    if (const auto m = nmea::motion::read(*s); m && m->time) {
      RELOCO_FUZZ_CHECK(m->time->year() >= 1980 && m->time->year() <= 2080);
    }
    reloco::array<char, 128> room{};
    nmea::writer w(room.as_span(), s->name());
    for (std::size_t i = 1; i <= s->size(); ++i) {
      w.field(s->field(i));
    }
    const auto text = w.finish();
    if (!text) {
      RELOCO_FUZZ_CHECK(text.error() == reloco::error::invalid_argument); // a backslash, or a second star
      continue;
    }
    const auto again = nmea::sentence::parse(*text);
    RELOCO_FUZZ_CHECK(again && again->text() == s->text());
  }
  return 0;
}
