// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file text_search.hpp
 * @brief Finds one text in another (`substring_finder`), or any number of texts at once (`pattern_set`), in time that
 * only grows with the length of what is searched, whatever the texts are. In memory of the caller.
 *
 * @code
 * constexpr reloco::substring_finder boundary("\r\n--frame");   // prepared once, and used often
 * std::size_t at = boundary.find(body);                         // or string_view::npos
 *
 * constexpr reloco::array<reloco::string_view, 3> words{{"error", "fatal", "out of memory"}};
 * reloco::pattern_storage<32> memory;                           // a node for each byte of the patterns, and one more
 * auto set = reloco::pattern_set::try_create(words.as_span(), memory.rooms(), reloco::letter_case::ignored);
 * set->search(line, [&](const reloco::pattern_match &m) noexcept { ++count[m.pattern]; });   // all, also overlapping
 * auto first = set->find(line);                                 // the leftmost one, and of these the longest
 *
 * reloco::pattern_scanner scan(*set);                           // for what comes in pieces
 * scan.feed(piece, report);                                     // finds also what is cut in two
 * @endcode
 *
 * - `substring_finder` is the two-way algorithm of Crochemore and Perrin: no tables, and no text makes it slow.
 *   `string_view::find` needs no preparation and is as good for short texts that nobody chose to be slow.
 * - `pattern_set` is the automaton of Aho and Corasick. A step costs a look at the bytes that may follow in the
 *   patterns: the more patterns share a beginning and then differ, the more.
 * - Texts are bytes. With `letter_case::ignored` the letters of ASCII are the same in both cases.
 * - For patterns with a structure see `regex.hpp`, for many searches in one text `suffix_array.hpp`.
 */

#include "array.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief One text to be found, prepared; see the file comment. */
class RELOCO_POINTER substring_finder {
public:
  constexpr explicit substring_finder(string_view needle RELOCO_LIFETIMEBOUND) noexcept : needle_(needle) {
    const cut less = last_suffix(needle, false);
    const cut greater = last_suffix(needle, true);
    const cut best = less.at > greater.at ? less : greater;
    at_ = best.at;
    period_ = best.period;
    repeats_ = at_ <= needle.size() - (needle.empty() ? 0 : period_);
    for (std::size_t i = 0; repeats_ && i < at_; ++i) {
      repeats_ = needle[i] == needle[i + period_];
    }
    if (!repeats_) { // a step that is never too long
      const std::size_t rest = needle.size() - at_;
      period_ = (at_ > rest ? at_ : rest) + 1U;
    }
    for (const char c : needle) {
      bytes_ |= bit(c);
    }
  }

  /** @brief Where it begins in @p text the first time, at @p from or later; `string_view::npos` if nowhere. */
  [[nodiscard]] constexpr std::size_t find(string_view text, std::size_t from = 0) const noexcept {
    const std::size_t size = needle_.size();
    if (from > text.size()) {
      return string_view::npos;
    }
    if (size == 0) {
      return from;
    }
    std::size_t known = 0; // so many bytes are right already, if it repeats itself
    while (size <= text.size() - from) {
      if ((bytes_ & bit(text[from + size - 1])) == 0) { // that is nowhere in it
        from += size;
        known = 0;
        continue;
      }
      std::size_t i = at_ > known ? at_ : known;
      while (i < size && needle_[i] == text[from + i]) {
        ++i;
      }
      if (i < size) {
        from += i - at_ + 1U;
        known = 0;
        continue;
      }
      i = at_;
      while (i > known && needle_[i - 1] == text[from + i - 1]) {
        --i;
      }
      if (i <= known) {
        return from;
      }
      from += period_;
      known = repeats_ ? size - period_ : 0;
    }
    return string_view::npos;
  }
  [[nodiscard]] constexpr bool is_in(string_view text) const noexcept { return find(text) != string_view::npos; }
  /** @brief How often it is in @p text, without overlaps; for an empty one, 0. */
  [[nodiscard]] constexpr std::size_t count(string_view text) const noexcept {
    std::size_t n = 0;
    for (std::size_t at = needle_.empty() ? string_view::npos : find(text); at != string_view::npos;
         at = find(text, at + needle_.size())) {
      ++n;
    }
    return n;
  }
  [[nodiscard]] constexpr string_view needle() const noexcept { return needle_; }

private:
  struct cut {
    std::size_t at;
    std::size_t period;
  };
  [[nodiscard]] static constexpr std::uint64_t bit(char c) noexcept {
    return std::uint64_t{1} << (static_cast<unsigned char>(c) & 63U);
  }
  /** @brief Where the largest suffix begins, in the order of the bytes or the other one, and its period. */
  [[nodiscard]] static constexpr cut last_suffix(string_view text, bool other_order) noexcept {
    std::size_t left = 0;
    std::size_t right = 1;
    std::size_t same = 0;
    std::size_t period = 1;
    while (right < text.size() && same < text.size() - right) {
      const auto a = static_cast<unsigned char>(text[right + same]);
      const auto b = static_cast<unsigned char>(text[left + same]);
      if (a == b) {
        ++same;
        if (same == period) {
          right += same;
          same = 0;
        }
      } else if ((a < b) != other_order) {
        right += same + 1U;
        same = 0;
        period = right - left;
      } else {
        left = right;
        ++right;
        same = 0;
        period = 1;
      }
    }
    return {left, period};
  }

  string_view needle_;
  std::size_t at_{0};
  std::size_t period_{1};
  std::uint64_t bytes_{0};
  bool repeats_{false};
};

enum class letter_case : std::uint8_t { matters, ignored };

/** @brief A pattern that was found: its number, and where it is in all that was searched. */
struct pattern_match {
  std::uint32_t pattern{0};
  std::uint64_t begin{0};
  std::uint64_t end{0};
};

/** @brief What `pattern_set` keeps for the beginning of a pattern. */
struct pattern_node {
  std::uint32_t child{0};   ///< The first one with one byte more; 0: none.
  std::uint32_t sibling{0}; ///< The next one with the same parent.
  std::uint32_t shorter{0}; ///< The longest one that this ends with.
  std::uint32_t ending{0};  ///< The longest whole pattern that this ends with, but is not; 0: none.
  std::uint32_t next{0};    ///< In the order of their lengths.
  std::uint32_t size{0};
  std::uint32_t pattern{none};
  std::uint8_t byte{0};
  static constexpr std::uint32_t none = ~std::uint32_t{0};
};

struct RELOCO_POINTER pattern_rooms {
  span<pattern_node> nodes{};
  span<std::uint32_t> first{}; ///< 256 of them.
};
/** @brief The memory of a `pattern_set` with patterns of fewer than @p Nodes bytes together. */
template <std::size_t Nodes> class pattern_storage {
public:
  [[nodiscard]] pattern_rooms rooms() noexcept RELOCO_LIFETIMEBOUND { return {nodes_.as_span(), first_.as_span()}; }

private:
  array<pattern_node, Nodes> nodes_{};
  array<std::uint32_t, 256> first_{};
};

/** @brief Any number of texts to be found at once; see the file comment. The patterns are not needed any more. */
class RELOCO_POINTER pattern_set {
public:
  /** @brief `invalid_argument` for an empty pattern, `already_exists` for one that is there twice, `capacity_exceeded`
   * if @p rooms has too few nodes. */
  [[nodiscard]] static result<pattern_set> try_create(span<const string_view> patterns,
                                                      pattern_rooms rooms RELOCO_LIFETIMEBOUND,
                                                      letter_case letters = letter_case::matters) noexcept {
    if (rooms.nodes.empty() || rooms.first.size() < 256 || patterns.size() >= pattern_node::none) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    pattern_set set(rooms, letters);
    for (std::size_t i = 0; i < patterns.size(); ++i) {
      RELOCO_RETURN_IF_ERROR(set.add(patterns[i], static_cast<std::uint32_t>(i)));
    }
    set.link();
    return set;
  }

  /** @brief Calls @p found with a `pattern_match` for each place where a pattern is, in the order of their ends, and
   * the longer ones first. */
  template <typename Found> void search(string_view text, Found &&found) const noexcept {
    std::uint32_t at = 0;
    for (std::size_t i = 0; i < text.size(); ++i) {
      at = step(at, text[i]);
      report(at, std::uint64_t{i} + 1U, found);
    }
  }
  /** @brief The match that begins first in @p text, at @p from or later, and of these the longest. */
  [[nodiscard]] optional<pattern_match> find(string_view text, std::size_t from = 0) const noexcept {
    optional<pattern_match> best;
    std::uint32_t at = 0;
    for (std::size_t i = from; i < text.size(); ++i) {
      at = step(at, text[i]);
      const std::uint64_t end = std::uint64_t{i} + 1U;
      if (best && end - nodes_[at].size > best->begin) {
        break; // whatever comes begins later
      }
      const std::uint32_t whole = nodes_[at].pattern != pattern_node::none ? at : nodes_[at].ending;
      if (whole != 0 && (!best || end - nodes_[whole].size <= best->begin)) {
        best = pattern_match{nodes_[whole].pattern, end - nodes_[whole].size, end};
      }
    }
    return best;
  }
  [[nodiscard]] bool is_any_in(string_view text) const noexcept { return find(text).has_value(); }
  /** @brief How many nodes are used. */
  [[nodiscard]] std::size_t size() const noexcept { return size_; }

private:
  friend class pattern_scanner;
  pattern_set(const pattern_rooms &rooms, letter_case letters) noexcept
      : nodes_(rooms.nodes), first_(rooms.first.first(256)), ignore_(letters == letter_case::ignored) {
    first_.fill(0);
    nodes_[0] = pattern_node();
  }
  [[nodiscard]] std::uint8_t folded(char c) const noexcept {
    return static_cast<std::uint8_t>(ignore_ && c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
  }
  [[nodiscard]] std::uint32_t child(std::uint32_t at, std::uint8_t byte) const noexcept {
    if (at == 0) {
      return first_[byte];
    }
    std::uint32_t c = nodes_[at].child;
    while (c != 0 && nodes_[c].byte != byte) {
      c = nodes_[c].sibling;
    }
    return c;
  }
  [[nodiscard]] result<void> add(string_view pattern, std::uint32_t number) noexcept {
    if (pattern.empty()) {
      return reloco::unexpected(error::invalid_argument);
    }
    std::uint32_t at = 0;
    for (const char c : pattern) {
      const std::uint8_t byte = folded(c);
      std::uint32_t to = child(at, byte);
      if (to == 0) {
        if (size_ >= nodes_.size() || size_ >= pattern_node::none) {
          return reloco::unexpected(error::capacity_exceeded);
        }
        to = static_cast<std::uint32_t>(size_++);
        pattern_node n;
        n.byte = byte;
        n.size = nodes_[at].size + 1U;
        n.sibling = nodes_[at].child;
        nodes_[to] = n;
        nodes_[at].child = to;
        if (at == 0) {
          first_[byte] = to;
        }
      }
      at = to;
    }
    if (nodes_[at].pattern != pattern_node::none) {
      return reloco::unexpected(error::already_exists);
    }
    nodes_[at].pattern = number;
    return {};
  }
  /** @brief Says where to go on when no pattern goes on; the shorter nodes first. */
  void link() noexcept {
    std::uint32_t last = 0;
    for (std::uint32_t at = 0;; at = nodes_[at].next) {
      for (std::uint32_t c = nodes_[at].child; c != 0; c = nodes_[c].sibling) {
        const std::uint32_t to = at == 0 ? 0 : step(nodes_[at].shorter, static_cast<char>(nodes_[c].byte));
        nodes_[c].shorter = to;
        nodes_[c].ending = nodes_[to].pattern != pattern_node::none ? to : nodes_[to].ending;
        nodes_[last].next = c;
        last = c;
      }
      if (at == last) {
        return;
      }
    }
  }
  [[nodiscard]] std::uint32_t step(std::uint32_t at, char c) const noexcept {
    const std::uint8_t byte = folded(c);
    for (;;) {
      const std::uint32_t to = child(at, byte);
      if (to != 0 || at == 0) {
        return to;
      }
      at = nodes_[at].shorter;
    }
  }
  template <typename Found> void report(std::uint32_t at, std::uint64_t end, Found &found) const noexcept {
    for (std::uint32_t n = nodes_[at].pattern != pattern_node::none ? at : nodes_[at].ending; n != 0;
         n = nodes_[n].ending) {
      found(pattern_match{nodes_[n].pattern, end - nodes_[n].size, end});
    }
  }

  span<pattern_node> nodes_;
  span<std::uint32_t> first_;
  std::size_t size_{1};
  bool ignore_;
};

/** @brief Searches a text that comes in pieces, such as from a connection. */
class RELOCO_POINTER pattern_scanner {
public:
  explicit pattern_scanner(const pattern_set &set RELOCO_LIFETIMEBOUND) noexcept : set_(set) {}

  /** @brief As `pattern_set::search`; places are counted from the first piece on. */
  template <typename Found> void feed(string_view piece, Found &&found) noexcept {
    for (const char c : piece) {
      at_ = set_.step(at_, c);
      ++size_;
      set_.report(at_, size_, found);
    }
  }
  /** @brief So many of the last bytes may be the beginning of a match. */
  [[nodiscard]] std::size_t pending() const noexcept { return set_.nodes_[at_].size; }
  [[nodiscard]] std::uint64_t size() const noexcept { return size_; }
  void restart() noexcept {
    at_ = 0;
    size_ = 0;
  }

private:
  const pattern_set &set_;
  std::uint32_t at_{0};
  std::uint64_t size_{0};
};

} // namespace reloco
