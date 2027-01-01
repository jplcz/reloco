// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file unicode_bidi.hpp
 * @brief The order in which text is shown that has Hebrew or Arabic in it: Unicode's bidirectional algorithm (UAX #9).
 *
 * @code
 * auto p = reloco::bidi_paragraph::try_create(text, reloco::bidi_direction::automatic, alloc);
 * auto runs = p->try_line(0, p->size(), alloc);                        // result<vector<bidi_run>>, from left to right
 * for (const reloco::bidi_run &r : *runs) draw(text.substr(r.position, r.size), r.is_right_to_left());
 * @endcode
 *
 * - Text is stored in the order in which it is read. Hebrew and Arabic go from right to left, but numbers and English
 *   words in them from left to right, and spaces and brackets go with what they belong to.
 * - Each byte gets a level: even ones are written from left to right, odd ones from right to left. A line is cut into
 *   runs of one level, in the order in which they are shown.
 * - First find out where the lines end (`unicode_lines.hpp`), then ask for each of them: the order depends on it.
 * - `try_visual_line` gives the text as it is shown, for a terminal that knows nothing of this. Arabic letters are not
 *   joined by it.
 * - One paragraph at a time, up to and with the first separator, such as `\n`; `size()` tells where the next begins.
 * - UTF-8, a byte that is not valid is a neutral character. The time goes with the length, whatever the text is. It
 *   takes 20 bytes for each code point while it works, and one for each byte afterwards. The table is that of Unicode
 *   17.0.
 */

#include "array.hpp"
#include "default_allocator.hpp"
#include "detail/unicode_bidi_table.hpp"
#include "detail/unicode_table.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string.hpp"
#include "string_view.hpp"
#include "unicode_graphemes.hpp"
#include "utf.hpp"
#include "vector.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <utility>

namespace reloco {

/** @brief Which way a paragraph goes as a whole. */
enum class bidi_direction : std::uint8_t {
  left_to_right,
  right_to_left,
  automatic, ///< As its first letter; from left to right if it has none.
};

/** @brief A part of a line that goes one way. */
struct bidi_run {
  std::size_t position{0}; ///< In the text of the paragraph.
  std::size_t size{0};
  std::uint8_t level{0};
  [[nodiscard]] constexpr bool is_right_to_left() const noexcept { return level % 2U != 0; }
};

namespace detail {

/** @brief `Bidi_Class`, in the order of the table. */
enum class bidi_class : std::uint8_t {
  left,
  right,
  arabic,
  number,
  sign,       // + and -
  terminator, // $ and %
  arabic_number,
  separator, // . and ,
  mark,
  nothing,
  paragraph,
  tab,
  space,
  neutral,
  embed_left,
  override_left,
  embed_right,
  override_right,
  pop,
  isolate_left,
  isolate_right,
  isolate_first,
  pop_isolate,
};

/** @brief What the table has for a code point. */
struct bidi_entry {
  bidi_class kind{bidi_class::neutral};
  bool opens{false};
  bool closes{false};
};
[[nodiscard]] constexpr bidi_entry bidi_entry_of(const utf_decoded &d) noexcept {
  if (!d.valid) {
    return {};
  }
  const unsigned v = unicode_value<unicode_bidi_table>(d.code_point);
  return {static_cast<bidi_class>(v & 31U), (v & 32U) != 0, (v & 64U) != 0};
}

/** @brief What goes with @p cp in a list, if it is there. */
[[nodiscard]] constexpr optional<char32_t> unicode_twin_of(span<const unicode_twin> all, char32_t cp) noexcept {
  std::size_t from = 0;
  std::size_t to = all.size();
  while (from < to) {
    const std::size_t middle = from + (to - from) / 2U;
    if (all[middle].first == cp) {
      return char32_t{all[middle].second};
    }
    if (all[middle].first < cp) {
      from = middle + 1U;
    } else {
      to = middle;
    }
  }
  return nullopt;
}

/** @brief Finds the levels of a paragraph; made for one, and gone afterwards. */
class bidi_resolver {
  using c = bidi_class;
  static constexpr std::uint8_t max_level = 125;
  static constexpr std::size_t max_brackets = 63;
  static constexpr std::uint32_t none = std::numeric_limits<std::uint32_t>::max();

  // Bits for the two ways, in what was found between brackets.
  static constexpr std::uint8_t found_left = 1;
  static constexpr std::uint8_t found_right = 2;

  /** @brief A code point. */
  struct item {
    std::uint32_t position{0};
    // First the isolate around this one, then the next of the same sequence, then the bracket that closes this one.
    std::uint32_t link{none};
    c original{c::neutral};
    c kind{c::neutral};
    std::uint8_t level{0};
    std::uint8_t placed{0}; // the level that the text asked for, before the rules about letters and numbers
    std::uint8_t found{0};
    bool opens{false};
    bool closes{false};
    bool starts{false}; // a sequence

    /** @brief Whether the rules after X9 do not see it. */
    [[nodiscard]] bool is_removed() const noexcept {
      return original == c::nothing || (original >= c::embed_left && original <= c::pop);
    }
    [[nodiscard]] bool is_isolate() const noexcept {
      return original >= c::isolate_left && original <= c::isolate_first;
    }
  };
  struct status {
    std::uint8_t level{0};
    c forced{c::neutral}; // left or right if something overrides
    bool isolate{false};
    std::uint32_t from{none};
  };
  struct opening {
    char32_t bracket{0};
    std::uint32_t place{0};
    std::uint8_t found{0};
  };

public:
  explicit bidi_resolver(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : items_(alloc), sequence_(alloc), statuses_(alloc), openings_(alloc) {}

  /** @brief Fills in a level for each byte, up to the end of the first paragraph; gives the level of the paragraph. */
  [[nodiscard]] result<std::uint8_t> run(string_view text, bidi_direction direction,
                                         vector<std::uint8_t> &levels) noexcept {
    const result<std::size_t> end = read(text);
    RELOCO_RETURN_IF_ERROR(end);
    std::uint8_t base = direction == bidi_direction::right_to_left ? 1 : 0;
    const c first = find_first_letters();
    if (direction == bidi_direction::automatic) {
      base = first == c::right ? 1 : 0;
    }
    RELOCO_RETURN_IF_ERROR(embed(base));
    connect();
    RELOCO_RETURN_IF_ERROR(resolve_all(text, base));
    RELOCO_RETURN_IF_ERROR(levels.try_reserve(*end));
    std::uint8_t level = base;
    for (std::size_t i = 0; i < items_.size(); ++i) {
      const item &x = items_[i];
      level = x.is_removed() ? level : x.level; // what is not seen goes with what is before it
      const std::size_t to = i + 1U < items_.size() ? items_[i + 1U].position : *end;
      for (std::size_t at = x.position; at < to; ++at) {
        RELOCO_RETURN_IF_ERROR(levels.try_push_back(level));
      }
    }
    return base;
  }

private:
  [[nodiscard]] static constexpr c way_of(std::uint8_t level) noexcept { return level % 2U == 0 ? c::left : c::right; }
  /** @brief The way of what is not neutral, where numbers count as from right to left (N0, N1). */
  [[nodiscard]] static constexpr optional<c> strong_of(c kind) noexcept {
    if (kind == c::left) {
      return c::left;
    }
    return kind == c::right || kind == c::number || kind == c::arabic_number ? optional<c>(c::right) : nullopt;
  }

  /** @brief P1: the code points of the first paragraph, and where it ends. */
  [[nodiscard]] result<std::size_t> read(string_view text) noexcept {
    if (text.size() >= none) {
      return reloco::unexpected(error::out_of_range);
    }
    std::size_t at = 0;
    while (at < text.size()) {
      const utf_decoded d = decode_utf8(text, at);
      const bidi_entry e = bidi_entry_of(d);
      item x;
      x.position = static_cast<std::uint32_t>(at);
      x.original = x.kind = e.kind;
      x.opens = e.opens;
      x.closes = e.closes;
      RELOCO_RETURN_IF_ERROR(items_.try_push_back(x));
      at += d.length;
      if (e.kind == c::paragraph) {
        if (d.code_point == U'\r' && at < text.size() && text[at] == '\n') {
          ++at; // as a part of the same item
        }
        break;
      }
    }
    return at;
  }

  /** @brief P2, P3: the way of the first letter in each isolate, in `found`, and in the paragraph, which is returned.
   */
  [[nodiscard]] c find_first_letters() noexcept {
    c first = c::neutral;
    std::uint32_t inside = none;
    for (std::size_t i = 0; i < items_.size(); ++i) {
      item &x = items_[i];
      if (x.is_isolate()) {
        x.link = inside;
        inside = static_cast<std::uint32_t>(i);
      } else if (x.original == c::pop_isolate) {
        inside = inside == none ? none : items_[inside].link;
      } else if (x.original <= c::arabic) {
        const bool left = x.original == c::left;
        if (inside == none) {
          first = first != c::neutral ? first : left ? c::left : c::right;
        } else if (items_[inside].found == 0) {
          items_[inside].found = left ? found_left : found_right;
        }
      }
    }
    return first;
  }

  /** @brief X1 to X8: the levels that the text asks for. Afterwards the link of a `pop_isolate` is what it ends. */
  [[nodiscard]] result<void> embed(std::uint8_t base) noexcept {
    RELOCO_RETURN_IF_ERROR(statuses_.try_push_back(status{base, c::neutral, false, none}));
    std::size_t lost_isolates = 0; // too deep
    std::size_t lost_embeddings = 0;
    std::size_t isolates = 0;
    for (std::size_t i = 0; i < items_.size(); ++i) {
      item x = items_[i];
      x.link = none;
      if (x.original == c::pop_isolate) {
        if (lost_isolates != 0) {
          --lost_isolates;
        } else if (isolates != 0) {
          lost_embeddings = 0;
          while (!statuses_[statuses_.size() - 1U].isolate) {
            statuses_.pop_back();
          }
          x.link = statuses_[statuses_.size() - 1U].from;
          statuses_.pop_back();
          --isolates;
        }
      }
      const status now = statuses_[statuses_.size() - 1U];
      x.level = x.placed = x.original == c::paragraph ? base : now.level;
      if (!x.is_removed() && x.original != c::paragraph && now.forced != c::neutral) {
        x.kind = now.forced;
      }
      items_[i] = x;
      if (x.original == c::pop) {
        if (lost_isolates == 0 && lost_embeddings != 0) {
          --lost_embeddings;
        } else if (lost_isolates == 0 && !now.isolate && statuses_.size() > 1U) {
          statuses_.pop_back();
        }
      } else if (x.is_isolate() || (x.original >= c::embed_left && x.original <= c::override_right)) {
        const bool right = x.original == c::embed_right || x.original == c::override_right ||
                           x.original == c::isolate_right || (x.original == c::isolate_first && x.found == found_right);
        status next;
        next.level = static_cast<std::uint8_t>(right ? (now.level + 1U) | 1U : (now.level + 2U) & ~1U);
        next.forced = x.original == c::override_left    ? c::left
                      : x.original == c::override_right ? c::right
                                                        : c::neutral;
        next.isolate = x.is_isolate();
        next.from = static_cast<std::uint32_t>(i);
        if (next.level <= max_level && lost_isolates == 0 && lost_embeddings == 0) {
          RELOCO_RETURN_IF_ERROR(statuses_.try_push_back(next));
          isolates += next.isolate ? 1U : 0U;
        } else if (next.isolate) {
          ++lost_isolates;
        } else if (lost_isolates == 0) {
          ++lost_embeddings;
        }
      }
    }
    return {};
  }

  /** @brief X10: links each code point to the next one of its sequence; an isolate leaves out what is in it. */
  void connect() noexcept {
    std::uint32_t before = none;
    for (std::size_t i = 0; i < items_.size(); ++i) {
      const item x = items_[i];
      if (x.is_removed()) {
        continue;
      }
      const std::uint32_t opened = x.link;
      const auto here = static_cast<std::uint32_t>(i);
      items_[i].link = none;
      if (before != none && items_[before].level == x.level) {
        items_[before].link = here;
      } else if (opened != none) {
        items_[opened].link = here;
      } else {
        items_[i].starts = true;
      }
      before = here;
    }
  }

  /** @brief X10: each sequence by the rules W1 to I2. */
  [[nodiscard]] result<void> resolve_all(string_view text, std::uint8_t base) noexcept {
    std::uint8_t before = base; // the level of the one before
    for (std::size_t i = 0; i < items_.size(); ++i) {
      if (items_[i].is_removed()) {
        continue;
      }
      if (items_[i].starts) {
        sequence_.clear();
        for (auto at = static_cast<std::uint32_t>(i); at != none; at = items_[at].link) {
          RELOCO_RETURN_IF_ERROR(sequence_.try_push_back(at));
        }
        const std::uint8_t level = items_[i].placed;
        const std::uint32_t last = sequence_[sequence_.size() - 1U];
        std::uint8_t after = base;
        if (!items_[last].is_isolate()) {
          std::size_t next = last + std::size_t{1};
          while (next < items_.size() && items_[next].is_removed()) {
            ++next;
          }
          after = next < items_.size() ? items_[next].placed : base;
        }
        const c start = way_of(std::max(before, level));
        const c end = way_of(std::max(after, level));
        resolve_weak(start);
        RELOCO_RETURN_IF_ERROR(resolve_brackets(text, start, way_of(level)));
        resolve_neutral(start, end, way_of(level));
        raise_levels();
      }
      before = items_[i].placed;
    }
    return {};
  }

  /** @brief W1 to W7: marks, numbers, and the signs in and around them. */
  void resolve_weak(c start) noexcept {
    c before = start; // for marks
    c strong = start;
    for (const std::uint32_t at : sequence_) {
      item &x = items_[at];
      if (x.kind == c::mark) { // W1
        x.kind = before >= c::isolate_left ? c::neutral : before;
      }
      before = x.kind;
      if (x.kind <= c::arabic) {
        strong = x.kind;
      } else if (x.kind == c::number && strong == c::arabic) { // W2
        x.kind = c::arabic_number;
      }
      if (x.kind == c::arabic) { // W3
        x.kind = c::right;
      }
    }
    for (std::size_t i = 1; i + 1U < sequence_.size(); ++i) { // W4
      const c a = items_[sequence_[i - 1U]].kind;
      const c b = items_[sequence_[i + 1U]].kind;
      item &x = items_[sequence_[i]];
      if (a == b && ((a == c::number && (x.kind == c::sign || x.kind == c::separator)) ||
                     (a == c::arabic_number && x.kind == c::separator))) {
        x.kind = a;
      }
    }
    before = start;
    strong = start;
    for (std::size_t i = 0; i < sequence_.size();) {
      const c kind = items_[sequence_[i]].kind;
      std::size_t end = i + 1U;
      c becomes = kind;
      if (kind == c::terminator) { // W5, W6
        while (end < sequence_.size() && items_[sequence_[end]].kind == c::terminator) {
          ++end;
        }
        const bool numeric =
            before == c::number || (end < sequence_.size() && items_[sequence_[end]].kind == c::number);
        becomes = numeric ? c::number : c::neutral;
      } else if (kind == c::sign || kind == c::separator) {
        becomes = c::neutral;
      }
      before = becomes;
      if (kind == c::left || kind == c::right) {
        strong = kind;
      } else if (becomes == c::number && strong == c::left) { // W7
        becomes = c::left;
      }
      for (; i < end; ++i) {
        items_[sequence_[i]].kind = becomes;
      }
    }
  }

  /** @brief N0: brackets go with what is in them, or else with what is before them. */
  [[nodiscard]] result<void> resolve_brackets(string_view text, c start, c embedding) noexcept {
    openings_.clear();
    bool any = false;
    for (const std::uint32_t at : sequence_) {
      items_[at].link = none;
      items_[at].found = 0;
    }
    for (std::size_t i = 0; i < sequence_.size(); ++i) { // BD16
      const item &x = items_[sequence_[i]];
      if (const auto way = strong_of(x.kind); way && !openings_.empty()) {
        openings_[openings_.size() - 1U].found |= *way == c::left ? found_left : found_right;
      }
      if (x.kind != c::neutral || (!x.opens && !x.closes)) {
        continue;
      }
      const auto bracket = unicode_twin_of(unicode_twins::brackets, decode_utf8(text, x.position).code_point);
      if (x.opens) {
        if (openings_.size() == max_brackets) {
          break;
        }
        RELOCO_RETURN_IF_ERROR(
            openings_.try_push_back(opening{bracket.value_or(U'\0'), static_cast<std::uint32_t>(i), 0}));
        continue;
      }
      std::size_t match = openings_.size();
      while (match != 0 && openings_[match - 1U].bracket != bracket.value_or(U'\0')) {
        --match;
      }
      if (match == 0) {
        continue;
      }
      std::uint8_t found = 0; // also in those that are not closed
      while (openings_.size() >= match) {
        const opening o = openings_[openings_.size() - 1U];
        openings_.pop_back();
        found |= o.found;
        if (openings_.size() + 1U == match) {
          items_[sequence_[o.place]].link = static_cast<std::uint32_t>(i);
          items_[sequence_[o.place]].found = found;
        }
      }
      if (!openings_.empty()) {
        openings_[openings_.size() - 1U].found |= found;
      }
      any = true;
    }
    if (any) {
      place_brackets(start, embedding);
    }
    return {};
  }
  void place_brackets(c start, c embedding) noexcept {
    c context = start;
    const std::uint8_t same = embedding == c::left ? found_left : found_right;
    for (std::size_t i = 0; i < sequence_.size(); ++i) {
      const item x = items_[sequence_[i]];
      if (x.link != none && x.found != 0) {
        // What is in them goes the other way only: then so do they, if what is before them does.
        const c way = (x.found & same) != 0 ? embedding : context;
        place_bracket(i, way);
        place_bracket(x.link, way);
      }
      context = strong_of(items_[sequence_[i]].kind).value_or(context);
    }
  }
  /** @brief A bracket, and the marks on it. */
  void place_bracket(std::size_t i, c way) noexcept {
    do {
      items_[sequence_[i]].kind = way;
      ++i;
    } while (i < sequence_.size() && items_[sequence_[i]].original == c::mark);
  }

  /** @brief N1, N2: what is neutral goes with both sides if they agree, or else with the level. */
  void resolve_neutral(c start, c end, c embedding) noexcept {
    c before = start;
    for (std::size_t i = 0; i < sequence_.size();) {
      if (const auto way = strong_of(items_[sequence_[i]].kind)) {
        before = *way;
        ++i;
        continue;
      }
      std::size_t to = i;
      optional<c> after{};
      while (to < sequence_.size() && !after) {
        after = strong_of(items_[sequence_[to]].kind);
        to += after ? 0U : 1U;
      }
      const c way = after.value_or(end) == before ? before : embedding;
      for (; i < to; ++i) {
        items_[sequence_[i]].kind = way;
      }
    }
  }

  /** @brief I1, I2. */
  void raise_levels() noexcept {
    for (const std::uint32_t at : sequence_) {
      item &x = items_[at];
      const bool number = x.kind == c::number || x.kind == c::arabic_number;
      if (x.level % 2U != 0) {
        x.level = static_cast<std::uint8_t>(x.level + (x.kind == c::right ? 0U : 1U));
      } else {
        x.level = static_cast<std::uint8_t>(x.level + (number ? 2U : x.kind == c::right ? 1U : 0U));
      }
    }
  }

  vector<item> items_;
  vector<std::uint32_t> sequence_; // indexes of items
  vector<status> statuses_;
  vector<opening> openings_;
};

} // namespace detail

/** @brief What looks like @p cp from the other side, such as `)` for `(`: it is shown instead in what goes from right
 * to left. */
[[nodiscard]] constexpr optional<char32_t> bidi_mirrored(char32_t cp) noexcept {
  return detail::unicode_twin_of(detail::unicode_twins::mirrored, cp);
}

/** @brief A paragraph whose levels are known. The text has to outlive it. */
class RELOCO_OWNER bidi_paragraph {
public:
  /** @brief Looks at the first paragraph of @p text. Fails with the error of the allocator, or `out_of_range` for a
   * text of 4 GB or more. */
  [[nodiscard]] static result<bidi_paragraph>
  try_create(string_view text RELOCO_LIFETIMEBOUND, bidi_direction direction = bidi_direction::automatic,
             allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept {
    vector<std::uint8_t> levels(alloc);
    const result<std::uint8_t> base = detail::bidi_resolver(alloc).run(text, direction, levels);
    RELOCO_RETURN_IF_ERROR(base);
    return bidi_paragraph(text.substr(0, levels.size()), *base, std::move(levels));
  }

  [[nodiscard]] string_view text() const noexcept { return text_; }
  /** @brief How many bytes it has, with its separator. */
  [[nodiscard]] std::size_t size() const noexcept { return text_.size(); }
  /** @brief 0 if it goes from left to right as a whole, or 1. */
  [[nodiscard]] std::uint8_t level() const noexcept { return base_; }
  /** @brief For each byte, before it is known where the lines end. */
  [[nodiscard]] span<const std::uint8_t> levels() const noexcept RELOCO_LIFETIMEBOUND { return levels_; }
  /** @brief Whether all of it is written from left to right, so that nothing has to be done. */
  [[nodiscard]] bool is_plain() const noexcept {
    for (const std::uint8_t l : levels_) {
      if (l != 0) {
        return false;
      }
    }
    return base_ == 0;
  }

  /** @brief The runs of the line from @p from up to @p to, in the order in which they are shown, from left to right.
   * `out_of_range` if there is no such line. */
  [[nodiscard]] result<vector<bidi_run>>
  try_line(std::size_t from, std::size_t to,
           allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) const noexcept {
    if (from > to || to > size()) {
      return reloco::unexpected(error::out_of_range);
    }
    using c = detail::bidi_class;
    vector<bidi_run> runs(alloc);
    // L1: spaces at the end of a line, and those before a tab, go with the paragraph.
    std::size_t spaces = from; // where those begin that may be such ones
    for (std::size_t at = from; at < to;) {
      const utf_decoded d = decode_utf8(text_, at);
      const c kind = detail::bidi_entry_of(d).kind;
      const std::size_t next = std::min<std::size_t>(at + d.length, to);
      if (kind == c::tab || kind == c::paragraph) {
        RELOCO_RETURN_IF_ERROR(add(runs, bidi_run{spaces, next - spaces, base_}));
        spaces = next;
      } else if (kind != c::space && kind != c::nothing && kind < c::embed_left) {
        for (; spaces < next; ++spaces) {
          RELOCO_RETURN_IF_ERROR(add(runs, bidi_run{spaces, 1, levels_[spaces]}));
        }
      }
      at = next;
    }
    if (spaces < to) {
      RELOCO_RETURN_IF_ERROR(add(runs, bidi_run{spaces, to - spaces, base_}));
    }
    put_in_order(runs);
    return runs;
  }

  /** @brief Puts a line at the end of @p out as it is shown, for a terminal that writes all from left to right: marks
   * stay behind what they are on, and brackets are turned round. */
  [[nodiscard]] result<void> try_visual_line(string &out, std::size_t from, std::size_t to) const noexcept {
    const auto runs = try_line(from, to, out.get_allocator());
    RELOCO_RETURN_IF_ERROR(runs);
    for (const bidi_run &r : *runs) {
      const string_view part = text_.substr(r.position, r.size);
      if (!r.is_right_to_left()) {
        RELOCO_RETURN_IF_ERROR(out.try_append(part));
        continue;
      }
      for (std::size_t end = part.size(); end != 0;) {
        const std::size_t begin = previous_grapheme(part, end);
        string_view one = part.substr(begin, end - begin);
        const utf_decoded d = decode_utf8(one, 0);
        const auto other = d.valid ? bidi_mirrored(d.code_point) : nullopt;
        if (other) {
          const utf8_encoded units = encode_utf8(*other);
          RELOCO_RETURN_IF_ERROR(out.try_append(units.view()));
          one = one.substr(d.length);
        }
        RELOCO_RETURN_IF_ERROR(out.try_append(one));
        end = begin;
      }
    }
    return {};
  }

private:
  bidi_paragraph(string_view text RELOCO_LIFETIMEBOUND, std::uint8_t base, vector<std::uint8_t> &&levels) noexcept
      : text_(text), levels_(std::move(levels)), base_(base) {}

  [[nodiscard]] static result<void> add(vector<bidi_run> &runs, bidi_run r) noexcept {
    if (!runs.empty() && runs[runs.size() - 1U].level == r.level) {
      runs[runs.size() - 1U].size += r.size;
      return {};
    }
    return runs.try_push_back(r);
  }
  /** @brief L2: from the highest level down to the lowest odd one, turns round all that is at least as high. */
  static void put_in_order(vector<bidi_run> &runs) noexcept {
    std::uint8_t highest = 0;
    for (const bidi_run &r : runs) {
      highest = std::max(highest, r.level);
    }
    const span<bidi_run> all(runs);
    for (std::uint8_t level = highest; level > 0; --level) {
      for (std::size_t from = 0; from < all.size(); ++from) {
        std::size_t to = from;
        while (to < all.size() && all[to].level >= level) {
          ++to;
        }
        if (to > from) {
          all.subspan(from, to - from).reverse();
          from = to;
        }
      }
    }
  }

  string_view text_;
  vector<std::uint8_t> levels_;
  std::uint8_t base_;
};

} // namespace reloco
