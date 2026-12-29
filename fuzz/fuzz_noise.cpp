// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// noise.hpp.
//
// Input: a byte for the pattern, one for what happens to a message, two for where, and a message.
// Checked: two that are left alone agree; one that gets something else says so, at the latest one message later.

#include "fuzz_common.hpp"

#include <reloco/noise.hpp>

#include <vector>

using cipher = reloco::chacha20_poly1305;
using reloco::noise_handshake;
using reloco::noise_role;
using reloco::span;
using reloco::string_view;

namespace {
constexpr reloco::array<string_view, 8> patterns{{"XX", "IK", "NN", "KKpsk0", "IXpsk2", "X", "XKpsk3", "NX"}};
}

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size);
  const string_view pattern = patterns[in.take_byte() % patterns.size()];
  const unsigned change = in.take_byte() % 4U; // 0: nothing, 1: a bit, 2: shorter, 3: another message
  const std::size_t where = in.take_u16();
  const span<const std::byte> other = in.bytes();

  reloco::array<std::byte, 32> one{std::byte{1}};
  reloco::array<std::byte, 32> two{std::byte{2}};
  reloco::x25519 ours(one.as_span());
  reloco::x25519 theirs(two.as_span());
  const auto our_key = ours.public_key();
  const auto their_key = theirs.public_key();
  noise_handshake<cipher> a;
  noise_handshake<cipher> b;
  reloco::noise_options options;
  options.psk = pattern.find('p') == string_view::npos ? span<const std::byte>() : span<const std::byte>(one.as_span());
  options.secret = one.as_span();
  options.them = *their_key;
  RELOCO_FUZZ_CHECK(a.begin(pattern, noise_role::initiator, options));
  options.secret = two.as_span();
  options.them = *our_key;
  RELOCO_FUZZ_CHECK(b.begin(pattern, noise_role::responder, options));

  std::vector<std::byte> out(200);
  std::vector<std::byte> got(size + 200);
  bool wrong = false;
  for (unsigned i = 0; !a.finished() || !b.finished(); ++i) {
    noise_handshake<cipher> &from = i % 2 == 0 ? a : b;
    noise_handshake<cipher> &to = i % 2 == 0 ? b : a;
    const std::size_t payload = other.size() % 50;
    const auto sent = from.write(other.first(payload), one.as_span(), span<std::byte>(out.data(), out.size()));
    if (!sent) { // the other side's new key was one that gives the same secret to everybody
      RELOCO_FUZZ_CHECK(wrong && sent.error() == reloco::error::security_violation);
      return 0;
    }
    std::vector<std::byte> message(sent->size());
    span<std::byte>(message.data(), message.size()).copy_from(*sent);
    if (i == where % 3) {
      if (change == 1) {
        message.at(where % message.size()) ^= std::byte{1};
      } else if (change == 2) {
        message.resize(where % message.size());
      } else if (change == 3) {
        const std::vector<std::byte> before = message;
        message.resize(other.size());
        span<std::byte>(message.data(), message.size()).copy_from(other);
        wrong = wrong || message != before;
      }
      wrong = wrong || change == 1 || change == 2;
    }
    const bool last = to.overhead() != 0 && (i == 2 || pattern == "X");
    const auto read =
        to.read(span<const std::byte>(message.data(), message.size()), span<std::byte>(got.data(), got.size()));
    if (!read) {
      RELOCO_FUZZ_CHECK(wrong && !to.writes_next() && !to.finished());
      return 0;
    }
    RELOCO_FUZZ_CHECK(!wrong || (i == 0 && !last));
  }
  RELOCO_FUZZ_CHECK(!wrong && a.hash() == b.hash());
  return 0;
}
