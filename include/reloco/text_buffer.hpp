// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file text_buffer.hpp
 * @brief `text_buffer`: a text that is edited, however long it is: to insert and erase anywhere, and to find a line,
 * takes a few steps (a piece table in a balanced tree, as editors have it).
 *
 * @code
 * RELOCO_ASSIGN_OR_RETURN(auto text, reloco::text_buffer::try_create(file, alloc));   // file is only looked at
 * RELOCO_RETURN_IF_ERROR(text.try_insert(5, "new"));
 * RELOCO_RETURN_IF_ERROR(text.try_replace(0, 3, "old"));                  // instead of the bytes 0 to 2
 * text.lines();                                                           // how many
 * RELOCO_ASSIGN_OR_RETURN(auto line, text.line(17));                      // from where to where, without the \n
 * text.for_each_part(line.begin, line.end, [&](reloco::string_view s) noexcept { out.write(s); });
 * text.line_of(cursor);
 * @endcode
 *
 * - Positions are bytes; keep to the borders of characters yourself (`utf8.hpp`). Lines end with `\n` and count from 0.
 * - The text it starts with stays where it is, and has to live as long. What is inserted is kept until the end, also
 *   when it is erased again: after very much editing, write it out and start anew.
 * - After an error nothing has changed.
 */

#include "default_allocator.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "span.hpp"
#include "string_view.hpp"
#include "vector.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <tuple>
#include <utility>

namespace reloco {

/** @brief From where to where something is in a text. */
struct text_range {
  std::size_t begin{0};
  std::size_t end{0};
};

/** @brief See the file comment. Move-only. */
class RELOCO_OWNER text_buffer {
public:
  text_buffer(text_buffer &&) noexcept = default;
  text_buffer &operator=(text_buffer &&) noexcept = default;
  text_buffer(const text_buffer &) = delete;
  text_buffer &operator=(const text_buffer &) = delete;

  /** @brief Starts with @p original, which it keeps looking at. About 72 bytes for each 4 KiB of it. */
  [[nodiscard]] static result<text_buffer>
  try_create(string_view original RELOCO_LIFETIMEBOUND,
             allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept {
    text_buffer b(original, alloc);
    RELOCO_RETURN_IF_ERROR(b.reserve_pieces(pieces_for(original.size())));
    b.root_ = b.pieces_of(false, 0, original.size());
    return b;
  }

  [[nodiscard]] std::size_t size() const noexcept { return size_of(root_); }
  [[nodiscard]] bool empty() const noexcept { return root_ == none; }
  /** @brief How many lines there are: one more than there are `\n`. */
  [[nodiscard]] std::size_t lines() const noexcept { return newlines_of(root_) + 1U; }

  /** @brief Puts @p text, which is not a part of this one, in at @p at; `out_of_range` behind the end. */
  [[nodiscard]] result<void> try_insert(std::size_t at, string_view text) noexcept { return try_replace(at, at, text); }
  /** @brief Takes the bytes from @p begin to before @p end away. */
  [[nodiscard]] result<void> try_erase(std::size_t begin, std::size_t end) noexcept {
    return try_replace(begin, end, string_view());
  }
  /** @brief Puts @p text in the place of the bytes from @p begin to before @p end. */
  [[nodiscard]] result<void> try_replace(std::size_t begin, std::size_t end, string_view text) noexcept {
    if (begin > end || end > size()) {
      return reloco::unexpected(error::out_of_range);
    }
    RELOCO_RETURN_IF_ERROR(make_room(added_, text.size()));
    RELOCO_RETURN_IF_ERROR(reserve_pieces(saturating_sum(pieces_for(text.size()), std::size_t{2})));
    const std::size_t from = added_.size();
    for (const char c : text) {
      std::ignore = added_.try_push_back(c);
    }
    if (begin == end && extend(begin, from, text.size())) {
      return {};
    }
    cut(begin);
    cut(end);
    const halves tail = split(root_, end);
    const halves head = split(tail.left, begin);
    release(head.right);
    const std::uint32_t inserted = pieces_of(true, from, text.size());
    const std::uint32_t begins = join(head.left, inserted);
    root_ = join(begins, tail.right);
    return {};
  }

  /** @brief The text from @p at on, as far as it is in one piece; empty at the end. */
  [[nodiscard]] string_view part_at(std::size_t at) const noexcept RELOCO_LIFETIMEBOUND {
    const place p = find(at);
    return p.piece == none ? string_view() : text_of(p.piece).substr(p.offset);
  }
  /** @brief Calls `visit(string_view)` for the pieces of the text from @p begin to before @p end, or its end. */
  template <typename Visit> void for_each_part(std::size_t begin, std::size_t end, Visit &&visit) const noexcept {
    place p = find(begin);
    for (std::size_t left = end > begin ? end - begin : 0; left != 0 && p.piece != none;) {
      const string_view part = text_of(p.piece).substr(p.offset, left);
      left -= part.size();
      visit(part);
      p = place{after(p.piece), 0};
    }
  }
  /** @brief Copies the text from @p at on to @p out, as much as there is; how much it was. */
  std::size_t copy(std::size_t at, span<char> out) const noexcept {
    std::size_t done = 0;
    for_each_part(at, at > ~std::size_t{0} - out.size() ? ~std::size_t{0} : at + out.size(),
                  [&done, out](string_view part) noexcept {
                    out.subspan(done, part.size()).copy_from(span<const char>(part));
                    done += part.size();
                  });
    return done;
  }

  /** @brief In which line the byte @p at is, or would be at the end. */
  [[nodiscard]] std::size_t line_of(std::size_t at) const noexcept {
    std::size_t before = 0;
    std::uint32_t n = root_;
    while (n != none) {
      const piece &p = pieces_[n];
      const std::size_t left = size_of(p.left);
      if (at < left) {
        n = p.left;
        continue;
      }
      at -= left;
      before += newlines_of(p.left);
      if (at < p.size) {
        return before + count_newlines(text_of(n).substr(0, at));
      }
      at -= p.size;
      before += p.newlines;
      n = p.right;
    }
    return before;
  }
  /** @brief Where line @p number begins and ends, without its `\n`; `out_of_range` if there are not so many. */
  [[nodiscard]] result<text_range> line(std::size_t number) const noexcept {
    if (number >= lines()) {
      return reloco::unexpected(error::out_of_range);
    }
    const std::size_t begin = number == 0 ? 0 : newline(number - 1U) + 1U;
    return text_range{begin, number + 1U == lines() ? size() : newline(number)};
  }

private:
  static constexpr std::uint32_t none = ~std::uint32_t{0};
  static constexpr std::size_t most = 4096; // of a piece: so much is looked through to find a line

  /** @brief A piece of one of the two texts, and a node of the tree: a treap, whose order is that of the text. */
  struct piece {
    std::size_t begin{0};
    std::size_t all_size{0}; ///< With all below it.
    std::size_t all_newlines{0};
    std::uint32_t size{0};
    std::uint32_t newlines{0};
    std::uint32_t left{none};
    std::uint32_t right{none};
    std::uint32_t up{none}; ///< In the list of free ones the next.
    std::uint32_t priority{0};
    bool is_added{false};
  };
  struct halves {
    std::uint32_t left;
    std::uint32_t right;
  };
  struct place {
    std::uint32_t piece;
    std::size_t offset;
  };

  text_buffer(string_view original RELOCO_LIFETIMEBOUND, allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : original_(original), added_(alloc), pieces_(alloc) {}

  [[nodiscard]] static constexpr std::size_t pieces_for(std::size_t size) noexcept {
    return saturating_sum(size / most, std::size_t{size % most != 0 ? 1U : 0U});
  }
  [[nodiscard]] static std::uint32_t count_newlines(string_view text) noexcept {
    std::uint32_t n = 0;
    for (const char c : text) {
      n += c == '\n' ? 1U : 0U;
    }
    return n;
  }
  [[nodiscard]] std::size_t size_of(std::uint32_t n) const noexcept { return n == none ? 0 : pieces_[n].all_size; }
  [[nodiscard]] std::size_t newlines_of(std::uint32_t n) const noexcept {
    return n == none ? 0 : pieces_[n].all_newlines;
  }
  [[nodiscard]] string_view text_of(std::uint32_t n) const noexcept RELOCO_LIFETIMEBOUND {
    const piece &p = pieces_[n];
    const string_view all = p.is_added ? string_view(span<const char>(added_)) : original_;
    return all.substr(p.begin, p.size);
  }

  // ---- memory ----

  /** @brief Room for @p more, and for as much again as there is, so that it is not moved for each key. */
  template <typename T> [[nodiscard]] static result<void> make_room(vector<T> &v, std::size_t more) noexcept {
    if (more <= v.capacity() - v.size()) {
      return {};
    }
    const std::size_t needed = saturating_sum(v.size(), more);
    return v.try_reserve(std::max(needed, saturating_sum(v.size(), v.size())));
  }
  [[nodiscard]] result<void> reserve_pieces(std::size_t count) noexcept {
    if (count > none - pieces_.size()) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    return make_room(pieces_, count > free_count_ ? count - free_count_ : 0);
  }
  /** @brief A new piece, for which there is room. */
  [[nodiscard]] std::uint32_t make(bool is_added, std::size_t begin, std::size_t size) noexcept {
    std::uint32_t n = free_;
    if (n != none) {
      free_ = pieces_[n].up;
      --free_count_;
    } else {
      n = static_cast<std::uint32_t>(pieces_.size());
      std::ignore = pieces_.try_push_back(piece{});
    }
    random_ ^= random_ << 13U;
    random_ ^= random_ >> 17U;
    random_ ^= random_ << 5U;
    piece p;
    p.begin = begin;
    p.size = static_cast<std::uint32_t>(size);
    p.priority = random_;
    p.is_added = is_added;
    pieces_[n] = p;
    count(n);
    return n;
  }
  void count(std::uint32_t n) noexcept {
    const std::uint32_t newlines = count_newlines(text_of(n));
    pieces_[n].newlines = newlines;
    renew(n);
  }
  [[nodiscard]] std::uint32_t pieces_of(bool is_added, std::size_t begin, std::size_t size) noexcept {
    std::uint32_t all = none;
    while (size != 0) {
      const std::size_t part = std::min(size, most);
      const std::uint32_t n = make(is_added, begin, part);
      all = join(all, n);
      begin += part;
      size -= part;
    }
    return all;
  }
  /** @brief Gives the tree below @p n back. */
  void release(std::uint32_t n) noexcept {
    std::uint32_t waiting = n; // linked through `up`
    if (n != none) {
      pieces_[n].up = none;
    }
    while (waiting != none) {
      const std::uint32_t at = waiting;
      const std::uint32_t left = pieces_[at].left;
      const std::uint32_t right = pieces_[at].right;
      waiting = pieces_[at].up;
      if (left != none) {
        pieces_[left].up = waiting;
        waiting = left;
      }
      if (right != none) {
        pieces_[right].up = waiting;
        waiting = right;
      }
      pieces_[at].up = free_;
      free_ = at;
      ++free_count_;
    }
  }

  // ---- the tree ----

  void renew(std::uint32_t n) noexcept {
    const std::uint32_t left = pieces_[n].left;
    const std::uint32_t right = pieces_[n].right;
    const std::size_t size = size_of(left) + size_of(right);
    const std::size_t newlines = newlines_of(left) + newlines_of(right);
    pieces_[n].all_size = size + pieces_[n].size;
    pieces_[n].all_newlines = newlines + pieces_[n].newlines;
  }
  void renew_from(std::uint32_t n) noexcept {
    for (; n != none; n = pieces_[n].up) {
      renew(n);
    }
  }
  /** @brief Hangs @p n below @p up, on one side; it is the top if there is none. */
  void hang(std::uint32_t up, bool right, std::uint32_t n, std::uint32_t &top) noexcept {
    if (up == none) {
      top = n;
    } else if (right) {
      pieces_[up].right = n;
    } else {
      pieces_[up].left = n;
    }
    if (n != none) {
      pieces_[n].up = up;
    }
  }
  /** @brief Parts the tree at @p at, where a piece begins. */
  [[nodiscard]] halves split(std::uint32_t n, std::size_t at) noexcept {
    halves top{none, none};
    std::uint32_t left_end = none; // where the next one of the left half hangs, on the right
    std::uint32_t right_end = none;
    while (n != none) {
      const std::uint32_t left = pieces_[n].left;
      const std::size_t before = size_of(left);
      if (at <= before) {
        hang(right_end, false, n, top.right);
        right_end = n;
        n = left;
      } else {
        hang(left_end, true, n, top.left);
        left_end = n;
        at -= before + pieces_[n].size;
        n = pieces_[n].right;
      }
    }
    hang(left_end, true, none, top.left);
    hang(right_end, false, none, top.right);
    renew_from(left_end);
    renew_from(right_end);
    return top;
  }
  [[nodiscard]] std::uint32_t join(std::uint32_t a, std::uint32_t b) noexcept {
    std::uint32_t top = none;
    std::uint32_t up = none;
    bool right = false;
    while (a != none && b != none) {
      const bool first = pieces_[a].priority >= pieces_[b].priority;
      const std::uint32_t n = first ? a : b;
      hang(up, right, n, top);
      up = n;
      right = first;
      if (first) {
        a = pieces_[n].right;
      } else {
        b = pieces_[n].left;
      }
    }
    hang(up, right, a != none ? a : b, top);
    renew_from(up);
    return top;
  }
  /** @brief The piece with the byte @p at; none behind the end. */
  [[nodiscard]] place find(std::size_t at) const noexcept {
    std::uint32_t n = root_;
    while (n != none) {
      const piece &p = pieces_[n];
      const std::size_t before = size_of(p.left);
      if (at < before) {
        n = p.left;
      } else if (at - before < p.size) {
        return {n, at - before};
      } else {
        at -= before + p.size;
        n = p.right;
      }
    }
    return {none, 0};
  }
  [[nodiscard]] std::uint32_t after(std::uint32_t n) const noexcept {
    if (pieces_[n].right != none) {
      n = pieces_[n].right;
      while (pieces_[n].left != none) {
        n = pieces_[n].left;
      }
      return n;
    }
    std::uint32_t up = pieces_[n].up;
    while (up != none && pieces_[up].right == n) {
      n = up;
      up = pieces_[n].up;
    }
    return up;
  }
  /** @brief Makes a piece begin at @p at. */
  void cut(std::size_t at) noexcept {
    const place p = find(at);
    if (p.piece == none || p.offset == 0) {
      return;
    }
    const piece whole = pieces_[p.piece];
    pieces_[p.piece].size = static_cast<std::uint32_t>(p.offset);
    count(p.piece);
    renew_from(p.piece);
    const std::uint32_t rest = make(whole.is_added, whole.begin + p.offset, whole.size - p.offset);
    const halves h = split(root_, at);
    const std::uint32_t begins = join(h.left, rest);
    root_ = join(begins, h.right);
  }
  /** @brief If what was added last ends at @p at, it grows by what was added behind it: a text that is typed does not
   * become a piece for each key. */
  [[nodiscard]] bool extend(std::size_t at, std::size_t from, std::size_t size) noexcept {
    if (at == 0 || size == 0) {
      return size == 0;
    }
    const std::uint32_t n = find(at - 1U).piece;
    const piece &p = pieces_[n];
    if (!p.is_added || p.begin + p.size != from || find(at - 1U).offset + 1U != p.size || size > most - p.size) {
      return false;
    }
    pieces_[n].size += static_cast<std::uint32_t>(size);
    count(n);
    renew_from(n);
    return true;
  }
  /** @brief Where the `\n` with this number is, which is there. */
  [[nodiscard]] std::size_t newline(std::size_t number) const noexcept {
    std::size_t before = 0;
    std::uint32_t n = root_;
    while (n != none) {
      const piece &p = pieces_[n];
      const std::size_t left = newlines_of(p.left);
      if (number < left) {
        n = p.left;
        continue;
      }
      number -= left;
      before += size_of(p.left);
      if (number < p.newlines) {
        for (const char c : text_of(n)) {
          if (c == '\n') {
            if (number == 0) {
              return before;
            }
            --number;
          }
          ++before;
        }
      }
      number -= p.newlines;
      before += p.size;
      n = p.right;
    }
    return before;
  }

  string_view original_;
  vector<char> added_;
  vector<piece> pieces_;
  std::uint32_t root_{none};
  std::uint32_t free_{none};
  std::uint32_t free_count_{0};
  std::uint32_t random_{0x9E3779B9U};
};

} // namespace reloco
