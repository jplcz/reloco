// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// string_view against std::string_view, and string, sso_string and inline_string<24> against a std::string model.
//
// Input: [mode] then mode-specific bytes.
// - 0, views: [split byte] text, cut into a haystack and a needle at the split byte. find/rfind (character and
//   substring, every start position), find_first_of/_not_of, find_last_of/_not_of, compare, starts_with/ends_with,
//   substr/try_substr, trim, the ASCII-case-insensitive comparisons, split_once, try_char_count and the ASCII case
//   conversions, try_replace, try_repeat.
// - 1, 2, 3: an operation program on a string, an sso_string or an inline_string<24>: append, push_back, pop_back,
//   insert, erase, resize, replace_range, replace_all, replacen, drain, split_off, assign_repeat, append_repeat,
//   padding, append_int, URL and C-escape round trips, hex round trip, case changes, truncate, strip prefix/suffix,
//   assign, clone. Arguments come from the input or, for the operations documented as alias-safe, from the string
//   itself. Opcode bit 7 makes the next allocation fail.
//
// Checked after every operation: the contents equal the model's and stay NUL-terminated. A failed operation fails
// only as it may (allocation_failed after an injected failure; past an inline_string's capacity, out_of_bounds, which
// it uses for a full buffer; out_of_bounds for a bad position; container_empty) and changes nothing. Everything
// allocated is freed.

#include "fuzz_alloc.hpp"

#include <reloco/inline_string.hpp>
#include <reloco/sso_string.hpp>
#include <reloco/string.hpp>
#include <reloco/string_view.hpp>

#include <cstdio>
#include <string>
#include <string_view>

namespace {

using reloco::error;
using reloco_fuzz::alloc_state;
using reloco_fuzz::input;

reloco::allocator<reloco_fuzz::failing_allocator_tag> tracked_heap;

std::string_view std_of(const reloco::string_view &v) {
  return v.empty() ? std::string_view() : std::string_view(v.data(), v.size());
}
reloco::string_view rel_of(const std::string &s) { return reloco::string_view(s.data(), s.size()); }

constexpr std::size_t npos = reloco::string_view::npos;

// ---- 0: views ------------------------------------------------------------------------------------------------------

bool ascii_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; }
char ascii_lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }
char ascii_upper(char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c; }
int sign(int v) { return (v > 0) - (v < 0); }

/** @brief UTF-8 scalar count, or -1 when invalid (no overlongs, surrogates or values past U+10FFFF). */
long utf8_count(std::string_view s) {
  long n = 0;
  for (std::size_t i = 0; i < s.size(); ++n) {
    const auto c = static_cast<unsigned char>(s[i]);
    std::size_t len = 0;
    std::uint32_t cp = 0;
    if (c < 0x80) {
      len = 1;
      cp = c;
    } else if (c >= 0xC2 && c <= 0xDF) {
      len = 2;
      cp = c & 0x1FU;
    } else if (c >= 0xE0 && c <= 0xEF) {
      len = 3;
      cp = c & 0x0FU;
    } else if (c >= 0xF0 && c <= 0xF4) {
      len = 4;
      cp = c & 0x07U;
    } else {
      return -1;
    }
    if (i + len > s.size()) {
      return -1;
    }
    for (std::size_t k = 1; k < len; ++k) {
      const auto cc = static_cast<unsigned char>(s[i + k]);
      if ((cc & 0xC0U) != 0x80U) {
        return -1;
      }
      cp = (cp << 6U) | (cc & 0x3FU);
    }
    if ((len == 3 && cp < 0x800) || (len == 4 && (cp < 0x10000 || cp > 0x10FFFF)) || (cp >= 0xD800 && cp <= 0xDFFF)) {
      return -1;
    }
    i += len;
  }
  return n;
}

void fuzz_views(input &in) {
  const std::uint8_t split = in.take_byte();
  const std::string all(std_of(in.text()));
  const std::size_t cut = all.empty() ? 0 : split % (all.size() + 1);
  const std::string hay = all.substr(0, cut);
  const std::string needle = all.substr(cut, 6);
  const reloco::string_view h = rel_of(hay);
  const reloco::string_view n = rel_of(needle);
  const std::string_view sh(hay);
  const std::string_view sn(needle);

  for (std::size_t pos = 0; pos <= hay.size() + 1; ++pos) {
    RELOCO_FUZZ_CHECK(h.find(n, pos) == sh.find(sn, pos));
    RELOCO_FUZZ_CHECK(h.rfind(n, pos) == sh.rfind(sn, pos));
    RELOCO_FUZZ_CHECK(h.find_first_of(n, pos) == sh.find_first_of(sn, pos));
    RELOCO_FUZZ_CHECK(h.find_first_not_of(n, pos) == sh.find_first_not_of(sn, pos));
    RELOCO_FUZZ_CHECK(h.find_last_of(n, pos) == sh.find_last_of(sn, pos));
    RELOCO_FUZZ_CHECK(h.find_last_not_of(n, pos) == sh.find_last_not_of(sn, pos));
    if (!needle.empty()) {
      RELOCO_FUZZ_CHECK(h.find(needle[0], pos) == sh.find(needle[0], pos));
      RELOCO_FUZZ_CHECK(h.rfind(needle[0], pos) == sh.rfind(needle[0], pos));
    }
    const auto sub = h.try_substr(pos, split);
    RELOCO_FUZZ_CHECK(sub.has_value() == (pos <= hay.size()));
    if (sub) {
      RELOCO_FUZZ_CHECK(std_of(*sub) == sh.substr(pos, split));
      RELOCO_FUZZ_CHECK(std_of(h.substr(pos, split)) == sh.substr(pos, split));
      RELOCO_FUZZ_CHECK(sign(h.compare(pos, split, n)) == sign(sh.compare(pos, split, sn)));
    }
  }
  RELOCO_FUZZ_CHECK(h.find(n) == sh.find(sn) && h.rfind(n) == sh.rfind(sn));
  RELOCO_FUZZ_CHECK(h.find_last_of(n) == sh.find_last_of(sn) && h.find_last_not_of(n) == sh.find_last_not_of(sn));
  RELOCO_FUZZ_CHECK(h.starts_with(n) == (sh.substr(0, sn.size()) == sn));
  RELOCO_FUZZ_CHECK(h.ends_with(n) == (sh.size() >= sn.size() && sh.substr(sh.size() - sn.size()) == sn));
  RELOCO_FUZZ_CHECK((h == n) == (sh == sn) && (h < n) == (sh < sn));

  // trim: ASCII whitespace from either end.
  std::size_t b = 0;
  std::size_t e = hay.size();
  while (b < e && ascii_space(hay[b])) {
    ++b;
  }
  while (e > b && ascii_space(hay[e - 1])) {
    --e;
  }
  RELOCO_FUZZ_CHECK(std_of(h.trim()) == sh.substr(b, e - b));
  std::size_t b2 = 0;
  while (b2 < hay.size() && ascii_space(hay[b2])) {
    ++b2;
  }
  RELOCO_FUZZ_CHECK(std_of(h.trim_start()) == sh.substr(b2));

  // ASCII case
  std::string lh;
  std::string ln;
  for (const char c : hay) {
    lh.push_back(ascii_lower(c));
  }
  for (const char c : needle) {
    ln.push_back(ascii_lower(c));
  }
  RELOCO_FUZZ_CHECK(h.eq_ignore_ascii_case(n) == (lh == ln));
  RELOCO_FUZZ_CHECK(sign(h.compare_ignore_ascii_case(n)) == sign(std::string_view(lh).compare(ln)));
  if (auto up = h.try_to_ascii_uppercase(); up) {
    std::string expect;
    for (const char c : hay) {
      expect.push_back(ascii_upper(c));
    }
    RELOCO_FUZZ_CHECK(std_of(up->view()) == expect);
  }
  if (auto low = h.try_to_ascii_lowercase(); low) {
    RELOCO_FUZZ_CHECK(std_of(low->view()) == lh);
  }

  // split_once: around the first occurrence of a non-empty needle.
  if (!needle.empty()) {
    const auto parts = h.split_once(n);
    const std::size_t at = sh.find(sn);
    RELOCO_FUZZ_CHECK(parts.has_value() == (at != std::string_view::npos));
    if (parts) {
      RELOCO_FUZZ_CHECK(std_of(parts->first) == sh.substr(0, at));
      RELOCO_FUZZ_CHECK(std_of(parts->second) == sh.substr(at + sn.size()));
    }
  }

  // UTF-8
  const long count = utf8_count(sh);
  RELOCO_FUZZ_CHECK(h.is_valid_utf8() == (count >= 0));
  const auto rc = h.try_char_count();
  RELOCO_FUZZ_CHECK(rc.has_value() == (count >= 0) && (!rc || static_cast<long>(*rc) == count));
  bool ascii = true;
  for (const char c : hay) {
    ascii = ascii && static_cast<unsigned char>(c) < 0x80;
  }
  RELOCO_FUZZ_CHECK(h.is_ascii() == ascii);

  // try_replace (every occurrence, left to right) and try_repeat
  if (!needle.empty()) {
    if (auto r = h.try_replace(n, "<>"); r) {
      std::string expect;
      std::size_t from = 0;
      for (std::size_t p = sh.find(sn); p != std::string_view::npos; p = sh.find(sn, from)) {
        expect.append(hay, from, p - from).append("<>");
        from = p + sn.size();
      }
      expect.append(hay, from, std::string::npos);
      RELOCO_FUZZ_CHECK(std_of(r->view()) == expect);
    }
  }
  if (auto r = n.try_repeat(split % 5U); r) {
    std::string expect;
    for (unsigned i = 0; i < split % 5U; ++i) {
      expect += needle;
    }
    RELOCO_FUZZ_CHECK(std_of(r->view()) == expect);
  }
}

// ---- 1..3: mutable strings -----------------------------------------------------------------------------------------

template <typename S> struct traits;
template <> struct traits<reloco::string> {
  static constexpr std::size_t capacity = npos;
  static reloco::string make() { return reloco::string(tracked_heap.ref()); }
};
template <> struct traits<reloco::sso_string> {
  static constexpr std::size_t capacity = npos;
  static reloco::sso_string make() {
    auto s = reloco::sso_string::try_allocate(tracked_heap.ref());
    RELOCO_FUZZ_CHECK_OK(s);
    return std::move(*s);
  }
};
template <> struct traits<reloco::inline_string<24>> {
  static constexpr std::size_t capacity = 24;
  static reloco::inline_string<24> make() { return {}; }
};

std::string take_piece(input &in) {
  const std::size_t len = in.take_byte() % 20U;
  std::string out;
  for (std::size_t i = 0; i < len && in.size() > 0; ++i) {
    out.push_back(static_cast<char>(in.take_byte()));
  }
  return out;
}

template <typename S> void check_same(const S &s, const std::string &model, unsigned op, bool ok) {
  if (std_of(s.view()) != model) {
    RELOCO_BEGIN_UNSAFE_BUFFER_USAGE
    std::fprintf(stderr, "operation %u %s: %zu characters, model %zu\n", op, ok ? "succeeded" : "failed", s.size(),
                 model.size());
    RELOCO_END_UNSAFE_BUFFER_USAGE
  }
  RELOCO_FUZZ_CHECK(s.size() == model.size());
  RELOCO_FUZZ_CHECK(std_of(s.view()) == model);
  RELOCO_BEGIN_UNSAFE_BUFFER_USAGE
  RELOCO_FUZZ_CHECK(s.data()[s.size()] == '\0');
  RELOCO_END_UNSAFE_BUFFER_USAGE
}

/** @brief The error a full @p S reports. inline_string uses out_of_bounds (its tests pin it), where error.hpp and the
 * other inline containers use capacity_exceeded. */
template <typename S> constexpr error full_error = error::out_of_bounds;

/** @brief Whether a failure is one @p S may report: an injected allocation failure, or a full inline string. */
template <typename S> bool may_fail(error e, bool injected) {
  return (e == error::allocation_failed && injected) || (e == full_error<S> && traits<S>::capacity != npos);
}

std::string int_text(std::int64_t v, unsigned base, bool upper) {
  const std::string_view digits =
      upper ? "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ" : "0123456789abcdefghijklmnopqrstuvwxyz";
  std::uint64_t mag = v < 0 ? std::uint64_t{0} - static_cast<std::uint64_t>(v) : static_cast<std::uint64_t>(v);
  std::string out;
  do {
    out.insert(out.begin(), digits[mag % base]);
    mag /= base;
  } while (mag != 0);
  if (v < 0) {
    out.insert(out.begin(), '-');
  }
  return out;
}

template <typename S> void run_strings(input &in) {
  S s = traits<S>::make();
  std::string model;
  constexpr std::size_t cap = traits<S>::capacity;

  // Replacing a character with many, repeatedly, grows a string exponentially: stop well before that costs memory.
  while (in.size() > 0 && model.size() < 8192) {
    const std::uint8_t op = in.take_byte();
    const bool inject = (op & 0x80U) != 0;
    const std::uint8_t a = in.take_byte();
    const std::uint8_t b = in.take_byte();
    // A piece of input, or (bit 6) a piece of the string itself, for the alias-safe operations.
    std::string piece = take_piece(in);
    const bool alias = (op & 0x40U) != 0 && !model.empty();
    const std::size_t alias_at = model.empty() ? 0 : a % model.size();
    const std::size_t alias_len = model.empty() ? 0 : b % (model.size() - alias_at + 1);
    const reloco::string_view self_piece = alias ? s.view().substr(alias_at, alias_len) : rel_of(piece);
    if (alias) {
      piece = model.substr(alias_at, alias_len);
    }
    const std::string before = model;
    std::string expect = model;
    reloco::result<void> r{};
    bool expect_ok = true;
    error expect_error = error::out_of_bounds;
    alloc_state.fail_next = inject;

    switch (op % 24U) {
    case 0:
      expect += piece;
      r = s.try_append(self_piece);
      break;
    case 1:
      expect.push_back(static_cast<char>(a));
      r = s.try_push_back(static_cast<char>(a));
      break;
    case 2:
      if (expect.empty()) {
        expect_ok = false;
        expect_error = error::container_empty;
      } else {
        expect.pop_back();
      }
      r = s.try_pop_back();
      break;
    case 3: {
      const std::size_t pos = a % (model.size() + 3);
      expect_ok = pos <= model.size();
      if (expect_ok) {
        expect.insert(pos, piece);
      }
      r = s.try_insert(pos, self_piece);
      break;
    }
    case 4: {
      const std::size_t pos = a % (model.size() + 3);
      const std::size_t count = b == 255 ? npos : b % 16U;
      expect_ok = pos <= model.size();
      if (expect_ok) {
        expect.erase(pos, count);
      }
      r = s.try_erase(pos, count);
      break;
    }
    case 5:
      expect.resize(a % 48U, static_cast<char>(b));
      r = s.try_resize(a % 48U, static_cast<char>(b));
      break;
    case 6: {
      const std::size_t pos = a % (model.size() + 3);
      const std::size_t count = b % 16U;
      expect_ok = pos <= model.size();
      if (expect_ok) {
        expect.replace(pos, count, piece);
      }
      r = s.try_replace_range(pos, count, self_piece);
      break;
    }
    case 7:
    case 8: {
      // from/to must not alias the string: always input pieces.
      if (model.size() >= 1024) {
        alloc_state.fail_next = false;
        continue;
      }
      const std::string from = model.substr(a % (model.size() + 1), 1 + b % 3U);
      const std::string to = take_piece(in);
      const std::size_t limit = op % 24U == 7 ? npos : b % 3U;
      if (!from.empty()) {
        std::size_t done = 0;
        std::string out;
        std::size_t at = 0;
        for (std::size_t p = model.find(from); p != std::string::npos && done < limit; p = model.find(from, at)) {
          out.append(model, at, p - at).append(to);
          at = p + from.size();
          ++done;
        }
        out.append(model, at, std::string::npos);
        expect = out;
      }
      r = op % 24U == 7 ? s.try_replace_all(rel_of(from), rel_of(to)) : s.try_replacen(rel_of(from), rel_of(to), limit);
      break;
    }
    case 9:
    case 10: {
      const std::size_t pos = a % (model.size() + 3);
      const std::size_t count = op % 24U == 9 ? b % 16U : npos;
      auto drained = op % 24U == 9 ? s.try_drain(pos, count) : s.try_split_off(pos);
      expect_ok = pos <= model.size();
      if (expect_ok) {
        const std::string removed = model.substr(pos, count);
        expect.erase(pos, count);
        if (drained) {
          RELOCO_FUZZ_CHECK(std_of(drained->view()) == removed);
        }
      }
      r = drained ? reloco::result<void>{} : reloco::result<void>(reloco::unexpected(drained.error()));
      break;
    }
    case 11:
      expect.assign(a % 40U, static_cast<char>(b));
      r = s.try_assign_repeat(static_cast<char>(b), a % 40U);
      break;
    case 12:
      for (unsigned i = 0; i < a % 4U; ++i) {
        expect += piece;
      }
      r = s.try_append_repeat(rel_of(piece), a % 4U);
      break;
    case 13: {
      const std::size_t width = a % 40U;
      const char fill = static_cast<char>(b);
      if (width > model.size()) {
        const std::size_t pad = width - model.size();
        switch (b % 3U) {
        case 0:
          expect.insert(0, pad, fill);
          break;
        case 1:
          expect.append(pad, fill);
          break;
        default:
          expect = std::string(pad / 2, fill) + model + std::string(pad - pad / 2, fill);
          break;
        }
      }
      r = b % 3U == 0   ? s.try_pad_left(width, fill)
          : b % 3U == 1 ? s.try_pad_right(width, fill)
                        : s.try_center(width, fill);
      break;
    }
    case 14: {
      std::int64_t v = 0;
      for (unsigned i = 0; i < 8; ++i) {
        v = static_cast<std::int64_t>(static_cast<std::uint64_t>(v) << 8U | in.take_byte());
      }
      const unsigned base = 2U + a % 35U;
      expect += int_text(v, base, (b & 1U) != 0);
      r = s.try_append_int(v, base, (b & 1U) != 0);
      break;
    }
    case 15:
    case 16: {
      // Round trips through a scratch string of the same type: URL encoding, then C escapes.
      S enc = traits<S>::make();
      S dec = traits<S>::make();
      const bool url = op % 24U == 15;
      auto e1 = url ? enc.try_append_url_encoded(rel_of(piece)) : enc.try_append_escaped(rel_of(piece));
      if (e1) {
        for (const char c : std_of(enc.view())) {
          if (url) {
            RELOCO_FUZZ_CHECK((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' ||
                              c == '.' || c == '_' || c == '~' || c == '%');
          }
        }
        auto e2 = url ? dec.try_append_url_decoded(enc.view()) : dec.try_append_unescaped(enc.view());
        if (e2) {
          RELOCO_FUZZ_CHECK(std_of(dec.view()) == piece);
        } else {
          RELOCO_FUZZ_CHECK(may_fail<S>(e2.error(), true));
        }
      } else {
        RELOCO_FUZZ_CHECK(may_fail<S>(e1.error(), true));
      }
      alloc_state.fail_next = false;
      continue;
    }
    case 17: {
      S hex = traits<S>::make();
      S back = traits<S>::make();
      RELOCO_BEGIN_UNSAFE_BUFFER_USAGE
      const reloco::span<const std::uint8_t> bytes(reinterpret_cast<const std::uint8_t *>(piece.data()), piece.size());
      RELOCO_END_UNSAFE_BUFFER_USAGE
      if (hex.try_append_hex(bytes, (a & 1U) != 0) && back.try_append_from_hex(hex.view())) {
        RELOCO_FUZZ_CHECK(std_of(back.view()) == piece);
      }
      alloc_state.fail_next = false;
      continue;
    }
    case 18:
      for (char &c : expect) {
        c = (a & 1U) != 0 ? ascii_upper(c) : ascii_lower(c);
      }
      if ((a & 1U) != 0) {
        s.make_ascii_uppercase();
      } else {
        s.make_ascii_lowercase();
      }
      break;
    case 19:
      if (a % 48U < expect.size()) {
        expect.resize(a % 48U);
      }
      s.truncate(a % 48U);
      break;
    case 20: {
      const bool prefix = (a & 1U) != 0;
      const bool has =
          prefix ? std::string_view(model).substr(0, piece.size()) == piece
                 : model.size() >= piece.size() && model.compare(model.size() - piece.size(), npos, piece) == 0;
      if (has) {
        expect = prefix ? model.substr(piece.size()) : model.substr(0, model.size() - piece.size());
      }
      const bool removed = prefix ? s.strip_prefix_in_place(rel_of(piece)) : s.strip_suffix_in_place(rel_of(piece));
      RELOCO_FUZZ_CHECK(removed == has);
      break;
    }
    case 21:
      expect = piece;
      r = s.try_assign(self_piece);
      break;
    case 22: {
      if constexpr (cap == npos) {
        auto c = s.try_clone();
        if (c) {
          RELOCO_FUZZ_CHECK(std_of(c->view()) == model);
        } else {
          RELOCO_FUZZ_CHECK(may_fail<S>(c.error(), inject));
        }
      }
      alloc_state.fail_next = false;
      continue;
    }
    default:
      expect = model;
      if (piece.size() <= 4) { // parse as an integer, like try_parse
        const auto p = s.template try_parse<std::int32_t>();
        RELOCO_FUZZ_CHECK(p.has_value() == rel_of(model).template try_parse<std::int32_t>().has_value());
      }
      break;
    }
    const bool injected = alloc_state.fail_next == false && inject; // the injected failure was consumed
    alloc_state.fail_next = false;

    if (r) {
      RELOCO_FUZZ_CHECK(expect_ok);
      RELOCO_FUZZ_CHECK(expect.size() <= cap);
      model = expect;
    } else if (!expect_ok) {
      RELOCO_FUZZ_CHECK(r.error() == expect_error);
    } else {
      if (!may_fail<S>(r.error(), injected)) {
        RELOCO_BEGIN_UNSAFE_BUFFER_USAGE
        std::fprintf(stderr, "operation %u on %zu characters (model result %zu): ", op % 24U, before.size(),
                     expect.size());
        RELOCO_END_UNSAFE_BUFFER_USAGE
        reloco_fuzz::failed_result(__FILE__, __LINE__, "an operation the model expects to succeed", r.error());
      }
      // Full only when the result would not fit; a growing replace_range from the string itself needs room for the
      // whole argument while it works (documented).
      const bool transient = op % 24U == 6 && alias && model.size() + piece.size() > cap;
      if (cap != npos && r.error() == full_error<S> && expect.size() <= cap && !transient) {
        RELOCO_BEGIN_UNSAFE_BUFFER_USAGE
        std::fprintf(stderr, "operation %u on %zu characters reported a full string; the result has %zu\n", op % 24U,
                     before.size(), expect.size());
        RELOCO_END_UNSAFE_BUFFER_USAGE
        RELOCO_FUZZ_CHECK(expect.size() > cap);
      }
    }
    check_same(s, r ? model : before, op % 24U, r.has_value());
    if (!r) {
      model = before;
    }
  }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  input in(data, size);
  alloc_state = {};
  switch (in.take_byte() % 4U) {
  case 0:
    fuzz_views(in);
    break;
  case 1:
    run_strings<reloco::string>(in);
    break;
  case 2:
    run_strings<reloco::sso_string>(in);
    break;
  default:
    run_strings<reloco::inline_string<24>>(in);
    break;
  }
  RELOCO_FUZZ_CHECK(alloc_state.outstanding == 0);
  return 0;
}
