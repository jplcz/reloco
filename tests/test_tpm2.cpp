// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "tpm2_scenario.hpp"
#include "tpm2_transcript.hpp"

#include <reloco/cell.hpp>
#include <reloco/lifetime.hpp>

namespace tpm2_tests {
namespace {

unsigned digit(char c) { return static_cast<unsigned>(c <= '9' ? c - '0' : c - 'a' + 10); }
bytes from_hex(string_view text, span<std::byte> out RELOCO_LIFETIMEBOUND) {
  for (std::size_t i = 0; i < text.size() / 2; ++i) {
    out[i] = static_cast<std::byte>(digit(text[2 * i]) << 4U | digit(text[2 * i + 1]));
  }
  return out.first(text.size() / 2);
}

/** @brief Gives the recorded answers, if it is asked exactly what was asked then. */
class replay {
public:
  static constexpr std::size_t nowhere = ~std::size_t{0};
  /** @brief With @p flip, bit @p bit of that byte of the last answer is another one. */
  explicit replay(span<const string_view> log RELOCO_LIFETIMEBOUND, std::size_t flip = nowhere, unsigned bit = 0)
      : log_(log), flip_(flip), bit_(bit) {}
  reloco::result<std::size_t> operator()(bytes c, span<std::byte> r) const noexcept {
    const std::size_t at = at_.get();
    if (log_.size() < 2 || at > log_.size() - 2) {
      return reloco::unexpected(error::no_message);
    }
    reloco::array<std::byte, 2048> asked{};
    EXPECT_TRUE(same(c, from_hex(log_[at], asked.as_span()))) << "command " << at / 2;
    const std::size_t size = from_hex(log_[at + 1], r).size();
    if (at + 2 == log_.size() && flip_ < size) {
      r[flip_] ^= static_cast<std::byte>(1U << bit_);
    }
    at_.set(at + 2);
    return size;
  }
  /** @brief Whether @p b was on the wires since `forget`. */
  [[nodiscard]] bool saw(bytes b) const {
    reloco::array<char, 64> text{};
    const string_view digits("0123456789abcdef");
    for (std::size_t i = 0; i < b.size(); ++i) {
      text[2 * i] = digits[std::to_integer<std::size_t>(b[i]) >> 4U];
      text[2 * i + 1] = digits[std::to_integer<std::size_t>(b[i]) & 15U];
    }
    const auto said = log_.subspan(mark_.get(), at_.get() - mark_.get());
    return std::any_of(said.begin(), said.end(), [&text, &b](string_view line) {
      return line.find(string_view(text.as_span().first(2 * b.size()))) != string_view::npos;
    });
  }
  void forget() const { mark_.set(at_.get()); }
  void signature(bytes, bytes, bytes) const {} // OpenSSL checked these when it was recorded
  [[nodiscard]] bool done() const { return at_.get() == log_.size(); }

private:
  span<const string_view> log_;
  std::size_t flip_;
  unsigned bit_;
  reloco::cell<std::size_t> at_{0};
  reloco::cell<std::size_t> mark_{0};
};

TEST(Tpm2, WholeLife) {
  const replay r(life_log.as_span());
  whole_life(r);
  EXPECT_TRUE(r.done());
}

TEST(Tpm2, ChangedAnswersAreNoticed) {
  reloco::array<std::byte, 4096> work{};
  {
    const replay r(hidden_log.as_span());
    const auto secret = hidden_secret(r, work.as_span());
    ASSERT_TRUE(secret);
    EXPECT_TRUE(same(secret->as_span(), string_view("the key of the dis").as_bytes()));
    // Nothing secret stays in the working memory.
    EXPECT_EQ(string_view(bytes(work.as_span()).as_chars()).find("the key"), string_view::npos);
  }
  const std::size_t size = hidden_log[hidden_log.size() - 1].size() / 2;
  for (std::size_t i = 0; i < size; ++i) {
    for (unsigned bit = 0; bit < 8; ++bit) {
      const replay r(hidden_log.as_span(), i, bit);
      EXPECT_FALSE(hidden_secret(r, work.as_span())) << i << ' ' << bit;
    }
  }
}

TEST(Tpm2, Policies) {
  // PolicyAuthValue alone, as in the TCG's own profiles.
  reloco::array<std::byte, 32> known{};
  tpm2::policy p;
  EXPECT_EQ(p.digest(), sha256_digest{});
  ASSERT_TRUE(p.auth_value());
  EXPECT_TRUE(same(p.digest().as_span(),
                   from_hex("8fcd2169ab92694e0c633f1ab772842b8241bbc20288981fc7ac1eddc1fddb0e", known.as_span())));
  const reloco::array<sha256_digest, 9> many{};
  EXPECT_EQ(p.any_of(many.as_span()).error(), error::invalid_argument);
  EXPECT_EQ(p.any_of(many.as_span().first(1)).error(), error::invalid_argument);
}

TEST(Tpm2, Codes) {
  EXPECT_EQ(tpm2::error_of(0x98E), error::permission_denied); // the first session's authorization
  EXPECT_EQ(tpm2::error_of(0x9A2), error::permission_denied);
  EXPECT_EQ(tpm2::error_of(0x18B), error::not_found);
  EXPECT_EQ(tpm2::error_of(0x921), error::busy);
  EXPECT_EQ(tpm2::error_of(0x922), error::try_again);
  EXPECT_EQ(tpm2::error_of(0x902), error::resource_exhausted);
  EXPECT_EQ(tpm2::error_of(0x910), error::not_found);
  EXPECT_EQ(tpm2::error_of(0x14C), error::already_exists);
  EXPECT_EQ(tpm2::error_of(0xFFFFFF00), error::protocol_error);
}

TEST(Tpm2, Registers) {
  tpm2::pcr_set s{0, 7, 23, 24, 99};
  EXPECT_EQ(s.bits(), 0x800081U);
  EXPECT_TRUE(s.has(23));
  EXPECT_FALSE(s.has(24));
  EXPECT_NE(s, tpm2::pcr_set());
  EXPECT_EQ(tpm2::pcr_set::of_bits(0xFF800081U), s);
}

TEST(Tpm2, Limits) {
  reloco::array<std::byte, 128> work{};
  const reloco::array<std::byte, 32> seed{};
  const reloco::cell<std::size_t> calls{0};
  tpm2::client tpm(
      [&calls](bytes, span<std::byte> r) noexcept -> reloco::result<std::size_t> {
        calls.set(calls.get() + 1);
        return r.size() + 1; // a transport that lies
      },
      work.as_span(), seed);
  EXPECT_EQ(tpm.startup().error(), error::bad_message);
  EXPECT_EQ(calls.get(), 1U);
  const reloco::array<std::byte, 100> large{};
  EXPECT_EQ(tpm.stir(large.as_span()).error(), error::capacity_exceeded); // half of the memory is for the command
  const auto nothing = tpm2::auth::password({});
  reloco::array<std::byte, 16> out{};
  EXPECT_EQ(tpm.create(tpm2::owner, nothing, tpm2::key_template::sealed(), {}, {}, out.as_span()).error(),
            error::invalid_argument); // nothing to seal
  EXPECT_EQ(tpm.create_primary(tpm2::owner, nothing, tpm2::key_template::sealed()).error(), error::invalid_argument);
  EXPECT_EQ(tpm.start_session(tpm2::owner, large.as_span().first(0)).error(), error::bad_message);
  EXPECT_EQ(calls.get(), 2U);
}

TEST(Tpm2, StatementsAreWhole) {
  // The quote of the recorded life, cut everywhere.
  reloco::array<std::byte, 2048> answer{};
  bool found = false;
  for (std::size_t i = 1; i < life_log.size(); i += 2) {
    const bytes a = from_hex(life_log[i], answer.as_span());
    if (string_view(life_log[i - 1]).substr(12, 8) != string_view("00000158") || a.size() < 100) {
      continue;
    }
    found = true;
    const std::size_t size = std::to_integer<std::size_t>(a[14]) << 8U | std::to_integer<std::size_t>(a[15]);
    const bytes said = a.subspan(16, size);
    EXPECT_TRUE(tpm2::statement::parse(said));
    for (std::size_t n = 0; n < said.size(); ++n) {
      EXPECT_FALSE(tpm2::statement::parse(said.first(n))) << n;
    }
    EXPECT_FALSE(tpm2::statement::parse(a.subspan(16, size + 1)));
  }
  EXPECT_TRUE(found);
}

} // namespace
} // namespace tpm2_tests
